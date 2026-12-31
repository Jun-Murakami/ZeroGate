// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Jun Murakami
// ゲートの静的カーブ、ヒステリシスとホールド、時定数、Duck、検出信号（サイドチェイン・フィルタ・試聴）。
#include "TestKit.h"
#include "ParameterIDs.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <cmath>
#include <vector>

using namespace testkit;
using Catch::Matchers::WithinAbs;

namespace
{
constexpr double kRate = 48000.0;
constexpr int kMs = 48; // 1 ms のサンプル数
constexpr int kWindow = 10 * kMs; // 検出レベルの窓（Gate::kPeakWindowSeconds）

struct Settings
{
    float thresholdDb = -80.0f, ratio = 4.0f, rangeDb = -80.0f, hysteresisDb = 0.0f, kneeDb = 0.0f;
    float attackMs = 1.0f, holdMs = 1.0f, releaseMs = 10.0f;
    bool duck = false;
};

void apply(juce::AudioProcessor& p, const Settings& s)
{
    setParameter(p, zg::id::THRESHOLD.getParamID(), s.thresholdDb);
    setParameter(p, zg::id::RATIO.getParamID(), s.ratio);
    setParameter(p, zg::id::RANGE_DB.getParamID(), s.rangeDb);
    setParameter(p, zg::id::HYSTERESIS_DB.getParamID(), s.hysteresisDb);
    setParameter(p, zg::id::KNEE_DB.getParamID(), s.kneeDb);
    setParameter(p, zg::id::ATTACK_MS.getParamID(), s.attackMs);
    setParameter(p, zg::id::HOLD_MS.getParamID(), s.holdMs);
    setParameter(p, zg::id::RELEASE_MS.getParamID(), s.releaseMs);
    setParameter(p, zg::id::MODE.getParamID(), s.duck ? 1.0f : 0.0f);
}

std::unique_ptr<juce::AudioProcessor> makeGate(const Settings& s)
{
    auto p = makeProcessor();
    apply(*p, s);
    return p;
}

void enableSidechainBus(juce::AudioProcessor& p)
{
    auto layout = p.getBusesLayout();
    layout.inputBuses.getReference(1) = juce::AudioChannelSet::stereo();
    REQUIRE(p.setBusesLayout(layout));
}

struct Step { double levelDb; int numSamples; };

// 一定の音量が、順に続く信号
Buffer steps(const std::vector<Step>& parts)
{
    int total = 0;
    for (const auto& part : parts)
        total += part.numSamples;
    Buffer buffer(2, total);
    int i = 0;
    for (const auto& part : parts)
        for (int n = 0; n < part.numSamples; ++n, ++i)
            for (int ch = 0; ch < 2; ++ch)
                buffer.setSample(ch, i, dbToGain(part.levelDb));
    return buffer;
}

// サンプル i でのリダクション（0 以上の dB）
double reductionAt(const Buffer& input, const Buffer& output, int i)
{
    return -gainToDb(output.getSample(0, i) / input.getSample(0, i));
}

// 一定の音量が続いたときのリダクション（dB）
double steadyReductionDb(const Settings& s, double levelDb)
{
    const auto p = makeGate(s);
    const auto input = constant(dbToGain(levelDb), 48000);
    return reductionAt(input, prepareAndRender(*p, input, kRate), 47999);
}
} // namespace

TEST_CASE("A new instance does not change the sound", "[gate]")
{
    for (const double level : { -1.0, -70.0 })
    {
        const auto processor = makeProcessor();
        const auto input = noise(level, 48000);
        CHECK(identical(prepareAndRender(*processor, input, kRate), input));
    }
}

TEST_CASE("Threshold at its lowest is off, in both modes", "[gate]")
{
    for (const bool duck : { false, true })
    {
        INFO("duck " << duck);
        const auto processor = makeGate({ -80.0f, 100.0f, -80.0f, 0.0f, 0.0f, 1.0f, 1.0f, 10.0f, duck });
        const auto input = steps({ { -100.0, 24000 }, { -3.0, 24000 }, { -100.0, 24000 } });
        CHECK(identical(prepareAndRender(*processor, input, kRate), input));
    }
}

// ---- 静的カーブ ----

