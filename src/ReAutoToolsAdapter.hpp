// SPDX-License-Identifier: MIT
// Optional gakuautotools.registry/v1 adapter for GakuLocalifyReHost.

#pragma once

#include "GakuAutoToolsRegistry.h"
#include "GakuPlugin.h"
#include "ReDesktopPanel.hpp"
#include "ReHostControl.hpp"

#include <nlohmann/json.hpp>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>

namespace GakuLocalifyReHost {

class ReAutoToolsAdapter {
public:
    static constexpr const char* kOwnerPluginId = "gkms.re.host";

    void Configure(
        const GakuHostApi* host,
        const std::filesystem::path& reRoot,
        ReDesktopWorker* worker,
        void (*logFn)(GakuLogLevel, const char*)) {
        std::lock_guard<std::mutex> lock(mutex_);
        host_ = host;
        reRoot_ = reRoot;
        worker_ = worker;
        logFn_ = logFn;
    }

    void OnRuntimeReady() {
        if (stopping_.load(std::memory_order_acquire)) return;
        std::lock_guard<std::mutex> lock(mutex_);
        if (connected_.load(std::memory_order_acquire) || stopping_.load(std::memory_order_acquire)) return;
        tickCounter_.store(0, std::memory_order_relaxed);
        nextRetryTick_.store(0, std::memory_order_relaxed);
        TryConnectLocked();
    }

    void OnTick() {
        if (connected_.load(std::memory_order_acquire) || stopping_.load(std::memory_order_acquire)) return;
        const uint64_t tick = tickCounter_.fetch_add(1, std::memory_order_relaxed);
        if (tick < nextRetryTick_.load(std::memory_order_relaxed)) return;

        std::lock_guard<std::mutex> lock(mutex_);
        if (connected_.load(std::memory_order_acquire) || stopping_.load(std::memory_order_acquire)) return;
        if (!TryConnectLocked()) {
            nextRetryTick_.store(tick + 60, std::memory_order_relaxed);
        }
    }

    void Shutdown() {
        stopping_.store(true, std::memory_order_release);
        std::lock_guard<std::mutex> lock(mutex_);
        if (connected_.load(std::memory_order_acquire)) {
            if (registry_.unregisterOwner) {
                registry_.unregisterOwner(registry_.context, kOwnerPluginId);
            } else if (registry_.unregisterTool) {
                registry_.unregisterTool(registry_.context, "re.status");
                registry_.unregisterTool(registry_.context, "re.plugin");
                registry_.unregisterTool(registry_.context, "re.settings");
                registry_.unregisterTool(registry_.context, "re.command");
            }
        }
        connected_.store(false, std::memory_order_release);
        registry_ = {};
        host_ = nullptr;
        worker_ = nullptr;
    }

private:
    static GakuStatus WriteJsonResponse(
        const nlohmann::json& obj,
        uint32_t responseCapacity,
        char* responseJson,
        uint32_t* requiredBytes) {
        const std::string dumped = obj.dump();
        const uint32_t needed = static_cast<uint32_t>(dumped.size() + 1);
        if (requiredBytes) *requiredBytes = needed;
        if (!responseJson || responseCapacity < needed) {
            return GAKU_E_SIZE;
        }
        std::memcpy(responseJson, dumped.data(), dumped.size());
        responseJson[dumped.size()] = '\0';
        return GAKU_OK;
    }

    static nlohmann::json ParseArgs(const char* argsJson) {
        if (!argsJson || !argsJson[0]) return nlohmann::json::object();
        try {
            auto parsed = nlohmann::json::parse(argsJson);
            if (parsed.is_object()) return parsed;
        } catch (...) {}
        return nlohmann::json::object();
    }

    static std::string GetStringArg(const nlohmann::json& args, const char* primary, const char* alias = nullptr) {
        if (args.contains(primary) && args[primary].is_string()) return args[primary].get<std::string>();
        if (alias && args.contains(alias) && args[alias].is_string()) return args[alias].get<std::string>();
        return {};
    }

