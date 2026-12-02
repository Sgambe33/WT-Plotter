#include "replay_manager.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <ctime>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#include "app_paths.h"
#include "logger.h"
#include "server_replay.h"

namespace {
    struct ParseRequest {
        std::string key;                // replay_db::PathKey
        std::filesystem::path file;
        int64_t size = 0;
        int64_t mtime = 0;
        int recorderPid = -1; // server replays: the local replay's recorder
        std::string opened; // Preferences::openedReplays entry, if any
    };

    std::mutex g_mutex;
    std::condition_variable g_cv;
    std::thread g_worker;
    bool g_stop = false;

    std::deque<ParseRequest> g_queue;
    std::string g_currentKey; // "" = idle
    std::unordered_set<std::string> g_discarded;
    ReplayScanProgress g_progress;
    uint64_t g_generation = 0;
    uint64_t g_listVersion = 0;

    std::unordered_map<std::string, replay_db::Summary> g_summaries;
    std::unordered_map<std::string, std::shared_ptr<const replay_parser::Replay>> g_loaded;
    std::unordered_map<int, ParseRequest> g_filesById;
    std::unordered_map<std::string, std::shared_ptr<const replay_parser::Replay>> g_merged;

    std::string ServerKey(const std::string &sessionHex) { return "server/" + sessionHex; }

    int IdOf(const std::string &key) { return static_cast<int>(std::hash<std::string>{}(key)); }

    // Total size of the parts, newest part time
    void FolderStamp(const std::filesystem::path &dir, int64_t &size, int64_t &mtime) {
        size = mtime = 0;
        std::error_code ec;
        for (const auto &e: std::filesystem::directory_iterator(dir, ec)) {
            if (e.path().extension() != ".wrpl") {
                continue;
            }
            int64_t s = 0, t = 0;
            replay_db::FileStamp(e.path(), s, t);
            size += s;
            mtime = std::max(mtime, t);
        }
    }

    // Caller holds g_mutex.
    void PrioritizeLocked(const ParseRequest &req, bool alreadyCounted) {
        if (g_currentKey == req.key) {
            return;
        }
        for (auto it = g_queue.begin(); it != g_queue.end(); ++it) {
            if (it->key == req.key) {
                g_queue.erase(it);
                break;
            }
        }
        g_queue.push_front(req);
        if (g_progress.done >= g_progress.total) {
            g_progress = {1, 0};
        } else if (!alreadyCounted) {
            ++g_progress.total;
        }
        g_cv.notify_one();
    }

    bool IsFresh(const replay_db::Summary &s, int64_t size, int64_t mtime) {
        return s.fileSize == size && s.fileMtime == mtime && s.parserVersion == replay_parser::PARSER_OUTPUT_VERSION;
    }

    // Server replay files are deleted once cached: only the parser version tells it is current
    bool IsFreshServer(const replay_db::Summary &s) { return s.parserVersion == replay_parser::PARSER_OUTPUT_VERSION; }

    // The server keeps replays for a limited time: older battles aren't auto-downloaded
    constexpr uint32_t AUTO_DOWNLOAD_MAX_AGE_S = 30 * 24 * 3600;

    bool AutoDownloadWanted(uint32_t startTime) {
        if (!g_AppState.prefs.autoDownloadServerReplay || startTime == 0) {
            return false;
        }
        const auto now = static_cast<int64_t>(std::time(nullptr));
        return now - static_cast<int64_t>(startTime) < AUTO_DOWNLOAD_MAX_AGE_S;
    }

    // A server replay downloaded during the battle has only its start: download it again for a while
    constexpr uint32_t RECENT_BATTLE_S = 2 * 3600;
    constexpr auto INCOMPLETE_RETRY = std::chrono::minutes(3);
    std::unordered_map<std::string, std::chrono::steady_clock::time_point> g_incompleteRetry;