TEST_CASE("Hard knee: below the threshold the level falls ratio times as fast, down to the range", "[gate][curve]")
{
    for (const float ratio : { 1.0f, 1.5f, 4.0f, 100.0f })
        for (const float range : { 0.0f, -20.0f, -80.0f })
            for (const double level : { -60.0, -45.0, -31.0, -29.9, -10.0 })
            {
                INFO("ratio " << ratio << ", range " << range << ", level " << level);
                const double below = std::max(0.0, -30.0 - level);
                CHECK_THAT(steadyReductionDb({ -30.0f, ratio, range }, level),
                           WithinAbs(std::min(below * (ratio - 1.0), -static_cast<double>(range)), 0.05));
            }
}

TEST_CASE("Soft knee: nothing happens at the threshold, and the curve joins the hard one below the knee", "[gate][curve]")
{
    const Settings s { -30.0f, 3.0f, -80.0f, 0.0f, 12.0f };
    CHECK(steadyReductionDb(s, -29.99) == 0.0);
    CHECK_THAT(steadyReductionDb(s, -36.0), WithinAbs(2.0 * 6.0 * 6.0 / 24.0, 0.05));
    CHECK_THAT(steadyReductionDb(s, -42.0), WithinAbs(2.0 * 6.0, 0.05));
    CHECK_THAT(steadyReductionDb(s, -50.0), WithinAbs(2.0 * (20.0 - 6.0), 0.05));
}

TEST_CASE("Ducking is the same curve, mirrored at the threshold", "[gate][curve][duck]")
{
    for (const float knee : { 0.0f, 8.0f })
        for (const float ratio : { 1.5f, 4.0f, 100.0f })
            for (const double distance : { 0.5, 3.0, 12.0 })
            {
                INFO("knee " << knee << ", ratio " << ratio << ", distance " << distance);
                Settings s { -30.0f, ratio, -40.0f, 0.0f, knee };
                const double below = steadyReductionDb(s, -30.0 - distance);
                CHECK(steadyReductionDb(s, -30.0 + distance) == 0.0);
                s.duck = true;
                CHECK_THAT(steadyReductionDb(s, -30.0 + distance), WithinAbs(below, 0.05));
                CHECK(steadyReductionDb(s, -30.0 - distance) == 0.0);
            }
}

// ---- 開閉 ----

TEST_CASE("An open gate passes the sound untouched", "[gate]")
{
    const auto processor = makeGate({ -40.0f, 100.0f, -80.0f, 6.0f, 6.0f, 1.0f, 50.0f });
    const auto input = sine(kRate, 60.0, -6.0, 48000);
    const auto output = prepareAndRender(*processor, input, kRate);
    for (int i = 24000; i < 48000; ++i)
        REQUIRE(output.getSample(0, i) == input.getSample(0, i));
}

TEST_CASE("Hysteresis: opens at the threshold, closes only below threshold minus hysteresis", "[gate]")
{
    const auto processor = makeGate({ -30.0f, 100.0f, -40.0f, 10.0f });
    // 閉じたまま（しきい値の下）→ 開く → ヒステリシスの中では開いたまま → 下へ出ると閉じる → 中へ戻っても閉じたまま
    const auto input = steps({ { -32.0, 24000 }, { -29.0, 24000 }, { -39.0, 24000 }, { -41.0, 24000 }, { -39.0, 24000 } });
    const auto output = prepareAndRender(*processor, input, kRate);
    CHECK_THAT(reductionAt(input, output, 23999), WithinAbs(40.0, 0.05));
    CHECK(reductionAt(input, output, 47999) == 0.0);
    CHECK(reductionAt(input, output, 71999) == 0.0);
    CHECK_THAT(reductionAt(input, output, 95999), WithinAbs(40.0, 0.05));
    CHECK_THAT(reductionAt(input, output, 119999), WithinAbs(40.0, 0.05));
}

TEST_CASE("Hold: the gate starts to close exactly that long after the sound is gone", "[gate]")
{
    for (const int holdMs : { 1, 5, 20, 300 })
    {
        INFO("hold " << holdMs << " ms");
        const auto processor = makeGate({ -30.0f, 100.0f, -40.0f, 6.0f, 0.0f, 1.0f, static_cast<float>(holdMs) });
        const auto input = steps({ { -10.0, 24000 }, { -60.0, 24000 } });
        const auto output = prepareAndRender(*processor, input, kRate);
        int firstReduced = 24000;
        while (firstReduced < 47999 && output.getSample(0, firstReduced) == input.getSample(0, firstReduced))
            ++firstReduced;
        // 10 ms より短いホールドでも、検出の窓（最大で 1 区間ぶん長い）の間は開いている
        const int expected = std::max(holdMs * kMs, kWindow);
        CHECK(firstReduced - 24000 >= expected - 1);
        CHECK(firstReduced - 24000 <= std::max(holdMs * kMs, kWindow + kWindow / 8) + 1);
    }
}

