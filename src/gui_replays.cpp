// Replay list, replay details and player details windows.

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include <SDL3/SDL.h>
#include <SDL3_image/SDL_image.h>

#include "i18n.h"
#include "app_state.h"
#include "constants.h"
#include "data_update.h"
#include "app_paths.h"
#include "gui_replay_common.h"
#include "gui_windows.h"
#include "replay_manager.h"

using replay_db::Result;
using replay_parser::Player;
using replay_parser::Replay;

namespace gui_replay {
std::string FormatDuration(uint32_t ms) {
    char buf[16];
    const uint32_t s = ms / 1000;
    if (s >= 3600) {
        std::snprintf(buf, sizeof(buf), "%u:%02u:%02u", s / 3600, (s / 60) % 60, s % 60);
    } else {
        std::snprintf(buf, sizeof(buf), "%02u:%02u", s / 60, s % 60);
    }
    return buf;
}

std::string FormatClock(uint32_t ms) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%02u:%02u", ms / 60000, (ms / 1000) % 60);
    return buf;
}

std::string FormatLocalDateTime(uint32_t epochSeconds) {
    if (epochSeconds == 0) {
        return "-";
    }
    const std::time_t t = epochSeconds;
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm);
    return buf;
}

// Strips the game's <color=...> markup
std::string StripMarkup(const std::string &text) {
    std::string out;
    out.reserve(text.size());
    bool inTag = false;
    for (char c: text) {
        if (c == '<') {
            inTag = true;
        } else if (c == '>') {
            inTag = false;
        } else if (!inTag) {
            out += c;
        }
    }
    return out;
}

const char *ChatChannelName(int channel) {
    switch (channel) {
        case 0: return tr("Team");
        case 1: return tr("All");
        case 2: return tr("Squad");
        default: return tr("Direct");
    }
}

const char *ResultText(Result r) {
    switch (r) {
        case Result::Victory: return tr("Victory");
        case Result::Defeat: return tr("Defeat");
        default: return tr("Left");
    }
}

ImVec4 ResultColor(Result r) {
    switch (r) {
        case Result::Victory: return Constants::COLOR_VICTORY;
        case Result::Defeat: return Constants::COLOR_AXIS;
        default: return Constants::COLOR_LEFT;
    }
}

// "Conquest #1" -> "Conquest", for the mode filter
std::string ModeFamily(const std::string &mode) {
    const auto hash = mode.find(" #");
    return hash == std::string::npos ? mode : mode.substr(0, hash);
}

Result ResultFor(const Replay &r) {
    const Player *rec = r.findPlayer(r.recorderPid);
    if (!rec || r.winningTeam == 0) {
        return Result::Unknown;
    }
    return r.winningTeam == rec->team ? Result::Victory : Result::Defeat;
}

ImVec4 AlliedColor() {
    const auto &c = g_AppState.prefs.alliedColor;
    return ImVec4(c[0], c[1], c[2], c[3]);
}

ImVec4 EnemyColor() {
    const auto &c = g_AppState.prefs.enemyColor;
    return ImVec4(c[0], c[1], c[2], c[3]);
}

float TrailThickness(bool aircraft) {
    const float t = std::clamp(g_AppState.prefs.trailThickness, 0.5f, 8.0f);
    return aircraft ? std::max(0.5f, t * 0.55f) : t;
}

ImVec4 TeamColor(const Replay &r, int pid) {
    const Player *recorder = r.findPlayer(r.recorderPid);
    const Player *p = r.findPlayer(pid);
    if (!p || (p->team != 1 && p->team != 2)) {
        return ImGui::GetStyleColorVec4(ImGuiCol_Text);
    }
    // No recorder: team 1 blue, team 2 red
    const int own = recorder ? recorder->team : 1;
    return p->team == own ? AlliedColor() : EnemyColor();
}

bool KillSideIsAI(const Replay &r, const replay_parser::Kill &k, bool offender) {
    const int pid = offender ? k.offenderPid : k.victimPid;
    const std::string &vehicle = offender ? k.offenderVehicle : k.victimVehicle;
    return r.findPlayer(pid) == nullptr && !vehicle.empty();
}

std::string KillSideName(const Replay &r, const replay_parser::Kill &k, bool offender) {
    if (const Player *p = r.findPlayer(offender ? k.offenderPid : k.victimPid)) {
        return p->name;
    }
    return KillSideIsAI(r, k, offender) ? tr("AI") : "?";
}

ImVec4 KillSideColor(const Replay &r, const replay_parser::Kill &k, bool offender) {
    const int pid = offender ? k.offenderPid : k.victimPid;
    if (r.findPlayer(pid) || !KillSideIsAI(r, k, offender)) {
        return TeamColor(r, pid);
    }
    const Player *other = r.findPlayer(offender ? k.victimPid : k.offenderPid);
    if (!other || (other->team != 1 && other->team != 2)) {
        return ImGui::GetStyleColorVec4(ImGuiCol_Text);
    }
    const Player *recorder = r.findPlayer(r.recorderPid);
    const int own = recorder ? recorder->team : 1;
    return 3 - other->team == own ? AlliedColor() : EnemyColor();
}

int PidByName(const Replay &r, const std::string &name) {
    for (const auto &p: r.players) {
        if (p.name == name) {
            return p.pid;
        }
    }
    return -1;
}

bool FindMapImage(const Replay &r, MapImage &out) {
    const std::string level = replay_parser::LevelName(r);
    const struct {
        const char *suffix;
        const replay_parser::MapBounds &bounds;
        bool tank;
    } candidates[] = {{"_tankmap", r.tankMap, true}, {"_map", r.airMap, false}};
    for (const auto &c: candidates) {
        std::string path = FindImageAsset(level + c.suffix);
        if (path.empty()) {
            continue;
        }
        out = {std::move(path), c.bounds, c.tank};
        return true;
    }
    return false;
}

