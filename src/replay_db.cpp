#include "replay_db.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <vector>
#include <string_view>
#include <mutex>

#include <nlohmann/json.hpp>

#include "../libs/sqlite3/sqlite3.h"
#include <zstd.h>
#include "logger.h"

using json = nlohmann::json;

namespace replay_parser {
    NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Spawn, vehicle, spawnMs, deathMs)
    NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Player, pid, accountId, name, clanTag, team, vehicle, country,
                                                    squadId, autoSquad, spawns, lineup, hasStats, score, airKills,
                                                    groundKills, navalKills, aiKills, aiAirKills, aiGroundKills, aiNavalKills,
                                                    assists, deaths, captures, teamKills, baseDamage, damageDealt,
                                                    missileEvades, shellInterceptions, mrank,
                                                    shotsFired, hitsDealt, critsDealt, hitsTaken)
    NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(ChatMessage, timeMs, sender, message, channel, isQuick)
    NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Kill, timeMs, offenderPid, offenderVehicle, victimPid,
                                                    victimVehicle, weapon, hasPosition, x, z)
    NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Award, timeMs, pid, award, stage)
    NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(HitTally, pid, hits, crits, vehicles)
    NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Replay::TicketSample, timeMs, team1, team2)
    NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(MapBounds, valid, x0, z0, x1, z1)
    NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(CaptureZone::OwnerChange, timeMs, team)
    NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(CaptureZone::Progress, timeMs, value)
    NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(CaptureZone::CaptureEvent, timeMs, team)
    NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(CaptureZone, label, x, z, radius, owners, progress, events)
    NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Airfield, team, x, z, dirX, dirZ, length, runways)

    void to_json(json &j, const Replay &r) {
        j = json{{"sessionId", r.sessionId}, {"sessionIdHex", r.sessionIdHex}, {"levelPath", r.levelPath},
                 {"missionFile", r.missionFile}, {"missionName", r.missionName}, {"locationName", r.locationName},
                 {"environment", r.environment}, {"weather", r.weather}, {"battleKillStreak", r.battleKillStreak},
                 {"startTime", r.startTime}, {"timeLimitMin", r.timeLimitMin}, {"scoreLimit", r.scoreLimit},
                 {"sessionType", r.sessionType}, {"gameMode", r.gameMode}, {"recorderPid", r.recorderPid},
                 {"serverReplay", r.serverReplay},
                 {"fullyParsed", r.fullyParsed}, {"lengthMs", r.lengthMs}, {"players", r.players},
                 {"chat", r.chat}, {"kills", r.kills}, {"awards", r.awards}, {"winningTeam", r.winningTeam}, {"matchRank", r.matchRank},
                 {"teamTickets", {r.teamTickets[0], r.teamTickets[1], r.teamTickets[2]}},
                 {"recorderHitsDealt", r.recorderHitsDealt}, {"recorderHitsTaken", r.recorderHitsTaken},
                 {"tankMap", r.tankMap}, {"airMap", r.airMap}, {"zones", r.zones}, {"airfields", r.airfields}, {"seaLevel", r.seaLevel}, {"tickets", r.tickets}};
        // tracks are stored separately (EncodeTracks)
    }

    void from_json(const json &j, Replay &r) {
        const auto get = [&j](const char *key, auto &dst) {
            if (auto it = j.find(key); it != j.end() && !it->is_null()) {
                it->get_to(dst);
            }
        };
        get("sessionId", r.sessionId);
        get("sessionIdHex", r.sessionIdHex);
        get("levelPath", r.levelPath);
        get("missionFile", r.missionFile);
        get("missionName", r.missionName);
        get("locationName", r.locationName);
        get("environment", r.environment);
        get("weather", r.weather);
        get("battleKillStreak", r.battleKillStreak);
        get("startTime", r.startTime);
        get("timeLimitMin", r.timeLimitMin);
        get("scoreLimit", r.scoreLimit);
        get("sessionType", r.sessionType);
        get("gameMode", r.gameMode);
        get("recorderPid", r.recorderPid);
        get("serverReplay", r.serverReplay);
        get("fullyParsed", r.fullyParsed);
        get("lengthMs", r.lengthMs);
        get("players", r.players);
        get("chat", r.chat);
        get("kills", r.kills);
        get("awards", r.awards);
        get("winningTeam", r.winningTeam);
        get("matchRank", r.matchRank);
        if (auto it = j.find("teamTickets"); it != j.end() && it->is_array() && it->size() == 3) {
            for (int i = 0; i < 3; ++i) {
                r.teamTickets[i] = (*it)[i].get<int>();
            }
        }
        get("recorderHitsDealt", r.recorderHitsDealt);
        get("recorderHitsTaken", r.recorderHitsTaken);
        get("tankMap", r.tankMap);
        get("airMap", r.airMap);
        get("zones", r.zones);
        get("airfields", r.airfields);
        get("seaLevel", r.seaLevel);
        get("tickets", r.tickets);
    }
}

