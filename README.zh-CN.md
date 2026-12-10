[English](README.md) | **简体中文** | [日本語](README.ja.md)

# GakuLocalifyReHost

标准的 `GakuLoader`（`ABI v1`）宿主插件，用于在 `GakuLoader` 内部运行 [crested-ezios/gkms-localify-dmm-RE](https://github.com/crested-ezios/gkms-localify-dmm-RE)（`.NET 6` 托管运行时 + `Gkms.NativeOverlay.dll`）。

## 核心特性
- 通过 `hostfxr` 在 Unity 主线程（`onTick`）上引导加载 `gakumas-local/re/Gkms.Runtime.dll`，并在 `shutdown` 时执行干净卸载。
- 将 RE 的 `Startup` Hook API（`CreateHook` / `EnableHook` / `DisableHook`）垫片映射至 `gakuloader.hooks`。
- 在 `gakuloader.shared-hooks` 可用时：
  - 将 `Gkms.NativeOverlay.dll`（`Ctrl+U` ImGui 叠加层）挂载到 `GAKU_SHARED_SWAPCHAIN_OVERLAY_TAIL`，使 `ScreenshotManager`、`GakuVRify` 与 `GakuAutoTools` 能够捕获干净的叠加层前帧，避免 MinHook 冲突。
  - 通过 GakuLoader 的 `DiagnosticBoundary` 观察者桥接 `UnityLogForwarder`（`DebugLogHandler::Internal_Log`），不修改 Unity 官方诊断接收器。
  - 当 RE 叠加层占有键盘输入时，抑制 GakuLoader 快捷键响应。
- 实现 `onDesktopUi`（`GakuLoader` 原生 `F1` ImGui 面板），显示 RE 运行时状态、命名管道连接状态、已安装的 RE 插件列表（支持 `profile.json` + `reload-profile` 切换），以及 **“打开 RE 面板 (Ctrl+U)”**（`open-panel`）按钮。

## 源码构建

构建依赖：
- Visual Studio 2022/2026 C++ x64 生成工具 + Windows 10/11 SDK
- 包含 `Microsoft.NETCore.App.Host.win-x64`（`libnethost.lib` / `hostfxr.h`）的 .NET SDK
- 本地的 `GakuLoader-API` 检出目录（`..\GakuLoader-API\include`，存在时自动检测，或通过 `-GakuLoaderApiRoot` / `$env:GAKU_LOADER_API_ROOT` 指定），且优先级高于 `GakuLoader` 自带的 `include/`
- 本地的 `GakuLoader` 检出目录（`..\GakuLoader\dev` 或 `..\GakuLoader\main`，也可通过 `-GakuLoaderRoot` / `$env:GAKU_LOADER_ROOT` 指定），用于获取 `deps/imgui` 与 `deps/nlohmann`

```powershell
pwsh -File build.ps1 -Configuration Release
# 或显式指定 GakuLoader-API / GakuLoader 路径：
pwsh -File build.ps1 -Configuration Release `
  -GakuLoaderApiRoot "D:\Database\Gakumas Develop\git-work\GakuLoader-API" `
  -GakuLoaderRoot "D:\Database\Gakumas Develop\git-work\GakuLoader\dev"
```

构建产物输出为 `build\Release\GakuLocalifyReHost.dll`。将其放入 `<GameRoot>\GakuLoader\plugins\`，并将分叉后的 `gkms-localify-dmm-RE` 文件（`Gkms.Runtime.*`、`Gkms.Host.dll`、`Gkms.Sdk.dll`、`ImGui.NET.dll`、`Gkms.NativeOverlay.dll`、`runtimes/`）部署到 `<GameRoot>\gakumas-local\re\` 目录下。
