// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Jun Murakami
#include "PluginProcessor.h"
#include "PluginEditor.h"
#include "Version.h"
#include "util/DiagnosticLog.h"

#include <cmath>
#include <algorithm>
#include <memory>
#include <vector>

namespace {
    inline void atomicMaxFloat(std::atomic<float>& slot, float candidate) noexcept
    {
        float prev = slot.load(std::memory_order_relaxed);
        while (candidate > prev &&
               !slot.compare_exchange_weak(prev, candidate,
                                           std::memory_order_acq_rel,
                                           std::memory_order_relaxed))
        { /* retry */ }
    }

    inline void sanitizeBufferFinite(juce::AudioBuffer<float>& buffer, int numChannels, int numSamples) noexcept
    {
        for (int ch = 0; ch < numChannels; ++ch)
        {
            auto* data = buffer.getWritePointer(ch);
            for (int i = 0; i < numSamples; ++i)
            {
                if (! std::isfinite(data[i]))
                    data[i] = 0.0f;
            }
        }
    }

    // SC フィルタの slope choice index (0..3) → dB/oct (6/12/18/24)。
    inline int scSlopeDbFromIndex(int idx) noexcept
    {
        static constexpr int kSlopes[] = { 6, 12, 18, 24 };
        return kSlopes[juce::jlimit(0, 3, idx)];
    }

    // 対数スキュー（等比マッピング）付き NormalisableRange を組み立てる。
    juce::NormalisableRange<float> makeLogRange(float start, float end, float interval = 0.0f)
    {
        return juce::NormalisableRange<float>(
            start, end,
            [](float a, float b, float t)  { return a * std::pow(b / a, t); },
            [](float a, float b, float v)  { return std::log(v / a) / std::log(b / a); },
            [interval](float a, float b, float v)
            {
                v = juce::jlimit(a, b, v);
                if (interval > 0.0f)
                    v = a * std::pow(b / a, std::round(std::log(v / a) / std::log(b / a) / interval) * interval);
                return v;
            });
    }
}

float ZeroGateAudioProcessor::gainToReductionDb(float gainLin) noexcept
{
    return gainLin >= 1.0f ? 0.0f : -juce::Decibels::gainToDecibels(gainLin, -kMaxReductionDb);
}

ZeroGateAudioProcessor::ZeroGateAudioProcessor()
    : AudioProcessor(BusesProperties()
                         .withInput ("Input",     juce::AudioChannelSet::stereo(), true)
                         .withInput ("Sidechain", juce::AudioChannelSet::stereo(), false)
                         .withOutput("Output",    juce::AudioChannelSet::stereo(), true)),
      parameters(*this, nullptr, juce::Identifier("ZeroGate"), createParameterLayout())
{
    // WebView 起動診断ログ + Linux 描画/起動緩和策（エディタ生成より前に実行）
    wvdiag::DiagnosticLog::install(ZEROGATE_PRODUCT_NAME, ZEROGATE_VERSION_STRING);

#if ZEROGATE_ENABLE_REMOTE
    // 作るだけでは通信しない。読み込みから 1.5 秒たってから JmRemote Hub を探し、見つけたらつなぐ
    //  （プラグインスキャンで一瞬だけ作られるインスタンスはつながらない）。
    remote = std::make_unique<jmremote::JuceRemoteSession>(*this, parameters, zg::remote::makeProduct(*this));
#endif
}

ZeroGateAudioProcessor::~ZeroGateAudioProcessor()
{
#if ZEROGATE_ENABLE_REMOTE
    remote.reset();
#endif
    meterSnapshotTimer.stopTimer();
}

