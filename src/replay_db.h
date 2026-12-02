#ifndef REPLAY_DB_H
#define REPLAY_DB_H

// SQLite cache of parsed replays (Documents/wtplotter/replays.sqlite3), keyed by file path or
// server/<session id>. Thread-safe.

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "replay_parser.h"

namespace replay_db {
    enum class Result { Unknown = 0, Victory = 1, Defeat = -1 };

    struct Summary {
        std::string path; // generic (forward-slash) path
        int64_t fileSize = 0;
        int64_t fileMtime = 0;
        int parserVersion = 0;

        bool ok = false;
        bool oldFormat = false; // older game version the parser can't read
        std::string error;

        std::string sessionId;
        std::string level;          // e.g. avg_egypt_sinai
        std::string locationName;
        std::string missionName;
        uint32_t startTime = 0;     // unix seconds
        uint32_t lengthMs = 0;
        std::string recorderName;
        Result result = Result::Unknown;
    };

    bool Open(const std::filesystem::path &dbFile, std::string *error = nullptr);
    void Close();

    std::unordered_map<std::string, Summary> LoadAllSummaries();

    // data is null when parsing failed
    bool Save(const Summary &summary, const replay_parser::Replay *data);

    std::shared_ptr<replay_parser::Replay> LoadReplay(const std::string &path);

    void Delete(const std::vector<std::string> &paths);

    Summary MakeSummary(const std::string &path, int64_t size, int64_t mtime, const replay_parser::Replay &r);

    std::string PathKey(const std::filesystem::path &file);
    bool FileStamp(const std::filesystem::path &file, int64_t &size, int64_t &mtime);
}

#endif // REPLAY_DB_H
