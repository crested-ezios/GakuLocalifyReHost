**English** | [简体中文](README.zh-CN.md) | [日本語](README.ja.md)

# GakuLocalifyReHost

Standard `GakuLoader` (`ABI v1`) host plugin that runs [crested-ezios/gkms-localify-dmm-RE](https://github.com/crested-ezios/gkms-localify-dmm-RE) (`.NET 6` managed runtime + `Gkms.NativeOverlay.dll`) inside `GakuLoader`.

## Features
- Boots `gakumas-local/re/Gkms.Runtime.dll` via `hostfxr` on the Unity main thread (`onTick`) with clean teardown on `shutdown`.
- Shims RE's `Startup` hook API (`CreateHook` / `EnableHook` / `DisableHook`) onto `gakuloader.hooks`.
- Uses `gakuloader.shared-hooks` when available:
  - Chains `Gkms.NativeOverlay.dll` (`Ctrl+U` ImGui overlay) at `GAKU_SHARED_SWAPCHAIN_OVERLAY_TAIL` so `ScreenshotManager`, `GakuVRify`, and `GakuAutoTools` capture clean pre-overlay frames without MinHook collisions.
  - Bridges `UnityLogForwarder` (`DebugLogHandler::Internal_Log`) through GakuLoader's `DiagnosticBoundary` observer without touching Unity's official diagnostic sink.
  - Suppresses GakuLoader hotkeys when the RE overlay owns keyboard input.
- Implements `onDesktopUi` (`GakuLoader` native `F1` ImGui panel) showing RE runtime status, named-pipe connection, installed RE plugin list with `profile.json` + `reload-profile` toggling, and an **“打开 RE 面板 (Ctrl+U)”** (`open-panel`) button.

## Build

Requires:
- Visual Studio 2022/2026 C++ x64 build tools + Windows 10/11 SDK
- .NET SDK with `Microsoft.NETCore.App.Host.win-x64` (`libnethost.lib` / `hostfxr.h`)
- A local checkout of `GakuLoader-API` (`..\GakuLoader-API\include`, auto-detected when present or via `-GakuLoaderApiRoot` / `$env:GAKU_LOADER_API_ROOT`) placed ahead of `GakuLoader`'s `include/`
- A local checkout of `GakuLoader` (`..\GakuLoader\dev` or `..\GakuLoader\main`, or via `-GakuLoaderRoot` / `$env:GAKU_LOADER_ROOT`) for `deps/imgui` and `deps/nlohmann`

```powershell
pwsh -File build.ps1 -Configuration Release
# Or specify GakuLoader-API / GakuLoader paths explicitly:
pwsh -File build.ps1 -Configuration Release `
  -GakuLoaderApiRoot "D:\Database\Gakumas Develop\git-work\GakuLoader-API" `
  -GakuLoaderRoot "D:\Database\Gakumas Develop\git-work\GakuLoader\dev"
```

Outputs `build\Release\GakuLocalifyReHost.dll`. Place it into `<GameRoot>\GakuLoader\plugins\` and stage the forked `gkms-localify-dmm-RE` files (`Gkms.Runtime.*`, `Gkms.Host.dll`, `Gkms.Sdk.dll`, `ImGui.NET.dll`, `Gkms.NativeOverlay.dll`, `runtimes/`) under `<GameRoot>\gakumas-local\re\`.