void ZeroGateAudioProcessor::pushWaveformSample(float absPeakSample, float perSampleGainLin) noexcept
{
    if (absPeakSample > waveformSlicePeakAccum)
        waveformSlicePeakAccum = absPeakSample;
    if (perSampleGainLin < waveformSliceMinGainAccum)
        waveformSliceMinGainAccum = perSampleGainLin;

    if (++waveformSliceSampleCount >= waveformSliceSize)
    {
        // SPSC: 満杯時は黙って捨てる（30Hz で数十 slice しか消費しないため、2048 slot では現実にはあふれない）
        int start1 = 0, size1 = 0, start2 = 0, size2 = 0;
        waveformFifo.prepareToWrite(1, start1, size1, start2, size2);
        if (size1 > 0)
        {
            waveformPeakBuffer   [static_cast<size_t>(start1)] = waveformSlicePeakAccum;
            waveformMinGainBuffer[static_cast<size_t>(start1)] = waveformSliceMinGainAccum;
            waveformFifo.finishedWrite(1);
        }
        // スマホリモート用の 2 本目（受信中だけ）。満杯なら同じく最新を捨てる
        if (remoteWaveformEnabled.load(std::memory_order_relaxed))
        {
            int r1 = 0, rs1 = 0, r2 = 0, rs2 = 0;
            remoteWaveformFifo.prepareToWrite(1, r1, rs1, r2, rs2);
            if (rs1 > 0)
            {
                remoteWaveformPeakBuffer   [static_cast<size_t>(r1)] = waveformSlicePeakAccum;
                remoteWaveformMinGainBuffer[static_cast<size_t>(r1)] = waveformSliceMinGainAccum;
                remoteWaveformFifo.finishedWrite(1);
            }
        }
        waveformSliceSampleCount  = 0;
        waveformSlicePeakAccum    = 0.0f;
        waveformSliceMinGainAccum = 1.0f;
    }
}

void ZeroGateAudioProcessor::setRemoteWaveformEnabled(bool enabled) noexcept
{
    if (enabled)
    {
        // 前回の受信の残りを読み捨ててから書き込みを始めてもらう（消費側の操作だけで済ませる）
        const int stale = remoteWaveformFifo.getNumReady();
        if (stale > 0)
        {
            int s1 = 0, n1 = 0, s2 = 0, n2 = 0;
            remoteWaveformFifo.prepareToRead(stale, s1, n1, s2, n2);
            remoteWaveformFifo.finishedRead(n1 + n2);
        }
    }
    remoteWaveformEnabled.store(enabled, std::memory_order_relaxed);
}

int ZeroGateAudioProcessor::readRemoteWaveform(float* peaks, float* grDbs, int maxSlices) noexcept
{
    if (maxSlices <= 0)
        return 0;
    int ready = remoteWaveformFifo.getNumReady();
    // 受信が滞って溜まりすぎたら古い分を捨てる（スマホの表示を今に追いつかせる）
    if (ready > maxSlices * 3)
    {
        int s1 = 0, n1 = 0, s2 = 0, n2 = 0;
        remoteWaveformFifo.prepareToRead(ready - maxSlices, s1, n1, s2, n2);
        remoteWaveformFifo.finishedRead(n1 + n2);
        ready = remoteWaveformFifo.getNumReady();
    }
    const int count = juce::jmin(ready, maxSlices);
    if (count <= 0)
        return 0;
    int s1 = 0, n1 = 0, s2 = 0, n2 = 0;
    remoteWaveformFifo.prepareToRead(count, s1, n1, s2, n2);
    int out = 0;
    auto copy = [&](int start, int size)
    {
        for (int i = 0; i < size; ++i, ++out)
        {
            const auto idx = static_cast<size_t>(start + i);
            const float gLin = remoteWaveformMinGainBuffer[idx];
            peaks[out] = remoteWaveformPeakBuffer[idx];
            grDbs[out] = gainToReductionDb(gLin);
        }
    };
    copy(s1, n1);
    copy(s2, n2);
    remoteWaveformFifo.finishedRead(n1 + n2);
    return out;
}

void ZeroGateAudioProcessor::acquireMeterSnapshot()
{
    jassert(juce::MessageManager::existsAndIsCurrentThread());
    if (meterSnapshotUsers++ == 0)
        meterSnapshotTimer.startTimerHz(60);
}

void ZeroGateAudioProcessor::releaseMeterSnapshot()
{
    jassert(juce::MessageManager::existsAndIsCurrentThread());
    if (meterSnapshotUsers > 0 && --meterSnapshotUsers == 0)
        meterSnapshotTimer.stopTimer();
}