    bool RecentBattle(uint32_t startTime) {
        const auto now = static_cast<int64_t>(std::time(nullptr));
        return startTime != 0 && now - static_cast<int64_t>(startTime) < RECENT_BATTLE_S;
    }

    void RetryIncomplete(const std::string &session) {
        const auto now = std::chrono::steady_clock::now();
        {
            std::lock_guard lock(g_mutex);
            auto it = g_incompleteRetry.find(session);
            if (it != g_incompleteRetry.end() && now - it->second < INCOMPLETE_RETRY) {
                return;
            }
            g_incompleteRetry[session] = now;
        }
        if (server_replay::Status(session).state == server_replay::DownloadStatus::State::None) {
            server_replay::Request(session);
        }
    }

    bool IsFreshFor(const replay_db::Summary &s, const std::string &key, int64_t size, int64_t mtime) {
        return key.starts_with("server/") ? IsFreshServer(s) : IsFresh(s, size, mtime);
    }

    bool IsQueued(const std::string &key) {
        for (const auto &r: g_queue) {
            if (r.key == key) {
                return true;
            }
        }
        return false;
    }

    void WorkerLoop() {
        // Load the game data now: names are translated from it, also for cached replays
        if (std::string error; !replay_parser::Init(GetGameDirectory(), &error)) {
            app_log::error(error);
        }
        for (;;) {
            ParseRequest req;
            uint64_t generation;
            {
                std::unique_lock lock(g_mutex);
                g_cv.wait(lock, [] { return g_stop || !g_queue.empty(); });
                if (g_stop) {
                    return;
                }
                req = std::move(g_queue.front());
                g_queue.pop_front();
                g_currentKey = req.key;
                generation = g_generation;
            }

            std::string error;
            auto parsed = std::make_shared<replay_parser::Replay>();
            const bool ok = replay_parser::Init(GetGameDirectory(), &error) &&
                            replay_parser::ParseFull(req.file, *parsed, &error, req.recorderPid);

            replay_db::Summary summary;
            if (ok) {
                summary = replay_db::MakeSummary(req.key, req.size, req.mtime, *parsed);
            } else {
                summary.path = req.key;
                summary.fileSize = req.size;
                summary.fileMtime = req.mtime;
                summary.parserVersion = replay_parser::PARSER_OUTPUT_VERSION;
                summary.error = error;
                summary.oldFormat = error.find("magic") != std::string::npos;
                if (!summary.oldFormat) {
                    app_log::error("Replay parse failed: " + error);
                }
            }
            // A failed Init (wrong game folder) is not a property of the file
            const bool cacheable = ok || replay_parser::IsInitialized();
            if (cacheable) {
                replay_db::Save(summary, ok ? parsed.get() : nullptr);
            }

            const bool local = !req.key.starts_with("server/");
            if (ok && !local && cacheable) {
                server_replay::Remove(req.key.substr(7));
            }

            ParseRequest serverReq;
            if (ok && local && !parsed->sessionIdHex.empty() &&
                server_replay::Status(parsed->sessionIdHex).state == server_replay::DownloadStatus::State::Ready) {
                serverReq = {ServerKey(parsed->sessionIdHex), server_replay::Folder(parsed->sessionIdHex)};
                serverReq.recorderPid = parsed->recorderPid;
                FolderStamp(serverReq.file, serverReq.size, serverReq.mtime);
            }

            const std::string autoSession =
                ok && local && !parsed->serverReplay && AutoDownloadWanted(parsed->startTime) ? parsed->sessionIdHex
                                                                                              : std::string{};

            std::lock_guard lock(g_mutex);
            if (!autoSession.empty()) {
                auto server = g_summaries.find(ServerKey(autoSession));
                if ((server == g_summaries.end() || !IsFreshServer(server->second)) &&
                    server_replay::Status(autoSession).state == server_replay::DownloadStatus::State::None) {
                    server_replay::Request(autoSession);
                }
            }
            if (g_discarded.erase(req.key)) {
                // Deleted while being parsed (the delete may have run before Save)
                replay_db::Delete({req.key});
                if (generation == g_generation) {
                    ++g_progress.done;
                }
                g_currentKey.clear();
                continue;
            }
            g_summaries[req.key] = summary;
            ++g_listVersion;
            if (!local) {
                g_merged.erase(req.key);
            }
            if (ok) {
                g_loaded[req.key] = std::move(parsed);
            }
            if (generation == g_generation) {
                ++g_progress.done;
                if (!serverReq.key.empty() && !IsQueued(serverReq.key)) {
                    auto it = g_summaries.find(serverReq.key);
                    if (it == g_summaries.end() || !IsFreshServer(it->second)) {
                        g_queue.push_back(serverReq);
                        ++g_progress.total;
                    }
                }
            }
            g_currentKey.clear();
        }
    }

