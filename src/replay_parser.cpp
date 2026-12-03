#include "replay_parser.h"

#include <cstdio>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <memory>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <mutex>
#include <set>
#include <tuple>
#include <fstream>

#include <nlohmann/json.hpp>
#include <unordered_map>
#include <sstream>

// Parser headers need Logger.h's macros first
#include "Logger.h"
#include "Replay/Replay.h"
#include "VROMFs.h"
#include "state/ParserState.h"
#include "init/initialize.h"
#include "translate.h"
#include "mpi/GeneralObject.h"
#include "Unit.h"
// Empty drawObject() definitions the parser leaves to the host app; include in one translation unit only
#include "mpi/codegen/mpiUiStubs.h"
#include "ecs/componentTypesDefs.h"

// Defined in the parser (replay/events/RocketryES.cpp.inl)
std::vector<Rocket *> collect_all_rockets(ParserState &state);
std::vector<Bomb *> collect_all_bombs(ParserState &state);
std::vector<Jettisoned *> collect_all_jettisoned(ParserState &state);

namespace replay_parser {
    namespace {
        // The last update before a full capture can read 97-99
        constexpr int CAPTURE_FULL = 97;

        std::mutex g_initMutex;
        bool g_initialized = false;

        void SetError(std::string *error, std::string msg) {
            if (error) {
                *error = std::move(msg);
            }
        }

        // Header strings are fixed-size and not always NUL terminated.
        template<size_t N>
        std::string FixedStr(const char (&s)[N]) {
            return {s, strnlen(s, N)};
        }

        // wt_symbols character for a vehicle's class, from its tags in priority order; 0 if none matches
        uint16_t VehicleClassIcon(const std::vector<std::string> &tags) {
            const auto has = [&tags](std::initializer_list<const char *> wanted) {
                for (const char *w: wanted) {
                    if (std::find(tags.begin(), tags.end(), w) != tags.end()) {
                        return true;
                    }
                }
                return false;
            };
            if (has({"type_heavy_tank"})) {
                return 0x2528;
            }
            if (has({"type_medium_tank"})) {
                return 0x252C;
            }
            if (has({"type_light_tank"})) {
                return 0x252A;
            }
            if (has({"type_tank_destroyer", "type_missile_tank"})) {
                return 0x2534; // SPG & tank destroyer
            }
            if (has({"type_spaa"})) {
                return 0x2530;
            }
            // Helicopters as in game: attack -> attacker icon, utility -> bomber icon
            if (has({"type_attack_helicopter"})) {
                return 0x251E;
            }
            if (has({"type_utility_helicopter"})) {
                return 0x2520;
            }
            if (has({"type_bomber", "type_dive_bomber", "type_frontline_bomber", "type_longrange_bomber", "type_light_bomber"})) {
                return 0x2520;
            }
            if (has({"type_assault"})) {
                return 0x251E; // attacker
            }
            if (has({"type_fighter", "type_interceptor", "type_jet_fighter", "type_aa_fighter"})) {
                return 0x2524;
            }
            if (has({"type_strike_aircraft"})) {
                return 0x251E;
            }
            if (has({"type_battleship"})) {
                return 0x2411;
            }
            if (has({"type_battlecruiser"})) {
                return 0x2410;
            }
            if (has({"type_heavy_cruiser"})) {
                return 0x240F;
            }
            if (has({"type_light_cruiser"})) {
                return 0x240E;
            }
            if (has({"type_destroyer", "type_frigate", "type_submarine_chaser", "type_minelayer"})) {
                return 0x240C;
            }
            if (has({"type_barge"})) {
                return 0x240B;
            }
            if (has({"type_heavy_boat", "type_heavy_gun_boat", "type_torpedo_gun_boat"})) {
                return 0x240A;
            }
            if (has({"type_boat", "type_torpedo_boat", "type_gun_boat", "type_hydroplane"})) {
                return 0x2409;
            }
            if (has({"type_submarine"})) {
                return 0x252E;
            }
            return 0;
        }

        // Its name is the game's "<id>_shop" string
        std::string UnitId(const unit::Unit *u) {
            if (!u) {
                return {};
            }
            return u->unit_name.empty() ? u->raw_unit_name : u->unit_name;
        }

        void FillHeader(const replay::ReplayHeader &h, Replay &out) {
            out.sessionId = h.session_id;
            char hex[32];
            std::snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(h.session_id)); // as in server replay URLs
            out.sessionIdHex = hex;
            out.levelPath = FixedStr(h.level_path);
            out.missionFile = FixedStr(h.mission_file);
            out.missionName = FixedStr(h.mission_name);
            out.locationName = FixedStr(h.location_name);
            out.environment = FixedStr(h.environment);
            out.weather = FixedStr(h.weather);
            out.battleKillStreak = FixedStr(h.battle_kill_streak);
            out.startTime = h.start_time;
            out.timeLimitMin = h.time_limit;
            out.scoreLimit = h.score_limit;
            out.sessionType = h.SessionType;
            out.gameMode = h.gameMode;
            // Server replays store 0x80000000 here
            out.recorderPid = (h.playerNo < 0 || h.playerNo >= 0x10000) ? -1 : h.playerNo;
        }

        // "dom_capture_area_02_arcade", "briefing_capturezone_01", ...
        struct MissionCaptureArea {
            int number = 0; // 02 -> zone B
            float x = 0.f, z = 0.f, radius = 0.f;
            bool exact = false; // not a briefing marker point
        };