ZeroGateAudioProcessor::MeterSnapshot ZeroGateAudioProcessor::getMeterSnapshot() const noexcept
{
    MeterSnapshot s;
    s.inPeakL = snapInPeakL.load(std::memory_order_acquire);
    s.inPeakR = snapInPeakR.load(std::memory_order_acquire);
    s.outPeakL = snapOutPeakL.load(std::memory_order_acquire);
    s.outPeakR = snapOutPeakR.load(std::memory_order_acquire);
    s.inRmsL = snapInRmsL.load(std::memory_order_acquire);
    s.inRmsR = snapInRmsR.load(std::memory_order_acquire);
    s.outRmsL = snapOutRmsL.load(std::memory_order_acquire);
    s.outRmsR = snapOutRmsR.load(std::memory_order_acquire);
    s.minGainLin = snapMinGain.load(std::memory_order_acquire);
    s.detectorDb = detectorDb.load(std::memory_order_acquire);
    return s;
}

void ZeroGateAudioProcessor::updateMeterSnapshot()
{
    // ここが区間最大の唯一の読み手（以前は Editor の timerCallback が読んでいた。係数も同じ）。
    //  60Hz で約 20 dB/sec のリリースカーブ相当。
    //  - Peak/RMS: processBlock が atomicMaxFloat で突き上げ、ここで毎フレーム係数を掛けて戻す。
    //  - GR:       減衰させず、最後のブロックの値をそのまま出す（減衰させると、短く開いたゲートが閉じたままに見える）。
    //              ホストが処理を止めたら、1.0（リダクション無し）に向かって戻す。
    //  - 検出レベル: GR と同じく最後のブロックの値。ホストが処理を止めたら、下限へ落とす（カーブのドットが残らない）。
    constexpr float kPeakDecay = 0.965f;
    constexpr float kRmsDecay  = 0.965f;
    constexpr float kGrDecay   = 0.965f;
    constexpr float kDetectorFallDb = 0.31f; // 0.965 倍と同じ速さ
    constexpr int   kIdleTicks = 30; // 0.5 秒

    auto readAndDecayMax = [](std::atomic<float>& slot, float decay) noexcept
    {
        float cur = slot.load(std::memory_order_relaxed);
        float next = cur * decay;
        while (! slot.compare_exchange_weak(cur, next,
                                             std::memory_order_acq_rel,
                                             std::memory_order_relaxed))
            next = cur * decay;
        return cur;
    };

    snapInPeakL.store(readAndDecayMax(inPeakAccumL, kPeakDecay), std::memory_order_release);
    snapInPeakR.store(readAndDecayMax(inPeakAccumR, kPeakDecay), std::memory_order_release);
    snapOutPeakL.store(readAndDecayMax(outPeakAccumL, kPeakDecay), std::memory_order_release);
    snapOutPeakR.store(readAndDecayMax(outPeakAccumR, kPeakDecay), std::memory_order_release);
    snapInRmsL.store(readAndDecayMax(inRmsAccumL, kRmsDecay), std::memory_order_release);
    snapInRmsR.store(readAndDecayMax(inRmsAccumR, kRmsDecay), std::memory_order_release);
    snapOutRmsL.store(readAndDecayMax(outRmsAccumL, kRmsDecay), std::memory_order_release);
    snapOutRmsR.store(readAndDecayMax(outRmsAccumR, kRmsDecay), std::memory_order_release);

    if (blockGainUpdated.exchange(false, std::memory_order_acq_rel))
    {
        ticksWithoutAudio = 0;
        snapMinGain.store(blockMinGain.load(std::memory_order_acquire), std::memory_order_release);
    }
    else if (++ticksWithoutAudio > kIdleTicks)
    {
        const float held = snapMinGain.load(std::memory_order_relaxed);
        snapMinGain.store(1.0f - (1.0f - held) * kGrDecay, std::memory_order_release);
        detectorDb.store(std::max(MeterSnapshot{}.detectorDb, detectorDb.load(std::memory_order_relaxed) - kDetectorFallDb),
                         std::memory_order_release);
    }
}