    // Called on the download thread
    void QueueDownloadedServerReplay(const std::string &session) {
        std::filesystem::path localFile;
        bool opened = false;
        {
            std::lock_guard lock(g_mutex);
            const std::string key = ServerKey(session);
            if (g_currentKey == key || IsQueued(key)) {
                return;
            }
            opened = g_filesById.contains(IdOf(key));
            for (const auto &[id, req]: g_filesById) {
                auto it = g_summaries.find(req.key);
                if (req.key != key && it != g_summaries.end() && it->second.sessionId == session) {
                    localFile = req.file;
                }
            }
        }
        replay_parser::Replay header;
        if (!localFile.empty() && !replay_parser::ParseHeader(localFile, header)) {
            localFile.clear();
        }
        if (localFile.empty() && !opened) {
            return;
        }
        ParseRequest req{ServerKey(session), server_replay::Folder(session)};
        req.recorderPid = localFile.empty() ? -1 : header.recorderPid;
        FolderStamp(req.file, req.size, req.mtime);
        std::lock_guard lock(g_mutex);
        if (g_currentKey == req.key || IsQueued(req.key)) {
            return;
        }
        g_queue.push_back(req);
        if (g_progress.done >= g_progress.total) {
            g_progress = {1, 0};
        } else {
            ++g_progress.total;
        }
        g_cv.notify_one();
    }

    // A .wrpl file, a server replay folder, or "server/<session>". False if it is gone.
    bool OpenedRequest(const std::string &entry, ParseRequest &req) {
        req = {};
        req.opened = entry;
        if (entry.starts_with("server/")) {
            req.key = entry;
            req.file = server_replay::Folder(entry.substr(7));
            FolderStamp(req.file, req.size, req.mtime);
            return true;
        }
        const std::filesystem::path path = PathFromUtf8(entry);
        std::error_code ec;
        if (std::filesystem::is_directory(path, ec)) {
            req.key = replay_db::PathKey(path);
            req.file = path;
            FolderStamp(path, req.size, req.mtime);
            return true;
        }
        if (!std::filesystem::is_regular_file(path, ec)) {
            return false;
        }
        req.key = replay_db::PathKey(path);
        req.file = path;
        replay_db::FileStamp(path, req.size, req.mtime);
        return true;
    }

    void StartDateTime(uint32_t startTime, std::string &date, std::string &time) {
        const std::time_t t = startTime;
        std::tm tm{};
#ifdef _WIN32
        localtime_s(&tm, &t);
#else
        localtime_r(&t, &tm);
#endif
        char d[16], h[16];
        std::strftime(d, sizeof(d), "%Y.%m.%d", &tm);
        std::strftime(h, sizeof(h), "%H.%M.%S", &tm);
        date = d;
        time = h;
    }

