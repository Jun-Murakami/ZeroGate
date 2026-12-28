// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Jun Murakami
// WASM デモ用 DSP オーケストレータ（ZeroGate 版）。
//  - 1 本のオーディオソース（PCM L/R）
//  - トランスポート（再生 / 停止 / シーク / ループ）
//  - Gate と DetectorFilter はプラグインと同じコード（plugin/src/dsp/）
//  - Input / GR / Output メーター（Peak / RMS / Momentary）
#pragma once

#include "DetectorFilter.h"
#include "Gate.h"
#include "momentary_processor.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace zg_wasm {

class DspEngine
{
public:
    // 波形表示用スライスレート（plugin 側と揃える）
    static constexpr double kWaveformSliceHz = 200.0;
    static constexpr int    kWaveformRingSize = 2048; // ~10 秒ぶん

    void prepare(double sr, int maxBlock) noexcept
    {
        sampleRate = std::isfinite(sr) && sr > 0.0 ? sr : 48000.0;
        maxBlockSize = std::max(1, maxBlock);

        gate.prepare(sampleRate);
        detectorFilter.prepare(sampleRate);
        momentaryIn .prepare(sampleRate, maxBlockSize);
        momentaryOut.prepare(sampleRate, maxBlockSize);

        // 波形スライス準備（plugin と同じ 200 Hz）
        waveformSliceSize = std::max(1, static_cast<int>(std::round(sampleRate / kWaveformSliceHz)));
        waveformPeaks.assign(static_cast<size_t>(kWaveformRingSize), 0.0f);
        waveformGrDb .assign(static_cast<size_t>(kWaveformRingSize), 0.0f);
        waveformWriteIdx = 0;
        waveformReadIdx  = 0;
        waveformSliceSampleCount = 0;
        waveformSlicePeakAccum   = 0.0f;
        waveformSliceGrAccum     = 0.0f;

        for (auto* scratch : { &gainScratch, &inputPeakScratch, &detectL, &detectR })
            scratch->assign(static_cast<size_t>(maxBlockSize), 0.0f);

        resetMeters();
    }

    // ====== ソース管理 ======

    void loadSource(const float* L, const float* R, int numSamples, double sourceSampleRate) noexcept
    {
        if (numSamples <= 0) { clearSource(); return; }
        sourceL.assign(L, L + numSamples);
        sourceR.assign(R ? R : L, (R ? R : L) + numSamples);
        for (auto& s : sourceL) s = sanitizeFinite(s);
        for (auto& s : sourceR) s = sanitizeFinite(s);
        sourceNumSamples = numSamples;
        sourceRate       = std::isfinite(sourceSampleRate) && sourceSampleRate > 0.0 ? sourceSampleRate : sampleRate;

        rateRatio = sourceRate / sampleRate;
        playPos   = 0.0;
        playing   = false;
        stoppedAtEnd = false;
    }

    void clearSource() noexcept
    {
        sourceL.clear(); sourceR.clear();
        sourceNumSamples = 0;
        playPos = 0.0;
        playing = false;
    }

    bool hasSource() const noexcept { return sourceNumSamples > 0; }

    // ====== トランスポート ======

    void setPlaying(bool p) noexcept
    {
        if (p && !hasSource()) return;
        if (p && stoppedAtEnd) { playPos = 0.0; stoppedAtEnd = false; }
        playing = p;
    }

    bool isPlaying() const noexcept { return playing; }

    void setLoop(bool enabled) noexcept { loopEnabled = enabled; }
    bool getLoop() const noexcept { return loopEnabled; }

    void seekNormalized(double norm) noexcept
    {
        if (sourceNumSamples <= 0) return;
        if (norm < 0.0) norm = 0.0;
        if (norm > 1.0) norm = 1.0;
        playPos = norm * static_cast<double>(sourceNumSamples);
        stoppedAtEnd = false;
    }

    double getPositionSeconds() const noexcept
    {
        if (sourceRate <= 0.0) return 0.0;
        return playPos / sourceRate;
    }

    double getDurationSeconds() const noexcept
    {
        if (sourceRate <= 0.0) return 0.0;
        return static_cast<double>(sourceNumSamples) / sourceRate;
    }