juce::AudioProcessorValueTreeState::ParameterLayout ZeroGateAudioProcessor::createParameterLayout()
{
    std::vector<std::unique_ptr<juce::RangedAudioParameter>> params;

    const auto addFloat = [&params](const juce::ParameterID& id, const char* name,
                                    juce::NormalisableRange<float> range, float defaultValue, const char* label)
    {
        params.push_back(std::make_unique<juce::AudioParameterFloat>(
            id, name, std::move(range), defaultValue, juce::AudioParameterFloatAttributes().withLabel(label)));
    };
    const auto addChoice = [&params](const juce::ParameterID& id, const char* name,
                                     const juce::StringArray& choices, int defaultIndex)
    {
        params.push_back(std::make_unique<juce::AudioParameterChoice>(id, name, choices, defaultIndex));
    };
    const auto addBool = [&params](const juce::ParameterID& id, const char* name)
    {
        params.push_back(std::make_unique<juce::AudioParameterBool>(id, name, false));
    };
    const auto linear = [](float start, float end) { return juce::NormalisableRange<float>(start, end, 0.1f); };
    const juce::StringArray slopes { "6", "12", "18", "24" };

    // 範囲と既定値の意味は ParameterIDs.h。log スキューの変換は UI 側（valueToNorm / normToValue）でも行う。
    addChoice(zg::id::MODE,          "Mode",          { "Gate", "Duck" }, 0);
    addFloat (zg::id::THRESHOLD,     "Threshold",     linear(-80.0f, 0.0f),          -80.0f,   "dB");
    addFloat (zg::id::RATIO,         "Ratio",         makeLogRange(1.0f, 100.0f),    4.0f,     ":1");
    addFloat (zg::id::RANGE_DB,      "Range",         linear(-80.0f, 0.0f),          -40.0f,   "dB");
    addFloat (zg::id::HYSTERESIS_DB, "Hysteresis",    linear(0.0f, 24.0f),           6.0f,     "dB");
    addFloat (zg::id::KNEE_DB,       "Knee",          linear(0.0f, 24.0f),           6.0f,     "dB");
    addFloat (zg::id::ATTACK_MS,     "Attack",        makeLogRange(0.01f, 500.0f),   1.0f,     "ms");
    addFloat (zg::id::HOLD_MS,       "Hold",          makeLogRange(1.0f, 2000.0f),   50.0f,    "ms");
    addFloat (zg::id::RELEASE_MS,    "Release",       makeLogRange(1.0f, 4000.0f),   100.0f,   "ms");
    addFloat (zg::id::OUTPUT_GAIN,   "Output Gain",   linear(-24.0f, 24.0f),         0.0f,     "dB");
    addBool  (zg::id::SIDECHAIN,     "Sidechain");
    addFloat (zg::id::SC_HPF_HZ,     "SC HPF",        makeLogRange(10.0f, 24000.0f), 10.0f,    "Hz");
    addChoice(zg::id::SC_HPF_SLOPE,  "SC HPF Slope",  slopes, 1);
    addFloat (zg::id::SC_LPF_HZ,     "SC LPF",        makeLogRange(10.0f, 24000.0f), 24000.0f, "Hz");
    addChoice(zg::id::SC_LPF_SLOPE,  "SC LPF Slope",  slopes, 1);
    addBool  (zg::id::SC_LISTEN,     "SC Listen");
    addChoice(zg::id::METERING_MODE, "Metering Mode", { "Peak", "RMS", "Momentary" }, 0);
    // UI のみの切替で DSP には影響しないが、プリセット保存・復帰を自然にするため APVTS で持つ
    addChoice(zg::id::DISPLAY_MODE,  "Display Mode",  { "Metering", "Waveform" }, 1);
    // DAW のバイパスとスマホのバイパスボタン
    addBool  (zg::id::BYPASS,        "Bypass");

    return { params.begin(), params.end() };
}

const juce::String ZeroGateAudioProcessor::getName() const { return JucePlugin_Name; }
bool ZeroGateAudioProcessor::acceptsMidi() const           { return false; }
bool ZeroGateAudioProcessor::producesMidi() const          { return false; }
bool ZeroGateAudioProcessor::isMidiEffect() const          { return false; }
double ZeroGateAudioProcessor::getTailLengthSeconds() const{ return 0.0; }

int ZeroGateAudioProcessor::getNumPrograms() { return 1; }
int ZeroGateAudioProcessor::getCurrentProgram() { return 0; }
void ZeroGateAudioProcessor::setCurrentProgram(int) {}
const juce::String ZeroGateAudioProcessor::getProgramName(int) { return {}; }
void ZeroGateAudioProcessor::changeProgramName(int, const juce::String&) {}

juce::AudioProcessorParameter* ZeroGateAudioProcessor::getBypassParameter() const
{
    // LV2 では DAW のバイパスが別の口（lv2:enabled）で届き、ここで返したパラメータは毎ブロック上書きされて
    //  スマホから切り替えられない。返さなければ、DAW のバイパスは JUCE が、スマホのバイパスは processBlock が扱う
    if (wrapperType == wrapperType_LV2)
        return nullptr;
    return parameters.getParameter(zg::id::BYPASS.getParamID());
}