TEST_CASE("A low steady tone does not make the gate flutter, even with the shortest hold", "[gate]")
{
    for (const double hz : { 50.0, 100.0, 1000.0 })
    {
        INFO(hz << " Hz");
        // 半周期ごとの 0 を拾うと、エキスパンダーのリダクションが波打つ
        const auto processor = makeGate({ -20.0f, 2.0f, -80.0f, 0.0f, 0.0f, 0.01f, 1.0f, 1.0f });
        const auto input = sine(kRate, hz, -30.0, 48000);
        const auto output = prepareAndRender(*processor, input, kRate);
        for (int i = 24000; i < 48000; ++i)
            if (std::abs(input.getSample(0, i)) > 1.0e-3f)
                REQUIRE_THAT(reductionAt(input, output, i), WithinAbs(10.0, 0.05));
    }
}

// ---- 時定数 ----

TEST_CASE("Attack opens 63 % of the way in gain, release closes 63 % of the way in dB", "[gate][time]")
{
    const auto processor = makeGate({ -30.0f, 100.0f, -60.0f, 0.0f, 0.0f, 20.0f, 50.0f, 200.0f });
    const auto input = steps({ { -50.0, 24000 }, { -10.0, 48000 }, { -50.0, 96000 } });
    const auto output = prepareAndRender(*processor, input, kRate);
    const auto gainAt = [&](int i) { return output.getSample(0, i) / input.getSample(0, i); };

    CHECK_THAT(reductionAt(input, output, 23999), WithinAbs(60.0, 0.05));
    CHECK_THAT(gainAt(24000 + 20 * kMs), WithinAbs(1.0 - std::exp(-1.0), 0.005));
    CHECK(gainAt(71999) == 1.0f);
    const int closing = 72000 + 50 * kMs;
    CHECK(gainAt(closing - 2) == 1.0f);
    CHECK_THAT(reductionAt(input, output, closing + 200 * kMs), WithinAbs(60.0 * (1.0 - std::exp(-1.0)), 0.2));
}

TEST_CASE("The deepest range does not delay the opening", "[gate][time]")
{
    const auto processor = makeGate({ -30.0f, 100.0f, -80.0f, 0.0f, 0.0f, 1.0f });
    const auto input = steps({ { -50.0, 24000 }, { -10.0, 24000 } });
    const auto output = prepareAndRender(*processor, input, kRate);
    CHECK(reductionAt(input, output, 24000 + 3 * kMs) < 0.5);
}

// 1 サンプルぶんの動きは、時定数が長くサンプルレートが高いほど小さい。丸めで消えると、目標の手前で止まる
TEST_CASE("The longest times still arrive at the end", "[gate][time]")
{
    constexpr double rate = 192000.0;
    const auto opening = makeGate({ -30.0f, 100.0f, -80.0f, 0.0f, 0.0f, 500.0f });
    const auto loud = constant(dbToGain(-10.0), static_cast<int>(rate) * 7);
    CHECK(reductionAt(loud, prepareAndRender(*opening, loud, rate), loud.getNumSamples() - 1) == 0.0);

    const auto closing = makeGate({ -30.0f, 100.0f, -80.0f, 0.0f, 0.0f, 0.01f, 1.0f, 4000.0f });
    const auto openFirst = constant(dbToGain(-10.0), 19200);
    prepareAndRender(*closing, openFirst, rate);
    const auto quiet = constant(dbToGain(-50.0), static_cast<int>(rate) * 4);
    CHECK_THAT(reductionAt(quiet, render(*closing, quiet, 4096), quiet.getNumSamples() - 1),
               WithinAbs(80.0 * (1.0 - std::exp(-1.0)), 0.2));
    for (int seconds = 0; seconds < 40; seconds += 4)
        render(*closing, quiet, 4096);
    CHECK_THAT(reductionAt(quiet, render(*closing, quiet, 4096), quiet.getNumSamples() - 1), WithinAbs(80.0, 0.01));
}

