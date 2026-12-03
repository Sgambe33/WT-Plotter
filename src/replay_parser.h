#ifndef REPLAY_PARSER_H
#define REPLAY_PARSER_H

// Wrapper around WrplReplayParser: keeps its headers out of the app and turns a .wrpl into plain structs.

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace replay_parser {
    /// Bump when parsing output changes, so cached results get re-parsed.
    constexpr int PARSER_OUTPUT_VERSION = 24;

    struct Spawn {
        std::string vehicle;
        uint32_t spawnMs = 0;
        uint32_t deathMs = NOT_KILLED;
        static constexpr uint32_t NOT_KILLED = 0xFFFFFFFF;
    };

    struct Player {
        int pid = -1; // slot index
        int64_t accountId = 0;      // negative for bots
        std::string name;
        std::string clanTag;
        int team = 0; // 1 or 2 (0 = none)
        std::string vehicle;
        std::string country;        // e.g. "country_germany"
        int squadId = 0;
        bool autoSquad = true;
        std::vector<Spawn> spawns;
        std::vector<std::string> lineup;

        // Scoreboard from the replay footer
        bool hasStats = false;
        int score = 0;
        int airKills = 0;
        int groundKills = 0;
        int navalKills = 0;
        int aiKills = 0;            // AI air + ground + naval
        int aiAirKills = 0;
        int aiGroundKills = 0;
        int aiNavalKills = 0;
        int assists = 0;
        int deaths = 0;
        int captures = 0;
        int teamKills = 0;
        int baseDamage = 0; // the game's damageZone
        int damageDealt = 0; // the game's awardDamage
        int missileEvades = 0;
        int shellInterceptions = 0;
        int mrank = 0; // 0 = unknown; see BattleRating

        // Approximate: from the hit packets the recording client received
        int shotsFired = 0;
        int hitsDealt = 0;
        int critsDealt = 0;
        int hitsTaken = 0;
    };

    struct ChatMessage {
        uint32_t timeMs = 0;
        std::string sender;
        std::string message;
        int channel = 1;            // 0 team, 1 all, 2 squad, 3 direct
        bool isQuick = false;
    };

    struct Kill {
        uint32_t timeMs = 0;
        int offenderPid = -1;
        std::string offenderVehicle;
        int victimPid = -1;
        std::string victimVehicle;
        std::string weapon;
        bool hasPosition = false; // world x / z
        float x = 0.f;
        float z = 0.f;
    };

    struct Award {
        uint32_t timeMs = 0;
        int pid = -1;
        std::string award;
        uint32_t stage = 0;
    };

    struct HitTally {
        int pid = -1;
        int hits = 0;
        int crits = 0;
        std::vector<std::string> vehicles;
    };

    // 1.0 + mrank / 3 (21 -> 8.0); 0 when unknown
    inline float BattleRating(int mrank) { return mrank > 0 ? 1.0f + static_cast<float>(mrank) / 3.0f : 0.0f; }

    struct MapBounds {
        bool valid = false;
        float x0 = 0.f, z0 = 0.f, x1 = 0.f, z1 = 0.f;
    };

    struct TrackPoint {
        uint32_t timeMs = 0;
        float x = 0.f;
        float z = 0.f;
        float y = 0.f; // metres
    };

    // Stored as a separate blob in the cache, not in the JSON.
    struct Track {
        int pid = -1;
        std::string vehicle;
        bool aircraft = false;
        uint16_t icon = 0; // wt_symbols character (0 = unknown)
        uint32_t spawnMs = 0;
        uint32_t deathMs = Spawn::NOT_KILLED;
        std::vector<TrackPoint> points;
    };

    // Ordnance in flight: the server's track for guided stores, the parser's rebuilt arc for unguided ones
    enum class StoreKind : uint8_t { Rocket, Bomb, Other };

    struct Store {
        int pid = -1; // owner's slot, -1 if unknown
        StoreKind kind = StoreKind::Other;
        std::string weapon;
        uint32_t launchMs = 0;
        uint32_t endMs = 0;
        std::vector<TrackPoint> points;
    };

    struct Airfield {
        int team = 0;
        float x = 0.f, z = 0.f;
        float dirX = 1.f, dirZ = 0.f; // unit vector
        float length = 2000.f;      // metres
        int runways = 1;
    };

    struct CaptureZone {
        std::string label;          // "A", "B", ...
        float x = 0.f, z = 0.f, radius = 0.f;
        // 0 = neutral, 1/2 = team
        struct OwnerChange {
            uint32_t timeMs = 0;
            int team = 0;
        };
        std::vector<OwnerChange> owners;
        // -100 = held by team 1, +100 = held by team 2
        struct Progress {
            uint32_t timeMs = 0;
            int value = 0;
        };
        std::vector<Progress> progress;
        // team 1/2 captured, or 0 = neutralized
        struct CaptureEvent {
            uint32_t timeMs = 0;
            int team = 0;
        };
        std::vector<CaptureEvent> events;

        int ProgressAt(uint32_t timeMs) const;
        int HolderAt(uint32_t timeMs) const;
    };

    struct Replay {
        uint64_t sessionId = 0;
        std::string sessionIdHex;
        std::string levelPath;
        std::string missionFile;
        std::string missionName;
        std::string locationName;
        std::string environment;
        std::string weather;
        std::string battleKillStreak;
        uint32_t startTime = 0;     // unix epoch seconds
        uint32_t timeLimitMin = 0;
        uint32_t scoreLimit = 0;
        uint32_t sessionType = 0;
        uint32_t gameMode = 0;
        int recorderPid = -1; // -1 for server replays
        bool serverReplay = false;

        // Full parse only
        bool fullyParsed = false;
        uint32_t lengthMs = 0;
        std::vector<Player> players;
        std::vector<ChatMessage> chat;
        std::vector<Kill> kills;
        std::vector<Award> awards;

        // winningTeam is 0 when it can't be told
        int winningTeam = 0;
        int matchRank = 0; // highest player mrank (0 = unknown)
        int teamTickets[3] = {0, 0, 0}; // index 1 and 2
        float seaLevel = 0.f; // altitudes are relative to it

        // One sample per change of either team
        struct TicketSample {
            uint32_t timeMs = 0;
            int team1 = 0;
            int team2 = 0;
        };
        std::vector<TicketSample> tickets;
        bool TicketsAt(uint32_t timeMs, int &team1, int &team2) const;

        // The client only gets hit packets involving the recorder
        std::vector<HitTally> recorderHitsDealt;
        std::vector<HitTally> recorderHitsTaken;

        MapBounds tankMap;          // area of <level>_tankmap.png
        MapBounds airMap;           // area of <level>_map.png
        std::vector<CaptureZone> zones;
        std::vector<Airfield> airfields;
        std::vector<Track> tracks;
        std::vector<Store> stores; // stored with the tracks in the cache

        const Player *findPlayer(int pid) const;
    };

    // Loads the game's vromfs/lang files from the War Thunder folder. Needed once before ParseFull.
    bool Init(const std::filesystem::path &gameDir, std::string *error = nullptr);
    bool IsInitialized();

    // Header only; doesn't need Init().
    bool ParseHeader(const std::filesystem::path &file, Replay &out, std::string *error = nullptr);

    // Not reentrant. file may be a server replay folder; recorderPid picks whose hits to break down.
    bool ParseFull(const std::filesystem::path &file, Replay &out, std::string *error = nullptr, int recorderPid = -1);

    // Names are stored as the game's keys and translated when shown. Thread-safe.

    // "en", "ru" or "fr"; names come from assets/locales, then the game's files, then the key.
    void SetDisplayLanguage(const std::string &code, const std::filesystem::path &vehicleNames,
                            const std::filesystem::path &gameNames);
    std::string VehicleName(const std::string &unitId);
    std::string MapName(const std::string &locationName, const std::string &levelName);
    std::string MapName(const Replay &r);
    std::string ModeName(const std::string &locationName, const std::string &missionName);
    std::string ModeName(const Replay &r);
    std::string AwardName(const std::string &award, uint32_t stage);
    // "us_aim9b_sidewinder" -> "AIM-9B Sidewinder"; the id if it has no name, "" for ""
    std::string WeaponName(const std::string &weapon);

    // Adds the recorder's chat and crew lineups to a server replay (pids match within a session).
    void MergeLocal(Replay &server, const Replay &local);

    // Developer aids:
    std::string DumpBlocks(const std::filesystem::path &file);
    std::string DumpMissionAreas(const std::filesystem::path &file);
    void ListVromfs(const std::filesystem::path &file);
    std::string PacketStats(const std::filesystem::path &file);
    std::string DumpLevelBlk(const std::string &levelName);

    // levels/avg_x.bin -> avg_x
    std::string LevelName(const Replay &replay);

    // False if the level file isn't found. Needs Init().
    bool LevelMapBounds(const std::string &levelName, MapBounds &tankMap, MapBounds &airMap);
}

#endif // REPLAY_PARSER_H