float ZeroGateAudioProcessor::parameterValue(const juce::ParameterID& id) const
{
    return parameters.getRawParameterValue(id.getParamID())->load();
}

void ZeroGateAudioProcessor::updateDspParameters()
{
    const auto index = [this](const juce::ParameterID& id) { return static_cast<int>(parameterValue(id) + 0.5f); };

    gate.setMode(index(zg::id::MODE) == 1 ? zg::dsp::Gate::Mode::Duck : zg::dsp::Gate::Mode::Gate);
    gate.setThresholdDb(parameterValue(zg::id::THRESHOLD));
    gate.setRatio(parameterValue(zg::id::RATIO));
    gate.setRangeDb(parameterValue(zg::id::RANGE_DB));
    gate.setHysteresisDb(parameterValue(zg::id::HYSTERESIS_DB));
    gate.setKneeDb(parameterValue(zg::id::KNEE_DB));
    gate.setAttackMs(parameterValue(zg::id::ATTACK_MS));
    gate.setHoldMs(parameterValue(zg::id::HOLD_MS));
    gate.setReleaseMs(parameterValue(zg::id::RELEASE_MS));

    detectorFilter.setHighPass(parameterValue(zg::id::SC_HPF_HZ), scSlopeDbFromIndex(index(zg::id::SC_HPF_SLOPE)));
    detectorFilter.setLowPass (parameterValue(zg::id::SC_LPF_HZ), scSlopeDbFromIndex(index(zg::id::SC_LPF_SLOPE)));
}

void ZeroGateAudioProcessor::prepareToPlay(double sampleRate, int samplesPerBlock)
{
    updateDspParameters();
    gate.prepare(sampleRate);
    gateStarting = true;
    detectorFilter.prepare(sampleRate);
    bypassSwitch.prepare(sampleRate, getMainBusNumOutputChannels(), samplesPerBlock,
                         parameterValue(zg::id::BYPASS) > 0.5f);
    listenShare.reset(sampleRate, audioutil::BypassSwitch::kFadeSeconds);
    listenShare.setCurrentAndTargetValue(isListening() ? 1.0f : 0.0f);

    inputMomentary.prepareToPlay(sampleRate, samplesPerBlock);
    outputMomentary.prepareToPlay(sampleRate, samplesPerBlock);

    // 波形表示用リングバッファ準備
    const double sliceHz = kWaveformSliceHz;
    waveformSliceSize = juce::jmax(1, static_cast<int>(std::round(sampleRate / sliceHz)));
    waveformSliceHz.store(static_cast<float>(sampleRate / static_cast<double>(waveformSliceSize)),
                           std::memory_order_relaxed);
    if (static_cast<int>(waveformPeakBuffer.size()) != kWaveformFifoSize)
    {
        waveformPeakBuffer.assign(kWaveformFifoSize, 0.0f);
        waveformMinGainBuffer.assign(kWaveformFifoSize, 1.0f);
    }
    else
    {
        std::fill(waveformPeakBuffer.begin(), waveformPeakBuffer.end(), 0.0f);
        std::fill(waveformMinGainBuffer.begin(), waveformMinGainBuffer.end(), 1.0f);
    }
    waveformFifo.reset();
    waveformSliceSampleCount  = 0;
    waveformSlicePeakAccum    = 0.0f;
    waveformSliceMinGainAccum = 1.0f;

    detectionBuffer.setSize(zg::dsp::DetectorFilter::kMaxChannels, samplesPerBlock);
    inputPeakScratch.assign(static_cast<size_t>(samplesPerBlock), 0.0f);
    gainScratch.assign(static_cast<size_t>(samplesPerBlock), 1.0f);
}

void ZeroGateAudioProcessor::releaseResources()
{
    gate.reset();
    detectorFilter.reset();
    inputMomentary.reset();
    outputMomentary.reset();
}