namespace replay_db {
    namespace {
        constexpr int SCHEMA_VERSION = 6;

        std::mutex g_mutex;
        sqlite3 *g_db = nullptr;

        struct Stmt {
            sqlite3_stmt *s = nullptr;
            Stmt(sqlite3 *db, const char *sql) {
                if (sqlite3_prepare_v2(db, sql, -1, &s, nullptr) != SQLITE_OK) {
                    app_log::error(std::string("SQLite prepare failed: ") + sqlite3_errmsg(db));
                    s = nullptr;
                }
            }
            ~Stmt() { sqlite3_finalize(s); }
            explicit operator bool() const { return s != nullptr; }
            void bind(int i, const std::string &v) { sqlite3_bind_text(s, i, v.c_str(), -1, SQLITE_TRANSIENT); }
            void bind(int i, int64_t v) { sqlite3_bind_int64(s, i, v); }
            std::string text(int col) const {
                const auto *t = reinterpret_cast<const char *>(sqlite3_column_text(s, col));
                return t ? t : "";
            }
            int64_t i64(int col) const { return sqlite3_column_int64(s, col); }
        };

        bool Exec(const char *sql) {
            char *err = nullptr;
            if (sqlite3_exec(g_db, sql, nullptr, nullptr, &err) != SQLITE_OK) {
                app_log::error(std::string("SQLite: ") + (err ? err : "?") + " in: " + sql);
                sqlite3_free(err);
                return false;
            }
            return true;
        }

        int UserVersion() {
            Stmt st(g_db, "PRAGMA user_version");
            return (st && sqlite3_step(st.s) == SQLITE_ROW) ? static_cast<int>(st.i64(0)) : 0;
        }

        bool Migrate() {
            if (UserVersion() >= SCHEMA_VERSION) {
                return true;
            }
            // Older layouts are only a cache: drop them and re-parse
            return Exec("DROP TABLE IF EXISTS ReplayData;"
                        "DROP TABLE IF EXISTS ReplayMetadata;"
                        "DROP TABLE IF EXISTS players;"
                        "DROP TABLE IF EXISTS replays;") &&
                   Exec(R"(
                CREATE TABLE replays (
                    path TEXT PRIMARY KEY,              -- file path, or server/<session id> for a server replay
                    file_size INTEGER NOT NULL,
                    file_mtime INTEGER NOT NULL,
                    parser_version INTEGER NOT NULL,
                    ok INTEGER NOT NULL,
                    old_format INTEGER NOT NULL DEFAULT 0,
                    error TEXT,
                    session_id TEXT,
                    level TEXT,
                    location_name TEXT,                 -- the game's map and mode keys, translated when shown
                    mission_name TEXT,
                    start_time INTEGER,
                    length_ms INTEGER,
                    recorder_name TEXT,
                    result INTEGER NOT NULL DEFAULT 0,  -- 1 victory, -1 defeat, 0 unknown
                    data BLOB,                          -- full parse as zstd-compressed JSON
                    tracks BLOB                         -- unit movement, see EncodeTracks
                );
            )") &&
                   Exec(("PRAGMA user_version = " + std::to_string(SCHEMA_VERSION)).c_str()) &&
                   Exec("VACUUM");
        }

