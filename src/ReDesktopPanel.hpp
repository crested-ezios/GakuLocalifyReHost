// SPDX-License-Identifier: MIT
// Desktop ImGui panel and non-blocking named-pipe/profile worker for GakuLocalifyReHost.

#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "GakuPlugin.h"
#include <imgui.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace GakuLocalifyReHost {

struct RePluginEntry {
    std::string id;
    std::string name;
    std::string version;
    std::string author;
    std::string punchline;
    bool requiresRestart{false};
    bool supportsHotEnable{true};
    bool supportsHotDisable{true};
    bool profileEnabled{false};
    bool runtimeActive{false};
    bool hasRuntimeState{false};
    int runtimeStateCode{0};
    std::vector<std::string> details;
    std::string warning;
};

struct ReDesktopSnapshot {
    bool bootAttempted{false};
    int bootStatus{-999};
    bool sharedHooksAvailable{false};
    size_t hookCount{0};
    std::string reRootUtf8;

    bool hasPolled{false};
    bool pipeConnected{false};
    std::string pipeSummary;
    std::string pipeError;
    std::vector<RePluginEntry> plugins;
    std::map<std::string, std::string> globalWarnings;

    std::string lastActionMessage;
    bool lastActionOk{true};
    bool busy{false};
    uint64_t lastRefreshTickMs{0};
};

namespace detail {

inline std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
        nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
        out.data(), needed, nullptr, nullptr);
    return out;
}

