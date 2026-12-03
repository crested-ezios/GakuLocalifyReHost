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
#include "GakuLanguage.h"
#include "ReHostControl.hpp"
#include <imgui.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace GakuLocalifyReHost {

struct RePanelStrings {
    const char* labelReRuntime;
    const char* runtimeWaiting;
    const char* runtimeRunning;
    const char* runtimeFailedFmt;
    const char* labelHooks;
    const char* labelSharedHooks;
    const char* sharedConnected;
    const char* sharedUnavailable;
    const char* labelNamedPipe;
    const char* pipeConnected;
    const char* pipeDisconnected;
    const char* labelDirectory;
    const char* btnOpenPanel;
    const char* btnRefresh;
    const char* syncingText;
    const char* pluginsHeaderFmt;
    const char* pluginsEmpty;
    const char* pluginsScanning;
    const char* colEnabled;
    const char* colPlugin;
    const char* colState;
    const char* colDetails;
    const char* statePendingDisable;
    const char* stateRunning;
    const char* stateRestartRequired;
    const char* stateProfileEnabled;
    const char* stateDisabled;
    const char* tagRestartRequired;
    const char* tagHotToggle;
};

inline const RePanelStrings& GetRePanelStrings(uint32_t language) {
    static constexpr std::array<RePanelStrings, 4> kTable{{
        // 0 = English (GAKU_LANGUAGE_ENGLISH)
        {
            "RE runtime",
            "Waiting for Unity main thread",
            "Running",
            "Failed (%d)",
            "Hooks",
            "Shared hooks",
            "Connected",
            "Unavailable",
            "Named pipe",
            "Connected",
            "Disconnected",
            "Directory",
            "Open RE panel (Ctrl+U)",
            "Refresh status",
            "Syncing...",
            "Installed RE plugins (%zu)",
            "No RE plugins found under gakumas-local/re/plugins.",
            "Scanning installed RE plugins...",
            "Enabled",
            "Plugin",
            "Version / state",
            "Details",
            "Disable on restart",
            "Running",
            "Restart required",
            "Enabled in profile",
            "Disabled",
            "[Restart required]",
            "[Hot-toggle]",
        },
        // 1 = Simplified Chinese (GAKU_LANGUAGE_SIMPLIFIED_CHINESE)
        {
            "RE 运行时",
            "等待 Unity 主线程初始化",
            "运行中",
            "启动失败 (%d)",
            "Hooks",
            "共享 Hooks",
            "已接入",
            "未提供",
            "命名管道",
            "已连接",
            "未连接",
            "目录",
            "打开 RE 面板 (Ctrl+U)",
            "刷新状态",
            "同步中...",
            "已安装 RE 插件 (%zu)",
            "未在 gakumas-local/re/plugins 下发现 RE 插件。",
            "正在扫描已安装的 RE 插件...",
            "启用",
            "插件",
            "版本 / 运行态",
            "说明",
            "待重启停用",
            "运行中",
            "需重启生效",
            "配置已启用",
            "已停用",
            "[需重启]",
            "[支持热切换]",
        },
        // 2 = Traditional Chinese (GAKU_LANGUAGE_TRADITIONAL_CHINESE)
        {
            "RE 執行階段",
            "等待 Unity 主執行緒初始化",
            "執行中",
            "啟動失敗 (%d)",
            "Hooks",
            "共用 Hooks",
            "已接入",
            "未提供",
            "具名管道",
            "已連線",
            "未連線",
            "目錄",
            "開啟 RE 面板 (Ctrl+U)",
            "重新整理狀態",
            "同步中...",
            "已安裝 RE 外掛 (%zu)",
            "在 gakumas-local/re/plugins 下找不到 RE 外掛。",
            "正在掃描已安裝的 RE 外掛...",
            "啟用",
            "外掛",
            "版本 / 執行狀態",
            "說明",
            "待重新啟動停用",
            "執行中",
            "需重新啟動生效",
            "設定檔已啟用",
            "已停用",
            "[需重新啟動]",
            "[支援熱切換]",
        },
        // 3 = Japanese (GAKU_LANGUAGE_JAPANESE)
        {
            "RE ランタイム",
            "Unity メインスレッドの初期化待ち",
            "稼働中",
            "起動失敗 (%d)",
            "フック",
            "共有フック",
            "接続済み",
            "利用不可",
            "名前付きパイプ",
            "接続済み",
            "未接続",
            "ディレクトリ",
            "RE パネルを開く (Ctrl+U)",
            "状態を更新",
            "同期中...",
            "インストール済み RE プラグイン (%zu)",
            "gakumas-local/re/plugins に RE プラグインが見つかりません。",
            "インストール済み RE プラグインをスキャン中...",
            "有効",
            "プラグイン",
            "バージョン / 状態",
            "説明",
            "再起動後に無効",
            "稼働中",
            "再起動が必要",
            "設定で有効",
            "無効",
            "[再起動が必要]",
            "[ホット切替対応]",
        },
    }};
    const uint32_t idx = (language < kTable.size()) ? language : GAKU_LANGUAGE_ENGLISH;
    return kTable[idx];
}