    // "#2026.01.21 22.57.15.wrpl" (client) or "2026.01.21 22.57.15.wrpl" (server); else the file time
    bool SplitDateTime(const std::filesystem::path &file, std::string &date, std::string &time) {
        std::string stem = file.stem().string();
        if (!stem.empty() && stem[0] == '#') {
            stem.erase(0, 1);
        }
        const bool looksDated = stem.size() >= 19 && stem[4] == '.' && stem[7] == '.' && stem[10] == ' ' &&
                                stem[13] == '.' && stem[16] == '.';
        if (looksDated) {
            date = stem.substr(0, 10);
            time = stem.substr(11, 8);
            return true;
        }
        std::error_code ec;
        const auto ftime = std::filesystem::last_write_time(file, ec);
        if (ec) {
            return false;
        }
        const std::time_t t = std::chrono::system_clock::to_time_t(
            std::chrono::clock_cast<std::chrono::system_clock>(ftime));
        std::tm tm{};
#ifdef _WIN32
        localtime_s(&tm, &t);
#else
        localtime_r(&t, &tm);
#endif
        char d[16], h[16];
        std::strftime(d, sizeof(d), "%Y.%m.%d", &tm);
        std::strftime(h, sizeof(h), "%H.%M.%S", &tm);
        date = d;
        time = h;
        return true;
    }
}

int OpenReplay(const std::string &entry) {
    ParseRequest req;
    if (!OpenedRequest(entry, req)) {
        return -1;
    }
    auto &opened = g_AppState.prefs.openedReplays;
    if (std::find(opened.begin(), opened.end(), entry) == opened.end()) {
        opened.push_back(entry);
        SavePreferences(g_AppState.prefs);
    }
    LoadReplaysFromDisk();
    const int id = IdOf(req.key);
    std::lock_guard lock(g_mutex);
    auto sumIt = g_summaries.find(req.key);
    const bool needsParse = !req.key.starts_with("server/") && (sumIt == g_summaries.end() || !IsFresh(sumIt->second, req.size, req.mtime));
    if (needsParse) {
        PrioritizeLocked(g_filesById[id], true);
    }
    return id;
}

void ForgetOpenedReplay(const std::string &entry) {
    std::erase(g_AppState.prefs.openedReplays, entry);
    SavePreferences(g_AppState.prefs);
    LoadReplaysFromDisk();
}

void SetNamesLanguage(const std::string &code) {
    const std::string language = code.empty() ? "en" : code;
    replay_parser::SetDisplayLanguage(language, AssetPath("locales/vehicles_" + language + ".json"),
                                      AssetPath("locales/game_" + language + ".json"));
}

std::filesystem::path GetGameDirectory() {
    if (!g_AppState.prefs.gamePath.empty()) {
        return PathFromUtf8(g_AppState.prefs.gamePath);
    }
    return PathFromUtf8(g_AppState.prefs.replayPath).parent_path();
}