inline bool ReadFileUtf8(const std::filesystem::path& path, std::string& outText) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;
    outText.assign((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    // Strip UTF-8 BOM if present.
    if (outText.size() >= 3 &&
        static_cast<unsigned char>(outText[0]) == 0xEF &&
        static_cast<unsigned char>(outText[1]) == 0xBB &&
        static_cast<unsigned char>(outText[2]) == 0xBF) {
        outText.erase(0, 3);
    }
    return true;
}

inline bool WriteFileUtf8Atomic(const std::filesystem::path& path, const std::string& content, std::string& outError) {
    const std::filesystem::path tempPath = path.wstring() + L".tmp";
    {
        std::ofstream file(tempPath, std::ios::binary | std::ios::trunc);
        if (!file) {
            outError = "无法写入临时配置文件: " + WideToUtf8(tempPath.wstring());
            return false;
        }
        file.write(content.data(), static_cast<std::streamsize>(content.size()));
        if (!file.good()) {
            outError = "写入临时配置文件失败";
            return false;
        }
    }
    if (!MoveFileExW(tempPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD err = GetLastError();
        DeleteFileW(tempPath.c_str());
        outError = "原子替换 profile.json 失败 (Win32=" + std::to_string(err) + ")";
        return false;
    }
    return true;
}

inline DWORD ResolveRePipePid(const std::filesystem::path& reRoot) {
    std::string text;
    if (ReadFileUtf8(reRoot / L"runtime.json", text)) {
        try {
            const auto j = nlohmann::json::parse(text);
            if (j.contains("processId") && j["processId"].is_number_integer()) {
                const uint32_t pid = j["processId"].get<uint32_t>();
                if (pid != 0) return pid;
            }
        } catch (...) {}
    }
    return GetCurrentProcessId();
}

inline bool ExchangeNamedPipeJson(
    const std::filesystem::path& reRoot,
    const std::string& jsonLine,
    std::string& outReplyLine,
    std::string& outError) {
    const DWORD pid = ResolveRePipePid(reRoot);
    const std::wstring pipeName = L"\\\\.\\pipe\\gkms-localify-" + std::to_wstring(pid);

    WaitNamedPipeW(pipeName.c_str(), 250);
    HANDLE pipe = CreateFileW(
        pipeName.c_str(),
        GENERIC_READ | GENERIC_WRITE,
        0,
        nullptr,
        OPEN_EXISTING,
        0,
        nullptr);
    if (pipe == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        outError = "命名管道未连接 (pid=" + std::to_string(pid) + ", Win32=" + std::to_string(err) + ")";
        return false;
    }

    struct ScopedHandle {
        HANDLE h;
        ~ScopedHandle() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
    } guard{pipe};

    const std::string payload = jsonLine + "\n";
    DWORD written = 0;
    if (!WriteFile(pipe, payload.data(), static_cast<DWORD>(payload.size()), &written, nullptr) ||
        written != payload.size()) {
        outError = "向 RE 命名管道发送命令失败 (Win32=" + std::to_string(GetLastError()) + ")";
        return false;
    }
    FlushFileBuffers(pipe);

    outReplyLine.clear();
    char ch = 0;
    DWORD read = 0;
    while (ReadFile(pipe, &ch, 1, &read, nullptr) && read == 1) {
        if (ch == '\n') break;
        if (ch != '\r') outReplyLine.push_back(ch);
        if (outReplyLine.size() > 65536) break;
    }
    if (outReplyLine.empty()) {
        outError = "RE 命名管道未返回数据";
        return false;
    }
    return true;
}

inline std::vector<RePluginEntry> ScanInstalledPlugins(
    const std::filesystem::path& reRoot,
    const std::set<std::string>& enabledIds) {
    std::vector<RePluginEntry> result;
    const std::filesystem::path pluginsDir = reRoot / L"plugins";
    std::error_code ec;
    if (!std::filesystem::exists(pluginsDir, ec)) return result;

    std::vector<std::filesystem::path> dirs;
    for (const auto& entry : std::filesystem::directory_iterator(pluginsDir, ec)) {
        if (entry.is_directory()) dirs.push_back(entry.path());
    }
    std::sort(dirs.begin(), dirs.end());

    std::set<std::string> seenIds;
    std::set<std::string> duplicateIds;
    std::vector<RePluginEntry> parsed;
    for (const auto& dir : dirs) {
        const std::filesystem::path manifestPath = dir / L"plugin.json";
        if (!std::filesystem::exists(manifestPath, ec)) continue;
        std::string text;
        if (!ReadFileUtf8(manifestPath, text)) continue;
        try {
            const auto j = nlohmann::json::parse(text);
            const std::string id = j.value("id", "");
            if (id.empty()) continue;
            if (!seenIds.insert(id).second) {
                duplicateIds.insert(id);
                continue;
            }
            RePluginEntry item;
            item.id = id;
            item.name = j.value("name", id);
            item.version = j.value("version", "");
            item.author = j.value("author", "");
            item.punchline = j.value("punchline", "");
            item.requiresRestart = j.value("requiresRestart", false);
            item.supportsHotEnable = j.contains("canHotEnable") && j["canHotEnable"].is_boolean()
                ? j["canHotEnable"].get<bool>() : !item.requiresRestart;
            item.supportsHotDisable = j.contains("canHotDisable") && j["canHotDisable"].is_boolean()
                ? j["canHotDisable"].get<bool>() : !item.requiresRestart;
            item.profileEnabled = enabledIds.count(id) > 0;
            parsed.push_back(std::move(item));
        } catch (...) {}
    }

    for (auto& item : parsed) {
        if (!duplicateIds.count(item.id)) {
            result.push_back(std::move(item));
        }
    }
    std::sort(result.begin(), result.end(), [](const RePluginEntry& a, const RePluginEntry& b) {
        return a.id < b.id;
    });
    return result;
}

inline std::set<std::string> ReadProfileEnabledIds(const std::filesystem::path& reRoot) {
    std::set<std::string> enabledIds;
    std::string text;
    if (!ReadFileUtf8(reRoot / L"profile.json", text)) return enabledIds;
    try {
        const auto j = nlohmann::json::parse(text);
        if (j.contains("enabled") && j["enabled"].is_array()) {
            for (const auto& v : j["enabled"]) {
                if (v.is_string()) enabledIds.insert(v.get<std::string>());
            }
        }
    } catch (...) {}
    return enabledIds;
}

} // namespace detail

class ReDesktopWorker {
public:
    void Configure(
        const std::filesystem::path& reRoot,
        bool sharedHooksAvailable) {
        std::lock_guard<std::mutex> lock(stateMutex_);
        reRoot_ = reRoot;
        snapshot_.reRootUtf8 = detail::WideToUtf8(reRoot.wstring());
        snapshot_.sharedHooksAvailable = sharedHooksAvailable;
    }

    void UpdateBootStatus(bool bootAttempted, int bootStatus, size_t hookCount) {
        std::lock_guard<std::mutex> lock(stateMutex_);
        snapshot_.bootAttempted = bootAttempted;
        snapshot_.bootStatus = bootStatus;
        snapshot_.hookCount = hookCount;
    }

    void Start() {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (running_) return;
        stop_ = false;
        running_ = true;
        worker_ = std::thread([this]() { WorkerLoop(); });
    }

    void Stop() {
        {
            std::lock_guard<std::mutex> lock(queueMutex_);
            if (!running_) return;
            stop_ = true;
            tasks_.clear();
        }
        cv_.notify_all();
        if (worker_.joinable()) worker_.join();
        running_ = false;
    }

    ReDesktopSnapshot Snapshot() const {
        std::lock_guard<std::mutex> lock(stateMutex_);
        return snapshot_;
    }

    void RequestRefreshIfStale(uint64_t intervalMs) {
        bool shouldEnqueue = false;
        const uint64_t now = GetTickCount64();
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            if (!snapshot_.hasPolled || (now - snapshot_.lastRefreshTickMs) >= intervalMs) {
                if (!refreshQueued_.load(std::memory_order_acquire)) {
                    shouldEnqueue = true;
                }
            }
        }
        if (shouldEnqueue) RequestRefresh();
    }

    void RequestRefresh() {
        if (refreshQueued_.exchange(true, std::memory_order_acq_rel)) return;
        Enqueue(Task{TaskKind::Refresh, "", false});
    }

    void RequestOpenPanel() {
        Enqueue(Task{TaskKind::OpenPanel, "", false});
    }

    void RequestTogglePlugin(const std::string& pluginId, bool enable) {
        Enqueue(Task{TaskKind::TogglePlugin, pluginId, enable});
    }

private:
    enum class TaskKind { Refresh, OpenPanel, TogglePlugin };
    struct Task {
        TaskKind kind;
        std::string pluginId;
        bool enable{false};
    };

    void Enqueue(Task task) {
        Start();
        {
            std::lock_guard<std::mutex> lock(queueMutex_);
            if (stop_) return;
            tasks_.push_back(std::move(task));
        }
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            snapshot_.busy = true;
        }
        cv_.notify_one();
    }

    void WorkerLoop() {
        while (true) {
            Task task;
            bool hasMore = false;
            {
                std::unique_lock<std::mutex> lock(queueMutex_);
                cv_.wait(lock, [this]() { return stop_ || !tasks_.empty(); });
                if (stop_) break;
                task = std::move(tasks_.front());
                tasks_.pop_front();
                hasMore = !tasks_.empty();
            }

            std::filesystem::path reRoot;
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                reRoot = reRoot_;
            }

            switch (task.kind) {
                case TaskKind::Refresh:
                    refreshQueued_.store(false, std::memory_order_release);
                    RunRefresh(reRoot);
                    break;
                case TaskKind::OpenPanel:
                    RunOpenPanel(reRoot);
                    break;
                case TaskKind::TogglePlugin:
                    RunTogglePlugin(reRoot, task.pluginId, task.enable);
                    break;
            }

            {
                std::lock_guard<std::mutex> qlock(queueMutex_);
                hasMore = !tasks_.empty();
            }
            if (!hasMore) {
                std::lock_guard<std::mutex> lock(stateMutex_);
                snapshot_.busy = false;
            }
        }
    }

    void RunRefresh(const std::filesystem::path& reRoot) {
        const auto enabledIds = detail::ReadProfileEnabledIds(reRoot);
        auto plugins = detail::ScanInstalledPlugins(reRoot, enabledIds);

        std::string reply;
        std::string pipeError;
        bool pipeConnected = false;
        std::string pipeSummary;
        std::map<std::string, std::string> globalWarnings;

        if (detail::ExchangeNamedPipeJson(reRoot, R"({"command":"status"})", reply, pipeError)) {
            pipeConnected = true;
            try {
                const auto j = nlohmann::json::parse(reply);
                pipeSummary = j.value("message", "");
                std::set<std::string> activeSet;
                if (j.contains("active") && j["active"].is_array()) {
                    for (const auto& a : j["active"]) {
                        if (a.is_string()) activeSet.insert(a.get<std::string>());
                    }
                }
                if (j.contains("warnings") && j["warnings"].is_object()) {
                    for (const auto& [k, v] : j["warnings"].items()) {
                        if (v.is_string()) globalWarnings[k] = v.get<std::string>();
                    }
                }
                for (auto& item : plugins) {
                    item.runtimeActive = activeSet.count(item.id) > 0;
                    if (globalWarnings.count(item.id)) item.warning = globalWarnings[item.id];
                    if (j.contains("states") && j["states"].is_object() && j["states"].contains(item.id)) {
                        const auto& st = j["states"][item.id];
                        item.hasRuntimeState = true;
                        item.runtimeStateCode = st.value("state", 0);
                        item.runtimeActive = st.value("active", item.runtimeActive);
                        if (st.contains("details") && st["details"].is_array()) {
                            for (const auto& d : st["details"]) {
                                if (d.is_string()) item.details.push_back(d.get<std::string>());
                            }
                        }
                    }
                }
            } catch (const std::exception& e) {
                pipeConnected = false;
                pipeError = std::string("解析 RE 状态响应失败: ") + e.what();
            }
        }

        std::lock_guard<std::mutex> lock(stateMutex_);
        snapshot_.hasPolled = true;
        snapshot_.lastRefreshTickMs = GetTickCount64();
        snapshot_.pipeConnected = pipeConnected;
        snapshot_.pipeSummary = std::move(pipeSummary);
        snapshot_.pipeError = std::move(pipeError);
        snapshot_.plugins = std::move(plugins);
        snapshot_.globalWarnings = std::move(globalWarnings);
    }

    void RunOpenPanel(const std::filesystem::path& reRoot) {
        std::string reply;
        std::string error;
        bool ok = false;
        std::string message;
        if (detail::ExchangeNamedPipeJson(reRoot, R"({"command":"open-panel"})", reply, error)) {
            try {
                const auto j = nlohmann::json::parse(reply);
                ok = j.value("success", false);
                message = ok ? "已请求弹出 RE 游戏内面板 (Ctrl+U)" : j.value("message", "打开 RE 面板失败");
            } catch (const std::exception& e) {
                message = std::string("解析 open-panel 响应失败: ") + e.what();
            }
        } else {
            message = error;
        }
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            snapshot_.lastActionOk = ok;
            snapshot_.lastActionMessage = message;
        }
        RunRefresh(reRoot);
    }

    void RunTogglePlugin(const std::filesystem::path& reRoot, const std::string& pluginId, bool enable) {
        const std::filesystem::path profilePath = reRoot / L"profile.json";
        const std::filesystem::path editLockPath = reRoot / L"profile.edit";

        // Acquire RE's profile.edit cooperative lock briefly so writes do not race ProfileEditor.
        HANDLE lockHandle = INVALID_HANDLE_VALUE;
        for (int attempt = 0; attempt < 20; ++attempt) {
            lockHandle = CreateFileW(
                editLockPath.c_str(),
                GENERIC_WRITE,
                0,
                nullptr,
                OPEN_ALWAYS,
                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE,
                nullptr);
            if (lockHandle != INVALID_HANDLE_VALUE) break;
            Sleep(25);
        }

        std::string writeError;
        bool wroteOk = false;
        {
            nlohmann::json profile = nlohmann::json::object();
            std::string existingText;
            if (detail::ReadFileUtf8(profilePath, existingText)) {
                try {
                    profile = nlohmann::json::parse(existingText);
                } catch (...) {
                    profile = nlohmann::json::object();
                }
            }
            if (!profile.is_object()) profile = nlohmann::json::object();
            std::vector<std::string> enabledList;
            if (profile.contains("enabled") && profile["enabled"].is_array()) {
                for (const auto& v : profile["enabled"]) {
                    if (v.is_string()) {
                        const auto s = v.get<std::string>();
                        if (s != pluginId && std::find(enabledList.begin(), enabledList.end(), s) == enabledList.end()) {
                            enabledList.push_back(s);
                        }
                    }
                }
            }
            if (enable) enabledList.push_back(pluginId);
            profile["enabled"] = enabledList;
            wroteOk = detail::WriteFileUtf8Atomic(profilePath, profile.dump(2), writeError);
        }

        if (lockHandle != INVALID_HANDLE_VALUE) CloseHandle(lockHandle);

        if (!wroteOk) {
            std::lock_guard<std::mutex> lock(stateMutex_);
            snapshot_.lastActionOk = false;
            snapshot_.lastActionMessage = writeError;
            return;
        }

        std::string reply;
        std::string pipeError;
        bool ok = true;
        std::string actionMsg = (enable ? "已保存启用 " : "已保存停用 ") + pluginId;
        if (detail::ExchangeNamedPipeJson(reRoot, R"({"command":"reload-profile"})", reply, pipeError)) {
            try {
                const auto j = nlohmann::json::parse(reply);
                ok = j.value("success", true);
                const std::string replyMsg = j.value("message", "");
                if (!replyMsg.empty()) actionMsg += " -> " + replyMsg;
            } catch (...) {}
        } else {
            actionMsg += "（管道未连接，配置将在下次启动时生效）";
        }

        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            snapshot_.lastActionOk = ok;
            snapshot_.lastActionMessage = actionMsg;
        }
        RunRefresh(reRoot);
    }

    mutable std::mutex stateMutex_;
    ReDesktopSnapshot snapshot_{};
    std::filesystem::path reRoot_;

    std::mutex queueMutex_;
    std::condition_variable cv_;
    std::deque<Task> tasks_;
    std::thread worker_;
    std::atomic_bool refreshQueued_{false};
    bool running_{false};
    bool stop_{false};
};