bool FindPlaybackMaps(const Replay &r, PlaybackMaps &out) {
    out = {};
    const std::string level = replay_parser::LevelName(r);
    const std::string tank = r.tankMap.valid ? FindImageAsset(level + "_tankmap") : std::string{};
    const std::string air = r.airMap.valid ? FindImageAsset(level + "_map") : std::string{};
    if (!air.empty()) {
        out.base = {air, r.airMap, false};
        if (!tank.empty()) {
            out.detail = {tank, r.tankMap, true};
            out.hasDetail = true;
        }
        return true;
    }
    if (!tank.empty()) {
        out.base = {tank, r.tankMap, true};
        return true;
    }
    return false;
}

namespace {
// Recently used map textures, most recent first
constexpr size_t MAP_TEXTURE_CACHE = 4;
std::vector<std::pair<std::string, SDL_Texture *>> g_mapTextures;
}

SDL_Texture *MapTexture(const std::string &path) {
    if (path.empty() || g_AppState.renderer == nullptr) {
        return nullptr;
    }
    auto it = std::find_if(g_mapTextures.begin(), g_mapTextures.end(), [&path](const auto &e) { return e.first == path; });
    if (it != g_mapTextures.end()) {
        std::rotate(g_mapTextures.begin(), it, it + 1);
        return g_mapTextures.front().second;
    }
    SDL_Surface *surface = IMG_Load(path.c_str());
    if (surface == nullptr) {
        SDL_Log("Failed to load map image '%s': %s", path.c_str(), SDL_GetError());
        return nullptr;
    }
    SDL_Texture *texture = SDL_CreateTextureFromSurface(g_AppState.renderer, surface);
    SDL_DestroySurface(surface);
    if (texture == nullptr) {
        return nullptr;
    }
    if (g_mapTextures.size() >= MAP_TEXTURE_CACHE) {
        SDL_DestroyTexture(g_mapTextures.back().second);
        g_mapTextures.pop_back();
    }
    g_mapTextures.insert(g_mapTextures.begin(), {path, texture});
    return texture;
}

void ReleaseMapTextures() {
    for (const auto &[path, texture]: g_mapTextures) {
        SDL_DestroyTexture(texture);
    }
    g_mapTextures.clear();
}

ImVec2 WorldToUV(const replay_parser::MapBounds &b, float x, float z) {
    // North (+z) at the top
    return {(x - b.x0) / (b.x1 - b.x0), (b.z1 - z) / (b.z1 - b.z0)};
}
} // namespace gui_replay

using namespace gui_replay;

