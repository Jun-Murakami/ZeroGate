必ず日本語で回答すること。

## ZeroGate 開発用 ルール（AGENTS）

この文書は JUCE + WebView（Vite/React/MUI）構成で「ゼロレイテンシー・ゲート／エキスパンダー／ダッカー」を実装するための合意ルールです。開発時の意思決定や PR レビューの基準として用います。土台は ZeroComp で、見た目・操作・ブリッジは ZeroComp に揃えます。

### 目的とスコープ

- **目的**: ルックアヘッド無しでフィードフォワード検出するゲート／エキスパンダー／ダッカー。放送／配信／ライブの音声処理を最優先（ゼロレイテンシー）、副次的にミックス用途にも対応。
- **対象フォーマット**: VST3 / AU / AAX / CLAP / Standalone（Windows / macOS）+ VST3 / LV2 / CLAP / Standalone（Linux）
- **機能要件**:
  - Mode（Gate / Duck の 2 択。Duck はカーブの左右反転）
  - Threshold フェーダー（-80..0 dB、下端は OFF）
  - Ratio フェーダー（1:1..∞:1、log skew）。ゲートとエキスパンダーは切り替えず、Ratio で連続的に変わる
  - Range / Hysteresis / Knee、Attack / Hold / Release
  - 検出フィルタ（HPF / LPF、6..24 dB/oct）と Listen（検出信号の試聴）。サイドチェイン ON のときだけ表示し、効く
  - Output Gain フェーダー（-24..+24 dB）
  - Ratio グラフ（Input→Output 静的カーブの可視化、検出レベルと実際のリダクションの動作点をドット表示）
  - Input / GR / Output メーター（Peak / RMS / Momentary LKFS 切替）

### アーキテクチャ

- **C++/JUCE**:
  - `PluginProcessor` が APVTS を保持、`processBlock` で DSP チェーンを実行
  - `zg::dsp::Gate` — ゲート／ダッカー本体。`zg::dsp::DetectorFilter` — 検出フィルタ
    - この 2 つは **JUCE に依存しない**。プラグインと Web デモ（WASM）が同じソースをそのままコンパイルするので、JUCE の型や関数を持ち込まない
  - メーター値は `std::atomic<float>` で audio → UI に受け渡し。GR メーターは減衰させず、最後のブロックの値を出す
- **WebUI**:
  - APVTS とは `useJuceParam.ts` 経由で `useSyncExternalStore` 購読（tearing-free）
  - フェーダーは `ParameterFader`（縦）と `HorizontalParameter`（横）に一本化
  - `RatioGraph` が静的カーブを canvas 描画。式は `Gate.cpp` と同じ（片方を変えたら両方直す）
    - キャンバス 2 枚（graph / dot）を重ね、graph はサイズとパラメータが変わったときだけ、動作点のドットは検出レベルかリダクションが変わったフレームだけ描き直す
    - ドットは x = 検出レベルで、必ず線の上に置く（開いている間は 1:1 の線、下げている間はカーブ）。実際の GR は、近いほうの線を選ぶのにだけ使う。y = 検出レベル − GR にすると、Attack / Hold / Release の間や開いた瞬間に、線の無い所へ飛ぶ。JmRemote の `web/src/products/zerogate` も同じ
  - Threshold フェーダー・レベルメーター・GR メーター・波形・グラフは、すべて 0..-80 dB の線形で、同じ高さが同じ dB になる
  - メーターは `meterUpdate` イベントを購読して canvas 描画
    - メーターの値とピークホールドは React の state にせず `store/meterStore.ts` に置く（App が state で持つと `meterUpdate` のたびに App 全体が再レンダする）。バー（`VUMeter`）とカーブのドットはストアを購読して rAF で直接描き、ホールドの数値（`MeterHoldText`）は表示する文字列が変わったときだけ再レンダする
  - `WaveformView` はキャンバス 4 枚（base / wave / labels / line）を重ね、slice が届いたフレームは wave だけ描き直す（無音のまま変わらなければ描き直さない）。処理後（ピーク − GR）をシアンのグラデーション、処理が掛かった所だけ処理前をその背景にグレー、GR を塗らずにオレンジの線（Threshold の線を起点に下へ）で描く。ZeroComp とは描き方が違う
  - キャンバスのサイズは変わったときだけ設定し直し（同じ値でも代入するとバッキングストアの作り直しになる）、解像度は最大 2 倍（`components/hiDpiCanvas.ts`）
  - 連続値のパラメータと MODE / SC_LISTEN は `App` で購読しない（`RatioGraph`・`ModeSelector`・`ListenButton`・`WaveformView`・各フェーダー / スライダーがそれぞれ購読する）。`App` が購読するとフェーダーを動かすたびに `App` 全体が再レンダする

