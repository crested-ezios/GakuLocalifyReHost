// SPDX-License-Identifier: MIT
// Shared named-pipe, plugin-catalog, and profile.json coordination helpers for GakuLocalifyReHost.

#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "GakuLanguage.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace GakuLocalifyReHost {

enum class ReControlCode {
    None = 0,
    Ok,
    CommandFailed,
    EmptyPluginId,
    PluginNotFound,
    SettingsNotObject,
    UnknownAction,
    TempFileOpenFailed,
    TempFileWriteFailed,
    ProfileReplaceFailed,
    PipeDisconnected,
    PipeBusy,
    PipeWriteFailed,
    PipeNoData,
    PipeParseFailed,
    StatusParseFailed,
    OpenPanelSent,
    OpenPanelFailed,
    PluginEnabledSaved,
    PluginDisabledSaved,
    SettingsUpdated,
};

struct ReStatusDetail {
    ReControlCode code{ReControlCode::None};
    uint32_t pid{0};
    uint32_t win32Error{0};
    std::string target;
    std::string detail;
    bool pipeConnected{false};
};

struct ReControlStrings {
    const char* ok;
    const char* commandFailed;
    const char* emptyPluginId;
    const char* pluginNotFoundPrefix;
    const char* settingsNotObject;
    const char* unknownActionPrefix;
    const char* tempFileOpenPrefix;
    const char* tempFileWriteFailed;
    const char* profileReplacePrefix;
    const char* pipeDisconnectedPrefix;
    const char* pipeDisconnectedHint;
    const char* pipeBusyPrefix;
    const char* pipeBusyHint;
    const char* pipeWriteFailedPrefix;
    const char* pipeNoData;
    const char* pipeParseFailedPrefix;
    const char* statusParseFailedPrefix;
    const char* openPanelSent;
    const char* openPanelFailed;
    const char* openPanelFailedPrefix;
    const char* pluginEnableSavedPrefix;
    const char* pluginEnableSavedSuffix;
    const char* pluginDisableSavedPrefix;
    const char* pluginDisableSavedSuffix;
    const char* settingsUpdatedPrefix;
    const char* settingsUpdatedSuffix;
    const char* pendingRestartOfflineSuffix;
};

