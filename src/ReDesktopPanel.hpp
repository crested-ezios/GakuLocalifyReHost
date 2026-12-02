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
#include "ReHostControl.hpp"
#include <imgui.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace GakuLocalifyReHost {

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
        auto live = detail::QueryLiveStatus(reRoot);
        std::lock_guard<std::mutex> lock(stateMutex_);
        snapshot_.hasPolled = true;
        snapshot_.lastRefreshTickMs = GetTickCount64();
        snapshot_.pipeConnected = live.pipeConnected;
        snapshot_.pipeSummary = std::move(live.pipeSummary);
        snapshot_.pipeError = std::move(live.pipeError);
        snapshot_.plugins = std::move(live.plugins);
        snapshot_.globalWarnings = std::move(live.globalWarnings);
    }

    void RunOpenPanel(const std::filesystem::path& reRoot) {
        const auto res = detail::SendPipeCommand(reRoot, "open-panel");
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            snapshot_.lastActionOk = res.ok;
            snapshot_.lastActionMessage = res.ok
                ? "已请求弹出 RE 游戏内面板 (Ctrl+U)"
                : (res.message.empty() ? "打开 RE 面板失败" : res.message);
        }
        RunRefresh(reRoot);
    }

    void RunTogglePlugin(const std::filesystem::path& reRoot, const std::string& pluginId, bool enable) {
        const auto res = detail::SetPluginEnabled(reRoot, pluginId, enable);
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            snapshot_.lastActionOk = res.ok;
            snapshot_.lastActionMessage = res.message;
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