### 静的カーブ

しきい値からの距離を d（Gate は T − x、Duck は x − T）、K = Knee、R = Ratio とすると:
- `d <= 0`：GR = 0（スルー）
- `0 < d < K`：GR = (R − 1) × d² / (2K)
- `d >= K`：GR = (R − 1) × (d − K/2)

最後に Range で頭打ち。ニーはしきい値の片側（下げる側）だけに置く。しきい値で開いた瞬間に、もう少し下げる分が残っていると、開いた音が原音にならないため。

### 開閉と時定数

- 検出レベルは直近 10 ms の最大ピーク（低い音の 0 交差を無音と間違えないため）。Threshold で ON、Threshold − Hysteresis を Hold の間下回ると OFF。Hold は最後に届いたサンプルから数えるので、10 ms 未満の Hold は 10 ms 相当になる
- Gate: ON の間は GR = 0、OFF の間は静的カーブ
- Duck: ON の間は、ON になってからの最大レベルで静的カーブを引く（言葉の合間に量が揺れないように）、OFF の間は GR = 0
- 音量を下げる向きは dB、戻す向きはリニアゲインで平滑化（どちらも 63% の時間）。Gate は Attack = 開く / Release = 閉じる、Duck は Attack = 下げる / Release = 戻す
- 平滑化の状態は double。float だと、長い時定数で 1 サンプルぶんの動きが丸めで消え、目標の手前で止まる
- 開き切ったらゲインはちょうど 1（原音とビット一致）
- 再生の始まりは「ずっと無音だった」状態（Gate は閉、Duck は下げなし）。書き出し（`isNonRealtime()`）はいつもこれで始める
- 鳴らした後に `prepareToPlay` からやり直したときは、素通しから始める（`Gate::continueFromDry()`）。電源ボタンのバイパスでプラグインを止める DAW（Logic、GarageBand、Cubase、FL Studio）で、解除した直後に音がへこまないように。10 ms の窓が埋まるまで待ち、Threshold に届けば開いたまま、届かなければ Release で閉じる

### サイドチェインと Listen

- 検出フィルタと Listen は SIDECHAIN が ON のときだけ UI に出し、DSP でも ON のときだけ効かせる（隠れた設定が音に効かないように）。値は OFF の間も残る
- Listen 中に SIDECHAIN を OFF にしたら、フェードアウトが終わるまでサイドチェインの検出を続ける（クリック防止）
- Web デモには外部入力が無いので、再生している音そのものをサイドチェインとみなす
- SIDECHAIN が ON でもホストがバスを出していないときは何も下げない。バスがあって無音のときは無音として判定する（Gate は閉じる）
- Listen は検出信号（フィルタ後）を 10 ms のクロスフェードで出力に切り替える。Output Gain の前。バイパス中は入力がそのまま出る
- `SC_LISTEN` はセッションに保存しない（開き直したときに検出音が出続けるのを防ぐ）

### オーディオスレッド原則

- `processBlock` 内でのメモリ確保・ロック・ファイル I/O は禁止
- メーター蓄積は `compare_exchange_weak` で区間最大を保持し、UI タイマーで `exchange(0)` して取り出し
- パラメータの読み取りは `getRawParameterValue(...)->load()` を使用し、`AudioProcessorValueTreeState::Listener` は使わない（UI スレッドからのコールバック発生を避ける）

### UI/UX 原則

- ダークテーマ前提。MUI v9、`@fontsource/jost` をデフォルトフォントに使用
- メーターは HiDPI 対応 canvas で描画
- 縦フェーダーは `ParameterFader` に一本化（linear / log skew 両対応）
  - @juce-framework/webview は lambda 形式 skew を認識できないので、log 変換は UI 側で `valueToNorm` / `normToValue` を使って行う