void LoadReplaysFromDisk() {
    const std::filesystem::path folder = PathFromUtf8(g_AppState.prefs.replayPath);

    std::vector<ParseRequest> stale;
    std::unordered_map<int, ParseRequest> filesById;
    bool scanned = false;
    try {
        for (auto const &entry: std::filesystem::directory_iterator{folder}) {
            if (!entry.is_regular_file() || entry.path().extension() != ".wrpl") {
                continue;
            }
            ParseRequest req{replay_db::PathKey(entry.path()), entry.path()};
            replay_db::FileStamp(entry.path(), req.size, req.mtime);
            filesById[IdOf(req.key)] = req;
        }
        scanned = true;
    } catch (const std::filesystem::filesystem_error &e) {
        app_log::error(std::string("Error reading the replay folder: ") + e.what());
    }
    for (const auto &entry: g_AppState.prefs.openedReplays) {
        if (ParseRequest req; OpenedRequest(entry, req)) {
            filesById[IdOf(req.key)] = req;
        }
    }
    g_AppState.replaysLoaded = scanned;

    std::lock_guard lock(g_mutex);
    if (g_summaries.empty()) {
        g_summaries = replay_db::LoadAllSummaries();
    }
    // Not when the folder can't be read, so a wrong path doesn't wipe the cache
    if (scanned) {
        std::unordered_set<std::string> present;
        for (const auto &[id, req]: filesById) {
            present.insert(req.key);
        }
        std::vector<std::string> gone;
        std::unordered_set<std::string> sessions;
        for (const auto &[key, summary]: g_summaries) {
            if (!key.starts_with("server/") && present.contains(key) && !summary.sessionId.empty()) {
                sessions.insert(summary.sessionId);
            }
        }
        for (const auto &[key, summary]: g_summaries) {
            const bool keep = present.contains(key) || (key.starts_with("server/") && sessions.contains(key.substr(7)));
            if (!keep) {
                gone.push_back(key);
            }
        }
        for (const auto &key: gone) {
            g_summaries.erase(key);
            g_loaded.erase(key);
        }
        if (!gone.empty()) {
            replay_db::Delete(gone);
            app_log::info("Removed " + std::to_string(gone.size()) + " replays from the cache (deleted or in another folder)");
        }
        for (const auto &[key, summary]: g_summaries) {
            if (key.starts_with("server/") && summary.ok && IsFreshServer(summary)) {
                server_replay::Remove(key.substr(7));
            }
        }
    }
    for (const auto &[id, req]: filesById) {
        auto it = g_summaries.find(req.key);
        if (req.key.starts_with("server/")) {
            if (it != g_summaries.end() && IsFreshServer(it->second) &&
                !(it->second.ok && it->second.result == replay_db::Result::Unknown && RecentBattle(it->second.startTime))) {
                continue;
            }
            const std::string session = req.key.substr(7);
            if (server_replay::Status(session).state == server_replay::DownloadStatus::State::Ready) {
                stale.push_back(req);
            } else {
                server_replay::Request(session);
            }
            continue;
        }
        if (it == g_summaries.end() || !IsFresh(it->second, req.size, req.mtime)) {
            stale.push_back(req);
        }
    }
    // Server replays downloaded but not cached yet (the app closed first)
    {
        std::unordered_set<std::string> staleKeys;
        for (const auto &req: stale) {
            staleKeys.insert(req.key);
        }
        for (const auto &[id, req]: filesById) {
            auto it = g_summaries.find(req.key);
            if (it == g_summaries.end() || !it->second.ok || it->second.sessionId.empty() || staleKeys.contains(req.key)) {
                continue;
            }
            const std::string &session = it->second.sessionId;
            auto server = g_summaries.find(ServerKey(session));
            if (server != g_summaries.end() && IsFreshServer(server->second)) {
                continue;
            }
            if (server_replay::Status(session).state != server_replay::DownloadStatus::State::Ready) {
                continue;
            }
            replay_parser::Replay header;
            if (!replay_parser::ParseHeader(req.file, header)) {
                continue;
            }
            ParseRequest serverReq{ServerKey(session), server_replay::Folder(session)};
            serverReq.recorderPid = header.recorderPid;
            FolderStamp(serverReq.file, serverReq.size, serverReq.mtime);
            stale.push_back(serverReq);
        }
    }
    // Re-download server replays cached by an older parser and, with auto-download, recent ones; newest first
    {
        std::vector<std::pair<uint32_t, std::string>> wanted;
        for (const auto &[id, req]: filesById) {
            if (req.key.starts_with("server/")) {
                continue;
            }
            auto it = g_summaries.find(req.key);
            if (it == g_summaries.end() || !it->second.ok || it->second.sessionId.empty()) {
                continue;
            }
            const std::string &session = it->second.sessionId;
            auto server = g_summaries.find(ServerKey(session));
            const bool outdated = server != g_summaries.end() && !IsFreshServer(server->second);
            const bool missing = server == g_summaries.end() && AutoDownloadWanted(it->second.startTime);
            if (outdated || missing) {
                wanted.emplace_back(it->second.startTime, session);
            }
        }
        std::sort(wanted.begin(), wanted.end(), std::greater<>());
        for (const auto &[start, session]: wanted) {
            if (server_replay::Status(session).state == server_replay::DownloadStatus::State::None) {
                server_replay::Request(session);
            }
        }
    }

    std::sort(stale.begin(), stale.end(), [](const ParseRequest &a, const ParseRequest &b) {
        return a.file.filename() > b.file.filename();
    });
    ++g_generation;
    ++g_listVersion;
    g_filesById = std::move(filesById);
    g_queue.assign(stale.begin(), stale.end());
    g_progress = {static_cast<int>(stale.size()), 0};
    for (const auto &req: stale) {
        g_loaded.erase(req.key);
    }
    std::erase_if(g_loaded, [](const auto &kv) { return kv.first.starts_with("server/"); });
    g_merged.clear();
    g_cv.notify_one();
}

