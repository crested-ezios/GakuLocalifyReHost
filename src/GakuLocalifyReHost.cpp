// SPDX-License-Identifier: MIT
// GakuLocalifyReHost: Standard GakuLoader plugin hosting gkms-localify-dmm-RE managed runtime.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define NETHOST_USE_AS_STATIC
#include <windows.h>
#include <nethost.h>
#include <hostfxr.h>
#include <coreclr_delegates.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <mutex>
#include <string>
#include <unordered_map>

#include "GakuPlugin.h"
#include "GakuPluginMetadata.h"
#include "GakuLanguage.h"
#include "GakuSharedHooks.h"
#include "ReAutoToolsAdapter.hpp"
#include "ReDesktopPanel.hpp"
#include "ReHookBridge.hpp"

namespace {

constexpr const char* kHostVersion = "0.2.0";

GakuHostApi g_host{};
GakuLogService g_log{};
GakuRuntimeService g_runtime{};
GakuHookService g_hooks{};
GakuMainThreadService g_mainThread{};
GakuSharedHooksV1 g_sharedHooks{};
bool g_hasSharedHooks = false;
GakuDesktopUiService g_desktopUi{};
bool g_hasDesktopUi = false;
GakuAppearanceService g_appearance{};
bool g_hasAppearance = false;
GakuLanguageServiceV1 g_language{};
bool g_hasLanguage = false;
GakuLocalifyReHost::ReDesktopWorker g_desktopWorker;
GakuLocalifyReHost::ReAutoToolsAdapter g_autoTools;
GakuLocalifyReHost::ReHookBridge g_hookBridge;

enum class ShimKind { Normal, DiagnosticObserver, OverlaySwapChain, ActorEntry, CameraProxy, CameraRedirect };

struct ShimmedHook {
    ShimKind kind{ShimKind::Normal};
    void* target{nullptr};
    void* detour{nullptr};
    void* original{nullptr};
    bool enabled{false};
    GakuLocalifyReHost::CameraHookRole cameraRole{GakuLocalifyReHost::CameraHookRole::None};
};

std::mutex g_shimMutex;
std::unordered_map<void*, ShimmedHook> g_shimmedHooks;
void* g_diagnosticLogTarget = nullptr;

using OverlaySetHooksFn = void(__cdecl*)(void*, void*, void*);
using OverlayCapturesInputFn = int(__cdecl*)();
using ReEntryFn = int(CORECLR_DELEGATE_CALLTYPE*)(void*, int);
using Il2CppLogDetourFn = void(*)(int32_t, int32_t, void*, void*, void*);

HMODULE g_overlayModule = nullptr;
OverlayCapturesInputFn g_overlayCapturesInput = nullptr;
ReEntryFn g_reShutdown = nullptr;
std::atomic_bool g_bootAttempted{false};
int g_reInitStatus = -999;

void Log(GakuLogLevel level, const char* msg) {
    if (g_log.write && msg) g_log.write(g_log.context, level, msg);
}

void LogFormatted(GakuLogLevel level, const char* fmt, ...) {
    char buf[1024]{};
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    Log(level, buf);
}

void DiagnosticLogObserverCallback(
    void* userData, int32_t logType, int32_t logOption,
    void* il2cppMessage, void* il2cppContext, void* methodInfo) {
    if (!userData) return;
    reinterpret_cast<Il2CppLogDetourFn>(userData)(
        logType, logOption, il2cppMessage, il2cppContext, methodInfo);
}

uint32_t OverlayInputCaptureProbe(void*) {
    if (!g_overlayCapturesInput) return 0u;
    return g_overlayCapturesInput() != 0 ? 1u : 0u;
}

int __cdecl ShimCreateHook(void* target, void* detour, void** original) {
    if (!target || !detour || !original) return 1;
    g_hookBridge.EnsureIl2CppResolved();
    std::lock_guard<std::mutex> lock(g_shimMutex);
    if (g_shimmedHooks.count(target)) return 4; // MH_ERROR_ALREADY_CREATED

    if (g_hookBridge.HasActorEntry() && g_hookBridge.IsLateUpdateTarget(target)) {
        void* stub = g_hookBridge.GetLateUpdateStub();
        *original = stub;
        g_hookBridge.CreateLateUpdateRedirect(detour);
        g_shimmedHooks.emplace(target, ShimmedHook{ShimKind::ActorEntry, target, detour, stub, false});
        return 0; // MH_OK
    }

    const auto cameraRole = g_hookBridge.ClassifyCameraTarget(target);
    if (cameraRole != GakuLocalifyReHost::CameraHookRole::None &&
        GakuLocalifyReHost::ReHookBridge::RolePrefersProxyFirst(cameraRole)) {
        void* proxyDetour = g_hookBridge.GetProxyDetourForRole(cameraRole);
        void* orig = nullptr;
        const GakuStatus st = proxyDetour
            ? g_hooks.acquire(g_hooks.context, target, proxyDetour, &orig)
            : GAKU_E_UNAVAILABLE;
        if (st == GAKU_OK) {
            *original = orig;
            g_hookBridge.CreateCameraProxy(cameraRole, detour, orig);
            g_shimmedHooks.emplace(target, ShimmedHook{ShimKind::CameraProxy, target, detour, orig, false, cameraRole});
            return 0; // MH_OK
        }
        if (st == GAKU_E_CONFLICT && g_hookBridge.EnsureCameraCoordinatorConnected()) {
            void* stub = g_hookBridge.GetStubForRole(cameraRole);
            *original = stub;
            g_hookBridge.CreateCameraRedirect(cameraRole, detour, target);
            g_shimmedHooks.emplace(target, ShimmedHook{ShimKind::CameraRedirect, target, detour, stub, false, cameraRole});
            return 0; // MH_OK
        }
        LogFormatted(GAKU_LOG_WARNING, "ShimCreateHook camera proxy/redirect failed target=%p role=%u gaku_status=%d",
            target, static_cast<unsigned>(cameraRole), static_cast<int>(st));
        return st == GAKU_E_CONFLICT ? 4 : 9;
    }

    void* orig = nullptr;
    GakuStatus st = g_hooks.acquire(g_hooks.context, target, detour, &orig);
    if (st == GAKU_OK) {
        *original = orig;
        g_shimmedHooks.emplace(target, ShimmedHook{ShimKind::Normal, target, detour, orig, true});
        return 0; // MH_OK
    }

    if (st == GAKU_E_CONFLICT && cameraRole != GakuLocalifyReHost::CameraHookRole::None &&
        g_hookBridge.EnsureCameraCoordinatorConnected()) {
        void* stub = g_hookBridge.GetStubForRole(cameraRole);
        *original = stub;
        g_hookBridge.CreateCameraRedirect(cameraRole, detour, target);
        g_shimmedHooks.emplace(target, ShimmedHook{ShimKind::CameraRedirect, target, detour, stub, false, cameraRole});
        return 0; // MH_OK
    }

    if (st == GAKU_E_CONFLICT && g_hasSharedHooks && g_sharedHooks.registerLogObserver) {
        void* noopOrig = nullptr;
        const GakuStatus obsStatus = g_sharedHooks.registerLogObserver(
            g_sharedHooks.context, target, &DiagnosticLogObserverCallback, detour, &noopOrig);
        if (obsStatus == GAKU_OK) {
            g_diagnosticLogTarget = target;
            *original = noopOrig;
            g_shimmedHooks.emplace(target,
                ShimmedHook{ShimKind::DiagnosticObserver, target, detour, noopOrig, true});
            Log(GAKU_LOG_INFO, "Attached RE UnityLogForwarder via gakuloader.shared-hooks diagnostic boundary");
            return 0;
        }
    }

    LogFormatted(GAKU_LOG_WARNING, "ShimCreateHook failed target=%p gaku_status=%d", target, static_cast<int>(st));
    return st == GAKU_E_CONFLICT ? 4 : 9;
}

int __cdecl ShimEnableHook(void* target) {
    std::lock_guard<std::mutex> lock(g_shimMutex);
    auto it = g_shimmedHooks.find(target);
    if (it == g_shimmedHooks.end()) return 5; // MH_ERROR_NOT_CREATED
    if (it->second.enabled) return 0;

    if (it->second.kind == ShimKind::ActorEntry) {
        if (!g_hookBridge.EnableLateUpdateRedirect()) return 9;
        it->second.enabled = true;
        return 0;
    }

    if (it->second.kind == ShimKind::CameraProxy) {
        if (!g_hookBridge.EnableCameraProxy(it->second.cameraRole, target)) return 9;
        it->second.enabled = true;
        return 0;
    }

    if (it->second.kind == ShimKind::CameraRedirect) {
        g_hookBridge.EnableCameraRedirect(it->second.cameraRole);
        it->second.enabled = true;
        return 0;
    }

    if (it->second.kind == ShimKind::DiagnosticObserver) {
        if (!g_hasSharedHooks || !g_sharedHooks.registerLogObserver) return 9;
        void* noopOrig = nullptr;
        const GakuStatus st = g_sharedHooks.registerLogObserver(
            g_sharedHooks.context, target, &DiagnosticLogObserverCallback, it->second.detour, &noopOrig);
        if (st != GAKU_OK) return 9;
        it->second.enabled = true;
        return 0;
    }

    void* orig = nullptr;
    const GakuStatus st = it->second.kind == ShimKind::OverlaySwapChain && g_hasSharedHooks && g_sharedHooks.acquireSwapChain
        ? g_sharedHooks.acquireSwapChain(
            g_sharedHooks.context, target, it->second.detour, &orig, GAKU_SHARED_SWAPCHAIN_OVERLAY_TAIL)
        : g_hooks.acquire(g_hooks.context, target, it->second.detour, &orig);
    if (st == GAKU_E_CONFLICT) return 4;
    if (st != GAKU_OK) return 9;
    it->second.enabled = true;
    return 0;
}

int __cdecl ShimDisableHook(void* target) {
    std::lock_guard<std::mutex> lock(g_shimMutex);
    auto it = g_shimmedHooks.find(target);
    if (it == g_shimmedHooks.end()) return 5;
    if (!it->second.enabled) return 7; // MH_ERROR_DISABLED

    if (it->second.kind == ShimKind::ActorEntry) {
        g_hookBridge.DisableLateUpdateRedirect();
        it->second.enabled = false;
        return 0;
    }

    if (it->second.kind == ShimKind::CameraProxy) {
        if (!g_hookBridge.DisableCameraProxy(it->second.cameraRole, target)) return 9;
        it->second.enabled = false;
        return 0;
    }

    if (it->second.kind == ShimKind::CameraRedirect) {
        g_hookBridge.DisableCameraRedirect(it->second.cameraRole);
        it->second.enabled = false;
        return 0;
    }

    if (it->second.kind == ShimKind::DiagnosticObserver) {
        if (g_hasSharedHooks && g_sharedHooks.unregisterLogObserver) {
            g_sharedHooks.unregisterLogObserver(g_sharedHooks.context);
        }
        it->second.enabled = false;
        return 0;
    }

    const GakuStatus st = it->second.kind == ShimKind::OverlaySwapChain && g_hasSharedHooks && g_sharedHooks.releaseSwapChain
        ? g_sharedHooks.releaseSwapChain(g_sharedHooks.context, target)
        : g_hooks.release(g_hooks.context, target);
    if (st != GAKU_OK) return 9;
    it->second.enabled = false;
    return 0;
}

int __cdecl ShimOverlayCreateHook(void* target, void* detour, void** original) {
    if (!target || !detour || !original) return 1;
    std::lock_guard<std::mutex> lock(g_shimMutex);
    if (g_shimmedHooks.count(target)) return 4;

    void* orig = nullptr;
    const GakuStatus st = g_hasSharedHooks && g_sharedHooks.acquireSwapChain
        ? g_sharedHooks.acquireSwapChain(
            g_sharedHooks.context, target, detour, &orig, GAKU_SHARED_SWAPCHAIN_OVERLAY_TAIL)
        : g_hooks.acquire(g_hooks.context, target, detour, &orig);
    if (st != GAKU_OK) {
        LogFormatted(GAKU_LOG_ERROR, "Overlay hook acquire failed target=%p gaku_status=%d", target, static_cast<int>(st));
        return st == GAKU_E_CONFLICT ? 4 : 9;
    }
    *original = orig;
    g_shimmedHooks.emplace(target, ShimmedHook{ShimKind::OverlaySwapChain, target, detour, orig, true});
    return 0;
}

struct StartupV2 {
    void* gameAssembly;
    void* create;
    void* enable;
    void* disable;
    const wchar_t* gameDirectory;
    const wchar_t* overlayLibrary;
};

int BootManagedRe() {
    if (!g_runtime.gameRoot) return -100;
    const std::filesystem::path gameRoot(g_runtime.gameRoot);
    const std::filesystem::path reRoot = gameRoot / L"gakumas-local" / L"re";
    const std::filesystem::path runtimeConfig = reRoot / L"Gkms.Runtime.runtimeconfig.json";
    const std::filesystem::path runtimeDll = reRoot / L"Gkms.Runtime.dll";
    const std::filesystem::path overlayDll = reRoot / L"Gkms.NativeOverlay.dll";

    if (!std::filesystem::exists(runtimeConfig) || !std::filesystem::exists(runtimeDll)) {
        LogFormatted(GAKU_LOG_ERROR, "Missing RE managed files under %ls", reRoot.c_str());
        return -110;
    }

    wchar_t fxrPath[32768]{};
    size_t pathSize = std::size(fxrPath);
    if (get_hostfxr_path(fxrPath, &pathSize, nullptr) != 0) {
        Log(GAKU_LOG_ERROR, "get_hostfxr_path failed (.NET 6 x64 runtime missing?)");
        return -101;
    }
    const HMODULE fxr = LoadLibraryW(fxrPath);
    if (!fxr) return -102;

    const auto init = reinterpret_cast<hostfxr_initialize_for_runtime_config_fn>(
        GetProcAddress(fxr, "hostfxr_initialize_for_runtime_config"));
    const auto getDelegate = reinterpret_cast<hostfxr_get_runtime_delegate_fn>(
        GetProcAddress(fxr, "hostfxr_get_runtime_delegate"));
    const auto close = reinterpret_cast<hostfxr_close_fn>(
        GetProcAddress(fxr, "hostfxr_close"));
    if (!init || !getDelegate || !close) return -103;

    hostfxr_handle ctx = nullptr;
    const int initRc = init(runtimeConfig.c_str(), nullptr, &ctx);
    if (initRc < 0 || !ctx) {
        if (ctx) close(ctx);
        LogFormatted(GAKU_LOG_ERROR, "hostfxr_initialize_for_runtime_config failed: 0x%08x", static_cast<unsigned>(initRc));
        return -104;
    }
    load_assembly_and_get_function_pointer_fn load = nullptr;
    const int getRc = getDelegate(ctx, hdt_load_assembly_and_get_function_pointer, reinterpret_cast<void**>(&load));
    close(ctx);
    if (getRc < 0 || !load) {
        LogFormatted(GAKU_LOG_ERROR, "hostfxr_get_runtime_delegate failed: 0x%08x", static_cast<unsigned>(getRc));
        return -105;
    }

    ReEntryFn entryInit = nullptr;
    const int loadInitRc = load(runtimeDll.c_str(),
        L"Gkms.Bridge.Entry, Gkms.Runtime", L"Initialize",
        UNMANAGEDCALLERSONLY_METHOD, nullptr, reinterpret_cast<void**>(&entryInit));
    if (loadInitRc < 0 || !entryInit) {
        LogFormatted(GAKU_LOG_ERROR, "Failed to bind Gkms.Bridge.Entry.Initialize: 0x%08x", static_cast<unsigned>(loadInitRc));
        return -106;
    }

    ReEntryFn entryShutdown = nullptr;
    const int loadShutdownRc = load(runtimeDll.c_str(),
        L"Gkms.Bridge.Entry, Gkms.Runtime", L"Shutdown",
        UNMANAGEDCALLERSONLY_METHOD, nullptr, reinterpret_cast<void**>(&entryShutdown));
    if (loadShutdownRc >= 0 && entryShutdown) {
        g_reShutdown = entryShutdown;
    }

    std::wstring overlayPathW;
    if (std::filesystem::exists(overlayDll)) {
        overlayPathW = overlayDll.wstring();
        g_overlayModule = LoadLibraryExW(overlayPathW.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (g_overlayModule) {
            const auto setHooks = reinterpret_cast<OverlaySetHooksFn>(
                GetProcAddress(g_overlayModule, "GkmsOverlaySetHooks"));
            g_overlayCapturesInput = reinterpret_cast<OverlayCapturesInputFn>(
                GetProcAddress(g_overlayModule, "GkmsOverlayCapturesInput"));
            if (setHooks) {
                setHooks(
                    reinterpret_cast<void*>(&ShimOverlayCreateHook),
                    reinterpret_cast<void*>(&ShimEnableHook),
                    reinterpret_cast<void*>(&ShimDisableHook));
                Log(GAKU_LOG_INFO, "Configured Gkms.NativeOverlay.dll with GakuLoader shared SwapChain hooks");
            } else {
                Log(GAKU_LOG_WARNING, "GkmsOverlaySetHooks missing in Gkms.NativeOverlay.dll");
            }
            if (g_hasSharedHooks && g_sharedHooks.registerInputCaptureProbe && g_overlayCapturesInput) {
                g_sharedHooks.registerInputCaptureProbe(
                    g_sharedHooks.context, &OverlayInputCaptureProbe, nullptr);
            }
        } else {
            LogFormatted(GAKU_LOG_WARNING, "Failed loading Gkms.NativeOverlay.dll (Win32=%lu)", GetLastError());
            overlayPathW.clear();
        }
    }

    void* gameAssembly = g_runtime.getGameAssembly ? g_runtime.getGameAssembly() : nullptr;
    g_hookBridge.EnsureIl2CppResolved();

    StartupV2 startup{
        gameAssembly,
        reinterpret_cast<void*>(&ShimCreateHook),
        reinterpret_cast<void*>(&ShimEnableHook),
        reinterpret_cast<void*>(&ShimDisableHook),
        g_runtime.gameRoot,
        overlayPathW.empty() ? nullptr : overlayPathW.c_str()
    };
    return entryInit(&startup, sizeof(startup));
}

GakuStatus Activate(const GakuHostApi* host, void** pluginState) {
    if (!host || !pluginState) return GAKU_E_INVALID_ARGUMENT;
    if (host->abiVersion != GAKU_ABI_VERSION || host->structSize < sizeof(GakuHostApi) || !host->queryService)
        return GAKU_E_VERSION;
    g_host = *host;
    if (host->queryService(host->hostContext, GAKU_SERVICE_LOG, GAKU_SERVICE_VERSION, sizeof(g_log), &g_log) != GAKU_OK ||
        host->queryService(host->hostContext, GAKU_SERVICE_RUNTIME, GAKU_SERVICE_VERSION, sizeof(g_runtime), &g_runtime) != GAKU_OK ||
        host->queryService(host->hostContext, GAKU_SERVICE_HOOKS, GAKU_SERVICE_VERSION, sizeof(g_hooks), &g_hooks) != GAKU_OK ||
        host->queryService(host->hostContext, GAKU_SERVICE_MAIN_THREAD, GAKU_SERVICE_VERSION, sizeof(g_mainThread), &g_mainThread) != GAKU_OK) {
        return GAKU_E_UNAVAILABLE;
    }
    if (host->queryService(host->hostContext, GAKU_SERVICE_SHARED_HOOKS,
            GAKU_SHARED_HOOKS_VERSION, sizeof(g_sharedHooks), &g_sharedHooks) == GAKU_OK) {
        g_hasSharedHooks = true;
    }
    if (host->queryService(host->hostContext, GAKU_SERVICE_DESKTOP_UI,
            GAKU_SERVICE_VERSION, sizeof(g_desktopUi), &g_desktopUi) == GAKU_OK &&
        g_desktopUi.bind) {
        g_hasDesktopUi = true;
    }
    if (host->queryService(host->hostContext, GAKU_SERVICE_APPEARANCE,
            GAKU_SERVICE_VERSION, sizeof(g_appearance), &g_appearance) == GAKU_OK &&
        g_appearance.getAppearance) {
        g_hasAppearance = true;
    }
    if (host->queryService(host->hostContext, GAKU_SERVICE_LANGUAGE,
            GAKU_LANGUAGE_VERSION, sizeof(g_language), &g_language) == GAKU_OK &&
        g_language.abiVersion == GAKU_LANGUAGE_VERSION &&
        g_language.structSize >= sizeof(g_language) &&
        g_language.getLanguage != nullptr) {
        g_hasLanguage = true;
    }
    if (g_runtime.gameRoot) {
        const auto reRoot = std::filesystem::path(g_runtime.gameRoot) / L"gakumas-local" / L"re";
        g_desktopWorker.Configure(reRoot, g_hasSharedHooks);
        g_autoTools.Configure(&g_host, reRoot, &g_desktopWorker, &Log);
    }
    g_hookBridge.SetAsActiveInstance();
    g_hookBridge.Configure(&g_host, &g_runtime, &g_hooks, &g_mainThread, &Log);
    *pluginState = &g_reInitStatus;
    LogFormatted(GAKU_LOG_INFO, "Activated (shared-hooks=%s, desktop-ui=%s, actor-entry=%s)",
        g_hasSharedHooks ? "available" : "absent",
        g_hasDesktopUi ? "available" : "absent",
        g_hookBridge.HasActorEntry() ? "available" : "absent");
    return GAKU_OK;
}

void OnRuntimeReady(void*) {
    Log(GAKU_LOG_INFO, "onRuntimeReady: queued RE managed boot for first Unity main-thread tick");
    g_autoTools.OnRuntimeReady();
}

void OnTick(void*, float) {
    g_autoTools.OnTick();
    if (g_bootAttempted.exchange(true, std::memory_order_acq_rel)) return;
    const ULONGLONG started = GetTickCount64();
    g_reInitStatus = BootManagedRe();
    const ULONGLONG elapsed = GetTickCount64() - started;
    size_t hookCount = 0;
    {
        std::lock_guard<std::mutex> lock(g_shimMutex);
        hookCount = g_shimmedHooks.size();
    }
    g_desktopWorker.UpdateBootStatus(true, g_reInitStatus, hookCount);
    g_desktopWorker.RequestRefresh();
    LogFormatted(g_reInitStatus == 0 ? GAKU_LOG_INFO : GAKU_LOG_ERROR,
        "RE managed runtime boot finished status=%d elapsed_ms=%llu hooks=%zu main_thread=%u",
        g_reInitStatus, elapsed, hookCount,
        g_mainThread.isMainThread ? g_mainThread.isMainThread(g_mainThread.context) : 0u);
}

void OnDesktopUi(void*) {
    if (!g_hasDesktopUi) return;
    size_t hookCount = 0;
    {
        std::lock_guard<std::mutex> lock(g_shimMutex);
        hookCount = g_shimmedHooks.size();
    }
    uint32_t activeLanguage = GAKU_LANGUAGE_ENGLISH;
    if (g_hasLanguage && g_language.getLanguage) {
        GakuUiLanguageV1 lang{};
        if (g_language.getLanguage(sizeof(lang), &lang) == GAKU_OK &&
            lang.abiVersion == GAKU_LANGUAGE_VERSION &&
            lang.structSize >= sizeof(lang)) {
            activeLanguage = lang.language;
        }
    }
    g_desktopWorker.UpdateBootStatus(g_bootAttempted.load(std::memory_order_acquire), g_reInitStatus, hookCount);
    GakuLocalifyReHost::RenderReDesktopPanel(
        g_desktopUi,
        g_hasAppearance ? &g_appearance : nullptr,
        g_desktopWorker,
        activeLanguage);
}

void Shutdown(void*) {
    g_autoTools.Shutdown();
    g_desktopWorker.Stop();
    g_hookBridge.ReleaseCameraControlBeforeShutdown();
    if (g_hasSharedHooks) {
        if (g_sharedHooks.unregisterInputCaptureProbe) {
            g_sharedHooks.unregisterInputCaptureProbe(g_sharedHooks.context);
        }
        if (g_sharedHooks.unregisterLogObserver) {
            g_sharedHooks.unregisterLogObserver(g_sharedHooks.context);
        }
    }
    g_overlayCapturesInput = nullptr;
    if (g_reShutdown) {
        const int rc = g_reShutdown(nullptr, 0);
        LogFormatted(GAKU_LOG_INFO, "RE managed runtime shutdown rc=%d", rc);
        g_reShutdown = nullptr;
    } else {
        Log(GAKU_LOG_INFO, "Shutdown complete");
    }
    g_hookBridge.ShutdownAfterManaged();
}

} // namespace

extern "C" GAKU_PLUGIN_EXPORT GakuStatus GakuPlugin_Query(
    uint32_t requestedAbi, uint32_t outputSize, GakuPluginDescriptor* output) {
    if (requestedAbi != GAKU_ABI_VERSION) return GAKU_E_VERSION;
    if (!output) return GAKU_E_INVALID_ARGUMENT;
    if (outputSize < sizeof(GakuPluginDescriptor)) return GAKU_E_SIZE;
    GakuPluginDescriptor d{};
    d.abiVersion = GAKU_ABI_VERSION;
    d.structSize = sizeof(d);
    d.id = "gkms.re.host";
    d.name = "Gakumas Localify RE Host";
    d.version = kHostVersion;
    d.activate = Activate;
    d.onRuntimeReady = OnRuntimeReady;
    d.onTick = OnTick;
    d.onDesktopUi = OnDesktopUi;
    d.shutdown = Shutdown;
    *output = d;
    return GAKU_OK;
}

extern "C" GAKU_PLUGIN_EXPORT GakuStatus GakuPlugin_QueryMetadata(
    uint32_t requestedAbi, uint32_t outputSize, GakuPluginMetadataV1* output) {
    if (requestedAbi != GAKU_METADATA_ABI_VERSION) return GAKU_E_VERSION;
    if (!output) return GAKU_E_INVALID_ARGUMENT;
    if (outputSize < GAKU_METADATA_V1_BASE_SIZE) return GAKU_E_SIZE;
    static const char* const kMaintainers[] = {"crested-ezios"};
    static const GakuPluginLocalizedTextV1 kLocalizedSummaries[] = {
        {"en", "Hosts gkms-localify-dmm-RE inside GakuLoader with cooperative DXGI SwapChain and diagnostic hooks."},
        {"zh-Hans", "在 GakuLoader 宿主内协同承载 gkms-localify-dmm-RE 运行时与 DXGI SwapChain 叠加层。"},
    };
    const uint32_t negotiatedSize = (outputSize >= sizeof(GakuPluginMetadataV1))
        ? static_cast<uint32_t>(sizeof(GakuPluginMetadataV1))
        : static_cast<uint32_t>(GAKU_METADATA_V1_BASE_SIZE);
    GakuPluginMetadataV1 m{};
    m.abiVersion = GAKU_METADATA_ABI_VERSION;
    m.structSize = negotiatedSize;
    m.originalAuthor = "chihya72";
    m.maintainerCount = static_cast<uint32_t>(std::size(kMaintainers));
    m.maintainers = kMaintainers;
    m.subVersion = "";
    m.releaseChannel = "stable";
    m.summary = "Hosts gkms-localify-dmm-RE inside GakuLoader with cooperative DXGI SwapChain and diagnostic hooks.";
    m.localizedSummaryCount = static_cast<uint32_t>(std::size(kLocalizedSummaries));
    m.localizedSummaries = kLocalizedSummaries;
    m.repositoryUrl = "https://github.com/crested-ezios/GakuLocalifyReHost";
    m.releaseUrl = "https://github.com/crested-ezios/GakuLocalifyReHost/releases";
    m.issuesUrl = "https://github.com/crested-ezios/GakuLocalifyReHost/issues";
    m.license = "MIT";
    m.minLoaderVersion = "1.1.0";
    std::memcpy(output, &m, negotiatedSize);
    return GAKU_OK;
}