- 横スライダーは `HorizontalParameter` を使用
- 数値入力欄は `block-host-shortcuts` クラスでキーイベントの DAW 転送を抑制
- 既定値は下のパラメータ一覧のとおり。新規インスタンスは Threshold が OFF なので、下端から上げるまで音に触れない

### ブリッジ / メッセージ設計

- JS → C++（コマンド系、`callNative` 経由）:
  - `system_action("ready")` — 初期化完了通知
  - `system_action("forward_key_event", payload)` — キー転送
  - `open_url(url)` — 外部 URL の起動
  - `window_action("resizeTo", w, h)` — Standalone 用リサイズ
- C++ → JS（イベント系、30Hz スロットル）:
  - `meterUpdate`: `{ input: {...}, output: {...}, grDb, detectorDb, meteringMode }`
    - mode 0 (Peak): `truePeakLeft / truePeakRight`
    - mode 1 (RMS): `rmsLeft / rmsRight`
    - mode 2 (Momentary): `momentary`（LKFS）

### パラメータ一覧（APVTS）

- `MODE`:          choice [Gate, Duck], 既定 Gate
- `THRESHOLD`:     float, -80..0 dB, 既定 -80（= OFF）
- `RATIO`:         float, 1..100, log skew, 既定 4.0（100 は ∞ と表示）
- `RANGE_DB`:      float, -80..0 dB, 既定 -40
- `HYSTERESIS_DB`: float, 0..24 dB, 既定 6.0
- `KNEE_DB`:       float, 0..24 dB, 既定 6.0
- `ATTACK_MS`:     float, 0.01..500 ms, log skew, 既定 1.0
- `HOLD_MS`:       float, 1..2000 ms, log skew, 既定 50.0
- `RELEASE_MS`:    float, 1..4000 ms, log skew, 既定 100.0
- `OUTPUT_GAIN`:   float, -24..+24 dB, 既定 0
- `SIDECHAIN`:     bool, 既定 false
- `SC_HPF_HZ` / `SC_LPF_HZ`: float, 10..24000 Hz, log skew, 既定 10 / 24000（端 = OFF）
- `SC_HPF_SLOPE` / `SC_LPF_SLOPE`: choice [6, 12, 18, 24], 既定 12
- `SC_LISTEN`:     bool, 既定 false。セッションに保存しない
- `METERING_MODE`: choice [Peak, RMS, Momentary], 既定 Peak
- `DISPLAY_MODE`:  choice [Metering, Waveform], 既定 Waveform（ZeroComp は Metering）
- `BYPASS`: bool, 既定 false。DAW のバイパスも同じパラメータ（`getBypassParameter`。LV2 だけは nullptr）。処理は続けたまま、`util/BypassSwitch.h` が 10ms のクロスフェードで入力の音に切り替える。GR の表示は 0

### React 設計方針

- 外部ストア購読は `useSyncExternalStore`（`hooks/useJuceParam.ts`）。tearing-free で StrictMode 安全
- `useEffect` は最小限。JUCE の `valueChangedEvent` から呼び出すコールバックでは Latest Ref Pattern を使う
- Latest Ref Pattern: `const xRef = useRef(x); xRef.current = x;` を render 中に実行

### コーディング規約（C++）

- 明示的な型、早期 return、2 段以上の深いネスト回避
- 例外は原則不使用。戻り値でエラー伝搬
- コメントは「なぜ」を中心に要点のみ
- 新規 DSP クラスは `plugin/src/dsp/` 配下、`namespace zg::dsp` で統一

### コーディング規約（Web）

- TypeScript 必須。any 型は禁止
- ESLint + Prettier。コンポーネントは疎結合・小さく
- MUI テーマはダーク優先

### ビルド

- テスト: 各形式のビルド前にユニットテスト（`tests/`）が自動で走る。書き方と DAW での確認手順は [AGENTS.md](./AGENTS.md) の「テスト」を参照
- Dev: WebView は `http://127.0.0.1:5173`（Vite dev server）
- Prod: `webui build` を zip 化 → `juce_add_binary_data` で埋め込み
- AAX SDK は `aax-sdk/` 配下に配置された場合のみ自動的に有効化
- Windows 配布ビルド: `powershell -File build_windows.ps1 -Configuration Release`
  - 成果物: `releases/<VERSION>/ZeroGate_<VERSION>_Windows_VST3_AAX_CLAP_Standalone.zip` と `ZeroGate_<VERSION>_Windows_Setup.exe`（Inno Setup 6 必須）
  - AAX 署名は `.env` に PACE 情報がある場合のみ自動実行