    bool consumeStoppedAtEnd() noexcept
    {
        if (stoppedAtEnd) { stoppedAtEnd = false; return true; }
        return false;
    }

    // ====== パラメータ ======

    // 範囲外の値と NaN は Gate / DetectorFilter の側で丸める
    void setMode(int m) noexcept             { gate.setMode(m == 1 ? zg::dsp::Gate::Mode::Duck : zg::dsp::Gate::Mode::Gate); }
    void setThresholdDb(float db) noexcept   { gate.setThresholdDb(db); }
    void setRatio(float r) noexcept          { gate.setRatio(r); }
    void setRangeDb(float db) noexcept       { gate.setRangeDb(db); }
    void setHysteresisDb(float db) noexcept  { gate.setHysteresisDb(db); }
    void setKneeDb(float db) noexcept        { gate.setKneeDb(db); }
    void setAttackMs(float ms) noexcept      { gate.setAttackMs(ms); }
    void setHoldMs(float ms) noexcept        { gate.setHoldMs(ms); }
    void setReleaseMs(float ms) noexcept     { gate.setReleaseMs(ms); }
    void setOutputGainDb(float db) noexcept  { outputGainDb = clampFinite(db, -24.0f, 24.0f, 0.0f); }

    // slopeIndex: 0..3 = 6 / 12 / 18 / 24 dB/oct
    void setScHighPass(float hz, int slopeIndex) noexcept { detectorFilter.setHighPass(hz, slopeDb(slopeIndex)); }
    void setScLowPass (float hz, int slopeIndex) noexcept { detectorFilter.setLowPass (hz, slopeDb(slopeIndex)); }
    void setScListen(bool on) noexcept { listen = on; }
    // Web デモには外部入力が無いので、再生している音そのものをサイドチェインとみなす。
    //  検出フィルタと Listen は、プラグインと同じく ON のときだけ効く
    void setSidechain(bool on) noexcept { sidechain = on; }

    void setMeteringMode(int mode) noexcept { meteringMode = mode; }
    void setBypass(bool b) noexcept         { bypass = b; }

    // ====== メイン処理 ======

    void processBlock(float* outL, float* outR, int numSamples) noexcept
    {
        if (numSamples <= 0) return;
        if (numSamples > maxBlockSize)
        {
            int offset = 0;
            while (offset < numSamples)
            {
                const int chunk = std::min(maxBlockSize, numSamples - offset);
                processBlock(outL + offset, outR + offset, chunk);
                offset += chunk;
            }
            return;
        }

        // --- 1) ソース fetch ---
        fetchSource(outL, outR, numSamples);
        sanitizeStereo(outL, outR, numSamples);

        // --- 2) 入力メーター ---
        accumInMeters(outL, outR, numSamples);
        momentaryIn.processStereo(outL, outR, numSamples);

        if (bypass)
        {
            grDbNow = 0.0f;
            accumOutMeters(outL, outR, numSamples);
            momentaryOut.processStereo(outL, outR, numSamples);
            return;
        }

        // 波形用の入力ピークと検出信号。どちらも、ゲインを掛ける前の音から作る
        for (int i = 0; i < numSamples; ++i)
        {
            const auto idx = static_cast<size_t>(i);
            inputPeakScratch[idx] = std::max(std::fabs(outL[i]), std::fabs(outR[i]));
            detectL[idx] = outL[i];
            detectR[idx] = outR[i];
        }
        float* const detect[] = { detectL.data(), detectR.data() };
        if (sidechain)
            detectorFilter.process(detect, 2, numSamples);
        const bool listening = sidechain && listen;

        // --- 3) Gate ---
        const float minGain = gate.process(detect[0], detect[1], gainScratch.data(), numSamples);
        for (int i = 0; i < numSamples; ++i)
        {
            const float g = gainScratch[static_cast<size_t>(i)];
            outL[i] = listening ? detect[0][i] : outL[i] * g;
            outR[i] = listening ? detect[1][i] : outR[i] * g;
        }
        accumWaveformSlices(inputPeakScratch.data(), gainScratch.data(), numSamples);

        // --- 4) Output Gain ---
        const float total = std::pow(10.0f, outputGainDb / 20.0f);
        if (std::fabs(total - 1.0f) > 1.0e-6f)
        {
            for (int i = 0; i < numSamples; ++i)
            {
                outL[i] *= total;
                outR[i] *= total;
            }
        }

        // --- 5) 出力メーター ---
        accumOutMeters(outL, outR, numSamples);
        momentaryOut.processStereo(outL, outR, numSamples);

        // GR は減衰させず、最後のブロックの値を出す（プラグインの updateMeterSnapshot と同じ）
        grDbNow = minGain < 1.0f ? -20.0f * std::log10(minGain) : 0.0f;
    }