namespace {
void InfoRow(const char *label, const std::string &value, const ImVec4 *color = nullptr) {
    ImGui::TextDisabled("%s", label);
    ImGui::SameLine(110);
    if (color) {
        ImGui::TextColored(*color, "%s", value.c_str());
    } else {
        ImGui::TextUnformatted(value.c_str());
    }
}

enum ResultFilter : int { AllResults, Victories, Defeats, LeftEarly };
enum class TreeCommand { None, CollapseAll, ExpandAll };

int g_resultFilter = AllResults;
std::string g_modeFilter; // empty = all modes
bool g_hideUnreadable = false;
TreeCommand g_treeCommand = TreeCommand::None;

int g_playerReplayId = -1;
int g_playerPid = -1;

void OpenPlayer(int replayId, int pid) {
    g_playerReplayId = replayId;
    g_playerPid = pid;
    g_AppState.showPlayerWindow = true;
}

bool MatchesFilters(const replay_db::Summary &s) {
    if (!s.ok) {
        return !g_hideUnreadable && g_resultFilter == AllResults && g_modeFilter.empty();
    }
    if (g_resultFilter == Victories && s.result != Result::Victory) {
        return false;
    }
    if (g_resultFilter == Defeats && s.result != Result::Defeat) {
        return false;
    }
    if (g_resultFilter == LeftEarly && s.result != Result::Unknown) {
        return false;
    }
    if (!g_modeFilter.empty() && ModeFamily(replay_parser::ModeName(s.locationName, s.missionName)) != g_modeFilter) {
        return false;
    }
    return true;
}

void DrawFilterBar(const std::set<std::string> &modes) {
    const int resultBefore = g_resultFilter;
    const std::string modeBefore = g_modeFilter;
    const char *results[] = {tr("All results"), tr("Victories"), tr("Defeats"), tr("Left")};
    ImGui::SetNextItemWidth(120);
    ImGui::Combo("##result", &g_resultFilter, results, IM_ARRAYSIZE(results));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(150);
    if (ImGui::BeginCombo("##mode", g_modeFilter.empty() ? tr("All modes") : g_modeFilter.c_str())) {
        if (ImGui::Selectable(tr("All modes"), g_modeFilter.empty())) {
            g_modeFilter.clear();
        }
        for (const auto &m: modes) {
            if (ImGui::Selectable(m.c_str(), g_modeFilter == m)) {
                g_modeFilter = m;
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::Checkbox(tr("Hide unreadable"), &g_hideUnreadable);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(tr("Hide replays recorded with older game versions"));
    }

    const bool narrowed = g_resultFilter != resultBefore || g_modeFilter != modeBefore;
    if (narrowed && (g_resultFilter != AllResults || !g_modeFilter.empty())) {
        g_treeCommand = TreeCommand::ExpandAll;
    }
}

void DrawReplayRow(const ReplayFile &replay) {
    const replay_db::Summary &s = replay.summary;
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    const bool selected = g_AppState.selectedReplayId == replay.id;
    char label[64];
    std::snprintf(label, sizeof(label), "%s%s##%d", replay.time.substr(0, 5).c_str(), replay.isServerReplay ? " (srv)" : "", replay.id);
    if (ImGui::Selectable(label, selected, ImGuiSelectableFlags_SpanAllColumns)) {
        g_AppState.selectedReplayId = replay.id;
        g_AppState.showDetailsWindow = true;
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", replay.filename.c_str());
    }

    ImGui::TableSetColumnIndex(1);
    if (!s.ok) {
        ImGui::TextDisabled("%s", s.oldFormat ? tr("older game version") : tr("could not be read"));
        return;
    }
    ImGui::TextUnformatted(replay_parser::MapName(s.locationName, s.level).c_str());
    ImGui::TableSetColumnIndex(2);
    ImGui::TextUnformatted(replay_parser::ModeName(s.locationName, s.missionName).c_str());
    ImGui::TableSetColumnIndex(3);
    ImGui::TextColored(ResultColor(s.result), "%s", ResultText(s.result));
}

struct KD {
    int kills = 0;
    int deaths = 0;
};

// For replays without a scoreboard
std::unordered_map<int, KD> CountKD(const Replay &r) {
    std::unordered_map<int, KD> byPid;
    for (const auto &k: r.kills) {
        ++byPid[k.offenderPid].kills;
        ++byPid[k.victimPid].deaths;
    }
    return byPid;
}

struct StatColumn {
    const char *header;
    const char *tooltip; // may be null
    int (*value)(const Player &);
    float width;
    bool hiddenByDefault; // shown from the header's right-click menu
    bool hideWhenAllZero;
};

const StatColumn STAT_COLUMNS[] = {
    {N_("BR"), N_("Battle rating of the player's lineup"), [](const Player &p) { return p.mrank; }, 0.5f, false, true},
    {N_("Score"), nullptr, [](const Player &p) { return p.score; }, 0.8f, false, false},
    {N_("Air"), N_("Aircraft destroyed"), [](const Player &p) { return p.airKills; }, 0.5f, false, true},
    {N_("Ground"), N_("Ground vehicles destroyed"), [](const Player &p) { return p.groundKills; }, 0.7f, false, true},
    {N_("Naval"), N_("Ships destroyed"), [](const Player &p) { return p.navalKills; }, 0.6f, false, true},
    {N_("AI"), N_("AI units destroyed (air + ground + naval)"), [](const Player &p) { return p.aiKills; }, 0.5f, false, true},
    {N_("Assists"), nullptr, [](const Player &p) { return p.assists; }, 0.7f, false, false},
    {N_("Deaths"), nullptr, [](const Player &p) { return p.deaths; }, 0.7f, false, false},
    {N_("Caps"), N_("Zones captured"), [](const Player &p) { return p.captures; }, 0.5f, false, true},
    {N_("Bases"), N_("Damage to bases and airfields (bombs, rockets)"), [](const Player &p) { return p.baseDamage; }, 0.6f, false, true},
    {N_("Damage"), N_("Damage dealt, as counted for awards (mostly naval)"), [](const Player &p) { return p.damageDealt; }, 0.8f, false, true},
    {N_("Team kills"), nullptr, [](const Player &p) { return p.teamKills; }, 0.7f, true, false},
    {N_("Missile evades"), nullptr, [](const Player &p) { return p.missileEvades; }, 0.9f, true, false},
    {N_("Shell interceptions"), nullptr, [](const Player &p) { return p.shellInterceptions; }, 1.0f, true, false},
};
constexpr int TEXT_COLUMNS = 2; // Player, Clan
constexpr int BR_STAT = 0;      // shown as a battle rating (8.3), sorted by mrank
constexpr int SCORE_COLUMN = TEXT_COLUMNS + 1;
constexpr int GROUND_STAT = 3, DEATHS_STAT = 7;

void DrawTeamTable(const Replay &r, int replayId, int team, const char *tableId) {
    std::vector<const Player *> rows;
    for (const auto &p: r.players) {
        if (p.team == team) {
            rows.push_back(&p);
        }
    }

    constexpr int columnCount = TEXT_COLUMNS + IM_ARRAYSIZE(STAT_COLUMNS);
    constexpr ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY |
                                      ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_Resizable |
                                      ImGuiTableFlags_Hideable | ImGuiTableFlags_Sortable;
    if (!ImGui::BeginTable(tableId, columnCount, flags)) {
        return;
    }
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn(tr("Player"), ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_NoHide, 2.6f);
    ImGui::TableSetupColumn(tr("Clan"), ImGuiTableColumnFlags_WidthStretch, 1.1f);
    for (int c = 0; c < IM_ARRAYSIZE(STAT_COLUMNS); ++c) {
        const StatColumn &col = STAT_COLUMNS[c];
        ImGuiTableColumnFlags columnFlags = ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_PreferSortDescending;
        if (col.hiddenByDefault) {
            columnFlags |= ImGuiTableColumnFlags_DefaultHide;
        }
        if (TEXT_COLUMNS + c == SCORE_COLUMN) {
            columnFlags |= ImGuiTableColumnFlags_DefaultSort;
        }
        ImGui::TableSetupColumn(tr(col.header), columnFlags, col.width);
    }

    // Columns nobody scored in start hidden, once per replay
    static std::unordered_map<std::string, int> configuredFor; // table -> replay
    bool anyStats = false;
    for (const auto &p: r.players) {
        anyStats |= p.hasStats;
    }
    if (auto &seen = configuredFor[tableId]; seen != replayId && anyStats) {
        seen = replayId;
        for (int c = 0; c < IM_ARRAYSIZE(STAT_COLUMNS); ++c) {
            if (!STAT_COLUMNS[c].hideWhenAllZero) {
                continue;
            }
            bool any = false;
            for (const auto &p: r.players) {
                any |= p.hasStats && STAT_COLUMNS[c].value(p) != 0;
            }
            ImGui::TableSetColumnEnabled(TEXT_COLUMNS + c, any);
        }
    }

    ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
    for (int c = 0; c < columnCount; ++c) {
        if (!ImGui::TableSetColumnIndex(c)) {
            continue;
        }
        ImGui::TableHeader(ImGui::TableGetColumnName(c));
        if (c >= TEXT_COLUMNS && STAT_COLUMNS[c - TEXT_COLUMNS].tooltip && ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", tr(STAT_COLUMNS[c - TEXT_COLUMNS].tooltip));
        }
    }

    int sortColumn = SCORE_COLUMN;
    bool ascending = false;
    if (const ImGuiTableSortSpecs *specs = ImGui::TableGetSortSpecs(); specs && specs->SpecsCount > 0) {
        sortColumn = specs->Specs[0].ColumnIndex;
        ascending = specs->Specs[0].SortDirection == ImGuiSortDirection_Ascending;
    }
    const std::unordered_map<int, KD> killFeed = anyStats ? std::unordered_map<int, KD>{} : CountKD(r);
    const auto feedOf = [&killFeed](int pid) {
        const auto it = killFeed.find(pid);
        return it == killFeed.end() ? KD{} : it->second;
    };
    std::stable_sort(rows.begin(), rows.end(), [&](const Player *a, const Player *b) {
        if (sortColumn == 0) {
            return ascending ? a->name < b->name : a->name > b->name;
        }
        if (sortColumn == 1) {
            return ascending ? a->clanTag < b->clanTag : a->clanTag > b->clanTag;
        }
        int va, vb;
        if (sortColumn - TEXT_COLUMNS == BR_STAT) {
            va = a->mrank;
            vb = b->mrank;
        } else if (a->hasStats || b->hasStats) {
            va = a->hasStats ? STAT_COLUMNS[sortColumn - TEXT_COLUMNS].value(*a) : -1;
            vb = b->hasStats ? STAT_COLUMNS[sortColumn - TEXT_COLUMNS].value(*b) : -1;
        } else {
            va = feedOf(a->pid).kills;
            vb = feedOf(b->pid).kills;
        }
        return ascending ? va < vb : va > vb;
    });

    for (const Player *p: rows) {
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::PushID(p->pid);
        const bool isRecorder = p->pid == r.recorderPid;
        if (isRecorder) {
            ImGui::PushStyleColor(ImGuiCol_Text, Constants::COLOR_VICTORY);
        }
        if (ImGui::Selectable(p->name.c_str(), g_AppState.showPlayerWindow && g_playerPid == p->pid && g_playerReplayId == replayId, ImGuiSelectableFlags_SpanAllColumns)) {
            OpenPlayer(replayId, p->pid);
        }
        if (isRecorder) {
            ImGui::PopStyleColor();
        }
        ImGui::PopID();
        if (ImGui::IsItemHovered()) {
            if (p->hasStats && p->aiKills > 0) {
                ImGui::SetTooltip(tr("Click for details\nAI destroyed: %d air, %d ground, %d naval"), p->aiAirKills,
                                  p->aiGroundKills, p->aiNavalKills);
            } else {
                ImGui::SetTooltip("%s", tr("Click for details"));
            }
        }
        if (ImGui::TableSetColumnIndex(1)) {
            ImGui::TextUnformatted(p->clanTag.c_str());
        }
        for (int c = 0; c < IM_ARRAYSIZE(STAT_COLUMNS); ++c) {
            if (!ImGui::TableSetColumnIndex(TEXT_COLUMNS + c)) {
                continue;
            }
            if (c == BR_STAT) {
                // uptiered
                if (p->mrank > 0) {
                    ImGui::TextColored(p->mrank < r.matchRank ? ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled)
                                                              : ImGui::GetStyleColorVec4(ImGuiCol_Text),
                                       "%.1f", replay_parser::BattleRating(p->mrank));
                }
            } else if (p->hasStats) {
                ImGui::Text("%d", STAT_COLUMNS[c].value(*p));
            } else if (c == GROUND_STAT || c == DEATHS_STAT) {
                // No scoreboard: kills and deaths from the kill feed
                const KD kd = feedOf(p->pid);
                ImGui::Text("%d", c == GROUND_STAT ? kd.kills : kd.deaths);
            }
        }
    }
    ImGui::EndTable();
}

void DrawKillLine(const Replay &r, const replay_parser::Kill &k) {
    ImGui::TextDisabled("%s", FormatClock(k.timeMs).c_str());
    ImGui::SameLine();
    ImGui::TextColored(KillSideColor(r, k, true), "%s", KillSideName(r, k, true).c_str());
    ImGui::SameLine(0, 4);
    ImGui::TextDisabled(tr("(%s)  destroyed"), replay_parser::VehicleName(k.offenderVehicle).c_str());
    ImGui::SameLine();
    ImGui::TextColored(KillSideColor(r, k, false), "%s", KillSideName(r, k, false).c_str());
    ImGui::SameLine(0, 4);
    ImGui::TextDisabled(tr("(%s)"), replay_parser::VehicleName(k.victimVehicle).c_str());
}

void DrawChatLine(const Replay &r, const replay_parser::ChatMessage &c) {
    ImGui::TextDisabled("%s [%s]", FormatClock(c.timeMs).c_str(), ChatChannelName(c.channel));
    ImGui::SameLine();
    ImGui::TextColored(TeamColor(r, PidByName(r, c.sender)), "%s:", c.sender.c_str());
    ImGui::SameLine();
    const std::string text = StripMarkup(c.message);
    if (c.isQuick) {
        ImGui::TextDisabled("%s", text.c_str());
    } else {
        ImGui::TextUnformatted(text.c_str());
    }
}

void DrawHitTable(const Replay &r, int replayId, const std::vector<replay_parser::HitTally> &tallies,
                  const char *id, const char *who, const char *vehicleHeader) {
    if (tallies.empty()) {
        ImGui::TextDisabled(tr("None recorded."));
        return;
    }
    constexpr ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp;
    if (!ImGui::BeginTable(id, 4, flags)) {
        return;
    }
    ImGui::TableSetupColumn(who, ImGuiTableColumnFlags_WidthStretch, 2.5f);
    ImGui::TableSetupColumn(vehicleHeader, ImGuiTableColumnFlags_WidthStretch, 3.0f);
    ImGui::TableSetupColumn(tr("Hits"), ImGuiTableColumnFlags_WidthStretch, 0.6f);
    ImGui::TableSetupColumn(tr("Crits"), ImGuiTableColumnFlags_WidthStretch, 0.6f);
    ImGui::TableHeadersRow();
    for (const auto &t: tallies) {
        const Player *p = r.findPlayer(t.pid);
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::PushID(t.pid);
        ImGui::PushStyleColor(ImGuiCol_Text, TeamColor(r, t.pid));
        if (ImGui::Selectable(p ? p->name.c_str() : "?", false, ImGuiSelectableFlags_SpanAllColumns) && p) {
            OpenPlayer(replayId, p->pid);
        }
        ImGui::PopStyleColor();
        ImGui::PopID();
        ImGui::TableSetColumnIndex(1);
        std::string vehicles;
        for (const auto &v: t.vehicles) {
            vehicles += (vehicles.empty() ? "" : ", ") + replay_parser::VehicleName(v);
        }
        ImGui::TextUnformatted(vehicles.c_str());
        ImGui::TableSetColumnIndex(2);
        ImGui::Text("%d", t.hits);
        ImGui::TableSetColumnIndex(3);
        ImGui::Text("%d", t.crits);
    }
    ImGui::EndTable();
}

void DrawCombatTab(const Replay &r, int replayId) {
    const Player *me = r.findPlayer(r.recorderPid);
    if (!me) {
        ImGui::TextDisabled(tr("This replay has no recording player (server replay)."));
        return;
    }
    ImGui::TextDisabled(tr("Counted from the hit packets your client received, so treat them as approximate."));
    ImGui::Spacing();
    if (ImGui::BeginTable("CombatSplit", 2, ImGuiTableFlags_SizingStretchSame)) {
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::SeparatorText(tr("Your hits"));
        DrawHitTable(r, replayId, r.recorderHitsDealt, "HitsDealt", tr("Target"), tr("Vehicle hit"));
        ImGui::TableSetColumnIndex(1);
        ImGui::SeparatorText(tr("Hits taken"));
        DrawHitTable(r, replayId, r.recorderHitsTaken, "HitsTaken", tr("Attacker"), tr("Hit you with"));
        ImGui::EndTable();
    }
}

void DrawAwardsTab(const Replay &r) {
    if (r.awards.empty()) {
        ImGui::TextDisabled(tr("No awards in this replay."));
        return;
    }
    constexpr ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY |
                                      ImGuiTableFlags_SizingStretchProp;
    if (!ImGui::BeginTable("Awards", 3, flags)) {
        return;
    }
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn(tr("Time"), ImGuiTableColumnFlags_WidthStretch, 0.5f);
    ImGui::TableSetupColumn(tr("Player"), ImGuiTableColumnFlags_WidthStretch, 2.0f);
    ImGui::TableSetupColumn(tr("Award"), ImGuiTableColumnFlags_WidthStretch, 3.0f);
    ImGui::TableHeadersRow();
    for (const auto &a: r.awards) {
        const Player *p = r.findPlayer(a.pid);
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::TextDisabled("%s", FormatClock(a.timeMs).c_str());
        ImGui::TableSetColumnIndex(1);
        ImGui::TextColored(TeamColor(r, a.pid), "%s", p ? p->name.c_str() : "?");
        ImGui::TableSetColumnIndex(2);
        ImGui::TextUnformatted(replay_parser::AwardName(a.award, a.stage).c_str());
    }
    ImGui::EndTable();
}
} // namespace

void DrawDataUpdateNotice() {
    using State = data_update::Status::State;
    const data_update::Status update = data_update::CurrentStatus();
    switch (update.state) {
        case State::Available:
            ImGui::TextColored(Constants::COLOR_LEFT, tr("Updated map data is available (%d files, %.1f MB)"), update.files,
                               static_cast<double>(update.bytes) / (1024.0 * 1024.0));
            ImGui::SameLine();
            if (ImGui::SmallButton(tr("Download"))) {
                data_update::DownloadInBackground();
            }
            break;
        case State::Downloading:
            ImGui::TextDisabled(tr("Downloading map data... %d / %d"), update.done, update.files);
            break;
        case State::Done:
            ImGui::TextDisabled("%s", tr("Map data updated. Restart the app to use the new map index."));
            break;
        case State::Failed:
            ImGui::TextDisabled(tr("Map data update failed: %s"), update.error.c_str());
            break;
        default:
            return;
    }
    ImGui::Separator();
}

void DrawReplayListPanel() {
    RefreshReplayList();
    DrawDataUpdateNotice();
    std::set<std::string> modes;
    for (const auto &[date, replays]: g_AppState.replaysByDate) {
        for (const auto &replay: replays) {
            if (replay.summary.ok) {
                modes.insert(ModeFamily(replay_parser::ModeName(replay.summary.locationName, replay.summary.missionName)));
            }
        }
    }
    DrawFilterBar(modes);

    const ReplayScanProgress progress = GetReplayScanProgress();
    if (progress.running()) {
        char overlay[64];
        std::snprintf(overlay, sizeof(overlay), tr("Parsing replays %d / %d"), progress.done, progress.total);
        ImGui::ProgressBar(progress.total ? static_cast<float>(progress.done) / progress.total : 0.0f,
                           ImVec2(-1, 0), overlay);
    }

    if (ImGui::BeginChild("ReplayTree", ImVec2(0, -Constants::TOOLBAR_HEIGHT), true)) {
        if (!g_AppState.replaysLoaded) {
            ImGui::TextWrapped(tr("Could not open the replay folder. Check the path in File > Preferences."));
        } else if (g_AppState.replaysByDate.empty()) {
            if (progress.running()) {
                ImGui::TextDisabled(tr("Reading replays..."));
            } else {
                ImGui::Text(tr("No replays found"));
            }
        } else {
            int shown = 0;
            bool firstDate = true;
            for (auto it = g_AppState.replaysByDate.rbegin(); it != g_AppState.replaysByDate.rend(); ++it) {
                const auto &[date, replays] = *it;
                std::vector<const ReplayFile *> rows;
                for (auto r = replays.rbegin(); r != replays.rend(); ++r) {
                    if (MatchesFilters(r->summary)) {
                        rows.push_back(&*r);
                    }
                }
                if (rows.empty()) {
                    continue;
                }
                shown += static_cast<int>(rows.size());

                if (g_treeCommand != TreeCommand::None) {
                    ImGui::SetNextItemOpen(g_treeCommand == TreeCommand::ExpandAll);
                } else if (firstDate) {
                    ImGui::SetNextItemOpen(true, ImGuiCond_Once);
                }
                firstDate = false;

                char nodeLabel[64];
                std::snprintf(nodeLabel, sizeof(nodeLabel), "%s  (%zu)###%s", date.c_str(), rows.size(), date.c_str());
                if (!ImGui::TreeNodeEx(nodeLabel, ImGuiTreeNodeFlags_SpanAvailWidth)) {
                    continue;
                }
                constexpr ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp |
                                                  ImGuiTableFlags_BordersInnerV;
                if (ImGui::BeginTable(date.c_str(), 4, flags)) {
                    ImGui::TableSetupColumn(tr("Time"), ImGuiTableColumnFlags_WidthFixed, 70.0f);
                    ImGui::TableSetupColumn(tr("Map"), ImGuiTableColumnFlags_WidthStretch, 1.4f);
                    ImGui::TableSetupColumn(tr("Mode"), ImGuiTableColumnFlags_WidthStretch, 1.1f);
                    ImGui::TableSetupColumn(tr("Result"), ImGuiTableColumnFlags_WidthFixed, 60.0f);
                    for (const ReplayFile *replay: rows) {
                        DrawReplayRow(*replay);
                    }
                    ImGui::EndTable();
                }
                ImGui::TreePop();
            }
            if (shown == 0) {
                ImGui::TextDisabled(tr("No replays match the filters."));
            }
        }
    }
    ImGui::EndChild();
    g_treeCommand = TreeCommand::None;

    ImGui::Separator();
    if (ImGui::Button(tr("Collapse All"))) {
        g_treeCommand = TreeCommand::CollapseAll;
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Expand All"))) {
        g_treeCommand = TreeCommand::ExpandAll;
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Refresh"))) {
        LoadReplaysFromDisk();
    }
}

namespace {
    std::set<int> g_autoRequested;