inline const ReControlStrings& GetReControlStrings(uint32_t language) {
    static constexpr std::array<ReControlStrings, 4> kTable{{
        // 0 = English (GAKU_LANGUAGE_ENGLISH)
        {
            "OK",
            "Command failed.",
            "plugin_id is required.",
            "Installed RE plugin not found: ",
            "Settings must be a JSON object.",
            "Unknown action: ",
            "Failed to open temporary profile file: ",
            "Failed to write temporary profile file.",
            "Failed to replace profile.json",
            "Named pipe disconnected",
            "Ensure RE runtime is running.",
            "Named pipe busy",
            "Retry shortly.",
            "Failed to send command to RE named pipe",
            "RE named pipe returned no data.",
            "Failed to parse RE pipe response: ",
            "Failed to parse RE status response: ",
            "Requested RE panel (Ctrl+U).",
            "Failed to open RE panel.",
            "Failed to open RE panel: ",
            "Saved enable for ",
            "",
            "Saved disable for ",
            "",
            "Updated settings for ",
            "",
            " (pipe disconnected; applies on next launch).",
        },
        // 1 = Simplified Chinese (GAKU_LANGUAGE_SIMPLIFIED_CHINESE)
        {
            "成功",
            "命令执行失败。",
            "plugin_id 不能为空。",
            "未找到已安装的 RE 插件：",
            "settings 必须是 JSON 对象。",
            "未知操作：",
            "无法打开临时配置文件：",
            "写入临时配置文件失败。",
            "替换 profile.json 失败",
            "命名管道未连接",
            "请确认 RE 运行时已启动。",
            "命名管道忙",
            "请稍后重试。",
            "向 RE 命名管道发送命令失败",
            "RE 命名管道未返回数据。",
            "解析 RE 管道响应失败：",
            "解析 RE 状态响应失败：",
            "已请求弹出 RE 面板 (Ctrl+U)。",
            "打开 RE 面板失败。",
            "打开 RE 面板失败：",
            "已保存启用 ",
            "",
            "已保存停用 ",
            "",
            "已更新 ",
            " 配置",
            "（管道未连接，将在下次启动时生效）。",
        },
        // 2 = Traditional Chinese (GAKU_LANGUAGE_TRADITIONAL_CHINESE)
        {
            "成功",
            "命令執行失敗。",
            "plugin_id 不能為空。",
            "找不到已安裝的 RE 外掛：",
            "settings 必須是 JSON 物件。",
            "未知操作：",
            "無法開啟暫存設定檔：",
            "寫入暫存設定檔失敗。",
            "取代 profile.json 失敗",
            "具名管道未連線",
            "請確認 RE 執行階段已啟動。",
            "具名管道忙碌中",
            "請稍後重試。",
            "傳送命令至 RE 具名管道失敗",
            "RE 具名管道未傳回資料。",
            "解析 RE 管道回應失敗：",
            "解析 RE 狀態回應失敗：",
            "已請求開啟 RE 面板 (Ctrl+U)。",
            "開啟 RE 面板失敗。",
            "開啟 RE 面板失敗：",
            "已儲存啟用 ",
            "",
            "已儲存停用 ",
            "",
            "已更新 ",
            " 設定",
            "（管道未連線，將於下次啟動時生效）。",
        },
        // 3 = Japanese (GAKU_LANGUAGE_JAPANESE)
        {
            "OK",
            "コマンドの実行に失敗しました。",
            "plugin_id を指定してください。",
            "インストール済みの RE プラグインが見つかりません: ",
            "settings は JSON オブジェクトである必要があります。",
            "不明な操作です: ",
            "一時設定ファイルを開けませんでした: ",
            "一時設定ファイルの書き込みに失敗しました。",
            "profile.json の置換に失敗しました",
            "名前付きパイプが未接続です",
            "RE ランタイムが起動しているか確認してください。",
            "名前付きパイプがビジー状態です",
            "しばらくしてから再試行してください。",
            "RE 名前付きパイプへのコマンド送信に失敗しました",
            "RE 名前付きパイプからデータが返されませんでした。",
            "RE パイプ応答の解析に失敗しました: ",
            "RE 状態応答の解析に失敗しました: ",
            "RE パネルの表示を要求しました (Ctrl+U)。",
            "RE パネルを開けませんでした。",
            "RE パネルを開けませんでした: ",
            "",
            " の有効化を保存しました",
            "",
            " の無効化を保存しました",
            "",
            " の設定を更新しました",
            "（パイプ未接続のため次回起動時に適用）。",
        },
    }};
    const uint32_t idx = (language < kTable.size()) ? language : GAKU_LANGUAGE_ENGLISH;
    return kTable[idx];
}

