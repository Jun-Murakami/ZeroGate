// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Jun Murakami
/**
 * @juce-framework/webview の Web 互換 shim（ZeroGate 版）。
 * Vite エイリアスで本家モジュールの代わりにこれが解決される。
 *
 * ZeroGate の APVTS パラメータ
 *   MODE / THRESHOLD / RATIO / RANGE_DB / HYSTERESIS_DB / KNEE_DB / ATTACK_MS / HOLD_MS / RELEASE_MS
 *   OUTPUT_GAIN / SC_HPF_* / SC_LPF_* / SC_LISTEN / METERING_MODE
 * を Web 側でエミュレートし、値変化を WebAudioEngine へ直送する。
 *
 * 重要: フェーダー側 (ParameterFader / HorizontalParameter) は `setScaled` を
 *  「scaled 値 → 線形正規化 → setNormalisedValue」で呼ぶ。
 *  shim 側でも `toScaled` / `fromScaled` は線形マッピングにしておけば、plugin 側と同じ往復になる。
 */

import {
  WebSliderState,
  WebToggleState,
  WebComboBoxState,
} from './WebParamState';
import { webAudioEngine } from './WebAudioEngine';

const sliderStates   = new Map<string, WebSliderState>();
const toggleStates   = new Map<string, WebToggleState>();
const comboBoxStates = new Map<string, WebComboBoxState>();

function makeLinearSlider(defaultScaled: number, min: number, max: number): WebSliderState
{
  return new WebSliderState({
    defaultScaled,
    min,
    max,
    toScaled:   (n: number) => min + n * (max - min),
    fromScaled: (v: number) => (v - min) / (max - min),
  });
}

// 値が変わるたびに send を呼ぶ。登録した時点の値も送る（WASM が未初期化の間はエンジンが覚えておく）。
function forwardSlider(id: string, defaultScaled: number, min: number, max: number, send?: (v: number) => void): void
{
  const state = makeLinearSlider(defaultScaled, min, max);
  sliderStates.set(id, state);
  if (!send) return;
  const forward = () => send(state.getScaledValue());
  state.valueChangedEvent.addListener(forward);
  forward();
}

function forwardToggle(id: string, defaultValue: boolean, send?: (v: boolean) => void): void
{
  const state = new WebToggleState(defaultValue);
  toggleStates.set(id, state);
  if (!send) return;
  const forward = () => send(state.getValue());
  state.valueChangedEvent.addListener(forward);
  forward();
}

function forwardChoice(id: string, defaultIndex: number, numChoices: number, send?: (index: number) => void): void
{
  const state = new WebComboBoxState(defaultIndex, numChoices);
  comboBoxStates.set(id, state);
  if (!send) return;
  const forward = () => send(state.getChoiceIndex());
  state.valueChangedEvent.addListener(forward);
  forward();
}

function registerDefaults(): void
{
  const engine = webAudioEngine;

  // --- Slider 系（すべて scaled 値 ⇔ 線形正規化。plugin 側と同じ仕組み）---
  forwardSlider('THRESHOLD',     -80,   -80, 0,    (v) => engine.setParam('threshold_db', v));
  forwardSlider('RATIO',         4,     1, 100,    (v) => engine.setParam('ratio', v));
  forwardSlider('RANGE_DB',      -40,   -80, 0,    (v) => engine.setParam('range_db', v));
  forwardSlider('HYSTERESIS_DB', 6,     0, 24,     (v) => engine.setParam('hysteresis_db', v));
  forwardSlider('KNEE_DB',       6,     0, 24,     (v) => engine.setParam('knee_db', v));
  forwardSlider('ATTACK_MS',     1,     0.01, 500, (v) => engine.setParam('attack_ms', v));
  forwardSlider('HOLD_MS',       50,    1, 2000,   (v) => engine.setParam('hold_ms', v));
  forwardSlider('RELEASE_MS',    100,   1, 4000,   (v) => engine.setParam('release_ms', v));
  forwardSlider('OUTPUT_GAIN',   0,     -24, 24,   (v) => engine.setParam('output_gain_db', v));

  // --- Choice ---
  forwardChoice('MODE',          0, 2, (i) => engine.setParam('mode', i));          // Gate / Duck
  forwardChoice('METERING_MODE', 0, 3, (i) => engine.setParam('metering_mode', i)); // Peak / RMS / Momentary
  forwardChoice('DISPLAY_MODE',  1, 2); // Metering / Waveform（既定。UI のみ、DSP 送信なし）

  // --- 検出フィルタ（周波数と slope を組で送る。端 = OFF は DSP 側で判定）---
  const sendHpf = () => engine.setFilter('sc_hpf', sliderStates.get('SC_HPF_HZ')!.getScaledValue(),
                                         comboBoxStates.get('SC_HPF_SLOPE')!.getChoiceIndex());
  const sendLpf = () => engine.setFilter('sc_lpf', sliderStates.get('SC_LPF_HZ')!.getScaledValue(),
                                         comboBoxStates.get('SC_LPF_SLOPE')!.getChoiceIndex());
  forwardSlider('SC_HPF_HZ', 10,    10, 24000);
  forwardSlider('SC_LPF_HZ', 24000, 10, 24000);
  forwardChoice('SC_HPF_SLOPE', 1, 4, sendHpf); // 6 / 12 / 18 / 24 dB/oct
  forwardChoice('SC_LPF_SLOPE', 1, 4, sendLpf);
  sliderStates.get('SC_HPF_HZ')!.valueChangedEvent.addListener(sendHpf);
  sliderStates.get('SC_LPF_HZ')!.valueChangedEvent.addListener(sendLpf);

  // --- Toggle ---
  forwardToggle('SC_LISTEN', false, (on) => engine.setParam('sc_listen', on ? 1 : 0));
  // Web デモには外部入力が無いので、ON の間は再生している音そのものをサイドチェインとして検出する。
  forwardToggle('SIDECHAIN', false, (on) => engine.setParam('sidechain', on ? 1 : 0));
}

registerDefaults();

// ---------- @juce-framework/webview 互換 API ----------

export function getSliderState(id: string): WebSliderState | null
{
  return sliderStates.get(id) ?? null;
}

export function getToggleState(id: string): WebToggleState | null
{
  return toggleStates.get(id) ?? null;
}

export function getComboBoxState(id: string): WebComboBoxState | null
{
  return comboBoxStates.get(id) ?? null;
}

export function getNativeFunction(
  _name: string,
): ((...args: unknown[]) => Promise<unknown>) | null
{
  return null;
}