TEST_CASE("Playback starts with the gate closed, and with the ducker open", "[gate][time]")
{
    Settings s { -30.0f, 100.0f, -40.0f, 0.0f, 0.0f, 100.0f };
    const auto loud = constant(dbToGain(-10.0), 4800);
    CHECK(reductionAt(loud, prepareAndRender(*makeGate(s), loud, kRate), 0) > 30.0);
    s.duck = true;
    CHECK(reductionAt(loud, prepareAndRender(*makeGate(s), loud, kRate), 0) < 0.1);
}

// ---- 止められた後の再開 ----
// DAW によっては、電源ボタンのバイパスでプラグインを止め、解除で prepareToPlay からやり直す。止まっている間は入力がそのまま
// 出ているので、そこから途切れずにつながること。

TEST_CASE("Coming back after the host stopped the plugin does not cut into the sound", "[gate][time][resume]")
{
    for (const float attackMs : { 1.0f, 500.0f })
        for (const double hz : { 50.0, 1000.0 })
        {
            INFO("attack " << attackMs << " ms, " << hz << " Hz");
            const auto processor = makeGate({ -30.0f, 100.0f, -80.0f, 6.0f, 6.0f, attackMs, 50.0f });
            const auto input = sine(kRate, hz, -28.0, 24000);
            prepareAndRender(*processor, input, kRate);
            processor->releaseResources();
            processor->prepareToPlay(kRate, 512); // 鳴らす前に 2 回呼ぶホストもある
            CHECK(identical(prepareAndRender(*processor, input, kRate), input));
        }
}

TEST_CASE("Coming back in a quiet passage closes the gate smoothly, never deeper than the curve", "[gate][time][resume]")
{
    const auto processor = makeGate({ -12.0f, 2.0f, -40.0f, 3.0f, 0.0f, 1.0f, 50.0f, 100.0f });
    const auto input = constant(dbToGain(-18.0), 48000);
    prepareAndRender(*processor, input, kRate);
    processor->releaseResources();
    const auto output = prepareAndRender(*processor, input, kRate);
    CHECK(reductionAt(input, output, kWindow - 1) == 0.0);
    CHECK_THAT(reductionAt(input, output, kWindow + 100 * kMs), WithinAbs(6.0 * (1.0 - std::exp(-1.0)), 0.05));
    double previous = 0.0;
    for (int i = 0; i < 48000; ++i)
    {
        const double reduction = reductionAt(input, output, i);
        REQUIRE(reduction >= previous - 1.0e-4);
        REQUIRE(reduction <= 6.001);
        previous = reduction;
    }
    CHECK_THAT(previous, WithinAbs(6.0, 0.05));
}

// 書き出しの頭に、開いている間の雑音が入らないこと。何度書き出しても同じ音になること
TEST_CASE("An offline render starts with the gate closed, whatever was played before", "[gate][time][resume]")
{
    const Settings s { -30.0f, 100.0f, -40.0f, 6.0f, 0.0f, 1.0f, 50.0f };
    const auto input = steps({ { -50.0, 4800 }, { -10.0, 4800 }, { -50.0, 4800 } });
    const auto fresh = prepareAndRender(*makeGate(s), input, kRate);

    const auto processor = makeGate(s);
    prepareAndRender(*processor, constant(dbToGain(-10.0), 24000), kRate);
    processor->releaseResources();
    processor->setNonRealtime(true);
    CHECK_THAT(reductionAt(input, fresh, 0), WithinAbs(40.0, 0.05));
    CHECK(identical(prepareAndRender(*processor, input, kRate), fresh));
    CHECK(identical(prepareAndRender(*processor, input, kRate), fresh));
}

// ---- Duck ----

TEST_CASE("Ducking: attack takes the sound down, hold and hysteresis keep it there, release brings it back", "[gate][duck]")
{
    const auto processor = makeGate({ -30.0f, 100.0f, -20.0f, 10.0f, 0.0f, 20.0f, 100.0f, 200.0f, true });
    const auto input = steps({ { -50.0, 24000 }, { -10.0, 24000 }, { -39.0, 24000 }, { -50.0, 144000 } });
    const auto output = prepareAndRender(*processor, input, kRate);
    CHECK(reductionAt(input, output, 23999) == 0.0);
    CHECK_THAT(reductionAt(input, output, 24000 + 20 * kMs), WithinAbs(20.0 * (1.0 - std::exp(-1.0)), 0.2));
    CHECK_THAT(reductionAt(input, output, 47999), WithinAbs(20.0, 0.05));
    CHECK_THAT(reductionAt(input, output, 71999), WithinAbs(20.0, 0.05));       // ヒステリシスの中
    CHECK_THAT(reductionAt(input, output, 72000 + 99 * kMs), WithinAbs(20.0, 0.05)); // ホールドの間
    const double afterRelease = 1.0 - (1.0 - dbToGain(-20.0)) * std::exp(-1.0);
    CHECK_THAT(dbToGain(-reductionAt(input, output, 72000 + 300 * kMs)), WithinAbs(afterRelease, 0.01));
    CHECK(reductionAt(input, output, input.getNumSamples() - 1) == 0.0);
}

