# ZeroGate

A **zero-latency** gate, expander, and ducker for broadcast, streaming, and live production. Built with JUCE + WebView (Vite / React 19 / MUI 9). Ships as **VST3 / AU / AAX / CLAP / Standalone** on Windows / macOS and **VST3 / LV2 / CLAP / Standalone** on Linux, plus a WebAssembly browser demo that runs the same DSP source files.

## Highlights

- **0-sample latency** — no lookahead, no oversampling. Suitable for live/broadcast where monitoring delay is unacceptable.
- **Gate and expander in one** — there is no switch between the two. A low Ratio is a gentle expander, a high Ratio is a hard gate, and Range limits how far the sound is turned down.
- **Ducking** — one click flips the curve: the sound is turned down while the detector is *above* the threshold. Feed the sidechain with a voice to duck music.
- **Transparent when open** — while nothing is being reduced, the output is bit-identical to the input.
- **Click-free, chatter-free** — Hysteresis (separate open / close levels), Hold, and a 10 ms peak window keep the gate from fluttering, even on low notes.
- **Filtered sidechain with Listen** — high-pass and low-pass filters (6 / 12 / 18 / 24 dB/oct) shape what the detector hears from the external sidechain. Listen plays that filtered signal so you can tune it by ear.
- **Real-time transfer curve graph** — the center panel shows the static IN→OUT curve; a blue dot shows the detector level and the reduction being applied right now.
- **Meters on the same scale as the Threshold fader** — Input L/R, Gain Reduction, Output L/R over 0..-80 dB, with Peak / RMS / Momentary LKFS (ITU-R BS.1770-4) switchable from a single button.
- **Waveform display mode** — Oscilloscope (~7 sec scrollback): what came in, what got through, the threshold line, and the gain reduction.
- **Stereo-linked gain** — L/R share the same gain (computed from `max(|L|,|R|)`) so the stereo image stays intact.

## Layout

- Left — Threshold fader (0..-80 dB, the lowest position is OFF) and Ratio fader (1:1..∞:1, log skew, 1:1 at top).
- Center — The waveform view, or the transfer curve graph and Input / GR / Output meters. Gate / Duck is below it, joined by Listen while Side-Chain is on.
- Right — Output Gain fader (-24..+24 dB).
- Bottom, first row — Sidechain high-pass and low-pass filters, while Side-Chain is on.
- Bottom left — Range, Hysteresis, Knee.
- Bottom right — Attack, Hold, Release.

The plugin window is resizable (minimum 540 × 400, default 720 × 500).

## Using the plugin in GarageBand

The first time you insert ZeroGate in GarageBand, macOS may ask whether to lower GarageBand's security settings. It asks because the plugin declares that it uses files and the network.

1. Choose the button that lowers the security settings.
2. Quit GarageBand and open it again. Until you do, the plugin shows a warning mark and its window does not open.

You only need to do this once. Logic Pro does not need this step.

## Remote control from your phone

ZeroGate can be controlled from a phone or tablet on the same Wi-Fi, with nothing to install on the phone. Install **JmRemote Hub** on the computer that runs your DAW and pair your phone with a QR code. We recommend adding the page to your phone's Home Screen, so that you can open it with one tap. See [JmRemote Hub](https://jun-murakami.web.app/apps/remotehub) for the setup. JmRemote is open source: the full guide and the source code are on [GitHub](https://github.com/Jun-Murakami/JmRemote).

## Requirements