- Linux 配布ビルド: `bash build_linux.sh`（WSL2 Ubuntu 24.04 で動作確認）
  - 成果物: `releases/<VERSION>/ZeroGate_<VERSION>_Linux_VST3_LV2_CLAP_Standalone.zip`。VST3 / LV2 / CLAP / Standalone を同梱
  - 自動インストール先: `~/.vst3/ZeroGate.vst3`, `~/.lv2/ZeroGate.lv2`, `~/.clap/ZeroGate.clap`（VST3 / LV2 は JUCE の `COPY_PLUGIN_AFTER_BUILD`、CLAP は `build_linux.sh` 側で明示コピー）
  - LV2 は **Linux ビルドでのみ** 有効化（`if(UNIX AND NOT APPLE)` で条件分岐）。CLAP は Windows / macOS / Linux のすべてでビルドして配布する
  - LV2URI: `https://junmurakami.com/apps/zerogate`（`plugin/CMakeLists.txt` の `juce_add_plugin` 内）。LV2 規約上 stable な URI 必須なのでバージョンを跨いで変更しない
  - CLAP: `clap-juce-extensions` を submodule として取り込み、`clap_juce_extensions_plugin(... CLAP_ID "com.junmurakami.zerogate" CLAP_FEATURES audio-effect gate expander)` を呼ぶ
  - 必要 apt パッケージ: `build-essential pkg-config cmake ninja-build git libasound2-dev libjack-jackd2-dev libcurl4-openssl-dev libfreetype-dev libfontconfig1-dev libx11-dev libxcomposite-dev libxcursor-dev libxext-dev libxinerama-dev libxrandr-dev libxrender-dev libxi-dev libwebkit2gtk-4.1-dev libglu1-mesa-dev mesa-common-dev libgtk-3-dev`

#### WASM ビルド（Web デモ用 DSP）

`wasm/src/wasm_exports.cpp` を Emscripten でビルドし、`webui/public-web/wasm/zerogate_dsp.wasm` に配置して Vite から配信する。

- 前提: emsdk が `D:/Synching/code/JUCE/emsdk` に checkout 済み。未 activate なら一度だけ以下を実行:
  ```powershell
  cd D:\Synching\code\JUCE\emsdk
  python emsdk.py install latest   # 未インストールの場合のみ
  python emsdk.py activate 5.0.4   # or latest
  ```
- `wasm/build.sh` は Unix bash 用（`emmake make` 前提）。**Windows では使わない**。
  Git Bash の `which` が `emcc.bat` を解決できない + 既存 CMake キャッシュは Ninja 前提、
  というハマりどころがあるので、Windows は PowerShell から直接 emcc を叩く:
  ```powershell
  & 'D:\Synching\code\JUCE\emsdk\emsdk_env.ps1'
  cd D:\Synching\code\JUCE\ZeroGate\wasm
  # 旧 emsdk パスで configure された古い build/ が残っているとサニティチェック失敗するので毎回消す
  Remove-Item -Recurse -Force build -ErrorAction SilentlyContinue
  New-Item -ItemType Directory build | Out-Null
  cd build
  emcmake cmake .. -G Ninja -DCMAKE_BUILD_TYPE=Release
  cmake --build .
  # WebUI 配信先にコピー（build.sh と同じ挙動）
  Copy-Item -Force dist\zerogate_dsp.wasm ..\dist\
  Copy-Item -Force dist\zerogate_dsp.wasm ..\..\webui\public-web\wasm\
  ```