    // ====== メーターデータ取り出し ======
    // レイアウト:
    //   0: mode
    //   1: inPeakL   2: inPeakR   3: inRmsL   4: inRmsR   5: inMomentary
    //   6: outPeakL  7: outPeakR  8: outRmsL  9: outRmsR 10: outMomentary
    //   11: grDb
    //   12: detectorDb
    void getMeterData(float* out) noexcept
    {
        const float minDb   = -80.0f;
        const float minLkfs = -70.0f;

        out[0]  = static_cast<float>(meteringMode);
        out[1]  = amplitudeToDb(inPeakAccumL, minDb);
        out[2]  = amplitudeToDb(inPeakAccumR, minDb);
        out[3]  = amplitudeToDb(inRmsAccumL,  minDb);
        out[4]  = amplitudeToDb(inRmsAccumR,  minDb);
        out[5]  = momentaryIn.getMomentaryLKFS();
        if (out[5] < minLkfs) out[5] = minLkfs;
        out[6]  = amplitudeToDb(outPeakAccumL, minDb);
        out[7]  = amplitudeToDb(outPeakAccumR, minDb);
        out[8]  = amplitudeToDb(outRmsAccumL,  minDb);
        out[9]  = amplitudeToDb(outRmsAccumR,  minDb);
        out[10] = momentaryOut.getMomentaryLKFS();
        if (out[10] < minLkfs) out[10] = minLkfs;
        out[11] = grDbNow;
        out[12] = gate.getDetectorDb();

        // プラグイン版 PluginEditor::timerCallback と同じ減衰を適用。
        constexpr float kMeterDecay = 0.89f;
        inPeakAccumL  *= kMeterDecay; inPeakAccumR  *= kMeterDecay;
        outPeakAccumL *= kMeterDecay; outPeakAccumR *= kMeterDecay;
        inRmsAccumL   *= kMeterDecay; inRmsAccumR   *= kMeterDecay;
        outRmsAccumL  *= kMeterDecay; outRmsAccumR  *= kMeterDecay;
    }

    void resetMomentaryHold() noexcept
    {
        momentaryIn.reset();
        momentaryOut.reset();
    }

    // ====== 波形スライス取り出し（JS から pull）======
    int getWaveformSlices(float* peaks, float* grDb, int maxN) noexcept
    {
        if (maxN <= 0 || !peaks || !grDb) return 0;
        int count = 0;
        while (count < maxN && waveformReadIdx != waveformWriteIdx)
        {
            peaks[count] = waveformPeaks[static_cast<size_t>(waveformReadIdx)];
            grDb [count] = waveformGrDb [static_cast<size_t>(waveformReadIdx)];
            waveformReadIdx = (waveformReadIdx + 1) % kWaveformRingSize;
            ++count;
        }
        return count;
    }

    double getWaveformSliceHz() const noexcept
    {
        return sampleRate / static_cast<double>(std::max(1, waveformSliceSize));
    }

private:
    static int slopeDb(int index) noexcept
    {
        static constexpr int kSlopes[] = { 6, 12, 18, 24 };
        return kSlopes[std::clamp(index, 0, 3)];
    }

    static float amplitudeToDb(float amp, float floorDb) noexcept
    {
        if (! std::isfinite(amp) || amp <= 0.0f) return floorDb;
        const float db = 20.0f * std::log10(amp);
        return std::max(db, floorDb);
    }