    bool TryConnectLocked() {
        if (!host_ || !host_->queryService) return false;
        GakuAutoToolsRegistryV1 reg{};
        const GakuStatus st = host_->queryService(
            host_->hostContext,
            GAKU_SERVICE_AUTOTOOLS_REGISTRY,
            GAKU_AUTOTOOLS_REGISTRY_VERSION,
            sizeof(reg),
            &reg);
        if (st != GAKU_OK || !reg.registerTool) {
            return false;
        }

        const GakuAutoToolsToolDescV1 tools[] = {
            {
                GAKU_AUTOTOOLS_REGISTRY_VERSION,
                sizeof(GakuAutoToolsToolDescV1),
                kOwnerPluginId,
                "re.status",
                "Inspect gkms-localify-dmm-RE runtime status, named pipe health, enabled plugins, warnings, and profile settings.",
                R"({"type":"object","properties":{"include_schema":{"type":"boolean","default":false}}})",
                GAKU_AUTOTOOLS_THREAD_ANY,
                0u,
                &InvokeStatus,
                this
            },
            {
                GAKU_AUTOTOOLS_REGISTRY_VERSION,
                sizeof(GakuAutoToolsToolDescV1),
                kOwnerPluginId,
                "re.plugin",
                "Enable or disable an installed gkms-localify-dmm-RE plugin in profile.json and trigger reload-profile.",
                R"({"type":"object","properties":{"plugin_id":{"type":"string"},"enabled":{"type":"boolean"}},"required":["plugin_id","enabled"]})",
                GAKU_AUTOTOOLS_THREAD_ANY,
                0u,
                &InvokePlugin,
                this
            },
            {
                GAKU_AUTOTOOLS_REGISTRY_VERSION,
                sizeof(GakuAutoToolsToolDescV1),
                kOwnerPluginId,
                "re.settings",
                "Get, set (merge or replace), or reset settings for an installed gkms-localify-dmm-RE plugin (e.g. camera-control) and trigger reload-profile.",
                R"({"type":"object","properties":{"plugin_id":{"type":"string"},"action":{"type":"string","enum":["get","set","reset"],"default":"get"},"settings":{"type":"object"},"replace":{"type":"boolean","default":false}},"required":["plugin_id"]})",
                GAKU_AUTOTOOLS_THREAD_ANY,
                0u,
                &InvokeSettings,
                this
            },
            {
                GAKU_AUTOTOOLS_REGISTRY_VERSION,
                sizeof(GakuAutoToolsToolDescV1),
                kOwnerPluginId,
                "re.command",
                "Send a runtime control command (status, open-panel, reload-profile, reload-resources) over the gkms-localify-dmm-RE named pipe.",
                R"({"type":"object","properties":{"command":{"type":"string","enum":["status","open-panel","reload-profile","reload-resources"]},"plugin":{"type":"string"}},"required":["command"]})",
                GAKU_AUTOTOOLS_THREAD_ANY,
                0u,
                &InvokeCommand,
                this
            }
        };

        for (const auto& desc : tools) {
            const GakuStatus regSt = reg.registerTool(reg.context, &desc);
            if (regSt != GAKU_OK && regSt != GAKU_E_CONFLICT) {
                if (reg.unregisterOwner) reg.unregisterOwner(reg.context, kOwnerPluginId);
                if (logFn_) logFn_(GAKU_LOG_WARNING, "GakuLocalifyReHost: registerTool failed");
                return false;
            }
        }

        registry_ = reg;
        connected_.store(true, std::memory_order_release);
        if (logFn_) logFn_(GAKU_LOG_INFO, "GakuLocalifyReHost: registered 4 MCP tools via gakuautotools.registry/v1");
        return true;
    }

    std::filesystem::path CopyReRoot() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return reRoot_;
    }