        std::string Compress(std::string_view in) {
            std::string out(ZSTD_compressBound(in.size()), '\0');
            const size_t n = ZSTD_compress(out.data(), out.size(), in.data(), in.size(), 9);
            if (ZSTD_isError(n)) {
                return {};
            }
            out.resize(n);
            return out;
        }

        bool Decompress(std::string_view in, std::string &out) {
            const unsigned long long size = ZSTD_getFrameContentSize(in.data(), in.size());
            if (size == ZSTD_CONTENTSIZE_ERROR || size == ZSTD_CONTENTSIZE_UNKNOWN || size > (1ull << 31)) {
                return false;
            }
            out.resize(static_cast<size_t>(size));
            const size_t n = ZSTD_decompress(out.data(), out.size(), in.data(), in.size());
            return !ZSTD_isError(n) && n == size;
        }

        // Tracks blob (zstd): varint count, then per track: zigzag pid, u8 aircraft, varint icon, varint spawnMs,
        // varint deathMs + 1 (0 = never killed), varint name length + name, varint point count, then per point
        // varint time delta and zigzag x/z/y deltas in decimetres.
        constexpr float TRACK_UNITS_PER_METRE = 10.0f;

        void PutVarint(std::string &out, uint64_t v) {
            while (v >= 0x80) {
                out.push_back(static_cast<char>((v & 0x7F) | 0x80));
                v >>= 7;
            }
            out.push_back(static_cast<char>(v));
        }

        void PutZigzag(std::string &out, int64_t v) {
            PutVarint(out, (static_cast<uint64_t>(v) << 1) ^ static_cast<uint64_t>(v >> 63));
        }

        bool TakeVarint(std::string_view &in, uint64_t &v) {
            v = 0;
            for (int shift = 0; shift < 64 && !in.empty(); shift += 7) {
                const auto byte = static_cast<uint8_t>(in.front());
                in.remove_prefix(1);
                v |= static_cast<uint64_t>(byte & 0x7F) << shift;
                if (!(byte & 0x80)) {
                    return true;
                }
            }
            return false;
        }

        bool TakeZigzag(std::string_view &in, int64_t &v) {
            uint64_t u = 0;
            if (!TakeVarint(in, u)) {
                return false;
            }
            v = static_cast<int64_t>(u >> 1) ^ -static_cast<int64_t>(u & 1);
            return true;
        }

        int64_t Quantize(float metres) { return std::llround(static_cast<double>(metres) * TRACK_UNITS_PER_METRE); }

        void EncodePoints(std::string &out, const std::vector<replay_parser::TrackPoint> &points) {
            PutVarint(out, points.size());
            uint32_t time = 0;
            int64_t x = 0, z = 0, y = 0;
            for (const auto &p: points) {
                const int64_t qx = Quantize(p.x), qz = Quantize(p.z), qy = Quantize(p.y);
                PutVarint(out, p.timeMs - time);
                PutZigzag(out, qx - x);
                PutZigzag(out, qz - z);
                PutZigzag(out, qy - y);
                time = p.timeMs;
                x = qx;
                z = qz;
                y = qy;
            }
        }

        bool DecodePoints(std::string_view &in, std::vector<replay_parser::TrackPoint> &points) {
            uint64_t count = 0;
            if (!TakeVarint(in, count) || count > in.size()) { // every point takes >= 4 bytes
                return false;
            }
            points.resize(static_cast<size_t>(count));
            uint64_t time = 0;
            int64_t x = 0, z = 0, y = 0;
            for (auto &p: points) {
                uint64_t dt = 0;
                int64_t dx = 0, dz = 0, dy = 0;
                if (!TakeVarint(in, dt) || !TakeZigzag(in, dx) || !TakeZigzag(in, dz) || !TakeZigzag(in, dy)) {
                    return false;
                }
                time += dt;
                x += dx;
                z += dz;
                y += dy;
                p.timeMs = static_cast<uint32_t>(time);
                p.x = static_cast<float>(x) / TRACK_UNITS_PER_METRE;
                p.z = static_cast<float>(z) / TRACK_UNITS_PER_METRE;
                p.y = static_cast<float>(y) / TRACK_UNITS_PER_METRE;
            }
            return true;
        }