TEST_CASE("A gentle ducker keeps its depth between the words of the key", "[gate][duck]")
{
    // 10 dB 超えたあと 3 dB 超えに下がっても、キーが続いている間は深いまま
    const auto processor = makeGate({ -30.0f, 2.0f, -80.0f, 6.0f, 0.0f, 1.0f, 1.0f, 10.0f, true });
    const auto input = steps({ { -20.0, 24000 }, { -27.0, 24000 } });
    const auto output = prepareAndRender(*processor, input, kRate);
    CHECK_THAT(reductionAt(input, output, 23999), WithinAbs(10.0, 0.05));
    CHECK_THAT(reductionAt(input, output, 47999), WithinAbs(10.0, 0.05));
    // 鳴っている間に設定を動かしたら、すぐ従う
    setParameter(*processor, zg::id::RATIO.getParamID(), 1.5f);
    const auto more = constant(dbToGain(-27.0), 24000);
    CHECK_THAT(reductionAt(more, render(*processor, more, 512), 23999), WithinAbs(5.0, 0.05));
}

// ---- 出力 ----

TEST_CASE("Both channels get the same gain, decided by the louder one", "[gate]")
{
    const auto processor = makeGate({ -30.0f, 2.0f, -80.0f });
    auto input = constant(dbToGain(-40.0), 24000);
    for (int i = 0; i < input.getNumSamples(); ++i)
        input.setSample(1, i, dbToGain(-60.0));
    const auto output = prepareAndRender(*processor, input, kRate);
    CHECK_THAT(gainToDb(output.getSample(0, 23999)), WithinAbs(-50.0, 0.05));
    CHECK_THAT(gainToDb(output.getSample(1, 23999)), WithinAbs(-70.0, 0.05));
}

TEST_CASE("Output gain comes on top", "[gate]")
{
    const auto processor = makeGate({ -30.0f, 2.0f, -80.0f });
    setParameter(*processor, zg::id::OUTPUT_GAIN.getParamID(), 6.0f);
    const auto output = prepareAndRender(*processor, constant(dbToGain(-40.0), 24000), kRate);
    CHECK_THAT(gainToDb(output.getSample(0, 23999)), WithinAbs(-44.0, 0.05));
}

// ---- 検出信号 ----

TEST_CASE("Sidechain: the other input decides, the main one is what gets reduced", "[gate][sidechain]")
{
    const auto quiet = constant(dbToGain(-50.0), 24000);
    const auto loud = constant(dbToGain(-6.0), 24000);
    for (const bool duck : { false, true })
    {
        INFO("duck " << duck);
        const auto processor = makeGate({ -30.0f, 100.0f, -20.0f, 0.0f, 0.0f, 1.0f, 1.0f, 10.0f, duck });
        enableSidechainBus(*processor);
        const auto reduction = [&](const Buffer& input, const Buffer& key)
        { return reductionAt(input, prepareAndRender(*processor, input, kRate, 512, &key), 23999); };

        // OFF のあいだは、サイドチェインに何が来ても無視する
        CHECK_THAT(reduction(quiet, loud), WithinAbs(duck ? 0.0 : 20.0, 0.05));
        CHECK_THAT(reduction(loud, quiet), WithinAbs(duck ? 20.0 : 0.0, 0.05));

        setParameter(*processor, zg::id::SIDECHAIN.getParamID(), 1.0f);
        CHECK_THAT(reduction(quiet, loud), WithinAbs(duck ? 20.0 : 0.0, 0.05));
        CHECK_THAT(reduction(loud, quiet), WithinAbs(duck ? 0.0 : 20.0, 0.05));
        CHECK_THAT(reduction(loud, silence(24000)), WithinAbs(duck ? 0.0 : 20.0, 0.05));
    }
}