inline std::string FormatControlMessage(const ReStatusDetail& info, uint32_t language) {
    const ReControlStrings& s = GetReControlStrings(language);
    switch (info.code) {
        case ReControlCode::None:
            return {};
        case ReControlCode::Ok:
            return info.detail.empty() ? std::string(s.ok) : info.detail;
        case ReControlCode::CommandFailed:
            return info.detail.empty() ? std::string(s.commandFailed) : info.detail;
        case ReControlCode::EmptyPluginId:
            return s.emptyPluginId;
        case ReControlCode::PluginNotFound:
            return std::string(s.pluginNotFoundPrefix) + info.target;
        case ReControlCode::SettingsNotObject:
            return s.settingsNotObject;
        case ReControlCode::UnknownAction:
            return std::string(s.unknownActionPrefix) + info.target;
        case ReControlCode::TempFileOpenFailed:
            return std::string(s.tempFileOpenPrefix) + info.target;
        case ReControlCode::TempFileWriteFailed:
            return s.tempFileWriteFailed;
        case ReControlCode::ProfileReplaceFailed:
            return std::string(s.profileReplacePrefix) +
                " (Win32=" + std::to_string(info.win32Error) + ")";
        case ReControlCode::PipeDisconnected:
            return std::string(s.pipeDisconnectedPrefix) +
                " (pid=" + std::to_string(info.pid) +
                ", Win32=" + std::to_string(info.win32Error) + "). " +
                s.pipeDisconnectedHint;
        case ReControlCode::PipeBusy:
            return std::string(s.pipeBusyPrefix) +
                " (pid=" + std::to_string(info.pid) +
                ", Win32=" + std::to_string(info.win32Error) + "). " +
                s.pipeBusyHint;
        case ReControlCode::PipeWriteFailed:
            return std::string(s.pipeWriteFailedPrefix) +
                " (Win32=" + std::to_string(info.win32Error) + ")";
        case ReControlCode::PipeNoData:
            return s.pipeNoData;
        case ReControlCode::PipeParseFailed:
            return std::string(s.pipeParseFailedPrefix) + info.detail;
        case ReControlCode::StatusParseFailed:
            return std::string(s.statusParseFailedPrefix) + info.detail;
        case ReControlCode::OpenPanelSent:
            return s.openPanelSent;
        case ReControlCode::OpenPanelFailed:
            return info.detail.empty()
                ? std::string(s.openPanelFailed)
                : (std::string(s.openPanelFailedPrefix) + info.detail);
        case ReControlCode::PluginEnabledSaved: {
            std::string msg = std::string(s.pluginEnableSavedPrefix) + info.target + s.pluginEnableSavedSuffix;
            if (info.pipeConnected) {
                if (!info.detail.empty()) msg += " -> " + info.detail;
            } else {
                msg += s.pendingRestartOfflineSuffix;
            }
            return msg;
        }
        case ReControlCode::PluginDisabledSaved: {
            std::string msg = std::string(s.pluginDisableSavedPrefix) + info.target + s.pluginDisableSavedSuffix;
            if (info.pipeConnected) {
                if (!info.detail.empty()) msg += " -> " + info.detail;
            } else {
                msg += s.pendingRestartOfflineSuffix;
            }
            return msg;
        }
        case ReControlCode::SettingsUpdated: {
            std::string msg = std::string(s.settingsUpdatedPrefix) + info.target + s.settingsUpdatedSuffix;
            if (info.pipeConnected) {
                if (!info.detail.empty()) msg += " -> " + info.detail;
            } else {
                msg += s.pendingRestartOfflineSuffix;
            }
            return msg;
        }
    }
    return {};
}

struct RePluginEntry {
    std::string id;
    std::string name;
    std::string version;
    std::string author;
    std::string punchline;
    bool requiresRestart{false};
    bool supportsHotEnable{true};
    bool supportsHotDisable{true};
    bool canReloadSettings{false};
    bool profileEnabled{false};
    bool runtimeActive{false};
    bool hasRuntimeState{false};
    int runtimeStateCode{0};
    std::vector<std::string> details;
    std::string warning;
    nlohmann::json settingsSchema = nlohmann::json::array();
};

struct ReLiveStatus {
    bool pipeConnected{false};
    std::string pipeSummary;
    std::string pipeError;
    ReStatusDetail pipeErrorDetail{};
    std::vector<RePluginEntry> plugins;
    std::map<std::string, std::string> globalWarnings;
    std::vector<std::string> enabledIds;
    nlohmann::json profileSettings = nlohmann::json::object();
};