    static float sanitizeFinite(float v, float fallback = 0.0f) noexcept
    {
        return std::isfinite(v) ? v : fallback;
    }

    static float clampFinite(float v, float lo, float hi, float fallback) noexcept
    {
        v = sanitizeFinite(v, fallback);
        return v < lo ? lo : (v > hi ? hi : v);
    }

    static void sanitizeStereo(float* L, float* R, int n) noexcept
    {
        for (int i = 0; i < n; ++i)
        {
            L[i] = sanitizeFinite(L[i]);
            R[i] = sanitizeFinite(R[i]);
        }
    }

    void fetchSource(float* outL, float* outR, int n) noexcept
    {
        if (!playing || sourceNumSamples <= 0)
        {
            std::memset(outL, 0, sizeof(float) * static_cast<size_t>(n));
            std::memset(outR, 0, sizeof(float) * static_cast<size_t>(n));
            return;
        }

        for (int i = 0; i < n; ++i)
        {
            double idx = playPos;
            int i0 = static_cast<int>(idx);
            int i1 = i0 + 1;
            double frac = idx - static_cast<double>(i0);

            if (i0 >= sourceNumSamples)
            {
                if (loopEnabled)
                {
                    playPos = 0.0; stoppedAtEnd = false;
                    idx = 0.0; i0 = 0; i1 = 1; frac = 0.0;
                }
                else
                {
                    outL[i] = 0.0f; outR[i] = 0.0f;
                    playing = false;
                    stoppedAtEnd = true;
                    for (int k = i + 1; k < n; ++k) { outL[k] = 0.0f; outR[k] = 0.0f; }
                    return;
                }
            }
            if (i1 >= sourceNumSamples) i1 = loopEnabled ? 0 : i0;

            const float l0 = sourceL[static_cast<size_t>(i0)];
            const float l1 = sourceL[static_cast<size_t>(i1)];
            const float r0 = sourceR[static_cast<size_t>(i0)];
            const float r1 = sourceR[static_cast<size_t>(i1)];
            outL[i] = static_cast<float>(l0 + (l1 - l0) * frac);
            outR[i] = static_cast<float>(r0 + (r1 - r0) * frac);

            playPos += rateRatio;
        }
    }

    void accumInMeters(const float* L, const float* R, int n) noexcept
    {
        float pL = inPeakAccumL, pR = inPeakAccumR;
        double sumL = 0.0, sumR = 0.0;
        for (int i = 0; i < n; ++i)
        {
            const float l = sanitizeFinite(L[i]);
            const float r = sanitizeFinite(R[i]);
            const float aL = std::fabs(l);
            const float aR = std::fabs(r);
            if (aL > pL) pL = aL;
            if (aR > pR) pR = aR;
            sumL += static_cast<double>(l) * l;
            sumR += static_cast<double>(r) * r;
        }
        inPeakAccumL = pL;
        inPeakAccumR = pR;
        const float rmsL = static_cast<float>(std::sqrt(sumL / static_cast<double>(n)));
        const float rmsR = static_cast<float>(std::sqrt(sumR / static_cast<double>(n)));
        if (rmsL > inRmsAccumL) inRmsAccumL = rmsL;
        if (rmsR > inRmsAccumR) inRmsAccumR = rmsR;
    }

    void accumOutMeters(const float* L, const float* R, int n) noexcept
    {
        float pL = outPeakAccumL, pR = outPeakAccumR;
        double sumL = 0.0, sumR = 0.0;
        for (int i = 0; i < n; ++i)
        {
            const float l = sanitizeFinite(L[i]);
            const float r = sanitizeFinite(R[i]);
            const float aL = std::fabs(l);
            const float aR = std::fabs(r);
            if (aL > pL) pL = aL;
            if (aR > pR) pR = aR;
            sumL += static_cast<double>(l) * l;
            sumR += static_cast<double>(r) * r;
        }
        outPeakAccumL = pL;
        outPeakAccumR = pR;
        const float rmsL = static_cast<float>(std::sqrt(sumL / static_cast<double>(n)));
        const float rmsR = static_cast<float>(std::sqrt(sumR / static_cast<double>(n)));
        if (rmsL > outRmsAccumL) outRmsAccumL = rmsL;
        if (rmsR > outRmsAccumR) outRmsAccumR = rmsR;
    }