    std::string FormatMiB(int64_t bytes) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
        return buf;
    }

    // Replays saved without '#' are already the server's recording
    void DrawServerReplayControls(const ReplayFile &file) {
        using State = ServerReplayStatus::State;
        if (file.isServerReplay) {
            ImGui::TextDisabled(tr("(server replay)"));
            return;
        }
        const ServerReplayStatus server = GetServerReplayStatus(file.id);
        if (server.state == State::None && g_AppState.prefs.autoDownloadServerReplay &&
            g_autoRequested.insert(file.id).second) {
            RequestServerReplay(file.id);
        }

        switch (server.state) {
            case State::None:
                if (ImGui::Button(tr("Download Server Replay"))) {
                    RequestServerReplay(file.id);
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip(tr("The server's recording of this battle: every player for the whole match."));
                }
                break;
            case State::Downloading:
                ImGui::BeginDisabled();
                {
                    char label[96];
                    std::snprintf(label, sizeof(label), tr("Downloading... %d parts, %s"), server.parts, FormatMiB(server.bytes).c_str());
                    ImGui::Button(label);
                }
                ImGui::EndDisabled();
                break;
            case State::Parsing:
                ImGui::BeginDisabled();
                ImGui::Button(tr("Reading server replay..."));
                ImGui::EndDisabled();
                break;
            case State::NotAvailable:
                if (ImGui::Button(tr("Retry Server Replay"))) {
                    RequestServerReplay(file.id);
                }
                ImGui::SameLine();
                ImGui::TextDisabled(tr("Not available"));
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip(tr("The server has no replay for this battle. It is published a while after the battle "
                                      "ends, and old ones are removed."));
                }
                break;
            case State::DownloadFailed:
                if (ImGui::Button(tr("Retry Server Replay"))) {
                    RequestServerReplay(file.id);
                }
                ImGui::SameLine();
                ImGui::TextColored(Constants::COLOR_AXIS, tr("Download failed"));
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("%s", server.error.c_str());
                }
                break;
            case State::Incomplete:
                if (ImGui::Button(tr("Retry Server Replay"))) {
                    RequestServerReplay(file.id);
                }
                ImGui::SameLine();
                ImGui::TextDisabled(tr("Server replay incomplete"));
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip(tr("It was downloaded while the battle was still going, so it ends before your "
                                      "recording. Your recording is shown; the server replay is downloaded again every "
                                      "few minutes for two hours after the battle."));
                }
                break;
            case State::Failed:
                ImGui::TextColored(Constants::COLOR_AXIS, tr("Server replay could not be read"));
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("%s", server.error.c_str());
                }
                break;
            case State::Ready:
                ImGui::TextDisabled(tr("Using the server replay"));
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip(tr("Everything shown comes from the server's recording of the battle, except chat, "
                                      "which is from your recording."));
                }
                break;
        }
    }
}

