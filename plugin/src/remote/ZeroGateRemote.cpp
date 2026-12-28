// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Jun Murakami
#include "ZeroGateRemote.h"

#include "../ParameterIDs.h"
#include "../PluginProcessor.h"
#include "Version.h"

#include <algorithm>
#include <array>
#include <iterator>

namespace zg::remote
{
    namespace
    {
        std::vector<std::string> levelFields()
        {
            std::vector<std::string> fields = {
                "inPeakL", "inPeakR", "outPeakL", "outPeakR",
                "inRmsL",  "inRmsR",  "outRmsL",  "outRmsR",
                "inMomentary", "outMomentary", "grDb", "detectorDb", "wfCount",
            };
            for (int i = 0; i < kWaveformSlicesPerFrame; ++i)
                fields.push_back("wfPeak" + std::to_string(i));
            for (int i = 0; i < kWaveformSlicesPerFrame; ++i)
                fields.push_back("wfGr" + std::to_string(i));
            return fields;
        }

        constexpr size_t kFixedFields = 13; // wfCount まで

        float toDb(float linear)
        {
            return juce::Decibels::gainToDecibels(linear, -80.0f);
        }
    }

    jmremote::JuceRemoteSession::Product makeProduct(ZeroGateAudioProcessor& processor)
    {
        jmremote::JuceRemoteSession::Product product;
        product.pluginType = "zerogate";
        product.pluginName = ZEROGATE_PRODUCT_NAME;
        product.pluginVersion = ZEROGATE_VERSION_STRING;
        product.exposedParamIds = {
            zg::id::MODE.getParamID().toStdString(),
            zg::id::THRESHOLD.getParamID().toStdString(),
            zg::id::RATIO.getParamID().toStdString(),
            zg::id::RANGE_DB.getParamID().toStdString(),
            zg::id::HYSTERESIS_DB.getParamID().toStdString(),
            zg::id::KNEE_DB.getParamID().toStdString(),
            zg::id::ATTACK_MS.getParamID().toStdString(),
            zg::id::HOLD_MS.getParamID().toStdString(),
            zg::id::RELEASE_MS.getParamID().toStdString(),
            zg::id::OUTPUT_GAIN.getParamID().toStdString(),
            zg::id::SIDECHAIN.getParamID().toStdString(),
            zg::id::SC_HPF_HZ.getParamID().toStdString(),
            zg::id::SC_HPF_SLOPE.getParamID().toStdString(),
            zg::id::SC_LPF_HZ.getParamID().toStdString(),
            zg::id::SC_LPF_SLOPE.getParamID().toStdString(),
            zg::id::SC_LISTEN.getParamID().toStdString(),
            zg::id::METERING_MODE.getParamID().toStdString(),
            zg::id::DISPLAY_MODE.getParamID().toStdString(),
            zg::id::BYPASS.getParamID().toStdString(),
        };
        product.meterLayout.levelFields = levelFields();
        product.meterLayout.spectrumBins = 0;

        // メーターを送っている間だけ、Editor と同じ共有スナップショットと波形の 2 本目の FIFO を動かす
        product.onMeterSubscription = [&processor](bool streaming)
        {
            if (streaming)
                processor.acquireMeterSnapshot();
            else
                processor.releaseMeterSnapshot();
            processor.setRemoteWaveformEnabled(streaming);
        };

        product.readMeters = [&processor](std::vector<float>& levels)
        {
            if (levels.size() < kFixedFields + 2 * static_cast<size_t>(kWaveformSlicesPerFrame))
                return;
            const auto s = processor.getMeterSnapshot();
            const float fixed[] = {
                toDb(s.inPeakL), toDb(s.inPeakR), toDb(s.outPeakL), toDb(s.outPeakR),
                toDb(s.inRmsL),  toDb(s.inRmsR),  toDb(s.outRmsL),  toDb(s.outRmsR),
                processor.inputMomentary.getMomentaryLKFS(), processor.outputMomentary.getMomentaryLKFS(),
                ZeroGateAudioProcessor::gainToReductionDb(s.minGainLin), s.detectorDb,
            };
            std::copy(std::begin(fixed), std::end(fixed), levels.begin());

            std::array<float, kWaveformSlicesPerFrame> peaks {};
            std::array<float, kWaveformSlicesPerFrame> grs {};
            const int count = processor.readRemoteWaveform(peaks.data(), grs.data(), kWaveformSlicesPerFrame);
            levels[kFixedFields - 1] = static_cast<float>(count);
            for (int i = 0; i < kWaveformSlicesPerFrame; ++i)
            {
                levels[kFixedFields + static_cast<size_t>(i)] = peaks[static_cast<size_t>(i)];
                levels[kFixedFields + static_cast<size_t>(kWaveformSlicesPerFrame + i)] = grs[static_cast<size_t>(i)];
            }
        };
        return product;
    }
}
