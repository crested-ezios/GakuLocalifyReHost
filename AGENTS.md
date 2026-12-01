# GakuLocalifyReHost 工作规约

本仓库位于 `git-work/GakuLocalifyReHost`，采用单分支 `main` 模式维护（`GakuLoader` `ABI v1` 宿主插件 `gkms.re.host`，用于在 `GakuLoader` 内托管运行 `gkms-localify-dmm-RE`）。

## 构建与依赖

- 使用 Windows x64 MSVC（C++20、`/W4` `/WX` `/utf-8`、Release 下 `/MT`）、Windows 10/11 SDK 与 `.NET SDK`（`Microsoft.NETCore.App.Host.win-x64`，提供 `nethost.h`、`hostfxr.h`、`coreclr_delegates.h`、`libnethost.lib`）。
- 依赖外部本地检出（不内置副本）：
  - `GakuLoader-API`（通过 `-GakuLoaderApiRoot` 或 `$env:GAKU_LOADER_API_ROOT` 指定，默认自动探测 `..\GakuLoader-API`；其 `include/` 优先级高于 `GakuLoader` 的 `include/`）。
  - `GakuLoader`（通过 `-GakuLoaderRoot` 或 `$env:GAKU_LOADER_ROOT` 指定，默认自动探测 `..\GakuLoader\dev` 或 `..\GakuLoader\main`，提供 `include/`、`deps/imgui`、`deps/nlohmann`）。
- 构建命令（输出 `build/Release/GakuLocalifyReHost.dll`，`build/` 与 `obj/` 均已 gitignore）：

```powershell
pwsh -File build.ps1 -Configuration Release
# 或显式指定依赖路径：
pwsh -File build.ps1 -Configuration Release `
  -GakuLoaderApiRoot "..\GakuLoader-API" `
  -GakuLoaderRoot "..\GakuLoader\dev"
```

## 托管契约与边界

- **Unity 主线程启动与卸载**：在首个 `onTick` 通过 `hostfxr` 加载 `gakumas-local/re/Gkms.Runtime.dll`（`Gkms.Bridge.Entry, Gkms.Runtime::Initialize`），在 `shutdown` 调用 `Gkms.Bridge.Entry::Shutdown`；保持 `StartupV2` 结构体字段布局（`gameAssembly`、`create`、`enable`、`disable`、`gameDirectory`、`overlayLibrary`）不变。
- **`gakuloader.shared-hooks` 协作边界**：
  - `Gkms.NativeOverlay.dll`（`GkmsOverlaySetHooks` / `GkmsOverlayCapturesInput`）在 `gakuloader.shared-hooks` 可用时接入 `GAKU_SHARED_SWAPCHAIN_OVERLAY_TAIL` 并注册 `registerInputCaptureProbe`，确保截图/VR 插件捕获干净的前置帧且避免热键冲突。
  - `UnityLogForwarder`（`DebugLogHandler::Internal_Log`）在 `gakuloader.hooks` 冲突时通过 `registerLogObserver` 接入诊断边界，不破坏 Unity 官方诊断接收端。
- **F1 原生面板契约**：`onDesktopUi`（`GakuDesktopUiService` + `GakuAppearanceService`）通过 `profile.edit` 协作锁原子更新 `gakumas-local/re/profile.json`，并通过命名管道 `\\.\pipe\gkms-localify-<pid>` 与 RE 交互（`status` / `open-panel` / `reload-profile`）。

## 脚本与安全约束

- 所有 `.ps1` 脚本（包括 `build.ps1`）必须保持纯 ASCII 编码，确保兼容 Windows PowerShell 5.1。
- 未经当前任务明确授权，严禁执行 `git push` 或修改远端仓库。
- **实机部署与验收边界**：当具备自动化实机验收条件（如已知游戏目录 `<GameRoot>\GakuLoader\plugins\` 与 `GakuAutoTools`）时，可先备份现有目标文件至 `backup/{timestamp}/`（勿提交入 Git），再部署至游戏目录自行实机验收；不稳定新功能探索验收后默认还原环境，已知问题修复可默认留在游戏目录；无自动化条件时仍不得擅自部署或控制游戏（包括启动/终止/附加游戏进程）。
- **检查点提交边界**：`feat/<name>` 与 `fix/<name>` 完成一轮修改后自动本地提交保持工作区干净；涉及运行时逻辑的改动若未经过实机验收则保留在工作区。
- **上游协同边界**：与上游 `gkms-localify-dmm-RE` / Localify RE 同步时按需对齐；提交 PR 时默认不带入 `AGENTS.md` 等本地代理规约文档。