    void resetMeters() noexcept
    {
        inPeakAccumL = inPeakAccumR = 0.0f;
        outPeakAccumL = outPeakAccumR = 0.0f;
        inRmsAccumL = inRmsAccumR = 0.0f;
        outRmsAccumL = outRmsAccumR = 0.0f;
        grDbNow = 0.0f;
    }

    // 入力サンプル + per-sample gain を slice にダウンサンプリングして内部リングに push。
    //   peak    = slice 内の max(|L|,|R|) の最大
    //   grDb    = per-sample gain から算出した slice 内最大リダクション（dB）
    void accumWaveformSlices(const float* inputPeakPerSample, const float* perSampleGain, int n) noexcept
    {
        for (int i = 0; i < n; ++i)
        {
            const float mergedAbs = inputPeakPerSample[i];
            if (mergedAbs > waveformSlicePeakAccum) waveformSlicePeakAccum = mergedAbs;

            const float gLin = perSampleGain[i];
            const float perSampleGrDb = (gLin >= 1.0f)
                ? 0.0f
                : -20.0f * std::log10(std::max(gLin, 1.0e-6f));
            if (perSampleGrDb > waveformSliceGrAccum) waveformSliceGrAccum = perSampleGrDb;

            if (++waveformSliceSampleCount >= waveformSliceSize)
            {
                const int nextWrite = (waveformWriteIdx + 1) % kWaveformRingSize;
                if (nextWrite == waveformReadIdx)
                {
                    // 満杯 → 最古を 1 つ捨てる
                    waveformReadIdx = (waveformReadIdx + 1) % kWaveformRingSize;
                }
                waveformPeaks[static_cast<size_t>(waveformWriteIdx)] = waveformSlicePeakAccum;
                waveformGrDb [static_cast<size_t>(waveformWriteIdx)] = waveformSliceGrAccum;
                waveformWriteIdx = nextWrite;

                waveformSliceSampleCount = 0;
                waveformSlicePeakAccum   = 0.0f;
                waveformSliceGrAccum     = 0.0f;
            }
        }
    }

    // state
    double sampleRate = 48000.0;
    int    maxBlockSize = 128;

    // Source
    std::vector<float> sourceL, sourceR;
    int    sourceNumSamples = 0;
    double sourceRate = 48000.0;
    double rateRatio = 1.0;

    // Transport
    double playPos = 0.0;
    bool   playing = false;
    bool   loopEnabled = true;
    bool   stoppedAtEnd = false;

    // Params
    float outputGainDb  = 0.0f;
    bool  sidechain     = false;
    bool  listen        = false;
    int   meteringMode  = 0;
    bool  bypass        = false;

    // DSP
    zg::dsp::Gate           gate;
    zg::dsp::DetectorFilter detectorFilter;
    MomentaryProcessor momentaryIn;
    MomentaryProcessor momentaryOut;

    // Meter accumulators（amplitude で保持、取り出し時に dB 変換）
    float inPeakAccumL  = 0.0f, inPeakAccumR  = 0.0f;
    float outPeakAccumL = 0.0f, outPeakAccumR = 0.0f;
    float inRmsAccumL   = 0.0f, inRmsAccumR   = 0.0f;
    float outRmsAccumL  = 0.0f, outRmsAccumR  = 0.0f;
    float grDbNow       = 0.0f;

    // Waveform ring（Pro-L 風オシロ表示用）
    std::vector<float> waveformPeaks;
    std::vector<float> waveformGrDb;
    int   waveformWriteIdx         = 0;
    int   waveformReadIdx          = 0;
    int   waveformSliceSize        = 240;
    int   waveformSliceSampleCount = 0;
    float waveformSlicePeakAccum   = 0.0f;
    float waveformSliceGrAccum     = 0.0f;

    // ブロック内の作業用
    std::vector<float> gainScratch, inputPeakScratch, detectL, detectR;
};

} // namespace zg_wasm