struct ReCommandResult {
    bool ok{false};
    bool pipeConnected{false};
    bool reloadSuccess{false};
    std::string message;
    std::string pipeError;
    ReStatusDetail statusDetail{};
    ReStatusDetail pipeErrorDetail{};
    nlohmann::json reply = nlohmann::json::object();
};

namespace detail {

inline std::mutex& PipeMutex() {
    static std::mutex m;
    return m;
}

inline std::mutex& ProfileMutex() {
    static std::mutex m;
    return m;
}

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
    if (outText.size() >= 3 &&
        static_cast<unsigned char>(outText[0]) == 0xEF &&
        static_cast<unsigned char>(outText[1]) == 0xBB &&
        static_cast<unsigned char>(outText[2]) == 0xBF) {
        outText.erase(0, 3);
    }
    return true;
}

inline bool WriteFileUtf8Atomic(
    const std::filesystem::path& path,
    const std::string& content,
    ReStatusDetail& outError) {
    const std::filesystem::path tempPath = path.wstring() + L".tmp";
    {
        std::ofstream file(tempPath, std::ios::binary | std::ios::trunc);
        if (!file) {
            outError = {ReControlCode::TempFileOpenFailed, 0, 0, WideToUtf8(tempPath.wstring()), {}, false};
            return false;
        }
        file.write(content.data(), static_cast<std::streamsize>(content.size()));
        if (!file.good()) {
            outError = {ReControlCode::TempFileWriteFailed, 0, 0, {}, {}, false};
            return false;
        }
    }
    if (!MoveFileExW(tempPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD err = GetLastError();
        DeleteFileW(tempPath.c_str());
        outError = {ReControlCode::ProfileReplaceFailed, 0, static_cast<uint32_t>(err), {}, {}, false};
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
    ReStatusDetail& outError) {
    std::lock_guard<std::mutex> pipeLock(PipeMutex());
    const DWORD pid = ResolveRePipePid(reRoot);
    const std::wstring pipeName = L"\\\\.\\pipe\\gkms-localify-" + std::to_wstring(pid);

    HANDLE pipe = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 4; ++attempt) {
        WaitNamedPipeW(pipeName.c_str(), 400);
        pipe = CreateFileW(
            pipeName.c_str(),
            GENERIC_READ | GENERIC_WRITE,
            0,
            nullptr,
            OPEN_EXISTING,
            0,
            nullptr);
        if (pipe != INVALID_HANDLE_VALUE) break;
        const DWORD err = GetLastError();
        if (err != ERROR_PIPE_BUSY) {
            outError = {
                ReControlCode::PipeDisconnected,
                static_cast<uint32_t>(pid),
                static_cast<uint32_t>(err),
                {},
                {},
                false
            };
            return false;
        }
        Sleep(40);
    }
    if (pipe == INVALID_HANDLE_VALUE) {
        outError = {
            ReControlCode::PipeBusy,
            static_cast<uint32_t>(pid),
            static_cast<uint32_t>(GetLastError()),
            {},
            {},
            false
        };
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
        outError = {
            ReControlCode::PipeWriteFailed,
            static_cast<uint32_t>(pid),
            static_cast<uint32_t>(GetLastError()),
            {},
            {},
            false
        };
        return false;
    }
    FlushFileBuffers(pipe);

    outReplyLine.clear();
    char ch = 0;
    DWORD read = 0;
    while (ReadFile(pipe, &ch, 1, &read, nullptr) && read == 1) {
        if (ch == '\n') break;
        if (ch != '\r') outReplyLine.push_back(ch);
        if (outReplyLine.size() > 262144) break;
    }
    if (outReplyLine.empty()) {
        outError = {ReControlCode::PipeNoData, static_cast<uint32_t>(pid), 0, {}, {}, false};
        return false;
    }
    return true;
}

inline nlohmann::json ReadProfileJson(const std::filesystem::path& reRoot) {
    std::string text;
    if (!ReadFileUtf8(reRoot / L"profile.json", text)) {
        return nlohmann::json::object();
    }
    try {
        auto j = nlohmann::json::parse(text);
        if (j.is_object()) return j;
    } catch (...) {}
    return nlohmann::json::object();
}

inline std::set<std::string> ReadProfileEnabledIds(const std::filesystem::path& reRoot) {
    std::set<std::string> enabledIds;
    const auto j = ReadProfileJson(reRoot);
    if (j.contains("enabled") && j["enabled"].is_array()) {
        for (const auto& v : j["enabled"]) {
            if (v.is_string()) enabledIds.insert(v.get<std::string>());
        }
    }
    return enabledIds;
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
            item.canReloadSettings = j.value("canReloadSettings", false);
            if (j.contains("settings") && j["settings"].is_array()) {
                item.settingsSchema = j["settings"];
            }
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

inline std::string JoinWarningValue(const nlohmann::json& v) {
    if (v.is_string()) return v.get<std::string>();
    if (v.is_array()) {
        std::string joined;
        for (const auto& elem : v) {
            if (elem.is_string()) {
                if (!joined.empty()) joined += "; ";
                joined += elem.get<std::string>();
            }
        }
        return joined;
    }
    return {};
}

inline ReLiveStatus QueryLiveStatus(const std::filesystem::path& reRoot) {
    ReLiveStatus status;
    const auto profile = ReadProfileJson(reRoot);
    std::set<std::string> enabledSet;
    if (profile.contains("enabled") && profile["enabled"].is_array()) {
        for (const auto& v : profile["enabled"]) {
            if (v.is_string()) {
                const auto s = v.get<std::string>();
                if (enabledSet.insert(s).second) {
                    status.enabledIds.push_back(s);
                }
            }
        }
    }
    if (profile.contains("settings") && profile["settings"].is_object()) {
        status.profileSettings = profile["settings"];
    }
    status.plugins = ScanInstalledPlugins(reRoot, enabledSet);

    std::string reply;
    if (ExchangeNamedPipeJson(reRoot, R"({"command":"status"})", reply, status.pipeErrorDetail)) {
        status.pipeConnected = true;
        try {
            const auto j = nlohmann::json::parse(reply);
            status.pipeSummary = j.value("message", "");
            std::set<std::string> activeSet;
            if (j.contains("active") && j["active"].is_array()) {
                for (const auto& a : j["active"]) {
                    if (a.is_string()) activeSet.insert(a.get<std::string>());
                }
            }
            if (j.contains("warnings") && j["warnings"].is_object()) {
                for (const auto& [k, v] : j["warnings"].items()) {
                    const std::string msg = JoinWarningValue(v);
                    if (!msg.empty()) status.globalWarnings[k] = msg;
                }
            }
            for (auto& item : status.plugins) {
                item.runtimeActive = activeSet.count(item.id) > 0;
                if (status.globalWarnings.count(item.id)) item.warning = status.globalWarnings[item.id];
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
            status.pipeConnected = false;
            status.pipeErrorDetail = {ReControlCode::StatusParseFailed, 0, 0, {}, e.what(), false};
            status.pipeError = FormatControlMessage(status.pipeErrorDetail, GAKU_LANGUAGE_ENGLISH);
        }
    } else {
        status.pipeError = FormatControlMessage(status.pipeErrorDetail, GAKU_LANGUAGE_ENGLISH);
    }
    return status;
}

inline bool MutateProfileJsonAtomic(
    const std::filesystem::path& reRoot,
    const std::function<bool(nlohmann::json& profile, ReStatusDetail& err)>& mutator,
    ReStatusDetail& outError) {
    std::lock_guard<std::mutex> guard(ProfileMutex());
    const std::filesystem::path profilePath = reRoot / L"profile.json";
    const std::filesystem::path editLockPath = reRoot / L"profile.edit";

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

    struct LockGuard {
        HANDLE h;
        ~LockGuard() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
    } fileLock{lockHandle};

    nlohmann::json profile = nlohmann::json::object();
    std::string existingText;
    if (ReadFileUtf8(profilePath, existingText)) {
        try {
            profile = nlohmann::json::parse(existingText);
        } catch (...) {
            profile = nlohmann::json::object();
        }
    }
    if (!profile.is_object()) profile = nlohmann::json::object();

    if (!mutator(profile, outError)) {
        return false;
    }

    return WriteFileUtf8Atomic(profilePath, profile.dump(2), outError);
}

inline ReCommandResult SendPipeCommand(
    const std::filesystem::path& reRoot,
    const std::string& command,
    const std::string& pluginArg = "") {
    ReCommandResult res;
    nlohmann::json req = nlohmann::json::object();
    req["command"] = command;
    if (!pluginArg.empty()) req["plugin"] = pluginArg;

    std::string replyLine;
    if (!ExchangeNamedPipeJson(reRoot, req.dump(), replyLine, res.pipeErrorDetail)) {
        res.statusDetail = res.pipeErrorDetail;
        res.pipeError = FormatControlMessage(res.pipeErrorDetail, GAKU_LANGUAGE_ENGLISH);
        res.message = res.pipeError;
        return res;
    }
    res.pipeConnected = true;
    try {
        res.reply = nlohmann::json::parse(replyLine);
        res.ok = res.reply.value("success", false);
        res.reloadSuccess = res.ok;
        const std::string replyMsg = res.reply.value("message", "");
        res.statusDetail = {
            res.ok ? ReControlCode::Ok : ReControlCode::CommandFailed,
            0,
            0,
            command,
            replyMsg,
            true
        };
        res.message = FormatControlMessage(res.statusDetail, GAKU_LANGUAGE_ENGLISH);
    } catch (const std::exception& e) {
        res.ok = false;
        res.statusDetail = {ReControlCode::PipeParseFailed, 0, 0, command, e.what(), true};
        res.message = FormatControlMessage(res.statusDetail, GAKU_LANGUAGE_ENGLISH);
    }
    return res;
}

inline ReCommandResult SetPluginEnabled(
    const std::filesystem::path& reRoot,
    const std::string& pluginId,
    bool enable) {
    ReCommandResult res;
    if (pluginId.empty()) {
        res.statusDetail = {ReControlCode::EmptyPluginId, 0, 0, {}, {}, false};
        res.message = FormatControlMessage(res.statusDetail, GAKU_LANGUAGE_ENGLISH);
        return res;
    }

    if (enable) {
        const auto installed = ScanInstalledPlugins(reRoot, {});
        const bool exists = std::any_of(installed.begin(), installed.end(),
            [&](const RePluginEntry& e) { return e.id == pluginId; });
        if (!exists) {
            res.statusDetail = {ReControlCode::PluginNotFound, 0, 0, pluginId, {}, false};
            res.message = FormatControlMessage(res.statusDetail, GAKU_LANGUAGE_ENGLISH);
            return res;
        }
    }

    ReStatusDetail writeError;
    const bool wroteOk = MutateProfileJsonAtomic(reRoot, [&](nlohmann::json& profile, ReStatusDetail&) {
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
        return true;
    }, writeError);

    if (!wroteOk) {
        res.statusDetail = writeError;
        res.message = FormatControlMessage(res.statusDetail, GAKU_LANGUAGE_ENGLISH);
        return res;
    }

    const auto pipeRes = SendPipeCommand(reRoot, "reload-profile");
    res.pipeConnected = pipeRes.pipeConnected;
    res.pipeErrorDetail = pipeRes.pipeErrorDetail;
    res.pipeError = pipeRes.pipeError;
    res.reply = pipeRes.reply;
    res.reloadSuccess = pipeRes.pipeConnected ? pipeRes.ok : false;
    res.ok = pipeRes.pipeConnected ? pipeRes.ok : true;
    res.statusDetail = {
        enable ? ReControlCode::PluginEnabledSaved : ReControlCode::PluginDisabledSaved,
        0,
        0,
        pluginId,
        pipeRes.pipeConnected ? pipeRes.statusDetail.detail : std::string{},
        pipeRes.pipeConnected
    };
    res.message = FormatControlMessage(res.statusDetail, GAKU_LANGUAGE_ENGLISH);
    return res;
}

inline ReCommandResult UpdatePluginSettings(
    const std::filesystem::path& reRoot,
    const std::string& pluginId,
    const std::string& action,
    const nlohmann::json& settingsObj,
    bool replace,
    nlohmann::json& outEffectiveSettings) {
    ReCommandResult res;
    if (pluginId.empty()) {
        res.statusDetail = {ReControlCode::EmptyPluginId, 0, 0, {}, {}, false};
        res.message = FormatControlMessage(res.statusDetail, GAKU_LANGUAGE_ENGLISH);
        return res;
    }

    if (action == "get") {
        const auto profile = ReadProfileJson(reRoot);
        if (profile.contains("settings") && profile["settings"].is_object() &&
            profile["settings"].contains(pluginId) && profile["settings"][pluginId].is_object()) {
            outEffectiveSettings = profile["settings"][pluginId];
        } else {
            outEffectiveSettings = nlohmann::json::object();
        }
        res.ok = true;
        res.statusDetail = {ReControlCode::Ok, 0, 0, pluginId, {}, false};
        res.message = "ok";
        return res;
    }

    ReStatusDetail writeError;
    const bool wroteOk = MutateProfileJsonAtomic(reRoot, [&](nlohmann::json& profile, ReStatusDetail& err) {
        if (!profile.contains("settings") || !profile["settings"].is_object()) {
            profile["settings"] = nlohmann::json::object();
        }
        auto& allSettings = profile["settings"];
        if (action == "reset") {
            allSettings.erase(pluginId);
            outEffectiveSettings = nlohmann::json::object();
            return true;
        }
        if (action == "set") {
            if (!settingsObj.is_object()) {
                err = {ReControlCode::SettingsNotObject, 0, 0, pluginId, {}, false};
                return false;
            }
            if (replace || !allSettings.contains(pluginId) || !allSettings[pluginId].is_object()) {
                allSettings[pluginId] = settingsObj;
            } else {
                for (const auto& [k, v] : settingsObj.items()) {
                    if (v.is_null()) {
                        allSettings[pluginId].erase(k);
                    } else {
                        allSettings[pluginId][k] = v;
                    }
                }
            }
            outEffectiveSettings = allSettings[pluginId];
            return true;
        }
        err = {ReControlCode::UnknownAction, 0, 0, action, {}, false};
        return false;
    }, writeError);

    if (!wroteOk) {
        res.statusDetail = writeError;
        res.message = FormatControlMessage(res.statusDetail, GAKU_LANGUAGE_ENGLISH);
        return res;
    }

    const auto pipeRes = SendPipeCommand(reRoot, "reload-profile");
    res.pipeConnected = pipeRes.pipeConnected;
    res.pipeErrorDetail = pipeRes.pipeErrorDetail;
    res.pipeError = pipeRes.pipeError;
    res.reply = pipeRes.reply;
    res.reloadSuccess = pipeRes.pipeConnected ? pipeRes.ok : false;
    res.ok = pipeRes.pipeConnected ? pipeRes.ok : true;
    res.statusDetail = {
        ReControlCode::SettingsUpdated,
        0,
        0,
        pluginId,
        pipeRes.pipeConnected ? pipeRes.statusDetail.detail : std::string{},
        pipeRes.pipeConnected
    };
    res.message = FormatControlMessage(res.statusDetail, GAKU_LANGUAGE_ENGLISH);
    return res;
}

} // namespace detail
} // namespace GakuLocalifyReHost