bool ZeroGateAudioProcessor::isBusesLayoutSupported(const juce::AudioProcessor::BusesLayout& layouts) const
{
    const auto& mainIn  = layouts.getMainInputChannelSet();
    const auto& mainOut = layouts.getMainOutputChannelSet();
    if (mainIn.isDisabled() || mainOut.isDisabled()) return false;
    if (mainIn != mainOut) return false;
    if (mainOut != juce::AudioChannelSet::mono()
        && mainOut != juce::AudioChannelSet::stereo())
        return false;

    // サイドチェイン入力（バス 1）はホスト側で ON/OFF。disabled / mono / stereo を許可。
    //  AAX は伝統的に mono key input、VST3/AU/CLAP は stereo もよく使う。
    if (layouts.inputBuses.size() > 1)
    {
        const auto& sc = layouts.inputBuses.getReference(1);
        if (! sc.isDisabled()
            && sc != juce::AudioChannelSet::mono()
            && sc != juce::AudioChannelSet::stereo())
            return false;
    }

    return true;
}

int ZeroGateAudioProcessor::fillDetectionBuffer(const juce::AudioBuffer<float>& mainBuffer,
                                                const juce::AudioBuffer<float>& sidechainBuffer,
                                                bool useSidechain) noexcept
{
    const auto& source = useSidechain ? sidechainBuffer : mainBuffer;
    const int numChannels = juce::jmin(source.getNumChannels(), detectionBuffer.getNumChannels());
    const int numSamples  = mainBuffer.getNumSamples();
    for (int ch = 0; ch < numChannels; ++ch)
    {
        detectionBuffer.copyFrom(ch, 0, source, ch, 0, numSamples);
    }
    sanitizeBufferFinite(detectionBuffer, numChannels, numSamples);
    if (useSidechain)
        detectorFilter.process(detectionBuffer.getArrayOfWritePointers(), numChannels, numSamples);
    return numChannels;
}

bool ZeroGateAudioProcessor::isListening() const
{
    return parameterValue(zg::id::SIDECHAIN) > 0.5f && parameterValue(zg::id::SC_LISTEN) > 0.5f;
}

void ZeroGateAudioProcessor::mixInDetection(juce::AudioBuffer<float>& mainBuffer, int numDetectionChannels) noexcept
{
    listenShare.setTargetValue(isListening() ? 1.0f : 0.0f);
    if (! listenShare.isSmoothing() && listenShare.getTargetValue() == 0.0f)
        return;

    for (int i = 0; i < mainBuffer.getNumSamples(); ++i)
    {
        const float share = listenShare.getNextValue();
        for (int ch = 0; ch < mainBuffer.getNumChannels(); ++ch)
        {
            // モノの検出信号は両チャンネルから、検出信号が無ければ無音を出す
            const float key = numDetectionChannels > 0
                                  ? detectionBuffer.getSample(juce::jmin(ch, numDetectionChannels - 1), i)
                                  : 0.0f;
            auto& sample = mainBuffer.getWritePointer(ch)[i];
            sample += (key - sample) * share;
        }
    }
}

void ZeroGateAudioProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& /*midi*/)
{
    juce::ScopedNoDenormals noDenormals;

    // メインバス（in/out 共有メモリ）とサイドチェインバスを分離。
    //  getBusBuffer は非所有 AudioBuffer を RVO で返すので alloc は発生しない。
    auto mainBuffer = getBusBuffer(buffer, false, 0);
    auto scBuffer   = getBusBuffer(buffer, true,  1);

    const int numChannels = mainBuffer.getNumChannels();
    const int numSamples  = mainBuffer.getNumSamples();
    if (numSamples <= 0 || numChannels <= 0) return;

    // 約束より長いブロックを渡すホストへの保険（通常は prepareToPlay の確保で足りる）
    if (static_cast<int>(gainScratch.size()) < numSamples)
    {
        gainScratch.resize(static_cast<size_t>(numSamples), 1.0f);
        inputPeakScratch.resize(static_cast<size_t>(numSamples), 0.0f);
    }
    if (detectionBuffer.getNumSamples() < numSamples)
        detectionBuffer.setSize(zg::dsp::DetectorFilter::kMaxChannels, numSamples, false, false, true);

    sanitizeBufferFinite(mainBuffer, numChannels, numSamples);

    const bool bypassed = parameterValue(zg::id::BYPASS) > 0.5f;
    bypassSwitch.captureInput(mainBuffer, getMainBusNumInputChannels(), bypassed);

    updateDspParameters();

    // 検出ソースは明示トグル（SIDECHAIN パラメータ）で選ぶ。
    //  OFF: 常にメイン信号。検出フィルタと Listen は効かない（UI にも出ない）。
    //  ON : サイドチェインバス。バスそのものが無いときは検出信号なし（numDetectionChannels = 0）とし、何も下げない。
    //       バスはあるが無音のときは、その無音で判定する（Gate なら閉じる）。
    //  Listen 中に OFF にされたときは、フェードアウトが終わるまで（10 ms）サイドチェインのまま続ける。
    //  先に切り替えると、聴こえている検出信号が途中でメイン信号に飛んでクリックになる。
    const bool useSidechain = parameterValue(zg::id::SIDECHAIN) > 0.5f || listenShare.getCurrentValue() > 0.0f;
    const int numDetectionChannels = fillDetectionBuffer(mainBuffer, scBuffer, useSidechain);

    // --- 入力メータ（Peak + RMS）---
    {
        auto* l = mainBuffer.getReadPointer(0);
        auto* r = mainBuffer.getReadPointer(std::min(1, numChannels - 1));
        float peakL = 0.0f, peakR = 0.0f, sqL = 0.0f, sqR = 0.0f;
        for (int i = 0; i < numSamples; ++i)
        {
            const float al = std::abs(l[i]);
            const float ar = std::abs(r[i]);
            peakL = std::max(peakL, al);
            peakR = std::max(peakR, ar);
            sqL += l[i] * l[i];
            sqR += r[i] * r[i];
            inputPeakScratch[static_cast<size_t>(i)] = std::max(al, ar);
        }
        atomicMaxFloat(inPeakAccumL, peakL);
        atomicMaxFloat(inPeakAccumR, peakR);
        const float invN = 1.0f / static_cast<float>(numSamples);
        atomicMaxFloat(inRmsAccumL, std::sqrt(sqL * invN));
        atomicMaxFloat(inRmsAccumR, std::sqrt(sqR * invN));
    }
    inputMomentary.processBlock(mainBuffer);

    // --- ゲート本体 ---
    //  DAW によっては、電源ボタンのバイパスでプラグインを止め、解除で prepareToPlay からやり直す（Logic、Cubase など）。
    //  止まっている間は入力がそのまま出ているので、鳴らした後の再開は素通しから始める。閉じた状態から始めると、音が一瞬へこむ。
    //  書き出しはいつも閉じた状態から始める（頭に雑音が入らず、何度書き出しても同じ音になる）。
    if (gateStarting)
    {
        if (hasPlayed && ! isNonRealtime())
            gate.continueFromDry();
        gateStarting = false;
        hasPlayed    = true;
    }
    //  per-sample gain は波形の slice 集計にも使う（block 単位の最小値だと、解像度が DAW のブロックサイズに依存する）。
    float* gainPerSample = gainScratch.data();
    const float* detectL = numDetectionChannels > 0 ? detectionBuffer.getReadPointer(0) : nullptr;
    const float* detectR = numDetectionChannels > 1 ? detectionBuffer.getReadPointer(1) : detectL;
    float minGain = gate.process(detectL, detectR, gainPerSample, numSamples);
    for (int ch = 0; ch < numChannels; ++ch)
        juce::FloatVectorOperations::multiply(mainBuffer.getWritePointer(ch), gainPerSample, numSamples);

    mixInDetection(mainBuffer, numDetectionChannels);

    // バイパス中に出る音には、リダクションが掛かっていない
    if (bypassed)
    {
        minGain = 1.0f;
        std::fill_n(gainPerSample, numSamples, 1.0f);
    }
    blockMinGain.store(minGain, std::memory_order_release);
    blockGainUpdated.store(true, std::memory_order_release);
    detectorDb.store(gate.getDetectorDb(), std::memory_order_release);

    // 波形表示: 入力ピーク + per-sample gain を slice に流す。
    //  slice 内では peak の最大と gain の最小（= 最大リダクション）を集計する。
    for (int i = 0; i < numSamples; ++i)
        pushWaveformSample(inputPeakScratch[static_cast<size_t>(i)], gainPerSample[i]);

    // --- 出力ゲイン ---
    const float outGainLin = juce::Decibels::decibelsToGain(parameterValue(zg::id::OUTPUT_GAIN));
    if (std::abs(outGainLin - 1.0f) > 1.0e-6f)
    {
        for (int ch = 0; ch < numChannels; ++ch)
            mainBuffer.applyGain(ch, 0, numSamples, outGainLin);
    }

    bypassSwitch.apply(mainBuffer);

    // --- 出力メータ（Peak + RMS）---
    {
        auto* l = mainBuffer.getReadPointer(0);
        auto* r = mainBuffer.getReadPointer(std::min(1, numChannels - 1));
        float peakL = 0.0f, peakR = 0.0f, sqL = 0.0f, sqR = 0.0f;
        for (int i = 0; i < numSamples; ++i)
        {
            const float al = std::abs(l[i]);
            const float ar = std::abs(r[i]);
            peakL = std::max(peakL, al);
            peakR = std::max(peakR, ar);
            sqL += l[i] * l[i];
            sqR += r[i] * r[i];
        }
        atomicMaxFloat(outPeakAccumL, peakL);
        atomicMaxFloat(outPeakAccumR, peakR);
        const float invN = 1.0f / static_cast<float>(numSamples);
        atomicMaxFloat(outRmsAccumL, std::sqrt(sqL * invN));
        atomicMaxFloat(outRmsAccumR, std::sqrt(sqR * invN));
    }
    outputMomentary.processBlock(mainBuffer);
}

