[English](README.md) | [简体中文](README.zh-CN.md) | **日本語**

# GakuLocalifyReHost

`GakuLoader` 内で [crested-ezios/gkms-localify-dmm-RE](https://github.com/crested-ezios/gkms-localify-dmm-RE)（`.NET 6` マネージドランタイム + `Gkms.NativeOverlay.dll`）を動作させる、標準 `GakuLoader`（`ABI v1`）ホストプラグインです。

## 主な機能
- Unity メインスレッド（`onTick`）上で `hostfxr` を通じて `gakumas-local/re/Gkms.Runtime.dll` を起動し、`shutdown` 時にクリーンな終了処理を実行します。
- RE の `Startup` フック API（`CreateHook` / `EnableHook` / `DisableHook`）を `gakuloader.hooks` へシム接続します。
- `gakuloader.shared-hooks` が利用可能な場合：
  - `Gkms.NativeOverlay.dll`（`Ctrl+U` ImGui オーバーレイ）を `GAKU_SHARED_SWAPCHAIN_OVERLAY_TAIL` にチェイン接続することで、`ScreenshotManager`、`GakuVRify`、`GakuAutoTools` が MinHook 競合を起こさずにオーバーレイ描画前のクリーンなフレームを取得できます。
  - Unity 公式の診断シンクには触れず、GakuLoader の `DiagnosticBoundary` オブザーバー経由で `UnityLogForwarder`（`DebugLogHandler::Internal_Log`）をブリッジします。
  - RE オーバーレイがキーボード入力を占有している間、GakuLoader のホットキーを抑止します。
- `onDesktopUi`（`GakuLoader` ネイティブ `F1` ImGui パネル）を実装し、RE ランタイム状態、名前付きパイプ接続、インストール済み RE プラグイン一覧（`profile.json` + `reload-profile` 切り替え対応）、および **“打开 RE 面板 (Ctrl+U)”**（`open-panel`）ボタンを表示します。

## ビルド方法

必要環境：
- Visual Studio 2022/2026 C++ x64 ビルドツール + Windows 10/11 SDK
- `Microsoft.NETCore.App.Host.win-x64`（`libnethost.lib` / `hostfxr.h`）を含む .NET SDK
- ローカルの `GakuLoader-API` チェックアウト（`..\GakuLoader-API\include`、存在する場合は自動検出、または `-GakuLoaderApiRoot` / `$env:GAKU_LOADER_API_ROOT` で指定）。`GakuLoader` 側の `include/` より優先して配置されます
- `deps/imgui` および `deps/nlohmann` 参照用のローカル `GakuLoader` チェックアウト（`..\GakuLoader\dev` または `..\GakuLoader\main`、あるいは `-GakuLoaderRoot` / `$env:GAKU_LOADER_ROOT` で指定）

```powershell
pwsh -File build.ps1 -Configuration Release
# または GakuLoader-API / GakuLoader のパスを明示的に指定：
pwsh -File build.ps1 -Configuration Release `
  -GakuLoaderApiRoot "D:\Database\Gakumas Develop\git-work\GakuLoader-API" `
  -GakuLoaderRoot "D:\Database\Gakumas Develop\git-work\GakuLoader\dev"
```

成果物は `build\Release\GakuLocalifyReHost.dll` に出力されます。これを `<GameRoot>\GakuLoader\plugins\` に配置し、フォーク版 `gkms-localify-dmm-RE` のファイル群（`Gkms.Runtime.*`、`Gkms.Host.dll`、`Gkms.Sdk.dll`、`ImGui.NET.dll`、`Gkms.NativeOverlay.dll`、`runtimes/`）を `<GameRoot>\gakumas-local\re\` 配下に配置してください。