struct ReDesktopSnapshot {
    bool bootAttempted{false};
    int bootStatus{-999};
    bool sharedHooksAvailable{false};
    size_t hookCount{0};
    std::string reRootUtf8;

    bool hasPolled{false};
    bool pipeConnected{false};
    std::string pipeSummary;
    ReStatusDetail pipeErrorDetail{};
    std::vector<RePluginEntry> plugins;
    std::map<std::string, std::string> globalWarnings;

    ReStatusDetail lastActionDetail{};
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
        snapshot_.pipeErrorDetail = std::move(live.pipeErrorDetail);
        snapshot_.plugins = std::move(live.plugins);
        snapshot_.globalWarnings = std::move(live.globalWarnings);
    }

    void RunOpenPanel(const std::filesystem::path& reRoot) {
        const auto res = detail::SendPipeCommand(reRoot, "open-panel");
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            snapshot_.lastActionOk = res.ok;
            if (res.ok) {
                snapshot_.lastActionDetail = ReStatusDetail{
                    ReControlCode::OpenPanelSent, 0, 0, {}, {}, res.pipeConnected};
            } else if (res.statusDetail.code != ReControlCode::None &&
                       res.statusDetail.code != ReControlCode::CommandFailed) {
                snapshot_.lastActionDetail = res.statusDetail;
            } else {
                snapshot_.lastActionDetail = ReStatusDetail{
                    ReControlCode::OpenPanelFailed, 0, 0, {}, res.statusDetail.detail, res.pipeConnected};
            }
        }
        RunRefresh(reRoot);
    }

    void RunTogglePlugin(const std::filesystem::path& reRoot, const std::string& pluginId, bool enable) {
        const auto res = detail::SetPluginEnabled(reRoot, pluginId, enable);
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            snapshot_.lastActionOk = res.ok;
            snapshot_.lastActionDetail = res.statusDetail;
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
    uint32_t language = GAKU_LANGUAGE_ENGLISH) {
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
    const RePanelStrings& s = GetRePanelStrings(language);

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

    // Compact 2-column runtime & pipe status table (wrapped value column prevents narrow clipping)
    const ImGuiTableFlags statusTableFlags = ImGuiTableFlags_SizingStretchProp;
    if (ImGui::BeginTable("re_status_table", 2, statusTableFlags)) {
        ImGui::TableSetupColumn("label", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableSetupColumn("value", ImGuiTableColumnFlags_WidthStretch, 1.0f);

        // RE runtime
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::TextColored(mutedText, "%s", s.labelReRuntime);
        ImGui::TableSetColumnIndex(1);
        if (!snap.bootAttempted) {
            ImGui::PushStyleColor(ImGuiCol_Text, warnAmber);
            ImGui::TextWrapped("%s", s.runtimeWaiting);
            ImGui::PopStyleColor();
        } else if (snap.bootStatus == 0) {
            ImGui::PushStyleColor(ImGuiCol_Text, okGreen);
            ImGui::TextWrapped("%s", s.runtimeRunning);
            ImGui::PopStyleColor();
        } else {
            char buf[96]{};
            std::snprintf(buf, sizeof(buf), s.runtimeFailedFmt, snap.bootStatus);
            ImGui::PushStyleColor(ImGuiCol_Text, errRed);
            ImGui::TextWrapped("%s", buf);
            ImGui::PopStyleColor();
        }

        // Hooks & shared hooks
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::TextColored(mutedText, "%s", s.labelHooks);
        ImGui::TableSetColumnIndex(1);
        {
            const std::string hooksText = std::to_string(snap.hookCount) + "  (" +
                s.labelSharedHooks + ": " +
                (snap.sharedHooksAvailable ? s.sharedConnected : s.sharedUnavailable) + ")";
            ImGui::TextWrapped("%s", hooksText.c_str());
        }

        // Named pipe
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::TextColored(mutedText, "%s", s.labelNamedPipe);
        ImGui::TableSetColumnIndex(1);
        if (snap.pipeConnected) {
            const std::string pipeText = snap.pipeSummary.empty()
                ? std::string(s.pipeConnected)
                : (std::string(s.pipeConnected) + " (" + snap.pipeSummary + ")");
            ImGui::PushStyleColor(ImGuiCol_Text, okGreen);
            ImGui::TextWrapped("%s", pipeText.c_str());
            ImGui::PopStyleColor();
        } else {
            const std::string pipeErr = FormatControlMessage(snap.pipeErrorDetail, language);
            const std::string pipeText = pipeErr.empty()
                ? std::string(s.pipeDisconnected)
                : (std::string(s.pipeDisconnected) + " (" + pipeErr + ")");
            ImGui::PushStyleColor(ImGuiCol_Text, warnAmber);
            ImGui::TextWrapped("%s", pipeText.c_str());
            ImGui::PopStyleColor();
        }

        // RE directory
        if (!snap.reRootUtf8.empty()) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextColored(mutedText, "%s", s.labelDirectory);
            ImGui::TableSetColumnIndex(1);
            ImGui::PushStyleColor(ImGuiCol_Text, mutedText);
            ImGui::TextWrapped("%s", snap.reRootUtf8.c_str());
            ImGui::PopStyleColor();
        }

        ImGui::EndTable();
    }

    ImGui::Spacing();

    // Primary actions (inherit active host theme colors)
    if (ImGui::Button(s.btnOpenPanel)) {
        worker.RequestOpenPanel();
    }
    ImGui::SameLine();
    if (ImGui::Button(s.btnRefresh)) {
        worker.RequestRefresh();
    }
    if (snap.busy) {
        ImGui::SameLine();
        ImGui::TextColored(mutedText, "%s", s.syncingText);
    }

    if (snap.lastActionDetail.code != ReControlCode::None) {
        const std::string actionMsg = FormatControlMessage(snap.lastActionDetail, language);
        if (!actionMsg.empty()) {
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Text, snap.lastActionOk ? okGreen : errRed);
            ImGui::TextWrapped("%s", actionMsg.c_str());
            ImGui::PopStyleColor();
        }
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    // Plugin list
    {
        char headerBuf[128]{};
        std::snprintf(headerBuf, sizeof(headerBuf), s.pluginsHeaderFmt, snap.plugins.size());
        ImGui::TextUnformatted(headerBuf);
    }
    ImGui::Spacing();

    if (snap.plugins.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, mutedText);
        ImGui::TextWrapped("%s", snap.hasPolled ? s.pluginsEmpty : s.pluginsScanning);
        ImGui::PopStyleColor();
        return;
    }

    const ImGuiTableFlags tableFlags = ImGuiTableFlags_BordersInnerH |
        ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_ScrollY;
    const float enabledColWidth = (std::max)(
        44.0f,
        ImGui::CalcTextSize(s.colEnabled).x + ImGui::GetStyle().CellPadding.x * 2.0f + 4.0f);
    const float listHeight = (std::max)(180.0f, ImGui::GetContentRegionAvail().y);
    if (ImGui::BeginTable("re_plugins_table", 4, tableFlags, ImVec2(0.0f, listHeight))) {
        ImGui::TableSetupColumn(s.colEnabled, ImGuiTableColumnFlags_WidthFixed, enabledColWidth);
        ImGui::TableSetupColumn(s.colPlugin, ImGuiTableColumnFlags_WidthStretch, 0.36f);
        ImGui::TableSetupColumn(s.colState, ImGuiTableColumnFlags_WidthStretch, 0.28f);
        ImGui::TableSetupColumn(s.colDetails, ImGuiTableColumnFlags_WidthStretch, 0.36f);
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
            ImGui::TextWrapped("%s", plugin.name.c_str());
            ImGui::PushStyleColor(ImGuiCol_Text, mutedText);
            ImGui::TextWrapped("%s", plugin.id.c_str());
            ImGui::PopStyleColor();

            // Column 2: version & runtime state
            ImGui::TableSetColumnIndex(2);
            if (!plugin.version.empty()) {
                ImGui::Text("v%s", plugin.version.c_str());
                ImGui::SameLine();
            }
            if (plugin.runtimeActive && !plugin.profileEnabled) {
                ImGui::TextColored(warnAmber, "%s", s.statePendingDisable);
            } else if (plugin.runtimeActive) {
                ImGui::TextColored(okGreen, "%s", s.stateRunning);
            } else if (plugin.profileEnabled && snap.pipeConnected) {
                ImGui::TextColored(warnAmber, "%s", s.stateRestartRequired);
            } else if (plugin.profileEnabled) {
                ImGui::TextColored(brandAccent, "%s", s.stateProfileEnabled);
            } else {
                ImGui::TextColored(mutedText, "%s", s.stateDisabled);
            }
            ImGui::TextColored(mutedText, "%s",
                plugin.requiresRestart ? s.tagRestartRequired : s.tagHotToggle);

            // Column 3: punchline / warning / details
            ImGui::TableSetColumnIndex(3);
            if (!plugin.warning.empty()) {
                ImGui::PushStyleColor(ImGuiCol_Text, errRed);
                ImGui::TextWrapped("%s", plugin.warning.c_str());
                ImGui::PopStyleColor();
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