TEST_CASE("Sidechain ON without a sidechain bus leaves the sound alone", "[gate][sidechain]")
{
    for (const bool duck : { false, true })
    {
        const auto processor = makeGate({ -30.0f, 100.0f, -80.0f, 0.0f, 0.0f, 1.0f, 1.0f, 10.0f, duck });
        setParameter(*processor, zg::id::SIDECHAIN.getParamID(), 1.0f);
        const auto input = steps({ { -6.0, 24000 }, { -50.0, 24000 } });
        CHECK(identical(prepareAndRender(*processor, input, kRate), input));
    }
}

TEST_CASE("Detector filters: 3 dB down at the cutoff, then the chosen slope", "[gate][filter]")
{
    // 検出信号をそのまま聴いて測る
    for (int slope = 0; slope < 4; ++slope)
        for (const bool highPass : { true, false })
        {
            INFO((highPass ? "HPF " : "LPF ") << 6 * (slope + 1) << " dB/oct");
            const auto processor = makeProcessor();
            enableSidechainBus(*processor);
            setParameter(*processor, zg::id::SIDECHAIN.getParamID(), 1.0f);
            setParameter(*processor, zg::id::SC_LISTEN.getParamID(), 1.0f);
            setParameter(*processor, (highPass ? zg::id::SC_HPF_HZ : zg::id::SC_LPF_HZ).getParamID(), 1000.0f);
            setParameter(*processor, (highPass ? zg::id::SC_HPF_SLOPE : zg::id::SC_LPF_SLOPE).getParamID(), static_cast<float>(slope));
            const auto key = impulse(48000);
            const auto response = prepareAndRender(*processor, silence(48000), kRate, 512, &key);
            const double order = slope + 1;
            const double octaves = 3.0; // カットオフから 3 オクターブ外れたところ
            const double outside = highPass ? 125.0 : 8000.0;
            const double inside = highPass ? 8000.0 : 125.0;
            CHECK_THAT(responseDb(response, 0, kRate, 1000.0), WithinAbs(-3.01, 0.05));
            CHECK_THAT(responseDb(response, 0, kRate, inside), WithinAbs(0.0, 0.1));
            // 双一次変換なので、LPF は高い側で理論値より深く落ちる
            const double expected = -10.0 * std::log10(1.0 + std::pow(2.0, 2.0 * octaves * order));
            CHECK_THAT(responseDb(response, 0, kRate, outside), WithinAbs(expected, highPass ? 0.2 : 2.0 * order));
        }
}

TEST_CASE("Detector filters decide what the key opens, and do not touch what is heard", "[gate][filter][sidechain]")
{
    const auto processor = makeGate({ -30.0f, 100.0f, -40.0f, 6.0f, 0.0f, 1.0f, 50.0f });
    enableSidechainBus(*processor);
    setParameter(*processor, zg::id::SIDECHAIN.getParamID(), 1.0f);
    const auto input = sine(kRate, 440.0, -20.0, 48000);
    const auto low = sine(kRate, 50.0, -10.0, 48000);
    const auto high = sine(kRate, 5000.0, -10.0, 48000);
    const auto levelWithKey = [&](const Buffer& key)
    { return peakDb(prepareAndRender(*processor, input, kRate, 512, &key), 24000); };

    setParameter(*processor, zg::id::SC_HPF_HZ.getParamID(), 1000.0f);
    setParameter(*processor, zg::id::SC_HPF_SLOPE.getParamID(), 3.0f);
    CHECK_THAT(levelWithKey(low), WithinAbs(-60.0, 0.1));
    CHECK_THAT(levelWithKey(high), WithinAbs(-20.0, 0.01));

    setParameter(*processor, zg::id::SC_HPF_HZ.getParamID(), 10.0f); // 端 = OFF
    setParameter(*processor, zg::id::SC_LPF_HZ.getParamID(), 200.0f);
    setParameter(*processor, zg::id::SC_LPF_SLOPE.getParamID(), 3.0f);
    CHECK_THAT(levelWithKey(low), WithinAbs(-20.0, 0.01));
    CHECK_THAT(levelWithKey(high), WithinAbs(-60.0, 0.1));
}