void RefreshReplayList() {
    static uint64_t built = UINT64_MAX;
    std::lock_guard lock(g_mutex);
    if (built == g_listVersion) {
        return;
    }
    built = g_listVersion;

    // A server replay is folded into its battle's row
    g_AppState.replaysByDate.clear();
    for (const auto &[id, req]: g_filesById) {
        auto summary = g_summaries.find(req.key);
        if (summary == g_summaries.end()) {
            continue;
        }
        ReplayFile replay;
        if (!SplitDateTime(req.file, replay.date, replay.time)) {
            if (summary->second.startTime == 0) {
                continue;
            }
            StartDateTime(summary->second.startTime, replay.date, replay.time);
        }
        replay.fullPath = req.file;
        replay.filename = PathToUtf8(req.file.filename());
        replay.isServerReplay = !replay.filename.empty() && replay.filename[0] != '#';
        replay.id = id;
        replay.summary = summary->second;
        // The server replay knows the result even when the recording stopped early
        if (replay.summary.ok && !replay.summary.sessionId.empty()) {
            auto server = g_summaries.find(ServerKey(replay.summary.sessionId));
            if (server != g_summaries.end() && server->second.ok && server->second.result != replay_db::Result::Unknown) {
                replay.summary.result = server->second.result;
            }
        }
        g_AppState.replaysByDate[replay.date].push_back(std::move(replay));
    }
    for (auto &[date, replays]: g_AppState.replaysByDate) {
        std::sort(replays.begin(), replays.end(), [](const ReplayFile &a, const ReplayFile &b) { return a.time < b.time; });
    }
}

const ReplayFile *FindReplayById(int replayId) {
    for (const auto &[date, replays]: g_AppState.replaysByDate) {
        for (const auto &replay: replays) {
            if (replay.id == replayId) {
                return &replay;
            }
        }
    }
    return nullptr;
}

void StartReplayParser() {
    std::lock_guard lock(g_mutex);
    if (g_worker.joinable()) {
        return;
    }
    g_stop = false;
    g_worker = std::thread(WorkerLoop);
    server_replay::SetOnDownloaded(QueueDownloadedServerReplay);
}

void StopReplayParser() {
    {
        std::lock_guard lock(g_mutex);
        g_stop = true;
    }
    g_cv.notify_all();
    if (g_worker.joinable()) {
        g_worker.join();
    }
}

ReplayParseStatus GetReplayParseStatus(int replayId) {
    std::unique_lock lock(g_mutex);
    auto fileIt = g_filesById.find(replayId);
    if (fileIt == g_filesById.end()) {
        return {};
    }
    const ParseRequest &req = fileIt->second;

    if (auto it = g_loaded.find(req.key); it != g_loaded.end()) {
        return {ReplayParseStatus::State::Ready, {}, false, it->second};
    }

    auto sumIt = g_summaries.find(req.key);
    if (sumIt != g_summaries.end() && IsFreshFor(sumIt->second, req.key, req.size, req.mtime)) {
        const replay_db::Summary summary = sumIt->second;
        if (!summary.ok) {
            return {ReplayParseStatus::State::Failed, summary.error, summary.oldFormat, nullptr};
        }
        lock.unlock(); // JSON decoding takes a few ms: don't block the worker
        auto data = replay_db::LoadReplay(req.key);
        lock.lock();
        if (data) {
            g_loaded[req.key] = data;
            return {ReplayParseStatus::State::Ready, {}, false, std::move(data)};
        }
    }

    if (req.key.starts_with("server/") &&
        server_replay::Status(req.key.substr(7)).state != server_replay::DownloadStatus::State::Ready) {
        return {ReplayParseStatus::State::Parsing, {}, false, nullptr};
    }

    const bool wasCounted = IsQueued(req.key) || sumIt == g_summaries.end() || !IsFreshFor(sumIt->second, req.key, req.size, req.mtime);
    PrioritizeLocked(req, wasCounted);
    return {ReplayParseStatus::State::Parsing, {}, false, nullptr};
}