        bool TakeString(std::string_view &in, std::string &out) {
            uint64_t len = 0;
            if (!TakeVarint(in, len) || in.size() < len) {
                return false;
            }
            out.assign(in.data(), static_cast<size_t>(len));
            in.remove_prefix(static_cast<size_t>(len));
            return true;
        }

        // Then the stores: varint count, per store zigzag pid, u8 kind, varint launchMs, varint endMs,
        // varint weapon length + weapon, and its points as above.
        std::string EncodeTracks(const std::vector<replay_parser::Track> &tracks,
                                 const std::vector<replay_parser::Store> &stores) {
            std::string out;
            PutVarint(out, tracks.size());
            for (const auto &t: tracks) {
                PutZigzag(out, t.pid);
                out.push_back(t.aircraft ? 1 : 0);
                PutVarint(out, t.icon);
                PutVarint(out, t.spawnMs);
                PutVarint(out, t.deathMs == replay_parser::Spawn::NOT_KILLED ? 0 : uint64_t(t.deathMs) + 1);
                PutVarint(out, t.vehicle.size());
                out += t.vehicle;
                EncodePoints(out, t.points);
            }
            PutVarint(out, stores.size());
            for (const auto &s: stores) {
                PutZigzag(out, s.pid);
                out.push_back(static_cast<char>(s.kind));
                PutVarint(out, s.launchMs);
                PutVarint(out, s.endMs);
                PutVarint(out, s.weapon.size());
                out += s.weapon;
                EncodePoints(out, s.points);
            }
            return Compress(out);
        }

        bool DecodeTracks(std::string_view blob, std::vector<replay_parser::Track> &tracks,
                          std::vector<replay_parser::Store> &stores) {
            std::string raw;
            if (!Decompress(blob, raw)) {
                return false;
            }
            std::string_view in = raw;
            uint64_t count = 0;
            if (!TakeVarint(in, count)) {
                return false;
            }
            tracks.reserve(static_cast<size_t>(std::min<uint64_t>(count, 4096)));
            for (uint64_t i = 0; i < count; ++i) {
                replay_parser::Track t;
                int64_t pid = 0;
                uint64_t spawn = 0, death = 0, icon = 0;
                if (!TakeZigzag(in, pid) || in.empty()) {
                    return false;
                }
                t.pid = static_cast<int>(pid);
                t.aircraft = in.front() != 0;
                in.remove_prefix(1);
                if (!TakeVarint(in, icon) || !TakeVarint(in, spawn) || !TakeVarint(in, death) || !TakeString(in, t.vehicle) ||
                    !DecodePoints(in, t.points)) {
                    return false;
                }
                t.icon = static_cast<uint16_t>(icon);
                t.spawnMs = static_cast<uint32_t>(spawn);
                t.deathMs = death == 0 ? replay_parser::Spawn::NOT_KILLED : static_cast<uint32_t>(death - 1);
                tracks.push_back(std::move(t));
            }
            if (!TakeVarint(in, count)) {
                return false;
            }
            stores.reserve(static_cast<size_t>(std::min<uint64_t>(count, 65536)));
            for (uint64_t i = 0; i < count; ++i) {
                replay_parser::Store s;
                int64_t pid = 0;
                uint64_t launch = 0, end = 0;
                if (!TakeZigzag(in, pid) || in.empty()) {
                    return false;
                }
                s.pid = static_cast<int>(pid);
                s.kind = static_cast<replay_parser::StoreKind>(static_cast<uint8_t>(in.front()));
                in.remove_prefix(1);
                if (!TakeVarint(in, launch) || !TakeVarint(in, end) || !TakeString(in, s.weapon) || !DecodePoints(in, s.points)) {
                    return false;
                }
                s.launchMs = static_cast<uint32_t>(launch);
                s.endMs = static_cast<uint32_t>(end);
                stores.push_back(std::move(s));
            }
            return true;
        }
    }