void DrawReplayDetails() {
    const ReplayFile *file = FindReplayById(g_AppState.selectedReplayId);
    if (file == nullptr) {
        if (g_AppState.selectedReplayId != -1 &&
            GetReplayParseStatus(g_AppState.selectedReplayId).state == ReplayParseStatus::State::Parsing) {
            ImGui::TextDisabled("%s", tr("Reading the replay..."));
        } else {
            ImGui::TextDisabled(tr("Select a replay to see its details."));
        }
        return;
    }

    const ReplayParseStatus status = GetDisplayedReplay(file->id);
    switch (status.state) {
        case ReplayParseStatus::State::None:
        case ReplayParseStatus::State::Parsing:
            ImGui::Text(tr("Parsing %s ..."), file->filename.c_str());
            return;
        case ReplayParseStatus::State::Failed:
            ImGui::TextColored(Constants::COLOR_AXIS, tr("Could not read this replay."));
            if (status.oldFormat) {
                ImGui::TextWrapped(tr("It was recorded with an older version of War Thunder, which the parser does not support."));
            } else {
                ImGui::TextWrapped("%s", status.error.c_str());
            }
            return;
        case ReplayParseStatus::State::Ready:
            break;
    }
    const Replay &r = *status.data;
    const Player *recorder = r.findPlayer(r.recorderPid);
    const Result result = ResultFor(r);

    ImGui::BeginGroup();
    {
        char resultText[128];
        if (r.teamTickets[1] || r.teamTickets[2]) {
            const int own = recorder ? recorder->team : 1;
            std::snprintf(resultText, sizeof(resultText), tr("%s  (tickets %d : %d)"), ResultText(result),
                          r.teamTickets[own], r.teamTickets[own == 1 ? 2 : 1]);
        } else {
            std::snprintf(resultText, sizeof(resultText), "%s", ResultText(result));
        }
        const ImVec4 color = ResultColor(result);
        InfoRow(tr("Result:"), resultText, &color);
        if (result == Result::Unknown && ImGui::IsItemHovered()) {
            ImGui::SetTooltip(tr("The recording ended before either team ran out of tickets or time."));
        }
    }
    InfoRow(tr("Map:"), replay_parser::MapName(r));
    InfoRow(tr("Mode:"), replay_parser::ModeName(r));
    InfoRow(tr("Start time:"), FormatLocalDateTime(r.startTime));
    InfoRow(tr("Time played:"), FormatDuration(r.lengthMs));
    InfoRow(tr("Conditions:"), r.environment + ", " + r.weather);
    if (recorder) {
        InfoRow(tr("Recorded by:"), recorder->name);
    }
    if (r.matchRank > 0) {
        // Matchmaking puts lineups up to 1.0 below the battle's top BR
        char brText[96];
        const float matchBr = replay_parser::BattleRating(r.matchRank);
        const int own = recorder ? recorder->mrank : 0;
        if (own > 0 && own < r.matchRank) {
            std::snprintf(brText, sizeof(brText), tr("%.1f  (you %.1f: uptier, +%.1f)"), matchBr,
                          replay_parser::BattleRating(own), matchBr - replay_parser::BattleRating(own));
        } else if (own > 0) {
            std::snprintf(brText, sizeof(brText), tr("%.1f  (you %.1f: top tier)"), matchBr, replay_parser::BattleRating(own));
        } else {
            std::snprintf(brText, sizeof(brText), "%.1f", matchBr);
        }
        const ImVec4 uptier = Constants::COLOR_AXIS, top = Constants::COLOR_VICTORY;
        InfoRow(tr("Battle rating:"), brText, own > 0 ? (own < r.matchRank ? &uptier : &top) : nullptr);
    }
    InfoRow(tr("Session ID:"), r.sessionIdHex);
    ImGui::EndGroup();

    ImGui::SameLine(0, 50);
    ImGui::BeginGroup();
    MapImage mapImage;
    SDL_Texture *mapTexture = FindMapImage(r, mapImage) ? MapTexture(mapImage.path) : nullptr;
    if (mapTexture) {
        ImGui::Image((ImTextureID) (intptr_t) mapTexture,
                     ImVec2(Constants::MAP_PREVIEW_WIDTH, Constants::MAP_PREVIEW_HEIGHT));
    } else {
        ImGui::Button(tr("[ No map image ]"), ImVec2(Constants::MAP_PREVIEW_WIDTH, Constants::MAP_PREVIEW_HEIGHT));
    }
    ImGui::EndGroup();

    ImGui::Separator();
    if (ImGui::Button(tr("Playback"))) {
        g_AppState.showPlaybackWindow = true;
        ImGui::SetWindowFocus("###Playback");
    }
    ImGui::SameLine();
    DrawServerReplayControls(*file);
    ImGui::SameLine();
    static std::string exportMessage;
    static bool exportOk = false;
    static int exportReplayId = -1;
    if (ImGui::Button(tr("Export Replay Plot"))) {
        std::string path, error;
        exportOk = ExportReplayPlot(r, path, error);
        exportMessage = exportOk ? std::string(tr("Saved")) + " " + path : std::string(tr("Export failed:")) + " " + error;
        exportReplayId = file->id;
    }
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.70f, 0.12f, 0.12f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.85f, 0.18f, 0.18f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.95f, 0.25f, 0.25f, 1.0f));
    if (ImGui::Button(tr("Delete from database"))) {
        ImGui::OpenPopup(tr("Delete replay?"));
    }
    ImGui::PopStyleColor(3);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(tr("Removes this battle's parsed data (and its server replay) from the database.\n"
                          "The replay file stays in your Replays folder, so Refresh parses it again."));
    }
    if (ImGui::BeginPopupModal(tr("Delete replay?"), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text(tr("Delete %s from the database?"), file->filename.c_str());
        if (!file->isServerReplay && GetServerReplayStatus(file->id).state == ServerReplayStatus::State::Ready) {
            ImGui::TextColored(Constants::COLOR_LEFT, tr("Its downloaded server replay is deleted too and has to be downloaded again."));
        }
        ImGui::TextDisabled(tr("The .wrpl file is not touched; Refresh parses it again."));
        ImGui::Spacing();
        bool deleted = false;
        if (ImGui::Button(tr("Delete"), ImVec2(100, 0))) {
            const int id = file->id;
            DeleteReplayFromCache(id);
            // Deselect, or the details view queues it for parsing again
            if (g_AppState.selectedReplayId == id) {
                g_AppState.selectedReplayId = -1;
            }
            if (g_playerReplayId == id) {
                g_AppState.showPlayerWindow = false;
            }
            deleted = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("Cancel"), ImVec2(100, 0))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
        if (deleted) {
            return;
        }
    }
    if (!exportMessage.empty() && exportReplayId == file->id) {
        if (exportOk) {
            ImGui::TextDisabled("%s", exportMessage.c_str());
        } else {
            ImGui::TextColored(Constants::COLOR_AXIS, "%s", exportMessage.c_str());
        }
    }
    ImGui::Separator();

    const int ownTeam = recorder ? recorder->team : 1;
    const int enemyTeam = ownTeam == 1 ? 2 : 1;
    if (ImGui::BeginTabBar("ReplayTabs")) {
        if (ImGui::BeginTabItem(recorder ? tr("Your team") : tr("Team 1"))) {
            DrawTeamTable(r, file->id, ownTeam, "OwnTeamTable");
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem(recorder ? tr("Enemy team") : tr("Team 2"))) {
            DrawTeamTable(r, file->id, enemyTeam, "EnemyTeamTable");
            ImGui::EndTabItem();
        }
        char killsLabel[64], chatLabel[64], awardsLabel[64];
        std::snprintf(killsLabel, sizeof(killsLabel), tr("Kills (%zu)###Kills"), r.kills.size());
        std::snprintf(chatLabel, sizeof(chatLabel), tr("Chat (%zu)###Chat"), r.chat.size());
        std::snprintf(awardsLabel, sizeof(awardsLabel), tr("Awards (%zu)###Awards"), r.awards.size());
        if (ImGui::BeginTabItem(killsLabel)) {
            if (ImGui::BeginChild("KillFeed")) {
                for (const auto &k: r.kills) {
                    DrawKillLine(r, k);
                }
            }
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem(chatLabel)) {
            if (ImGui::BeginChild("ChatLog")) {
                if (r.chat.empty()) {
                    ImGui::TextDisabled(tr("Nobody wrote in chat."));
                }
                for (const auto &c: r.chat) {
                    DrawChatLine(r, c);
                }
            }
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem(awardsLabel)) {
            DrawAwardsTab(r);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem(tr("Hits"))) {
            DrawCombatTab(r, file->id);
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
}

void DrawPlayerWindow() {
    if (!g_AppState.showPlayerWindow) {
        return;
    }
    const ReplayParseStatus status = GetDisplayedReplay(g_playerReplayId);
    const Replay *r = status.state == ReplayParseStatus::State::Ready ? status.data.get() : nullptr;
    const Player *p = r ? r->findPlayer(g_playerPid) : nullptr;

    ImGui::SetNextWindowSize(ImVec2(560, 520), ImGuiCond_FirstUseEver);
    char title[160];
    std::snprintf(title, sizeof(title), tr("Player: %s###PlayerDetails"), p ? p->name.c_str() : "-");
    if (!ImGui::Begin(title, &g_AppState.showPlayerWindow)) {
        ImGui::End();
        return;
    }
    if (!p) {
        ImGui::TextDisabled(tr("Select a player in the Details window."));
        ImGui::End();
        return;
    }
    ImGui::TextColored(TeamColor(*r, p->pid), "%s %s", p->clanTag.c_str(), p->name.c_str());
    ImGui::SameLine();
    ImGui::TextDisabled("%s %s", TeamSideName(*r, p->team), p->pid == r->recorderPid ? tr("(you)") : "");
    if (!p->country.empty()) {
        std::string country = p->country.rfind("country_", 0) == 0 ? p->country.substr(8) : p->country;
        if (!country.empty()) {
            country[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(country[0])));
        }
        ImGui::TextDisabled(tr("Nation: %s"), country.c_str());
    }
    if (p->hasStats) {
        ImGui::Text(tr("Score %d  -  %d ground, %d air, %d AI kills  -  %d assists  -  %d deaths  -  %d captures"),
                    p->score, p->groundKills, p->airKills, p->aiKills, p->assists, p->deaths, p->captures);
    }
    if (!p->autoSquad && p->squadId != 0) {
        std::string mates;
        for (const auto &o: r->players) {
            if (o.pid != p->pid && o.squadId == p->squadId && !o.autoSquad) {
                mates += (mates.empty() ? "" : ", ") + o.name;
            }
        }
        if (!mates.empty()) {
            ImGui::TextWrapped(tr("Squad with: %s"), mates.c_str());
        }
    }
    if (!p->lineup.empty()) {
        std::string lineup;
        for (const auto &v: p->lineup) {
            lineup += (lineup.empty() ? "" : ", ") + replay_parser::VehicleName(v);
        }
        ImGui::TextWrapped(tr("Lineup: %s"), lineup.c_str());
    }
    ImGui::Spacing();

    if (ImGui::BeginTabBar("PlayerTabs")) {
        if (ImGui::BeginTabItem(tr("Spawns"))) {
            constexpr ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp;
            if (ImGui::BeginTable("Spawns", 4, flags)) {
                ImGui::TableSetupColumn(tr("Vehicle"), ImGuiTableColumnFlags_WidthStretch, 2.5f);
                ImGui::TableSetupColumn(tr("Spawned"), ImGuiTableColumnFlags_WidthStretch, 0.8f);
                ImGui::TableSetupColumn(tr("Destroyed"), ImGuiTableColumnFlags_WidthStretch, 0.8f);
                ImGui::TableSetupColumn(tr("Kills"), ImGuiTableColumnFlags_WidthStretch, 0.6f);
                ImGui::TableHeadersRow();
                for (const auto &s: p->spawns) {
                    int kills = 0;
                    for (const auto &k: r->kills) {
                        if (k.offenderPid == p->pid && k.timeMs >= s.spawnMs && k.timeMs <= s.deathMs) {
                            ++kills;
                        }
                    }
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    ImGui::TextUnformatted(replay_parser::VehicleName(s.vehicle).c_str());
                    ImGui::TableSetColumnIndex(1);
                    ImGui::TextUnformatted(FormatClock(s.spawnMs).c_str());
                    ImGui::TableSetColumnIndex(2);
                    if (s.deathMs == replay_parser::Spawn::NOT_KILLED) {
                        ImGui::TextDisabled(tr("survived"));
                    } else {
                        ImGui::TextUnformatted(FormatClock(s.deathMs).c_str());
                    }
                    ImGui::TableSetColumnIndex(3);
                    ImGui::Text("%d", kills);
                }
                ImGui::EndTable();
            }
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem(tr("Kills & deaths"))) {
            if (ImGui::BeginChild("PlayerKills")) {
                bool any = false;
                for (const auto &k: r->kills) {
                    if (k.offenderPid != p->pid && k.victimPid != p->pid) {
                        continue;
                    }
                    DrawKillLine(*r, k);
                    any = true;
                }
                if (!any) {
                    ImGui::TextDisabled(tr("No kills or deaths."));
                }
            }
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem(tr("Awards"))) {
            bool any = false;
            for (const auto &a: r->awards) {
                if (a.pid != p->pid) {
                    continue;
                }
                ImGui::TextDisabled("%s", FormatClock(a.timeMs).c_str());
                ImGui::SameLine();
                ImGui::TextUnformatted(replay_parser::AwardName(a.award, a.stage).c_str());
                any = true;
            }
            if (!any) {
                ImGui::TextDisabled(tr("No awards."));
            }
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem(tr("Chat"))) {
            bool any = false;
            for (const auto &c: r->chat) {
                if (c.sender != p->name) {
                    continue;
                }
                DrawChatLine(*r, c);
                any = true;
            }
            if (!any) {
                ImGui::TextDisabled(tr("No chat messages."));
            }
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::End();
}