// サイドチェインが OFF の間は画面に出ないので、隠れた設定が音に効いてはいけない
TEST_CASE("With the sidechain off, its filters and listen do nothing", "[gate][filter][listen][sidechain]")
{
    const Settings s { -30.0f, 100.0f, -40.0f, 6.0f, 0.0f, 1.0f, 50.0f };
    const auto plain = makeGate(s);
    const auto processor = makeGate(s);
    enableSidechainBus(*processor);
    setParameter(*processor, zg::id::SC_HPF_HZ.getParamID(), 1000.0f);
    setParameter(*processor, zg::id::SC_LPF_HZ.getParamID(), 2000.0f);
    setParameter(*processor, zg::id::SC_LISTEN.getParamID(), 1.0f);
    const auto input = steps({ { -10.0, 24000 }, { -50.0, 24000 } });
    const auto key = noise(-6.0, 48000);
    CHECK(identical(prepareAndRender(*processor, input, kRate, 512, &key), prepareAndRender(*plain, input, kRate)));
}

TEST_CASE("Listen: the key is heard instead of the main signal", "[gate][listen]")
{
    const auto processor = makeGate({ -30.0f, 100.0f, -80.0f });
    enableSidechainBus(*processor);
    setParameter(*processor, zg::id::SIDECHAIN.getParamID(), 1.0f);
    const auto input = sine(kRate, 440.0, -10.0, 24000);
    const auto key = noise(-50.0, 24000);

    setParameter(*processor, zg::id::SC_LISTEN.getParamID(), 1.0f);
    CHECK(maxDifference(prepareAndRender(*processor, input, kRate, 512, &key), key) < 1.0e-7);
    // バイパスが優先
    setParameter(*processor, zg::id::BYPASS.getParamID(), 1.0f);
    CHECK(identical(prepareAndRender(*processor, input, kRate, 512, &key), input));
}

TEST_CASE("Switching listen fades instead of clicking", "[gate][listen]")
{
    const auto processor = makeProcessor();
    enableSidechainBus(*processor);
    setParameter(*processor, zg::id::SIDECHAIN.getParamID(), 1.0f);
    const auto input = constant(0.5f, 4800);
    const auto key = constant(-0.5f, 4800);
    prepareAndRender(*processor, input, kRate, 512, &key);
    for (const float on : { 1.0f, 0.0f })
    {
        setParameter(*processor, zg::id::SC_LISTEN.getParamID(), on);
        const auto output = render(*processor, input, 512, &key);
        float previous = on > 0.5f ? 0.5f : -0.5f;
        for (int i = 0; i < output.getNumSamples(); ++i)
        {
            REQUIRE(std::abs(output.getSample(0, i) - previous) < 1.0f / 400.0f);
            previous = output.getSample(0, i);
        }
        CHECK_THAT(previous, WithinAbs(on > 0.5f ? -0.5 : 0.5, 1.0e-6));
    }

    // 聴いている途中でサイドチェインを切っても、クリックは出ない
    setParameter(*processor, zg::id::SC_LISTEN.getParamID(), 1.0f);
    render(*processor, input, 512, &key);
    setParameter(*processor, zg::id::SIDECHAIN.getParamID(), 0.0f);
    const auto output = render(*processor, input, 512, &key);
    float previous = -0.5f;
    for (int i = 0; i < output.getNumSamples(); ++i)
    {
        REQUIRE(std::abs(output.getSample(0, i) - previous) < 1.0f / 400.0f);
        previous = output.getSample(0, i);
    }
    CHECK_THAT(previous, WithinAbs(0.5, 1.0e-6));
}

TEST_CASE("Listen is not saved with the session", "[gate][listen][state]")
{
    const auto original = makeProcessor();
    setParameter(*original, zg::id::SC_LISTEN.getParamID(), 1.0f);
    setParameter(*original, zg::id::THRESHOLD.getParamID(), -33.0f);
    juce::MemoryBlock data;
    original->getStateInformation(data);

    const auto restored = makeProcessor();
    setParameter(*restored, zg::id::SC_LISTEN.getParamID(), 1.0f);
    restored->setStateInformation(data.getData(), static_cast<int>(data.getSize()));
    CHECK(getParameter(*restored, zg::id::SC_LISTEN.getParamID()) == 0.0f);
    CHECK_THAT(getParameter(*restored, zg::id::THRESHOLD.getParamID()), WithinAbs(-33.0, 1.0e-4));
    CHECK(getParameter(*original, zg::id::SC_LISTEN.getParamID()) == 1.0f);
}