        std::vector<MissionCaptureArea> LoadMissionCaptureAreas(const std::string &missionFile) {
            std::vector<MissionCaptureArea> found;
            DataBlock mission;
            if (missionFile.empty() || !dblk::load(mission, missionFile.c_str(), dblk::ReadFlag::ROBUST)) {
                return found;
            }
            const DataBlock *areas = mission.getBlockByName("areas");
            if (!areas) {
                return found;
            }
            for (uint32_t i = 0; i < areas->blockCount(); ++i) {
                const DataBlock *a = areas->getBlock(i);
                std::string name = a->getBlockName();
                std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return std::tolower(c); });
                const auto at = name.find("capture");
                if (at == std::string::npos) {
                    continue;
                }
                const auto digit = name.find_first_of("0123456789", at);
                MissionCaptureArea c;
                c.number = digit == std::string::npos ? 0 : std::atoi(name.c_str() + digit);
                const TMatrix tm = a->getTm("tm", TMatrix::IDENT);
                const Point3 &pos = tm.getcol(3);
                const Point3 &axis = tm.getcol(0);
                c.x = pos.x;
                c.z = pos.z;
                const std::string type = a->getStr("type", "");
                c.exact = type == "Cylinder" || type == "Sphere";
                c.radius = c.exact ? std::sqrt(axis.x * axis.x + axis.y * axis.y + axis.z * axis.z) : 30.0f;
                found.push_back(c);
            }
            // Real areas win over briefing markers with the same number
            std::stable_sort(found.begin(), found.end(),
                             [](const MissionCaptureArea &a, const MissionCaptureArea &b) { return a.exact > b.exact; });
            return found;
        }

        // Missions import a different airfield set per rank range; rank 0 = every set.
        void CollectAirfields(const std::string &file, int rank, int depth, std::set<std::string> &visited,
                              std::vector<Airfield> &out) {
            if (file.empty() || depth > 6 || !visited.insert(file).second) {
                return;
            }
            DataBlock mission;
            if (!dblk::load(mission, file.c_str(), dblk::ReadFlag::ROBUST)) {
                return;
            }
            if (const DataBlock *units = mission.getBlockByName("units")) {
                for (uint32_t i = 0; i < units->blockCount(); ++i) {
                    const DataBlock *unit = units->getBlock(i);
                    const std::string unitClass = unit->getStr("unit_class", "");
                    if (!unitClass.starts_with("dynaf_")) {
                        continue;
                    }
                    const TMatrix tm = unit->getTm("tm", TMatrix::IDENT);
                    const Point3 &pos = tm.getcol(3);
                    const Point3 &along = tm.getcol(0);
                    const float len = std::sqrt(along.x * along.x + along.z * along.z);
                    if (len < 1e-3f) {
                        continue;
                    }
                    Airfield a;
                    a.x = pos.x;
                    a.z = pos.z;
                    a.dirX = along.x / len;
                    a.dirZ = along.z / len;
                    if (const DataBlock *props = unit->getBlockByName("props")) {
                        a.team = props->getInt("army", 0);
                    }
                    // Count and length are in the class name: "2line", "3000"
                    std::stringstream parts(unitClass);
                    for (std::string part; std::getline(parts, part, '_');) {
                        const int number = std::atoi(part.c_str());
                        if (part.ends_with("line") && number > 0) {
                            a.runways = std::min(number, 4);
                        } else if (number >= 500 && part.find_first_not_of("0123456789") == std::string::npos) {
                            a.length = static_cast<float>(number);
                        }
                    }
                    const bool duplicate = std::any_of(out.begin(), out.end(), [&a](const Airfield &o) {
                        return std::fabs(o.x - a.x) < 100.f && std::fabs(o.z - a.z) < 100.f;
                    });
                    if (!duplicate) {
                        out.push_back(a);
                    }
                }
            }
            if (const DataBlock *imports = mission.getBlockByName("imports")) {
                for (uint32_t i = 0; i < imports->blockCount(); ++i) {
                    const DataBlock *record = imports->getBlock(i);
                    if (!record->getBool("importUnits", true)) {
                        continue;
                    }
                    if (rank > 0 && record->findParam("rankRange") >= 0) {
                        const IPoint2 range = record->getIPoint2("rankRange", IPoint2(0, 1000));
                        if (rank < range.x || rank > range.y) {
                            continue;
                        }
                    }
                    CollectAirfields(record->getStr("file", ""), rank, depth + 1, visited, out);
                }
            }
        }

        // Missions can swap the teams' sides (randomSpawnTeams): swap the airfields' teams when they sit
        // nearer the other team's spawns.
        void MatchAirfieldTeams(Replay &r) {
            double sumX[3][2] = {}, sumZ[3][2] = {};
            int count[3][2] = {};
            for (const auto &t: r.tracks) {
                const Player *p = r.findPlayer(t.pid);
                if (!p || (p->team != 1 && p->team != 2) || t.points.empty()) {
                    continue;
                }
                const int kind = t.aircraft ? 1 : 0;
                sumX[p->team][kind] += t.points.front().x;
                sumZ[p->team][kind] += t.points.front().z;
                ++count[p->team][kind];
            }
            float spawnX[3] = {}, spawnZ[3] = {};
            for (int team = 1; team <= 2; ++team) {
                const int kind = count[team][0] > 0 ? 0 : 1;
                if (count[team][kind] == 0) {
                    return;
                }
                spawnX[team] = static_cast<float>(sumX[team][kind] / count[team][kind]);
                spawnZ[team] = static_cast<float>(sumZ[team][kind] / count[team][kind]);
            }
            const auto distance = [&](const Airfield &a, int team) {
                return std::hypot(a.x - spawnX[team], a.z - spawnZ[team]);
            };
            float asIs = 0.f, swapped = 0.f;
            for (const auto &a: r.airfields) {
                if (a.team != 1 && a.team != 2) {
                    continue;
                }
                asIs += distance(a, a.team);
                swapped += distance(a, 3 - a.team);
            }
            if (swapped < asIs) {
                for (auto &a: r.airfields) {
                    if (a.team == 1 || a.team == 2) {
                        a.team = 3 - a.team;
                    }
                }
            }
        }

        constexpr std::string_view FULLWIDTH_PAREN = "\xEF\xBC\x88"; // U+FF08, used by CJK strings

        // Only the languages loaded in Init(); anything else gets English
        Languages LanguageFromCode(const std::string &code) {
            if (code == "fr") {
                return Languages::French;
            }
            if (code == "ru") {
                return Languages::Russian;
            }
            return Languages::English;
        }

        bool OpenReplay(const std::filesystem::path &file, replay::IReplay &wrpl, std::string *error) {
            if (!wrpl.isValid()) {
                SetError(error, "Cannot open " + file.filename().string() + ": " + std::string(wrpl.lastError()));
                return false;
            }
            return true;
        }
    } // namespace

    bool Replay::TicketsAt(uint32_t timeMs, int &team1, int &team2) const {
        auto it = std::upper_bound(tickets.begin(), tickets.end(), timeMs,
                                   [](uint32_t t, const TicketSample &s) { return t < s.timeMs; });
        if (it == tickets.begin()) {
            return false;
        }
        team1 = (it - 1)->team1;
        team2 = (it - 1)->team2;
        return true;
    }

    int CaptureZone::ProgressAt(uint32_t timeMs) const {
        auto it = std::upper_bound(progress.begin(), progress.end(), timeMs,
                                   [](uint32_t t, const Progress &p) { return t < p.timeMs; });
        return it == progress.begin() ? 0 : (it - 1)->value;
    }

    int CaptureZone::HolderAt(uint32_t timeMs) const {
        int team = 0;
        for (const auto &e: events) {
            if (e.timeMs > timeMs) {
                break;
            }
            team = e.team;
        }
        return team;
    }

    const Player *Replay::findPlayer(int pid) const {
        for (const auto &p: players) {
            if (p.pid == pid) {
                return &p;
            }
        }
        return nullptr;
    }

    bool Init(const std::filesystem::path &gameDir, std::string *error) {
        std::lock_guard lock(g_initMutex);
        if (g_initialized) {
            return true;
        }

        // initialize() asserts on missing archives
        for (const char *required: {"aces.vromfs.bin", "game.vromfs.bin", "char.vromfs.bin"}) {
            if (!std::filesystem::exists(gameDir / required)) {
                SetError(error, "War Thunder files not found in " + gameDir.string() + " (missing " + required + ")");
                return false;
            }
        }

        try {
            InitOptions options{};
            options.game_path = gameDir.string();
            options.load_grps = false; // only needed for turret/hit analysis
            options.allowed_languages = {Languages::English, Languages::Russian, Languages::French};
            initialize(options);
        } catch (const std::exception &e) {
            SetError(error, std::string("Replay parser init failed: ") + e.what());
            return false;
        }
        g_initialized = true;
        return true;
    }

    bool IsInitialized() {
        std::lock_guard lock(g_initMutex);
        return g_initialized;
    }

    bool ParseHeader(const std::filesystem::path &file, Replay &out, std::string *error) {
        try {
            replay::Replay wrpl{file.string()};
            if (!OpenReplay(file, wrpl, error)) {
                return false;
            }
            out = Replay{};
            FillHeader(wrpl.getHeader(), out);
            return true;
        } catch (const std::exception &e) {
            SetError(error, "Failed to read " + file.filename().string() + ": " + e.what());
            return false;
        }
    }

    bool ParseFull(const std::filesystem::path &file, Replay &out, std::string *error, int recorderPid) {
        if (!IsInitialized()) {
            SetError(error, "Replay parser is not initialized (War Thunder folder not set?)");
            return false;
        }
        try {
            // A folder is a server replay, a file a client replay
            std::unique_ptr<replay::IReplay> opened;
            const bool server = std::filesystem::is_directory(file);
            if (server) {
                opened = std::make_unique<replay::ServerReplay>(file.string());
            } else {
                opened = std::make_unique<replay::Replay>(file.string());
            }
            replay::IReplay &wrpl = *opened;
            if (!OpenReplay(file, wrpl, error)) {
                return false;
            }
            out = Replay{};
            FillHeader(wrpl.getHeader(), out);
            out.serverReplay = server;
            if (server) {
                out.recorderPid = recorderPid;
            }

            LevelMapBounds(LevelName(out), out.tankMap, out.airMap);

            ParserState state{&wrpl};
            state.getConfig().GMOpts.turret_parsing = false; // needs grps, which Init() skips
            {
                auto reader = wrpl.getReplayReader();
                replay::ReplayPacket pkt{};
                while (reader->getNextPacket(pkt) && state.ParsePacket(pkt)) {}
            }
            out.seaLevel = state.getSeaLevel();
            out.lengthMs = state.finishedLoading() ? state.getReplayLengthMs() : state.getCurrTimeMs();

            std::vector<std::vector<const unit::Unit *>> unitsByPid;
            for (const unit::Unit *u: state.getUnitLookup()) {
                if (!u || u->owner_pid < 0) {
                    continue;
                }
                if (static_cast<size_t>(u->owner_pid) >= unitsByPid.size()) {
                    unitsByPid.resize(u->owner_pid + 1);
                }
                auto &units = unitsByPid[u->owner_pid];
                if (std::find(units.begin(), units.end(), u) == units.end()) {
                    units.push_back(u);
                }
            }
            const auto &players = state.getPlayers();
            for (size_t pid = 0; pid < players.size(); ++pid) {
                if (pid >= unitsByPid.size()) {
                    unitsByPid.resize(pid + 1);
                }
                for (const unit::Unit *u: players[pid].allOwnedUnits) {
                    auto &units = unitsByPid[pid];
                    if (u && std::find(units.begin(), units.end(), u) == units.end()) {
                        units.push_back(u);
                    }
                }
                std::stable_sort(unitsByPid[pid].begin(), unitsByPid[pid].end(),
                                 [](const unit::Unit *a, const unit::Unit *b) { return a->created_at_ms < b->created_at_ms; });
            }

            // Scoreboard from the footer, joined by account id (else name)
            const DataBlock *footer = wrpl.hasFooterBlk() ? &wrpl.getFooterBlk() : nullptr;
            const DataBlock *playersInfo = nullptr;
            if (footer) {
                if (const DataBlock *ui = footer->getBlockByName("uiScriptsData")) {
                    playersInfo = ui->getBlockByName("playersInfo");
                }
            }
            const auto findFooterPlayer = [footer](int64_t accountId, const std::string &name) -> const DataBlock * {
                if (!footer) {
                    return nullptr;
                }
                const DataBlock *byName = nullptr;
                for (uint32_t i = 0; i < footer->blockCount(); ++i) {
                    const DataBlock *b = footer->getBlock(i);
                    if (!b || std::strcmp(b->getBlockName(), "player") != 0) {
                        continue;
                    }
                    const char *userId = b->getStr("userId", "");
                    if (*userId && std::to_string(accountId) == userId) {
                        return b;
                    }
                    if (!byName && name == b->getStr("name", "")) {
                        byName = b;
                    }
                }
                return byName;
            };

            for (size_t pid = 0; pid < players.size(); ++pid) {
                const auto &plr = players[pid];
                const danet::Uid *uid = plr.uid.Get();
                if (!uid || uid->get_player_name().empty()) {
                    continue; // unused slot
                }
                Player p;
                p.pid = static_cast<int>(pid);
                p.accountId = uid->account_id;
                p.name = std::string(uid->get_player_name());
                if (const std::string *clan = plr.ClanTag.Get()) {
                    p.clanTag = *clan;
                }
                if (const uint8_t *team = plr.team.Get()) {
                    p.team = *team;
                }

                for (const unit::Unit *u: unitsByPid[pid]) {
                    // Units created for the spawn-screen preview never move
                    if (u->positions.history().empty()) {
                        continue;
                    }
                    std::string name = UnitId(u);
                    // "...": placeholder units with no real vehicle
                    const char *shopName = translate::localize_rNull(name + "_shop", Languages::English);
                    if (name.empty() || (shopName && std::string_view(shopName) == "...")) {
                        continue;
                    }
                    p.spawns.push_back({name, u->created_at_ms, u->killed_at_ms});

                    // Downsampled: plenty for a 2048 px map
                    Track track;
                    track.pid = static_cast<int>(pid);
                    track.vehicle = std::move(name);
                    track.aircraft = u->unitType == UnitType::AircraftType;
                    track.icon = VehicleClassIcon(u->getTags());
                    track.spawnMs = u->created_at_ms;
                    track.deathMs = u->killed_at_ms;
                    const uint32_t step = track.aircraft ? 500 : 1000;
                    const auto &history = u->positions.history();
                    for (size_t i = 0; i < history.size(); ++i) {
                        const auto &st = history[i];
                        const Point3 &loc = st.data.location;
                        if (loc.x == 0.f && loc.z == 0.f) {
                            continue;
                        }
                        const bool last = i + 1 == history.size();
                        if (!track.points.empty() && !last && st.time_ms - track.points.back().timeMs < step) {
                            continue;
                        }
                        // Ground heights are relative to the level's sea level, aircraft heights absolute
                        const float height = track.aircraft ? loc.y : loc.y + state.getSeaLevel();
                        track.points.push_back({st.time_ms, loc.x, loc.z, height});
                    }
                    if (!track.points.empty()) {
                        out.tracks.push_back(std::move(track));
                    }
                }
                if (!p.spawns.empty()) {
                    p.vehicle = p.spawns.back().vehicle;
                }

                if (const DataBlock *s = findFooterPlayer(p.accountId, p.name)) {
                    p.hasStats = true;
                    p.score = s->getInt("score", 0);
                    p.airKills = s->getInt("kills", 0);
                    p.groundKills = s->getInt("groundKills", 0);
                    p.navalKills = s->getInt("navalKills", 0);
                    p.aiAirKills = s->getInt("aiKills", 0);
                    p.aiGroundKills = s->getInt("aiGroundKills", 0);
                    p.aiNavalKills = s->getInt("aiNavalKills", 0);
                    p.aiKills = p.aiAirKills + p.aiGroundKills + p.aiNavalKills;
                    p.assists = s->getInt("assists", 0);
                    p.deaths = s->getInt("deaths", 0);
                    p.captures = s->getInt("captureZone", 0);
                    p.teamKills = s->getInt("teamKills", 0);
                    p.baseDamage = s->getInt("damageZone", 0);
                    p.damageDealt = s->getInt("awardDamage", 0);
                    p.missileEvades = s->getInt("missileEvades", 0);
                    p.shellInterceptions = s->getInt("shellIntgerceptions", s->getInt("shellInterceptions", 0)); // sic
                    p.squadId = s->getInt("squadId", 0);
                    p.autoSquad = s->getBool("autoSquad", true);
                    if (p.team == 0) {
                        p.team = s->getInt("team", 0);
                    }
                }
                if (playersInfo) {
                    const std::string key = "__int_" + std::to_string(p.accountId);
                    if (const DataBlock *info = playersInfo->getBlockByName(key.c_str())) {
                        p.country = info->getStr("country", "");
                        p.mrank = info->getInt("mrank", 0);
                        if (const DataBlock *crafts = info->getBlockByName("crafts")) {
                            for (int slot = 0; slot < 16; ++slot) {
                                const char *id = crafts->getStr(std::to_string(slot).c_str(), nullptr);
                                if (id && *id) {
                                    p.lineup.emplace_back(id);
                                }
                            }
                        }
                    }
                }
                out.players.push_back(std::move(p));
            }

            {
                constexpr uint32_t STORE_STEP_MS = 100;
                const auto addStores = [&out](const auto &list, StoreKind kind) {
                    for (const auto *s: list) {
                        if (!s) {
                            continue;
                        }
                        const auto &recorded = s->positions.history();
                        const auto &history = recorded.empty() ? s->ballistic_positions.history() : recorded;
                        if (history.empty()) {
                            continue;
                        }
                        Store store;
                        store.kind = kind;
                        store.pid = s->owned_by ? s->owned_by->owner_pid : -1;
                        if (s->weapon_obj) {
                            store.weapon = s->weapon_obj->weapon_name;
                        }
                        for (size_t i = 0; i < history.size(); ++i) {
                            const auto &st = history[i];
                            const Point3 &loc = st.data.location;
                            if (loc.x == 0.f && loc.z == 0.f) {
                                continue;
                            }
                            const bool last = i + 1 == history.size();
                            if (!store.points.empty() && !last && st.time_ms - store.points.back().timeMs < STORE_STEP_MS) {
                                continue;
                            }
                            store.points.push_back({st.time_ms, loc.x, loc.z, loc.y});
                        }
                        if (store.points.empty()) {
                            continue;
                        }
                        store.launchMs = s->created_at_ms != 0xFFFFFFFF ? s->created_at_ms : store.points.front().timeMs;
                        store.endMs = s->destroyed_at_ms != 0xFFFFFFFF ? s->destroyed_at_ms : store.points.back().timeMs;
                        out.stores.push_back(std::move(store));
                    }
                };
                addStores(collect_all_rockets(state), StoreKind::Rocket);
                addStores(collect_all_bombs(state), StoreKind::Bomb);
                addStores(collect_all_jettisoned(state), StoreKind::Other);
            }

            const auto playerByUnit = [&out](const unit::Unit *u) -> Player * {
                if (!u || u->owner_pid < 0) {
                    return nullptr;
                }
                for (auto &p: out.players) {
                    if (p.pid == u->owner_pid) {
                        return &p;
                    }
                }
                return nullptr;
            };
            for (const auto &shot: state.getShotEvents()) {
                if (Player *p = playerByUnit(shot.unit)) {
                    ++p->shotsFired;
                }
            }
            // Server replays carry each hit record twice
            std::vector<const mpi::HitAnalysis *> hits;
            {
                std::set<std::tuple<const void *, const void *, int32_t, uint32_t>> seen;
                for (const auto &hit: state.getHitAnalysis()) {
                    const uint32_t when = hit.projectile_uid != 0 ? 0 : hit.time_ms;
                    if (seen.emplace(hit.offender_unit, hit.offended_unit, hit.projectile_uid, when).second) {
                        hits.push_back(&hit);
                    }
                }
            }
            for (const auto *hit: hits) {
                if (Player *p = playerByUnit(hit->offender_unit)) {
                    ++p->hitsDealt;
                }
                if (Player *p = playerByUnit(hit->offended_unit)) {
                    ++p->hitsTaken;
                }
            }
            // A shell that crits several parts gives several records: count each projectile once
            std::set<std::tuple<int, int, uint64_t>> critShots; // (shooter pid, victim pid, projectile)
            for (const auto &dmg: state.getHitDamages()) {
                if (!dmg.crit || !dmg.offender_unit || !dmg.offended_unit) {
                    continue;
                }
                const uint64_t key = (uint64_t(dmg.projectile.offender_oid) << 32) |
                                     (uint64_t(dmg.projectile.projectile_id) << 8) | dmg.projectile.generation;
                critShots.emplace(dmg.offender_unit->owner_pid, dmg.offended_unit->owner_pid, key);
            }
            for (const auto &[from, to, key]: critShots) {
                for (auto &p: out.players) {
                    if (p.pid == from) {
                        ++p.critsDealt;
                    }
                }
            }

            const auto tally = [](std::vector<HitTally> &list, int pid) -> HitTally & {
                for (auto &t: list) {
                    if (t.pid == pid) {
                        return t;
                    }
                }
                return list.emplace_back(HitTally{pid});
            };
            const auto ownerPid = [](const unit::Unit *u) { return u ? u->owner_pid : -1; };
            if (out.recorderPid >= 0) {
                const auto addVehicle = [](HitTally &t, const unit::Unit *u) {
                    std::string name = UnitId(u);
                    if (!name.empty() && std::find(t.vehicles.begin(), t.vehicles.end(), name) == t.vehicles.end()) {
                        t.vehicles.push_back(std::move(name));
                    }
                };
                for (const auto *hit: hits) {
                    const int from = ownerPid(hit->offender_unit), to = ownerPid(hit->offended_unit);
                    if (from == out.recorderPid && to >= 0 && to != from) {
                        auto &t = tally(out.recorderHitsDealt, to);
                        ++t.hits;
                        addVehicle(t, hit->offended_unit);
                    }
                    if (to == out.recorderPid && from >= 0 && from != to) {
                        auto &t = tally(out.recorderHitsTaken, from);
                        ++t.hits;
                        addVehicle(t, hit->offender_unit);
                    }
                }
                for (const auto &[from, to, key]: critShots) {
                    if (from == out.recorderPid && to >= 0 && to != from) {
                        ++tally(out.recorderHitsDealt, to).crits;
                    }
                    if (to == out.recorderPid && from >= 0 && from != to) {
                        ++tally(out.recorderHitsTaken, from).crits;
                    }
                }
                const auto byHits = [](const HitTally &a, const HitTally &b) { return a.hits > b.hits; };
                std::sort(out.recorderHitsDealt.begin(), out.recorderHitsDealt.end(), byHits);
                std::sort(out.recorderHitsTaken.begin(), out.recorderHitsTaken.end(), byHits);
            }

            // Out of tickets loses; at the time limit, more tickets wins
            const auto &teams = state.getTeams();
            for (int t = 1; t <= 2; ++t) {
                if (const uint16_t *tickets = teams[t].tickets.Get()) {
                    out.teamTickets[t] = *tickets;
                }
            }
            {
                const auto &h1 = teams[1].tickets.history();
                const auto &h2 = teams[2].tickets.history();
                size_t i1 = 0, i2 = 0;
                int v1 = 0, v2 = 0;
                while (i1 < h1.size() || i2 < h2.size()) {
                    const uint32_t ta = i1 < h1.size() ? h1[i1].time_ms : UINT32_MAX;
                    const uint32_t tb = i2 < h2.size() ? h2[i2].time_ms : UINT32_MAX;
                    const uint32_t t = std::min(ta, tb);
                    while (i1 < h1.size() && h1[i1].time_ms == t) {
                        v1 = h1[i1++].data;
                    }
                    while (i2 < h2.size() && h2[i2].time_ms == t) {
                        v2 = h2[i2++].data;
                    }
                    if (!out.tickets.empty() && out.tickets.back().timeMs == t) {
                        out.tickets.back() = {t, v1, v2};
                    } else {
                        out.tickets.push_back({t, v1, v2});
                    }
                }
            }
            const int t1 = out.teamTickets[1], t2 = out.teamTickets[2];
            const bool reachedTimeLimit = out.timeLimitMin > 0 && out.lengthMs + 5000 >= out.timeLimitMin * 60000u;
            if ((t1 == 0) != (t2 == 0)) {
                out.winningTeam = t1 == 0 ? 2 : 1;
            } else if (reachedTimeLimit && t1 != t2) {
                out.winningTeam = t1 > t2 ? 1 : 2;
            }

            for (const auto &msg: state.getChatMessages()) {
                // is_local_message is set on ordinary team/all chat too
                out.chat.push_back({msg.time_ms, msg.player_name, msg.message, static_cast<int>(msg.channel),
                                    msg.is_quick_message});
            }

            for (const mpi::IBattleMessage *bm: state.getBattleMessages()) {
                if (auto *kill = dynamic_cast<const mpi::KillMessage *>(bm)) {
                    Kill k;
                    k.timeMs = kill->time_ms;
                    k.offenderPid = kill->offender_unit ? kill->offender_unit->owner_pid : kill->offender_pid;
                    k.offenderVehicle = kill->offender_unit ? UnitId(kill->offender_unit) : kill->offender_vehicle;
                    k.victimPid = kill->offended_unit ? kill->offended_unit->owner_pid : kill->VictimPid;
                    k.victimVehicle = UnitId(kill->offended_unit);
                    k.weapon = kill->used_weapon;
                    if (kill->offended_unit) {
                        const Point3 &pos = kill->offended_unit_position;
                        k.hasPosition = pos.x != 0.f || pos.z != 0.f;
                        k.x = pos.x;
                        k.z = pos.z;
                    }
                    out.kills.push_back(std::move(k));
                } else if (auto *award = dynamic_cast<const mpi::AwardMessage *>(bm)) {
                    // hidden_* are internal streak trackers with no text
                    if (award->award.rfind("hidden_", 0) == 0) {
                        continue;
                    }
                    out.awards.push_back({award->time_ms, award->player_pid, award->award, award->stage});
                }
            }

            // Where the ground fighting happened: mean of all ground track points
            float battleX = 0.f, battleZ = 0.f;
            {
                double sx = 0, sz = 0;
                size_t n = 0;
                for (const auto &t: out.tracks) {
                    if (t.aircraft) {
                        continue;
                    }
                    for (const auto &p: t.points) {
                        sx += p.x;
                        sz += p.z;
                        ++n;
                    }
                }
                if (n) {
                    battleX = static_cast<float>(sx / n);
                    battleZ = static_cast<float>(sz / n);
                }
            }
            bool missionAreasLoaded = false;
            std::vector<MissionCaptureArea> missionCaptures;
            for (const auto *zoneState: state.getZones()) {
                if (!zoneState || zoneState->history().empty()) {
                    continue;
                }
                const MissionZone *zone = zoneState->history().back().data;
                const auto *capture = dynamic_cast<const ::CaptureZone *>(zone);
                if (!capture) {
                    continue;
                }
                // The area can arrive after the zone (area_id: cmake/patches/wrplreplayparser-zone-area-id.patch)
                const MissionArea *area = zone->area;
                const auto &areas = state.getMissionAreas1();
                if (!area && zone->area_id < areas.size() && areas[zone->area_id] &&
                    !areas[zone->area_id]->history().empty()) {
                    area = areas[zone->area_id]->history().back().data;
                }
                const uint8_t *icon = capture->iconIdx.Get();
                const int zoneIndex = icon ? *icon : static_cast<int>(out.zones.size());
                CaptureZone z;
                z.label = std::string(1, static_cast<char>('A' + zoneIndex % 26));
                if (area) {
                    const TMatrix &tm = area->tm;
                    const Point3 &pos = tm.getcol(3);
                    const Point3 &axis = tm.getcol(0);
                    z.x = pos.x;
                    z.z = pos.z;
                    z.radius = std::sqrt(axis.x * axis.x + axis.y * axis.y + axis.z * axis.z);
                } else {
                    // Some replays never replicate the mission areas: fall back to the mission file's, by zone number
                    if (!missionAreasLoaded) {
                        missionAreasLoaded = true;
                        missionCaptures = LoadMissionCaptureAreas(out.missionFile);
                    }
                    // Arcade and realistic variants can sit far apart: take the one nearest the fighting
                    const bool singleZone = state.getZones().size() == 1;
                    const MissionCaptureArea *match = nullptr;
                    float best = 0.f;
                    for (const auto &c: missionCaptures) {
                        if (!singleZone && c.number != zoneIndex + 1) {
                            continue;
                        }
                        const float d = (c.x - battleX) * (c.x - battleX) + (c.z - battleZ) * (c.z - battleZ);
                        const bool better = !match || (c.exact != match->exact ? c.exact : d < best);
                        if (better) {
                            match = &c;
                            best = d;
                        }
                    }
                    if (!match) {
                        continue;
                    }
                    z.x = match->x;
                    z.z = match->z;
                    z.radius = match->radius;
                }
                for (const auto &st: capture->conqTeam.history()) {
                    if (z.owners.empty() || z.owners.back().team != st.data) {
                        z.owners.push_back({st.time_ms, st.data});
                    }
                }
                for (const auto &st: capture->mpTimeX100.history()) {
                    z.progress.push_back({st.time_ms, st.data});
                }
                // Captured at a full bar; neutralized when a held zone drains past 0
                int holder = 0;
                for (const auto &p: z.progress) {
                    const int full = p.value <= -CAPTURE_FULL ? 1 : p.value >= CAPTURE_FULL ? 2 : 0;
                    if (full != 0 && full != holder) {
                        holder = full;
                        z.events.push_back({p.timeMs, full});
                    } else if (holder != 0 && (holder == 1 ? p.value >= 0 : p.value <= 0)) {
                        holder = 0;
                        z.events.push_back({p.timeMs, 0});
                    }
                }
                out.zones.push_back(std::move(z));
            }

            // The battle's rank picks the mission's airfield set
            for (const auto &p: out.players) {
                out.matchRank = std::max(out.matchRank, p.mrank);
            }
            {
                std::set<std::string> visited;
                CollectAirfields(out.missionFile, out.matchRank, 0, visited, out.airfields);
            }
            MatchAirfieldTeams(out);

            out.fullyParsed = true;
            return true;
        } catch (const std::exception &e) {
            SetError(error, "Failed to parse " + file.filename().string() + ": " + e.what());
            return false;
        }
    }

    std::string DumpMissionAreas(const std::filesystem::path &file) {
        if (!IsInitialized()) {
            return "parser not initialized";
        }
        Replay r;
        std::string err;
        if (!ParseHeader(file, r, &err)) {
            return err;
        }
        std::ostringstream out;
        out << "mission file: " << r.missionFile << "\n";
        DataBlock mis;
        if (!dblk::load(mis, r.missionFile.c_str(), dblk::ReadFlag::ROBUST)) {
            return out.str() + "could not load\n";
        }
        const DataBlock *areas = mis.getBlockByName("areas");
        if (!areas) {
            return out.str() + "no areas block\n";
        }
        for (uint32_t i = 0; i < areas->blockCount(); ++i) {
            const DataBlock *a = areas->getBlock(i);
            const TMatrix tm = a->getTm("tm", TMatrix::IDENT);
            const Point3 p = tm.getcol(3);
            out << i << " " << a->getBlockName() << " type=" << a->getStr("type", "?") << " pos=(" << p.x << ", "
                << p.z << ") scale=" << std::sqrt(Point3(tm.getcol(0)).lengthSq()) << "\n";
        }
        return out.str();
    }

    void ListVromfs(const std::filesystem::path &file) {
        VROMFs vromfs{file.string()};
        const_cast<Directory &>(vromfs.getDirectory()).print(0);
    }

    std::string PacketStats(const std::filesystem::path &file) {
        replay::Replay wrpl{file.string()};
        if (!wrpl.isValid()) {
            return std::string(wrpl.lastError());
        }
        auto reader = wrpl.getReplayReader();
        replay::ReplayPacket pkt{};
        uint32_t counts[16] = {};
        uint32_t firstMs[16], lastMs[16] = {};
        std::fill(std::begin(firstMs), std::end(firstMs), UINT32_MAX);
        size_t bytes[16] = {};
        while (reader->getNextPacket(pkt)) {
            const auto t = static_cast<size_t>(pkt.type) & 15;
            ++counts[t];
            firstMs[t] = std::min(firstMs[t], pkt.timestamp_ms);
            lastMs[t] = std::max(lastMs[t], pkt.timestamp_ms);
            bytes[t] += pkt.stream.GetNumberOfBytesUsed();
            if (pkt.type == replay::ReplayPacketType::EndMarker) {
                break;
            }
        }
        std::ostringstream out;
        for (int t = 0; t < 16; ++t) {
            if (counts[t]) {
                out << "type " << t << ": " << counts[t] << " packets, " << bytes[t] << " bytes, " << firstMs[t]
                    << ".." << lastMs[t] << " ms\n";
            }
        }
        return out.str();
    }

    std::string DumpLevelBlk(const std::string &levelName) {
        if (!IsInitialized()) {
            return "parser not initialized";
        }
        const std::string path = levelName.ends_with(".blk") ? levelName : "levels/" + levelName + ".blk";
        DataBlock blk;
        if (!dblk::load(blk, path.c_str(), dblk::ReadFlag::ROBUST)) {
            return path + " not found";
        }
        std::ostringstream out;
        blk.printBlock(out);
        return out.str();
    }

    std::string DumpBlocks(const std::filesystem::path &file) {
        replay::Replay wrpl{file.string()};
        if (!wrpl.isValid()) {
            return std::string(wrpl.lastError());
        }
        std::ostringstream out;
        out << "=== header blk\n";
        wrpl.getHeaderBlk().printBlock(out);
        out << "\n=== footer blk (present: " << wrpl.hasFooterBlk() << ")\n";
        if (wrpl.hasFooterBlk()) {
            wrpl.getFooterBlk().printBlock(out);
        }
        return out.str();
    }

    void MergeLocal(Replay &server, const Replay &local) {
        if (server.recorderPid < 0) {
            server.recorderPid = local.recorderPid;
        }

        // Chat is the recorder's: the server's chat is a different selection
        server.chat = local.chat;

        // Lineups and battle ratings only reach the players' own clients
        for (auto &p: server.players) {
            const Player *lp = local.findPlayer(p.pid);
            if (!lp || lp->name != p.name) {
                lp = nullptr;
                for (const auto &candidate: local.players) {
                    if (candidate.name == p.name) {
                        lp = &candidate;
                    }
                }
            }
            if (!lp) {
                continue;
            }
            if (p.lineup.empty()) {
                p.lineup = lp->lineup;
            }
            if (p.mrank == 0) {
                p.mrank = lp->mrank;
            }
        }
        if (server.matchRank == 0 && local.matchRank > 0) {
            server.matchRank = local.matchRank;
            server.airfields = local.airfields;
        }
    }

    bool LevelMapBounds(const std::string &levelName, MapBounds &tankMap, MapBounds &airMap) {
        tankMap = airMap = {};
        DataBlock level;
        const std::string levelBlk = "levels/" + levelName + ".blk";
        if (!dblk::load(level, levelBlk.c_str(), dblk::ReadFlag::ROBUST)) {
            return false;
        }
        const auto readBounds = [&level](const char *corner0, const char *corner1, MapBounds &bounds) {
            if (level.findParam(corner0) < 0 || level.findParam(corner1) < 0) {
                return;
            }
            const Point2 p0 = level.getPoint2(corner0, Point2(0, 0));
            const Point2 p1 = level.getPoint2(corner1, Point2(0, 0));
            if (p0.x == p1.x || p0.y == p1.y) {
                return;
            }
            bounds = {true, p0.x, p0.y, p1.x, p1.y};
        };
        readBounds("tankMapCoord0", "tankMapCoord1", tankMap);
        readBounds("mapCoord0", "mapCoord1", airMap);
        return true;
    }

    namespace {
        std::mutex g_namesMutex;
        Languages g_displayLanguage = Languages::English;
        std::unordered_map<std::string, std::string> g_names; // "<kind>|<key>" -> name
        std::unordered_map<std::string, std::string> g_vehicleTable; // lowercase vehicle id -> name
        std::unordered_map<std::string, std::string> g_gameTable;    // map, mode and award key -> text

        void LoadTable(const std::filesystem::path &file, std::unordered_map<std::string, std::string> &table) {
            table.clear();
            std::ifstream in(file);
            if (!in) {
                return;
            }
            const auto json = nlohmann::json::parse(in, nullptr, false);
            if (!json.is_object()) {
                return;
            }
            for (const auto &[key, value]: json.items()) {
                if (value.is_string()) {
                    table.emplace(key, value.get<std::string>());
                }
            }
        }

        // Name table first, then the game's language files; empty if neither has it
        std::string Lookup(const std::string &key) {
            if (key.empty()) {
                return {};
            }
            if (auto it = g_gameTable.find(key); it != g_gameTable.end()) {
                return it->second;
            }
            if (!IsInitialized()) {
                return {};
            }
            const char *s = translate::localize_rNull(key, g_displayLanguage);
            return s ? s : std::string{};
        }

        // Not cached before Init, or the fallback would stick.
        template<typename Make>
        std::string Cached(const std::string &cacheKey, const Make &make) {
            std::lock_guard lock(g_namesMutex);
            if (auto it = g_names.find(cacheKey); it != g_names.end()) {
                return it->second;
            }
            if (!IsInitialized()) {
                return make();
            }
            return g_names.emplace(cacheKey, make()).first->second;
        }

        // e.g. "missions/_Dom1;sector_montmedy/name;missions/winter"
        std::vector<std::string> LocationParts(const std::string &locationName) {
            std::vector<std::string> parts;
            for (size_t start = 0; start <= locationName.size();) {
                const auto end = locationName.find(';', start);
                parts.push_back(locationName.substr(start, end == std::string::npos ? std::string::npos : end - start));
                if (end == std::string::npos) {
                    break;
                }
                start = end + 1;
            }
            return parts;
        }
    }

    void SetDisplayLanguage(const std::string &code, const std::filesystem::path &vehicleNames,
                            const std::filesystem::path &gameNames) {
        std::lock_guard lock(g_namesMutex);
        g_displayLanguage = LanguageFromCode(code);
        g_names.clear();
        LoadTable(vehicleNames, g_vehicleTable);
        LoadTable(gameNames, g_gameTable);
    }

    std::string VehicleName(const std::string &unitId) {
        return Cached("v|" + unitId, [&unitId] {
            std::string id = unitId;
            std::transform(id.begin(), id.end(), id.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (auto it = g_vehicleTable.find(id); it != g_vehicleTable.end()) {
                return it->second;
            }
            std::string name = Lookup(unitId + "_shop");
            return name.empty() ? unitId : name;
        });
    }

    std::string MapName(const std::string &locationName, const std::string &levelName) {
        return Cached("m|" + locationName + "|" + levelName, [&] {
            const auto parts = LocationParts(locationName);
            std::string name = parts.size() > 1 ? Lookup(parts[1]) : std::string{};
            if (name.empty()) {
                return levelName;
            }
            for (size_t i = 2; i < parts.size(); ++i) {
                const std::string variant = Lookup(parts[i]);
                if (variant.empty()) {
                    continue;
                }
                const bool parenthesized = variant[0] == '(' || variant.starts_with(FULLWIDTH_PAREN);
                name += parenthesized ? " " + variant : " (" + variant + ")";
            }
            std::erase(name, '\t'); // tabs as line-break hints
            return name;
        });
    }

    std::string ModeName(const std::string &locationName, const std::string &missionName) {
        return Cached("g|" + locationName + "|" + missionName, [&] {
            const auto parts = LocationParts(locationName);
            std::string mode = parts.empty() ? std::string{} : Lookup(parts[0]);
            if (mode.empty()) {
                const auto underscore = missionName.rfind('_');
                mode = underscore == std::string::npos ? missionName : missionName.substr(underscore + 1);
            }
            // "[Conquest #1]"
            if (mode.size() >= 2 && mode.front() == '[' && mode.back() == ']') {
                mode = mode.substr(1, mode.size() - 2);
            }
            return mode;
        });
    }

    std::string MapName(const Replay &r) { return MapName(r.locationName, LevelName(r)); }
    std::string ModeName(const Replay &r) { return ModeName(r.locationName, r.missionName); }

    std::string AwardName(const std::string &award, uint32_t stage) {
        return Cached("a|" + award + "|" + std::to_string(stage), [&] {
            std::string text = Lookup("streaks/" + award);
            if (text.empty()) {
                return award;
            }
            // "Tank Rescuer: x%d"
            if (const auto at = text.find("%d"); at != std::string::npos) {
                if (stage > 0) {
                    text.replace(at, 2, std::to_string(stage));
                } else {
                    const bool hasX = at >= 2 && text.compare(at - 2, 2, " x") == 0;
                    text.erase(hasX ? at - 2 : at, hasX ? 4 : 2);
                }
            }
            return text;
        });
    }

    std::string WeaponName(const std::string &weapon) {
        if (weapon.empty()) {
            return {};
        }
        return Cached("w|" + weapon, [&] {
            const std::string text = Lookup("weapons/" + weapon);
            return text.empty() ? weapon : text;
        });
    }

    std::string LevelName(const Replay &replay) {
        std::filesystem::path p{replay.levelPath};
        return p.stem().string();
    }
}