- CMake 3.22+
- C++17 toolchain
  - Windows: Visual Studio 2022 with the C++ workload
  - macOS: Xcode 14+
  - Linux: gcc 13+ / clang + the apt packages listed under [Building on Linux](#building-on-linux)
- Node.js 18+ and npm (for the WebUI)
- JUCE (included as a submodule)
- `clap-juce-extensions` (also a git submodule, used for the CLAP target on every platform)
- Optional: AAX SDK for Pro Tools builds (drop at `aax-sdk/`)
- Optional: Inno Setup 6 for the Windows installer
- Optional: [Emscripten](https://emscripten.org) for the WebAssembly demo

## Getting started

```bash
# 1. Clone with submodules
git clone <this-repo>
cd ZeroGate
git submodule update --init --recursive

# 2. WebUI dependencies
cd webui && npm install && cd ..

# 3. Build (Windows, Release distribution)
powershell -ExecutionPolicy Bypass -File build_windows.ps1 -Configuration Release
# → produces releases/<VERSION>/ZeroGate_<VERSION>_Windows_VST3_AAX_CLAP_Standalone.zip
#   and (if Inno Setup 6 is installed) ZeroGate_<VERSION>_Windows_Setup.exe

# 4. Build (macOS)
./build_macos.zsh

# 5. Build (Linux — see "Building on Linux" below)
bash build_linux.sh
```

### Building on Linux

Tested on **WSL2 Ubuntu 24.04**, but should work on any modern glibc-based distro with `webkit2gtk-4.1` available.

```bash
sudo apt update
sudo apt install -y \
  build-essential pkg-config cmake ninja-build git \
  libasound2-dev libjack-jackd2-dev libcurl4-openssl-dev \
  libfreetype-dev libfontconfig1-dev \
  libx11-dev libxcomposite-dev libxcursor-dev libxext-dev \
  libxinerama-dev libxrandr-dev libxrender-dev libxi-dev \
  libwebkit2gtk-4.1-dev libglu1-mesa-dev mesa-common-dev libgtk-3-dev

git submodule update --init --recursive   # JUCE + clap-juce-extensions
bash build_linux.sh                        # Release VST3 / LV2 / CLAP / Standalone + zip
```

Output:

- Build artefacts: `build-linux/plugin/ZeroGate_artefacts/Release/{VST3,LV2,CLAP,Standalone}/`
- Auto-installed: `~/.vst3/ZeroGate.vst3`, `~/.lv2/ZeroGate.lv2`, `~/.clap/ZeroGate.clap`
- Distribution zip: `releases/<VERSION>/ZeroGate_<VERSION>_Linux_VST3_LV2_CLAP_Standalone.zip`

LV2 is gated behind `if(UNIX AND NOT APPLE)` in CMake, so it is built on Linux only. CLAP is built on Windows, macOS and Linux. AU and AAX are skipped on Linux as expected.

### Manual CMake build (for development)

```bash
# Windows (Debug)
cmake -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Debug --target ZeroGate_VST3

# macOS (Debug)
cmake -B build -G Xcode
cmake --build build --config Debug --target ZeroGate_VST3
```

### Development mode (hot-reload WebUI)

```bash
# Terminal A: Vite dev server
cd webui && npm run dev

# Terminal B: Debug build of the plugin
cmake --build build --config Debug --target ZeroGate_Standalone
```

Debug builds load the WebUI from `http://127.0.0.1:5173`. Release builds embed the bundled assets via `juce_add_binary_data`.

### Web demo (WebAssembly)

The same C++ gate DSP is compiled to WebAssembly and driven by an `AudioWorklet` in the browser. The React UI is reused verbatim; a Vite alias swaps `@juce-framework/webview` for a local shim that owns parameter state and forwards changes to the AudioWorklet.

```bash
# Build the WASM module (requires emsdk activated in the shell)
cd wasm
bash build.sh        # emits webui/public-web/wasm/zerogate_dsp.wasm

# Start the web-demo dev server
cd ../webui
npm run dev:web      # http://127.0.0.1:5174

# Production bundle
npm run build:web    # dist/ ready for static hosting

# Firebase Hosting deploy
npm run deploy:web   # requires firebase CLI + zerogate-demo project
```

At 480 px or narrower, the web UI rearranges itself: graph + meters on top, the three vertical faders on the second row, and the horizontal sliders stacked below.

## Parameters

| ID              | Type                 | Range / Values         | Default  | Notes |
| --------------- | -------------------- | ---------------------- | -------- | ----- |
| `MODE`          | choice               | Gate / Duck            | Gate     | Turn the sound down below the threshold (Gate) or above it (Duck). |
| `THRESHOLD`     | float (dB)           | -80 .. 0               | -80 dB   | -80 = OFF (nothing is reduced). |
| `RATIO`         | float (log skew)     | 1 .. 100               | 4.0      | 1:1 = no reduction, 100 is shown as ∞. |
| `RANGE_DB`      | float (dB)           | -80 .. 0               | -40 dB   | The most the sound is turned down. |
| `HYSTERESIS_DB` | float (dB)           | 0 .. 24                | 6.0      | Opens at the threshold, closes this much below it. In Duck, the reduction ends this much below it. |
| `KNEE_DB`       | float (dB)           | 0 .. 24                | 6.0      | Width of the soft knee on the reduced side of the threshold. 0 = hard knee. |
| `ATTACK_MS`     | float (ms, log skew) | 0.01 .. 500            | 1.0      | Gate: how fast it opens. Duck: how fast it turns the sound down. |
| `HOLD_MS`       | float (ms, log skew) | 1 .. 2000              | 50.0     | Time to wait after the detector falls silent, before Release starts. |
| `RELEASE_MS`    | float (ms, log skew) | 1 .. 4000              | 100.0    | Gate: how fast it closes. Duck: how fast the sound comes back. |
| `OUTPUT_GAIN`   | float (dB)           | -24 .. +24             | 0 dB     | Trim after the gate. |
| `SIDECHAIN`     | bool                 | off / on               | off      | Detect from the external sidechain input. |
| `SC_HPF_HZ`     | float (Hz, log skew) | 10 .. 24000            | 10       | Detector high-pass. 10 = OFF. |
| `SC_HPF_SLOPE`  | choice               | 6 / 12 / 18 / 24       | 12       | dB/oct. |
| `SC_LPF_HZ`     | float (Hz, log skew) | 10 .. 24000            | 24000    | Detector low-pass. 24000 = OFF. |
| `SC_LPF_SLOPE`  | choice               | 6 / 12 / 18 / 24       | 12       | dB/oct. |
| `SC_LISTEN`     | bool                 | off / on               | off      | Hear the filtered sidechain instead of the output. Not saved with the session. |
| `METERING_MODE` | choice               | Peak / RMS / Momentary | Peak     | Display mode for IN / OUT meters. Forced to Peak in Waveform view. |
| `DISPLAY_MODE`  | choice               | Metering / Waveform    | Waveform | Center-panel visual: transfer curve + meters vs. oscilloscope waveform. |
| `BYPASS`        | bool                 | off / on               | off      | Same as the host's bypass. The input passes through bit-identical; switching is a 10 ms crossfade. |

## DSP details

### Static curve

With `d` = the distance from the threshold in dB (`T - x` in Gate, `x - T` in Duck), `R` = ratio, `K` = knee:

```
       0                       (d ≤ 0)
GR =   (R - 1) · d² / 2K       (0 < d < K)
       (R - 1) · (d - K/2)     (d ≥ K)
```

limited to the Range. The knee sits entirely on the reduced side, so Gate leaves everything above the threshold alone, and Duck everything below it.

### Detection and states

The detector is the highest peak of the last 10 ms, so the zero crossings of a low note do not read as silence. It switches ON at the threshold, and OFF once it has stayed below `threshold - hysteresis` for the Hold time.

- **Gate** — ON: no reduction. OFF: the static curve.
- **Duck** — ON: the static curve at the highest level seen since it switched ON, so the depth does not wobble between words. OFF: no reduction.

Hold is counted from the last sample that reached the closing level. Because of the 10 ms window, settings shorter than about 10 ms behave like 10 ms.

### Smoothing

Turning the sound down is smoothed in dB, bringing it back is smoothed in linear gain. In both cases the time is what it takes to cover 63 % of the way. The gain is shared across channels.

### Sidechain

The filters and Listen are shown, and take effect, only while Sidechain is on. Their settings are kept while it is off.

When Sidechain is on and the host does not provide the sidechain bus at all, nothing is reduced. When the bus is there but silent, silence is what gets detected: Gate closes, Duck does nothing.

## Waveform display mode

The center panel shows an oscilloscope view by default. Switch between it and the transfer-curve / meter layout via the `Metering / Waveform` switch at the top of the plugin window.

- **Processed envelope (cyan gradient)** — what got through the gate: input peaks (merged L/R absolute value, 200 Hz slices of ~5 ms) less the gain reduction, scrolled right-to-left over a 7-second window.
- **Input envelope (gray)** — the input behind it, drawn only where the gate turned something down. What shows gray is what was taken away.
- **Threshold line (white, dashed)** — tracks the Threshold parameter. The scale is the same linear 0..-80 dB as the Threshold fader, so the line sits at the height of the fader knob.
- **Gain reduction (orange line)** — drawn downwards from the threshold line. Depth at each slice is the *actual* gain that was applied, so it shows Attack, Hold and Release. No line where nothing is reduced.
- **Right-side strip** — a thin GR bar and a single merged-L/R OUT meter remain visible so level and reduction can still be read at a glance. Metering mode is pinned to Peak here.
- **Performance** — canvas drawing is paused during window resize to keep drag interactions smooth; it resumes automatically once the ResizeObserver settles. The view is split into stacked canvas layers (background/grid, waveform, dB labels, threshold line) so that incoming slices only redraw the waveform layer.

Internally the gate writes per-sample gain to a scratch buffer that is then aggregated into slices, so the visualization resolution is decoupled from the DAW's block size.

## Latency verification

ZeroGate reports **0 samples** to the host. To confirm empirically in your DAW:

1. Open the plugin info / delay compensation display — e.g. in Cubase the MixConsole insert header shows `Latency: 0 samples`.
2. Null test — duplicate a clip on two tracks; insert ZeroGate on one with its default settings (Threshold OFF); invert polarity on the other; sum. The result is silence.

## Host compatibility notes

- **Pro Tools (AAX) on Windows**: the UI follows the scale of the display, as in other hosts. The editor defers a `setSize()` enforcement on the next message-loop iteration to overcome hosts that open the plugin below the declared minimum size.
- **All hosts**: a per-monitor DPI poll runs on a 30 Hz timer and forces a re-layout when the DPI scale factor changes (useful when dragging the plugin window between monitors).

## Directory layout

```
ZeroGate/
├─ plugin/              # JUCE plugin (C++)
│  ├─ src/
│  │  ├─ PluginProcessor.*        # APVTS, DSP chain entry
│  │  ├─ PluginEditor.*           # WebView init, Web↔APVTS relays, DPI polling
│  │  ├─ ParameterIDs.h
│  │  ├─ KeyEventForwarder.*      # WebView → host DAW key forwarding
│  │  └─ dsp/
│  │     ├─ Gate.*                # Zero-latency gate / expander / ducker (no JUCE, shared with the web demo)
│  │     ├─ DetectorFilter.*      # HPF / LPF for the detector (no JUCE, shared with the web demo)
│  │     └─ MomentaryProcessor.*  # ITU-R BS.1770-4 Momentary LKFS
│  └─ CMakeLists.txt
├─ wasm/                # Web demo engine for Emscripten
│  ├─ src/
│  │  ├─ wasm_exports.cpp         # C ABI consumed by the AudioWorklet
│  │  ├─ dsp_engine.h             # Orchestrator (source, transport, meters)
│  │  └─ momentary_processor.h    # Pure-C++ port of MomentaryProcessor
│  ├─ CMakeLists.txt
│  └─ build.sh                    # emcmake + emmake, copies to webui/public-web/wasm/
├─ webui/               # Vite + React 19 + MUI 9 frontend (plugin + web demo)
│  ├─ src/
│  │  ├─ App.tsx                  # Layout, meter event routing, responsive breakpoints
│  │  ├─ components/
│  │  │  ├─ ParameterFader.tsx    # Vertical fader (linear / log skew, inverted option)
│  │  │  ├─ HorizontalParameter.tsx
│  │  │  ├─ ModeSelector.tsx      # Gate / Duck
│  │  │  ├─ ListenButton.tsx      # Detector listen
│  │  │  ├─ RatioGraph.tsx        # Real-time transfer curve with operating-point dot (curve and dot on separate canvas layers)
│  │  │  ├─ VUMeter.tsx           # Peak / RMS / Momentary meters (drawn from the meter store, without React state)
│  │  │  ├─ WebTransportBar.tsx   # Web-demo only: play / pause / seek / loop / bypass / file upload
│  │  │  └─ ...
│  │  ├─ bridge/juce.ts           # Plugin: @juce-framework/webview wrapper
│  │  ├─ bridge/web/              # Web demo: Vite alias targets
│  │  │  ├─ WebAudioEngine.ts     # AudioContext + worklet bridge
│  │  │  ├─ juce-shim.ts          # Parameter-state drop-in for the @juce-framework/webview API
│  │  │  └─ ...
│  │  ├─ store/meterStore.ts      # Meter values + peak holds outside React state (fed by meterUpdate)
│  │  └─ hooks/useJuceParam.ts    # Reactive APVTS subscription (useSyncExternalStore)
│  ├─ public-web/                 # Web-demo static assets (WASM, worklet, ZeroGateDemo.mp3)
│  ├─ vite.config.ts              # Plugin build (embedded into the native binary)
│  ├─ vite.config.web.ts          # Web-demo SPA build
│  ├─ firebase.json / .firebaserc # Firebase Hosting config (project: zerogate-demo)
│  └─ package.json
├─ cmake/               # Version.cmake, icon
├─ scripts/             # AAX signing helper, WebView2 download, etc.
├─ JUCE/                # Submodule
├─ aax-sdk/             # Optional — place the AAX SDK here to enable AAX builds
├─ installer.iss        # Inno Setup script for Windows installer
├─ build_windows.ps1    # Windows release build pipeline (WebUI + VST3 / CLAP / AAX / Standalone + signing + installer)
├─ build_macos.zsh      # macOS release build pipeline
├─ VERSION              # Single source of truth for the version string
└─ LICENSE
```

## License

This project is licensed under the **GNU Affero General Public License v3.0 or later** (AGPL-3.0-or-later) — see the [LICENSE](LICENSE) file for the full text.

It uses [JUCE](https://juce.com/) under the AGPLv3 option of its dual-licensing scheme. Other third-party SDKs (VST3 / AAX / WebView2 / etc.) are governed by their own licenses; the runtime dependency list is shown in the in-app *Licenses* dialog.

## Credits

Developed by **Jun Murakami**. Built on **JUCE** with an embedded **WebView2 / WKWebView** frontend, and a WebAssembly build of the same DSP for the browser demo.
