// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Jun Murakami
// ラウドネスとゲインリダクションの表示値。
#include "TestKit.h"
#include "PluginProcessor.h"
#include "dsp/MomentaryProcessor.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>

using namespace testkit;
using Catch::Matchers::WithinAbs;

namespace
{
float momentaryAfter(zg::dsp::MomentaryProcessor& meter, const Buffer& input, int blockSize = 512)
{
    for (int start = 0; start < input.getNumSamples(); start += blockSize)
    {
        const int n = std::min(blockSize, input.getNumSamples() - start);
        Buffer block(input.getNumChannels(), n);
        for (int ch = 0; ch < input.getNumChannels(); ++ch)
            block.copyFrom(ch, 0, input, ch, start, n);
        meter.processBlock(block);
    }
    return meter.getMomentaryLKFS();
}
} // namespace

// ITU-R BS.1770: 997 Hz・両チャンネル同じ正弦波なら、ピークの dBFS がそのまま LKFS になる
TEST_CASE("Momentary loudness of the BS.1770 reference tone", "[meters]")
{
    for (const double level : { -40.0, -23.0, -6.0 })
    {
        zg::dsp::MomentaryProcessor meter;
        meter.prepareToPlay(48000.0, 512);
        INFO(level << " dBFS");
        CHECK_THAT(momentaryAfter(meter, sine(48000.0, 997.0, level, 48000)), WithinAbs(level, 0.1));
    }
}

TEST_CASE("Momentary loudness follows a loud passage back down", "[meters]")
{
    zg::dsp::MomentaryProcessor meter;
    meter.prepareToPlay(48000.0, 512);
    momentaryAfter(meter, sine(48000.0, 997.0, 0.0, 48000 * 20));
    CHECK_THAT(momentaryAfter(meter, sine(48000.0, 997.0, -50.0, 48000)), WithinAbs(-50.0, 0.5));
    CHECK(momentaryAfter(meter, silence(48000)) <= -69.0f);
}

// バイパス中に出る音にはリダクションが掛かっていないので、GR メーターも波形の GR も動かない。出力メーターは実際の音を測る
TEST_CASE("Bypassed, the meters show no gain reduction", "[meters][bypass]")
{
    const auto processor = makeProcessor();
    auto& plugin = dynamic_cast<ZeroGateAudioProcessor&>(*processor);
    setParameter(*processor, zg::id::THRESHOLD.getParamID(), -24.0f);
    setParameter(*processor, zg::id::RATIO.getParamID(), 10.0f);
    const auto tone = sine(48000.0, 1000.0, -36.0, 48000);

    prepareAndRender(*processor, tone, 48000.0);
    CHECK(plugin.blockMinGain.load() < 0.5f);

    setParameter(*processor, zg::id::BYPASS.getParamID(), 1.0f);
    render(*processor, silence(4800), 512); // 切り替えのクロスフェードをやり過ごす
    plugin.outPeakAccumL.store(0.0f);
    plugin.waveformFifo.reset();
    render(*processor, tone, 512);
    CHECK(plugin.blockMinGain.load() == 1.0f);
    CHECK_THAT(gainToDb(plugin.outPeakAccumL.load()), WithinAbs(-36.0, 0.01));
    REQUIRE(plugin.waveformFifo.getNumReady() > 100);
    CHECK(*std::min_element(plugin.waveformMinGainBuffer.begin() + 1, plugin.waveformMinGainBuffer.begin() + 100) == 1.0f);
}

TEST_CASE("The reduction shown goes as deep as the range", "[meters]")
{
    const auto processor = makeProcessor();
    auto& plugin = dynamic_cast<ZeroGateAudioProcessor&>(*processor);
    setParameter(*processor, zg::id::THRESHOLD.getParamID(), -20.0f);
    setParameter(*processor, zg::id::RATIO.getParamID(), 100.0f);
    setParameter(*processor, zg::id::RANGE_DB.getParamID(), -80.0f);
    prepareAndRender(*processor, sine(48000.0, 1000.0, -40.0, 48000), 48000.0);
    CHECK_THAT(ZeroGateAudioProcessor::gainToReductionDb(plugin.blockMinGain.load()), WithinAbs(80.0, 0.01));
    CHECK(ZeroGateAudioProcessor::gainToReductionDb(0.0f) == ZeroGateAudioProcessor::kMaxReductionDb);
    CHECK_THAT(plugin.getMeterSnapshot().detectorDb, WithinAbs(-40.0, 0.01));
}

// 残ったままだと、再生を止めた後もカーブの上にドットが出続ける
TEST_CASE("The detector level falls after the host stops calling", "[meters]")
{
    const auto processor = makeProcessor();
    auto& plugin = dynamic_cast<ZeroGateAudioProcessor&>(*processor);
    prepareAndRender(*processor, sine(48000.0, 1000.0, -40.0, 48000), 48000.0);
    plugin.acquireMeterSnapshot();
    const auto levelAfter = [&plugin](int ms)
    {
        for (const auto end = juce::Time::getMillisecondCounter() + static_cast<juce::uint32>(ms); juce::Time::getMillisecondCounter() < end;)
        {
            juce::Timer::callPendingTimersSynchronously();
            juce::Thread::sleep(1);
        }
        return plugin.getMeterSnapshot().detectorDb;
    };
    CHECK_THAT(levelAfter(100), WithinAbs(-40.0, 0.01)); // 大きいバッファの間は待つ
    CHECK(levelAfter(1500) < -45.0f);
    plugin.releaseMeterSnapshot();
}