inline void RenderReDesktopPanel(
    const GakuDesktopUiService& desktopUi,
    const GakuAppearanceService* appearance,
    ReDesktopWorker& worker,
    const char* hostVersion) {
    const GakuImGuiAbi abi{
        IMGUI_VERSION_NUM,
        sizeof(ImGuiIO),
        sizeof(ImGuiStyle),
        sizeof(ImDrawVert),
        sizeof(ImDrawIdx),
        sizeof(ImWchar)
    };
    GakuDesktopUiBinding binding{};
    if (!desktopUi.bind ||
        desktopUi.bind(&abi, sizeof(binding), &binding) != GAKU_OK ||
        !binding.imguiContext || !binding.alloc || !binding.free) {
        return;
    }

    ImGui::SetAllocatorFunctions(binding.alloc, binding.free, binding.allocatorUserData);
    ImGuiContext* previousCtx = ImGui::GetCurrentContext();
    ImGui::SetCurrentContext(static_cast<ImGuiContext*>(binding.imguiContext));
    struct RestoreCtx {
        ImGuiContext* prev;
        ~RestoreCtx() { ImGui::SetCurrentContext(prev); }
    } restore{previousCtx};

    worker.RequestRefreshIfStale(2500);
    const ReDesktopSnapshot snap = worker.Snapshot();

    bool isLightTheme = false;
    if (appearance && appearance->getAppearance) {
        GakuUiAppearanceV1 app{};
        if (appearance->getAppearance(sizeof(app), &app) == GAKU_OK) {
            isLightTheme = (app.theme == GAKU_UI_THEME_PAPER_AND_INK ||
                            app.theme == GAKU_UI_THEME_APPLE_LIGHT);
        }
    }

    const ImVec4 brandAccent = isLightTheme
        ? ImVec4(0.16f, 0.36f, 0.78f, 1.0f)
        : ImVec4(0.45f, 0.72f, 1.0f, 1.0f);
    const ImVec4 okGreen = isLightTheme
        ? ImVec4(0.08f, 0.52f, 0.24f, 1.0f)
        : ImVec4(0.29f, 0.87f, 0.50f, 1.0f);
    const ImVec4 warnAmber = isLightTheme
        ? ImVec4(0.75f, 0.42f, 0.02f, 1.0f)
        : ImVec4(0.98f, 0.75f, 0.14f, 1.0f);
    const ImVec4 errRed = isLightTheme
        ? ImVec4(0.76f, 0.14f, 0.14f, 1.0f)
        : ImVec4(0.97f, 0.44f, 0.44f, 1.0f);
    const ImVec4 mutedText = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);

    // Header
    ImGui::TextUnformatted("Gakumas Localify RE Host");
    ImGui::SameLine();
    ImGui::TextColored(brandAccent, "v%s", hostVersion ? hostVersion : "0.2.0");
    ImGui::SameLine();
    ImGui::TextColored(mutedText, "· Hosted RE Runtime");
    if (!snap.reRootUtf8.empty()) {
        ImGui::TextColored(mutedText, "目录: %s", snap.reRootUtf8.c_str());
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    // Runtime & Pipe Status
    ImGui::TextUnformatted("RE Runtime:");
    ImGui::SameLine();
    if (!snap.bootAttempted) {
        ImGui::TextColored(warnAmber, "等待 Unity 主线程初始化...");
    } else if (snap.bootStatus == 0) {
        ImGui::TextColored(okGreen, "RUNNING (status=0)");
    } else {
        ImGui::TextColored(errRed, "FAILED (status=%d)", snap.bootStatus);
    }
    ImGui::SameLine();
    ImGui::TextColored(mutedText, "· Hooks: %zu · SharedHooks: %s",
        snap.hookCount, snap.sharedHooksAvailable ? "已接入" : "未提供");

    ImGui::TextUnformatted("命名管道:");
    ImGui::SameLine();
    if (snap.pipeConnected) {
        ImGui::TextColored(okGreen, "已连接");
        if (!snap.pipeSummary.empty()) {
            ImGui::SameLine();
            ImGui::TextColored(mutedText, "(%s)", snap.pipeSummary.c_str());
        }
    } else {
        ImGui::TextColored(warnAmber, "未连接");
        if (!snap.pipeError.empty()) {
            ImGui::SameLine();
            ImGui::TextColored(mutedText, "(%s)", snap.pipeError.c_str());
        }
    }

    ImGui::Spacing();

    // Primary Actions
    ImGui::PushStyleColor(ImGuiCol_Button, brandAccent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(brandAccent.x * 1.1f, brandAccent.y * 1.1f, (std::min)(1.0f, brandAccent.z * 1.1f), 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    if (ImGui::Button("打开 RE 面板 (Ctrl+U)")) {
        worker.RequestOpenPanel();
    }
    ImGui::PopStyleColor(3);

    ImGui::SameLine();
    if (ImGui::Button("刷新状态")) {
        worker.RequestRefresh();
    }
    if (snap.busy) {
        ImGui::SameLine();
        ImGui::TextColored(mutedText, "同步中...");
    }

    if (!snap.lastActionMessage.empty()) {
        ImGui::Spacing();
        ImGui::TextColored(snap.lastActionOk ? okGreen : errRed, "%s", snap.lastActionMessage.c_str());
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    // Plugin List
    ImGui::Text("已安装 RE 插件 (%zu)", snap.plugins.size());
    ImGui::SameLine();
    ImGui::TextColored(mutedText, "勾选后写入 profile.json 并触发 reload-profile");
    ImGui::Spacing();

    if (snap.plugins.empty()) {
        ImGui::TextColored(mutedText, snap.hasPolled
            ? "未在 gakumas-local/re/plugins 下发现 RE 插件。"
            : "正在扫描已安装的 RE 插件...");
        return;
    }

    const ImGuiTableFlags tableFlags = ImGuiTableFlags_BordersInnerH |
        ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_ScrollY;
    const float listHeight = (std::max)(180.0f, ImGui::GetContentRegionAvail().y);
    if (ImGui::BeginTable("re_plugins_table", 4, tableFlags, ImVec2(0.0f, listHeight))) {
        ImGui::TableSetupColumn("启用", ImGuiTableColumnFlags_WidthFixed, 44.0f);
        ImGui::TableSetupColumn("插件", ImGuiTableColumnFlags_WidthStretch, 0.36f);
        ImGui::TableSetupColumn("版本 / 运行态", ImGuiTableColumnFlags_WidthStretch, 0.28f);
        ImGui::TableSetupColumn("说明", ImGuiTableColumnFlags_WidthStretch, 0.36f);
        ImGui::TableHeadersRow();

        for (const auto& plugin : snap.plugins) {
            ImGui::TableNextRow();
            ImGui::PushID(plugin.id.c_str());

            // Column 0: profile checkbox
            ImGui::TableSetColumnIndex(0);
            bool enabled = plugin.profileEnabled;
            if (ImGui::Checkbox("##enabled", &enabled)) {
                worker.RequestTogglePlugin(plugin.id, enabled);
            }

            // Column 1: name & id
            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(plugin.name.c_str());
            ImGui::TextColored(mutedText, "%s", plugin.id.c_str());

            // Column 2: version & runtime state
            ImGui::TableSetColumnIndex(2);
            if (!plugin.version.empty()) {
                ImGui::Text("v%s", plugin.version.c_str());
                ImGui::SameLine();
            }
            if (plugin.runtimeActive && !plugin.profileEnabled) {
                ImGui::TextColored(warnAmber, "待重启停用");
            } else if (plugin.runtimeActive) {
                ImGui::TextColored(okGreen, "运行中");
            } else if (plugin.profileEnabled && snap.pipeConnected) {
                ImGui::TextColored(warnAmber, "需重启生效");
            } else if (plugin.profileEnabled) {
                ImGui::TextColored(brandAccent, "配置已启用");
            } else {
                ImGui::TextColored(mutedText, "已停用");
            }
            if (plugin.requiresRestart) {
                ImGui::TextColored(mutedText, "[需重启]");
            } else {
                ImGui::TextColored(mutedText, "[支持热切换]");
            }

            // Column 3: punchline / warning / details
            ImGui::TableSetColumnIndex(3);
            if (!plugin.warning.empty()) {
                ImGui::TextColored(errRed, "%s", plugin.warning.c_str());
            } else if (!plugin.details.empty()) {
                for (const auto& line : plugin.details) {
                    ImGui::TextWrapped("%s", line.c_str());
                }
            } else if (!plugin.punchline.empty()) {
                ImGui::TextWrapped("%s", plugin.punchline.c_str());
            } else {
                ImGui::TextColored(mutedText, "-");
            }

            ImGui::PopID();
        }
        ImGui::EndTable();
    }
}

} // namespace GakuLocalifyReHost