    static GakuStatus InvokeStatus(
        void* userData,
        const char* argsJson,
        uint32_t responseCapacity,
        char* responseJson,
        uint32_t* requiredBytes) {
        auto* self = static_cast<ReAutoToolsAdapter*>(userData);
        if (!self) return GAKU_E_INVALID_ARGUMENT;

        const auto args = ParseArgs(argsJson);
        const bool includeSchema = args.value("include_schema", false);
        const auto reRoot = self->CopyReRoot();
        const auto live = detail::QueryLiveStatus(reRoot);

        ReDesktopSnapshot desktopSnap{};
        if (self->worker_) desktopSnap = self->worker_->Snapshot();

        nlohmann::json pluginsJson = nlohmann::json::array();
        for (const auto& p : live.plugins) {
            nlohmann::json item = {
                {"id", p.id},
                {"name", p.name},
                {"version", p.version},
                {"profileEnabled", p.profileEnabled},
                {"runtimeActive", p.runtimeActive},
                {"hasRuntimeState", p.hasRuntimeState},
                {"runtimeStateCode", p.runtimeStateCode},
                {"requiresRestart", p.requiresRestart},
                {"supportsHotEnable", p.supportsHotEnable},
                {"supportsHotDisable", p.supportsHotDisable},
                {"canReloadSettings", p.canReloadSettings},
                {"warning", p.warning},
                {"details", p.details}
            };
            if (live.profileSettings.contains(p.id)) {
                item["settings"] = live.profileSettings[p.id];
            }
            if (includeSchema && !p.settingsSchema.empty()) {
                item["settingsSchema"] = p.settingsSchema;
            }
            pluginsJson.push_back(std::move(item));
        }

        const nlohmann::json out = {
            {"ok", true},
            {"reRoot", detail::WideToUtf8(reRoot.wstring())},
            {"bootAttempted", desktopSnap.bootAttempted},
            {"bootStatus", desktopSnap.bootStatus},
            {"sharedHooksAvailable", desktopSnap.sharedHooksAvailable},
            {"hookCount", desktopSnap.hookCount},
            {"pipeConnected", live.pipeConnected},
            {"pipeSummary", live.pipeSummary},
            {"pipeError", live.pipeError},
            {"enabled", live.enabledIds},
            {"settings", live.profileSettings},
            {"globalWarnings", live.globalWarnings},
            {"plugins", std::move(pluginsJson)}
        };
        return WriteJsonResponse(out, responseCapacity, responseJson, requiredBytes);
    }

    static GakuStatus InvokePlugin(
        void* userData,
        const char* argsJson,
        uint32_t responseCapacity,
        char* responseJson,
        uint32_t* requiredBytes) {
        auto* self = static_cast<ReAutoToolsAdapter*>(userData);
        if (!self) return GAKU_E_INVALID_ARGUMENT;

        const auto args = ParseArgs(argsJson);
        const std::string pluginId = GetStringArg(args, "plugin_id", "pluginId");
        if (pluginId.empty() || !args.contains("enabled") || !args["enabled"].is_boolean()) {
            return WriteJsonResponse(
                {{"ok", false}, {"status", "InvalidArgument"}, {"error", "plugin_id (string) and enabled (boolean) are required"}},
                responseCapacity, responseJson, requiredBytes);
        }
        const bool enable = args["enabled"].get<bool>();
        const auto reRoot = self->CopyReRoot();
        const auto res = detail::SetPluginEnabled(reRoot, pluginId, enable);
        if (self->worker_) self->worker_->RequestRefresh();

        const auto live = detail::QueryLiveStatus(reRoot);
        bool runtimeActive = false;
        bool profileEnabled = false;
        std::string warning;
        for (const auto& p : live.plugins) {
            if (p.id == pluginId) {
                runtimeActive = p.runtimeActive;
                profileEnabled = p.profileEnabled;
                warning = p.warning;
                break;
            }
        }

        const nlohmann::json out = {
            {"ok", res.ok},
            {"pluginId", pluginId},
            {"enabled", enable},
            {"profileEnabled", profileEnabled},
            {"runtimeActive", runtimeActive},
            {"pipeConnected", res.pipeConnected},
            {"reloadSuccess", res.reloadSuccess},
            {"message", res.message},
            {"warning", warning},
            {"pipeError", res.pipeError}
        };
        return WriteJsonResponse(out, responseCapacity, responseJson, requiredBytes);
    }