- macOS / Linux は `wasm/build.sh` をそのまま使える（`source /path/to/emsdk_env.sh` 後に `./wasm/build.sh`）。
- 出力サイズは Release -O3 で ~30KB。`STANDALONE_WASM=1` + `ALLOW_MEMORY_GROWTH=1`。エクスポート関数一覧は `wasm/CMakeLists.txt` の `EXPORTED_FUNCTIONS` を参照。
- `Gate` と `DetectorFilter` は `plugin/src/dsp/` のソースをそのままビルドする。`wasm/src/` にあるのは再生・メーター・Listen などの周りの処理だけ。
- **DSP に変更を入れたら必ず WASM も再ビルドして `webui/public-web/wasm/` 配下を更新する**。WASM を更新せず `webui build` すると Web デモだけ旧ロジックのままになる。

### JUCE パッチ機構（Linux WebView 修正）

- `patches/juce-webview-linux-{utf8,ldpath,soname,childlog,focus}.patch` を `cmake/ApplyJucePatch.cmake` が configure 時に冪等適用する（`git apply --reverse --check` で適用済みを判定し、未適用のみ apply）。**適用失敗・パッチ欠落は FATAL**（かつて WARNING で握りつぶし、パッチ無しバイナリを黙って出荷する事故があった）。失敗時は **touched files を `git checkout HEAD --` で pristine 化して全パッチを再適用する自動リカバリ**を持つ（旧版が焼き込まれた stale ツリーを回復）。
  - utf8: 非ASCII文字化け修正（＋LV2 HiDPI） / ldpath: WebView 子プロセスの `LD_LIBRARY_PATH` サニタイズ＋`GDK_BACKEND=x11` 固定 / soname: `dlopen` をバージョン付き SONAME（`.so.0` 等）へフォールバック / childlog: 子プロセスの stdout/stderr をログへ dup2 / focus: 開いた直後から WebView にキーボードフォーカスを渡す（無いと最初のクリックまでキーが捨てられる）。**この順序でのみ適用可**（childlog は soname が追加した行を文脈に含む）。
  - **JUCE 9 用のパッチは `patches/juce-9/`**（マスターも `../JuceMasterPatches/juce-9/`）。`patches/` 直下は JUCE 8 用で、どちらを使うかは `JUCE/CMakeLists.txt` の版番号で自動で決まる。JUCE 9 では soname が不要になり、LV2 の 2 つ（`juce-lv2-linux-scale`: ホストの表示倍率、`juce-lv2-linux-embedded-size`: Ardour で窓を広げられない問題）が加わる
- **JUCE の C/C++ ソースは CRLF**（`git show HEAD:*.cpp` の生バイトが `\r\n`。autocrlf 副作用ではなくリポジトリの blob 自体）。よってパッチも **CRLF 必須**。`.gitattributes` の `patches/**/*.patch text eol=crlf` で、コミットしたマシンの改行設定に依存せず**チェックアウト時に必ず CRLF を実体化**する（`-text` はバイト保全なので、どこかのマシンで LF 保存されると劣化し configure が FATAL する）。
- **マスター同期**: パッチの唯一の置き場は、このリポジトリの隣にクローンした `../JuceMasterPatches`（GitHub の `Jun-Murakami/JuceMasterPatches`）。あれば、configure 時にローカル `patches/` へ**生ファイルコピーで上書き同期**される（`configure_file COPYONLY`＝gitattributes を貫通）。**パッチの追加・編集は `../JuceMasterPatches` で行い、そこでコミットする**。同期されたローカル `patches/` も一緒にコミットする（隣にクローンが無いマシンと Docker の container は、こちらを使う）。**ローカルだけを直すと、次の configure で黙って旧版へ戻る**。`JuceMasterPatches` は `.gitattributes` の `*.patch -text` で改行を固定している（JUCE 用は CRLF）ので、外さないこと。
- 姉妹7リポ（MixCompare / TinyVU / ZeroComp / ZeroEQ / ZeroGate / ZeroLimit / TestTone）で同一機構。JUCE submodule commit が揃っていればパッチは共有可。

### バージョン管理

- `VERSION` ファイルで一元管理。CMake と `build_windows.ps1` がここから読む
- `webui/package.json` の `version` も手動で同期する
- コミットは**ユーザが明示的に指示しない限り行わない**

### デフォルト挙動メモ

- 新規インスタンスは Threshold OFF（-80）で立ち上がり、音に触れない。Threshold を上げると掛かり始める
- プラグインウィンドウ最小 540 × 400、初期 720 × 500（`PluginEditor.h` / `PluginEditor.cpp` と `App.tsx` の値を揃える）
