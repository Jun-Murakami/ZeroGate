// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Jun Murakami
// Web デモの DSP（wasm/src。ゲートと検出フィルタは同じコード、周りの処理は別のコード）がプラグインと同じ音を出すこと。
#include "TestKit.h"
#include "ParameterIDs.h"
#include "dsp_engine.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>

using namespace testkit;

TEST_CASE("The web demo sounds like the plugin", "[web-demo]")
{
    const double sampleRate = 48000.0;
    const int numSamples = 48000;
    // 0.1 秒ごとに音量が変わるので、どのしきい値でも開閉が起きる
    auto input = noise(0.0, numSamples);
    for (int i = 0; i < numSamples; ++i)
        for (int ch = 0; ch < 2; ++ch)
            input.setSample(ch, i, input.getSample(ch, i) * dbToGain(-14.0 * ((i / 4800 * 5) % 6)));

    for (int seed = 1; seed <= 24; ++seed)
    {
        const auto processor = makeProcessor();
        zg_wasm::DspEngine demo;
        demo.prepare(sampleRate, 128);

        juce::Random random(seed);
        const auto pick = [&](const juce::ParameterID& id)
        {
            parameter(*processor, id.getParamID()).setValueNotifyingHost(random.nextFloat());
            return getParameter(*processor, id.getParamID());
        };
        const auto pickIndex = [&](const juce::ParameterID& id) { return static_cast<int>(pick(id) + 0.5f); };
        demo.setThresholdDb(pick(zg::id::THRESHOLD));
        demo.setRatio(pick(zg::id::RATIO));
        demo.setRangeDb(pick(zg::id::RANGE_DB));
        demo.setHysteresisDb(pick(zg::id::HYSTERESIS_DB));
        demo.setKneeDb(pick(zg::id::KNEE_DB));
        demo.setAttackMs(pick(zg::id::ATTACK_MS));
        demo.setHoldMs(pick(zg::id::HOLD_MS));
        demo.setReleaseMs(pick(zg::id::RELEASE_MS));
        demo.setOutputGainDb(pick(zg::id::OUTPUT_GAIN));
        const float hpf = pick(zg::id::SC_HPF_HZ), lpf = pick(zg::id::SC_LPF_HZ);
        demo.setScHighPass(hpf, pickIndex(zg::id::SC_HPF_SLOPE));
        demo.setScLowPass(lpf, pickIndex(zg::id::SC_LPF_SLOPE));
        setParameter(*processor, zg::id::MODE.getParamID(), static_cast<float>(seed % 2));
        demo.setMode(seed % 2);
        setParameter(*processor, zg::id::SC_LISTEN.getParamID(), seed % 6 == 0 ? 1.0f : 0.0f);
        demo.setScListen(seed % 6 == 0);
        // デモのサイドチェインは、再生している音そのもの
        const bool sidechain = seed % 3 != 1;
        auto layout = processor->getBusesLayout();
        layout.inputBuses.getReference(1) = juce::AudioChannelSet::stereo();
        REQUIRE(processor->setBusesLayout(layout));
        setParameter(*processor, zg::id::SIDECHAIN.getParamID(), sidechain ? 1.0f : 0.0f);
        demo.setSidechain(sidechain);

        demo.loadSource(input.getReadPointer(0), input.getReadPointer(1), numSamples, sampleRate);
        demo.setPlaying(true);
        Buffer fromDemo(2, numSamples);
        for (int start = 0; start < numSamples; start += 128)
            demo.processBlock(fromDemo.getWritePointer(0, start), fromDemo.getWritePointer(1, start),
                              std::min(128, numSamples - start));

        INFO("seed " << seed << ", mode " << seed % 2);
        CHECK(maxDifference(prepareAndRender(*processor, input, sampleRate, 512, &input), fromDemo) < 1.0e-4);
    }
}