    bool Open(const std::filesystem::path &dbFile, std::string *error) {
        std::lock_guard lock(g_mutex);
        if (g_db) {
            return true;
        }
        std::error_code ec;
        std::filesystem::create_directories(dbFile.parent_path(), ec);
        const std::u8string utf8 = dbFile.u8string();
        if (sqlite3_open(reinterpret_cast<const char *>(utf8.c_str()), &g_db) != SQLITE_OK) {
            if (error) {
                *error = sqlite3_errmsg(g_db);
            }
            sqlite3_close(g_db);
            g_db = nullptr;
            return false;
        }
        Exec("PRAGMA foreign_keys = ON; PRAGMA journal_mode = WAL; PRAGMA synchronous = NORMAL;");
        if (!Migrate()) {
            if (error) {
                *error = "schema migration failed";
            }
            return false;
        }
        return true;
    }

    void Close() {
        std::lock_guard lock(g_mutex);
        sqlite3_close(g_db);
        g_db = nullptr;
    }

    std::unordered_map<std::string, Summary> LoadAllSummaries() {
        std::lock_guard lock(g_mutex);
        std::unordered_map<std::string, Summary> out;
        if (!g_db) {
            return out;
        }
        Stmt st(g_db, "SELECT path, file_size, file_mtime, parser_version, ok, old_format, error, session_id, level,"
                      " location_name, mission_name, start_time, length_ms, recorder_name, result FROM replays");
        if (!st) {
            return out;
        }
        while (sqlite3_step(st.s) == SQLITE_ROW) {
            Summary s;
            s.path = st.text(0);
            s.fileSize = st.i64(1);
            s.fileMtime = st.i64(2);
            s.parserVersion = static_cast<int>(st.i64(3));
            s.ok = st.i64(4) != 0;
            s.oldFormat = st.i64(5) != 0;
            s.error = st.text(6);
            s.sessionId = st.text(7);
            s.level = st.text(8);
            s.locationName = st.text(9);
            s.missionName = st.text(10);
            s.startTime = static_cast<uint32_t>(st.i64(11));
            s.lengthMs = static_cast<uint32_t>(st.i64(12));
            s.recorderName = st.text(13);
            s.result = static_cast<Result>(st.i64(14));
            out.emplace(s.path, std::move(s));
        }
        return out;
    }

    bool Save(const Summary &s, const replay_parser::Replay *data) {
        // Encode before taking the lock
        std::string dataBlob, tracksBlob;
        if (data) {
            dataBlob = Compress(json(*data).dump());
            tracksBlob = EncodeTracks(data->tracks, data->stores);
        }
        std::lock_guard lock(g_mutex);
        if (!g_db) {
            return false;
        }
        Stmt st(g_db, "INSERT OR REPLACE INTO replays (path, file_size, file_mtime, parser_version, ok, old_format, error,"
                      " session_id, level, location_name, mission_name, start_time, length_ms, recorder_name, result,"
                      " data, tracks) VALUES (?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13,?14,?15,?16,?17)");
        if (!st) {
            return false;
        }
        st.bind(1, s.path);
        st.bind(2, s.fileSize);
        st.bind(3, s.fileMtime);
        st.bind(4, static_cast<int64_t>(s.parserVersion));
        st.bind(5, static_cast<int64_t>(s.ok));
        st.bind(6, static_cast<int64_t>(s.oldFormat));
        st.bind(7, s.error);
        st.bind(8, s.sessionId);
        st.bind(9, s.level);
        st.bind(10, s.locationName);
        st.bind(11, s.missionName);
        st.bind(12, static_cast<int64_t>(s.startTime));
        st.bind(13, static_cast<int64_t>(s.lengthMs));
        st.bind(14, s.recorderName);
        st.bind(15, static_cast<int64_t>(s.result));
        if (!dataBlob.empty()) {
            sqlite3_bind_blob(st.s, 16, dataBlob.data(), static_cast<int>(dataBlob.size()), SQLITE_STATIC);
        } else {
            sqlite3_bind_null(st.s, 16);
        }
        if (!tracksBlob.empty()) {
            sqlite3_bind_blob(st.s, 17, tracksBlob.data(), static_cast<int>(tracksBlob.size()), SQLITE_STATIC);
        } else {
            sqlite3_bind_null(st.s, 17);
        }
        const bool ok = sqlite3_step(st.s) == SQLITE_DONE;
        if (!ok) {
            app_log::error("Failed to save replay to database: " + s.path + ": " + sqlite3_errmsg(g_db));
        }
        return ok;
    }