ReplayScanProgress GetReplayScanProgress() {
    std::lock_guard lock(g_mutex);
    ReplayScanProgress progress = g_progress;
    if (!g_currentKey.empty()) {
        progress.current = g_currentKey.starts_with("server/") ? g_currentKey
                                                                 : g_currentKey.substr(g_currentKey.find_last_of('/') + 1);
    }
    return progress;
}

bool IsReplayParserBusy() {
    std::lock_guard lock(g_mutex);
    return !g_queue.empty() || !g_currentKey.empty();
}

namespace {
    std::string SessionOf(int replayId, std::shared_ptr<const replay_parser::Replay> *local) {
        const ReplayParseStatus status = GetReplayParseStatus(replayId);
        if (status.state != ReplayParseStatus::State::Ready || !status.data) {
            return {};
        }
        if (local) {
            *local = status.data;
        }
        return status.data->sessionIdHex;
    }
}

ServerReplayStatus GetServerReplayStatus(int replayId) {
    using State = ServerReplayStatus::State;
    using Download = server_replay::DownloadStatus::State;
    ServerReplayStatus out;
    std::shared_ptr<const replay_parser::Replay> local;
    const std::string session = SessionOf(replayId, &local);
    if (session.empty() || local->serverReplay) {
        return out;
    }
    const std::string key = ServerKey(session);

    std::unique_lock lock(g_mutex);
    const auto sumIt = g_summaries.find(key);
    const bool cached = sumIt != g_summaries.end();
    const bool cachedOk = cached && sumIt->second.ok;
    const bool fresh = cached && IsFreshServer(sumIt->second);
    const std::string cachedError = cached ? sumIt->second.error : std::string{};
    // Downloaded before the battle ended: shorter than the local recording and without a result
    const bool incomplete = cachedOk && fresh && sumIt->second.result == replay_db::Result::Unknown &&
                            sumIt->second.lengthMs + 5000 < local->lengthMs;
    std::shared_ptr<const replay_parser::Replay> merged;
    if (auto it = g_merged.find(key); it != g_merged.end()) {
        merged = it->second;
    }
    lock.unlock();
    if (incomplete) {
        const auto download = server_replay::Status(session);
        if (download.state == server_replay::DownloadStatus::State::Ready) {
            ParseRequest req{key, server_replay::Folder(session)};
            req.recorderPid = local->recorderPid;
            FolderStamp(req.file, req.size, req.mtime);
            lock.lock();
            if (g_currentKey != req.key && !IsQueued(req.key)) {
                PrioritizeLocked(req, false);
            }
            lock.unlock();
            out.state = State::Parsing;
            return out;
        }
        if (download.state == server_replay::DownloadStatus::State::Queued ||
            download.state == server_replay::DownloadStatus::State::Downloading) {
            out.state = State::Downloading;
            out.parts = download.parts;
            out.bytes = download.bytes;
            return out;
        }
        if (RecentBattle(local->startTime)) {
            RetryIncomplete(session);
        }
        out.state = State::Incomplete;
        return out;
    }
    if (merged && fresh) { // every frame
        out.state = State::Ready;
        out.data = std::move(merged);
        return out;
    }

    // An outdated server copy isn't shown: it is downloaded again
    const auto download = server_replay::Status(session);
    out.parts = download.parts;
    out.bytes = download.bytes;
    bool parsing = false;
    if (download.state == Download::Ready && !fresh) {
        ParseRequest req{key, server_replay::Folder(session)};
        req.recorderPid = local->recorderPid;
        FolderStamp(req.file, req.size, req.mtime);
        lock.lock();
        if (g_currentKey != req.key) {
            PrioritizeLocked(req, IsQueued(req.key));
        }
        lock.unlock();
        parsing = true;
    } else if (cachedOk && !fresh && download.state == Download::None) {
        server_replay::Request(session);
    }

    if (cachedOk && fresh) {
        if (!merged) {
            lock.lock();
            std::shared_ptr<const replay_parser::Replay> server;
            if (auto it = g_loaded.find(key); it != g_loaded.end()) {
                server = it->second;
            }
            lock.unlock();
            if (!server) {
                server = replay_db::LoadReplay(key);
            }
            if (server) {
                auto m = std::make_shared<replay_parser::Replay>(*server);
                replay_parser::MergeLocal(*m, *local);
                merged = std::move(m);
                lock.lock();
                g_loaded[key] = server;
                g_merged[key] = merged;
                lock.unlock();
            }
        }
        if (merged) {
            out.state = State::Ready;
            out.data = std::move(merged);
            return out;
        }
    }
    if (parsing) {
        out.state = State::Parsing;
        return out;
    }
    if (cached && fresh) { // parsed with this parser, and it failed
        out.state = State::Failed;
        out.error = cachedError;
        return out;
    }
    switch (download.state) {
        case Download::Queued:
        case Download::Downloading: out.state = State::Downloading; break;
        case Download::NotAvailable: out.state = State::NotAvailable; break;
        case Download::Failed:
            out.state = State::DownloadFailed;
            out.error = download.error;
            break;
        default: break;
    }
    return out;
}