    static GakuStatus InvokeSettings(
        void* userData,
        const char* argsJson,
        uint32_t responseCapacity,
        char* responseJson,
        uint32_t* requiredBytes) {
        auto* self = static_cast<ReAutoToolsAdapter*>(userData);
        if (!self) return GAKU_E_INVALID_ARGUMENT;

        const auto args = ParseArgs(argsJson);
        const std::string pluginId = GetStringArg(args, "plugin_id", "pluginId");
        if (pluginId.empty()) {
            return WriteJsonResponse(
                {{"ok", false}, {"status", "InvalidArgument"}, {"error", "plugin_id is required"}},
                responseCapacity, responseJson, requiredBytes);
        }

        std::string action = GetStringArg(args, "action");
        if (action.empty()) {
            action = args.contains("settings") ? "set" : "get";
        }
        const bool replace = args.value("replace", false);
        const nlohmann::json settingsObj = args.contains("settings") ? args["settings"] : nlohmann::json::object();

        const auto reRoot = self->CopyReRoot();
        nlohmann::json effective = nlohmann::json::object();
        const auto res = detail::UpdatePluginSettings(reRoot, pluginId, action, settingsObj, replace, effective);
        if (self->worker_ && action != "get") self->worker_->RequestRefresh();

        nlohmann::json schema = nlohmann::json::array();
        std::string warning;
        bool runtimeActive = false;
        const auto live = detail::QueryLiveStatus(reRoot);
        for (const auto& p : live.plugins) {
            if (p.id == pluginId) {
                schema = p.settingsSchema;
                warning = p.warning;
                runtimeActive = p.runtimeActive;
                break;
            }
        }

        const nlohmann::json out = {
            {"ok", res.ok},
            {"pluginId", pluginId},
            {"action", action},
            {"settings", effective},
            {"runtimeActive", runtimeActive},
            {"pipeConnected", res.pipeConnected},
            {"reloadSuccess", res.reloadSuccess},
            {"message", res.message},
            {"warning", warning},
            {"schema", schema}
        };
        return WriteJsonResponse(out, responseCapacity, responseJson, requiredBytes);
    }

    static GakuStatus InvokeCommand(
        void* userData,
        const char* argsJson,
        uint32_t responseCapacity,
        char* responseJson,
        uint32_t* requiredBytes) {
        auto* self = static_cast<ReAutoToolsAdapter*>(userData);
        if (!self) return GAKU_E_INVALID_ARGUMENT;

        const auto args = ParseArgs(argsJson);
        const std::string command = GetStringArg(args, "command");
        const std::string plugin = GetStringArg(args, "plugin");
        if (command != "status" && command != "open-panel" &&
            command != "reload-profile" && command != "reload-resources") {
            return WriteJsonResponse(
                {{"ok", false}, {"status", "InvalidArgument"}, {"error", "command must be one of status, open-panel, reload-profile, reload-resources"}},
                responseCapacity, responseJson, requiredBytes);
        }

        const auto reRoot = self->CopyReRoot();
        const auto res = detail::SendPipeCommand(reRoot, command, plugin);
        if (self->worker_) self->worker_->RequestRefresh();

        const nlohmann::json out = {
            {"ok", res.ok},
            {"command", command},
            {"pipeConnected", res.pipeConnected},
            {"message", res.message},
            {"pipeError", res.pipeError},
            {"reply", res.reply}
        };
        return WriteJsonResponse(out, responseCapacity, responseJson, requiredBytes);
    }

    mutable std::mutex mutex_;
    const GakuHostApi* host_{nullptr};
    std::filesystem::path reRoot_;
    ReDesktopWorker* worker_{nullptr};
    void (*logFn_)(GakuLogLevel, const char*){nullptr};
    GakuAutoToolsRegistryV1 registry_{};
    std::atomic_bool connected_{false};
    std::atomic_bool stopping_{false};
    std::atomic_uint64_t tickCounter_{0};
    std::atomic_uint64_t nextRetryTick_{0};
};

} // namespace GakuLocalifyReHost