    std::shared_ptr<replay_parser::Replay> LoadReplay(const std::string &path) {
        std::string dataBlob, tracksBlob;
        {
            std::lock_guard lock(g_mutex);
            if (!g_db) {
                return nullptr;
            }
            Stmt st(g_db, "SELECT data, tracks FROM replays WHERE path = ?1 AND ok = 1");
            if (!st) {
                return nullptr;
            }
            st.bind(1, path);
            if (sqlite3_step(st.s) != SQLITE_ROW) {
                return nullptr;
            }
            const auto blob = [&st](int col) {
                const auto *p = static_cast<const char *>(sqlite3_column_blob(st.s, col));
                return p ? std::string(p, static_cast<size_t>(sqlite3_column_bytes(st.s, col))) : std::string{};
            };
            dataBlob = blob(0);
            tracksBlob = blob(1);
        }
        try {
            std::string text;
            if (!Decompress(dataBlob, text)) {
                throw std::runtime_error("bad data blob");
            }
            auto r = std::make_shared<replay_parser::Replay>(json::parse(text).get<replay_parser::Replay>());
            if (!tracksBlob.empty() && !DecodeTracks(tracksBlob, r->tracks, r->stores)) {
                throw std::runtime_error("bad tracks blob");
            }
            return r;
        } catch (const std::exception &e) {
            app_log::error(std::string("Corrupt cached replay, will re-parse: ") + e.what());
            return nullptr;
        }
    }

    void Delete(const std::vector<std::string> &paths) {
        std::lock_guard lock(g_mutex);
        if (!g_db || paths.empty()) {
            return;
        }
        Exec("BEGIN");
        Stmt st(g_db, "DELETE FROM replays WHERE path = ?1");
        for (const auto &path: paths) {
            if (!st) {
                break;
            }
            sqlite3_reset(st.s);
            st.bind(1, path);
            sqlite3_step(st.s);
        }
        Exec("COMMIT");
    }

    Summary MakeSummary(const std::string &path, int64_t size, int64_t mtime, const replay_parser::Replay &r) {
        Summary s;
        s.path = path;
        s.fileSize = size;
        s.fileMtime = mtime;
        s.parserVersion = replay_parser::PARSER_OUTPUT_VERSION;
        s.ok = true;
        s.sessionId = r.sessionIdHex;
        s.level = replay_parser::LevelName(r);
        s.locationName = r.locationName;
        s.missionName = r.missionName;
        s.startTime = r.startTime;
        s.lengthMs = r.lengthMs;
        if (const auto *rec = r.findPlayer(r.recorderPid)) {
            s.recorderName = rec->name;
            if (r.winningTeam != 0) {
                s.result = r.winningTeam == rec->team ? Result::Victory : Result::Defeat;
            }
        }
        return s;
    }

    std::string PathKey(const std::filesystem::path &file) {
        return file.lexically_normal().generic_string();
    }

    bool FileStamp(const std::filesystem::path &file, int64_t &size, int64_t &mtime) {
        std::error_code ec;
        size = static_cast<int64_t>(std::filesystem::file_size(file, ec));
        if (ec) {
            return false;
        }
        mtime = std::filesystem::last_write_time(file, ec).time_since_epoch().count();
        return !ec;
    }
}