void RequestServerReplay(int replayId) {
    const std::string session = SessionOf(replayId, nullptr);
    if (!session.empty()) {
        server_replay::Request(session);
    }
}

ReplayParseStatus GetDisplayedReplay(int replayId) {
    ReplayParseStatus status = GetReplayParseStatus(replayId);
    if (status.state != ReplayParseStatus::State::Ready) {
        return status;
    }
    ServerReplayStatus server = GetServerReplayStatus(replayId);
    if (server.state == ServerReplayStatus::State::Ready && server.data) {
        status.data = std::move(server.data);
    }
    return status;
}

void DeleteReplayFromCache(int replayId) {
    std::vector<std::string> keys;
    {
        std::lock_guard lock(g_mutex);
        auto fileIt = g_filesById.find(replayId);
        if (fileIt == g_filesById.end()) {
            return;
        }
        const std::string key = fileIt->second.key;
        keys.push_back(key);
        if (const std::string opened = fileIt->second.opened; !opened.empty()) {
            std::erase(g_AppState.prefs.openedReplays, opened);
            SavePreferences(g_AppState.prefs);
            g_filesById.erase(fileIt);
        }
        if (auto it = g_summaries.find(key); it != g_summaries.end() && !it->second.sessionId.empty()) {
            keys.push_back(ServerKey(it->second.sessionId));
        }
        for (const auto &k: keys) {
            g_summaries.erase(k);
            g_loaded.erase(k);
            g_merged.erase(k);
            // a dropped request counts as done for the progress bar
            const auto dropped = std::erase_if(g_queue, [&k](const ParseRequest &r) { return r.key == k; });
            g_progress.done = std::min(g_progress.total, g_progress.done + static_cast<int>(dropped));
            if (g_currentKey == k) {
                g_discarded.insert(k);
            }
        }
        ++g_listVersion;
    }
    replay_db::Delete(keys);
    app_log::info("Deleted " + keys.front() + " from the replay cache");
}