bool ZeroGateAudioProcessor::hasEditor() const { return true; }

juce::AudioProcessorEditor* ZeroGateAudioProcessor::createEditor()
{
    return new ZeroGateAudioProcessorEditor(*this);
}

void ZeroGateAudioProcessor::getStateInformation(juce::MemoryBlock& destData)
{
    auto state = parameters.copyState();
    // 試聴は保存しない。開き直したセッションが、処理した音の代わりに検出信号を出し続けるのを防ぐ
    state.removeChild(state.getChildWithProperty("id", zg::id::SC_LISTEN.getParamID()), nullptr);
#if ZEROGATE_ENABLE_REMOTE
    // スマホリモートのインスタンス ID と「利用者が OFF にした」を子ノード "Remote" に保存する
    remote->saveTo(state);
#endif
    if (auto xml = state.createXml())
        copyXmlToBinary(*xml, destData);
}

void ZeroGateAudioProcessor::setStateInformation(const void* data, int sizeInBytes)
{
    if (auto xml = getXmlFromBinary(data, sizeInBytes))
    {
        if (xml->hasTagName(parameters.state.getType()))
        {
            auto state = juce::ValueTree::fromXml(*xml);
#if ZEROGATE_ENABLE_REMOTE
            remote->restoreFrom(state);
#endif
            // "Remote" はパラメータではないので APVTS の状態には入れない
            state.removeChild(state.getChildWithName("Remote"), nullptr);
            parameters.replaceState(state);
        }
    }
}

void ZeroGateAudioProcessor::updateTrackProperties(const TrackProperties& properties)
{
#if ZEROGATE_ENABLE_REMOTE
    // DAW のトラック名と色をスマホの一覧に出す
    remote->setTrackProperties(properties);
#else
    juce::ignoreUnused(properties);
#endif
}

ZeroGateAudioProcessor::RemoteInfo ZeroGateAudioProcessor::getRemoteInfo() const
{
    RemoteInfo info;
#if ZEROGATE_ENABLE_REMOTE
    const auto session = remote->info();
    info.available = true;
    info.enabled = session.enabled;
    info.running = session.running;
    info.connected = session.connected;
    info.status = juce::String(session.status);
#endif
    return info;
}

void ZeroGateAudioProcessor::setRemoteEnabled(bool enabled)
{
#if ZEROGATE_ENABLE_REMOTE
    remote->setUserEnabled(enabled);
#else
    juce::ignoreUnused(enabled);
#endif
}

#if ZEROGATE_ENABLE_REMOTE
juce::VST3ClientExtensions* ZeroGateAudioProcessor::getVST3ClientExtensions()
{
    return remote->vst3ClientExtensions();
}
#endif

bool ZeroGateAudioProcessor::consumeRemoteIdentifyRequest()
{
#if ZEROGATE_ENABLE_REMOTE
    return remote->consumeIdentifyRequest();
#else
    return false;
#endif
}

bool ZeroGateAudioProcessor::isRemoteHubRunning() const
{
#if ZEROGATE_ENABLE_REMOTE
    return jmremote::JuceRemoteSession::isHubRunning();
#else
    return false;
#endif
}


juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new ZeroGateAudioProcessor();
}
