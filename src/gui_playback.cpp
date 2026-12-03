// Playback window (unit tracks on the map over a timeline) and replay plot export.

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <string>
#include <vector>

#include <SDL3/SDL.h>
#include <SDL3_image/SDL_image.h>

#include "i18n.h"
#include "app_paths.h"
#include "app_state.h"
#include "constants.h"
#include "gui_replay_common.h"
#include "gui_windows.h"
#include "replay_manager.h"

using namespace gui_replay;
using replay_parser::Player;
using replay_parser::Replay;
using replay_parser::Track;

namespace {
constexpr ImVec4 COLOR_SELF = ImVec4(0.2f, 0.95f, 0.3f, 1.0f);

int g_shownReplayId = -1; // replay this state belongs to
double g_timeMs = 0.0;
int g_speedIndex = 2;
constexpr float SPEEDS[] = {0.5f, 1.0f, 2.0f, 5.0f, 10.0f, 30.0f};
constexpr const char *SPEED_LABELS[] = {"0.5x", "1x", "2x", "5x", "10x", "30x"};
int g_trailIndex = 1;
constexpr int TRAIL_SECONDS[] = {-1, 60, 15, 0}; // -1 = full track
constexpr const char *TRAIL_LABELS[] = {"Full tracks", "Trail 60 s", "Trail 15 s", "No trails"}; // English: tr() at use

bool g_showAircraft = true;
bool g_showKills = true;
bool g_showZones = true;
bool g_showNames = false;
OrdnanceFilter g_ordnance;

bool g_logKills = true;
bool g_logChat = true;
bool g_logZones = true;
float g_logWidth = 340.0f;

// 2D view: zoom and top-left corner in 0..1 map coordinates
float g_zoom = 1.0f;
float g_panU = 0.0f;
float g_panV = 0.0f;
std::string g_exportMessage;

bool g_mode3d = false;
float g_heightExaggeration = 1.5f;
int g_followPid = -1; // 3D camera follows this player, -1 = free

bool PositionAt(const Track &t, uint32_t timeMs, float &x, float &z) {
    float y;
    return TrackPositionAt(t, timeMs, x, z, y);
}
} // namespace

namespace gui_replay {
ImU32 WithAlpha(ImVec4 c, float a) {
    c.w = a;
    return ImGui::ColorConvertFloat4ToU32(c);
}

ImVec4 UnitColor(const Replay &r, int pid) {
    if (pid == r.recorderPid) {
        return COLOR_SELF;
    }
    return TeamColor(r, pid);
}

ImVec4 TeamSideColor(const Replay &r, int team) {
    if (team != 1 && team != 2) {
        return ImVec4(1, 1, 1, 1);
    }
    const auto *recorder = r.findPlayer(r.recorderPid);
    const int own = recorder ? recorder->team : 1;
    return team == own ? AlliedColor() : EnemyColor();
}

const char *TeamSideName(const Replay &r, int team) {
    const auto *recorder = r.findPlayer(r.recorderPid);
    if (!recorder) {
        return team == 1 ? tr("Team 1") : tr("Team 2");
    }
    return team == recorder->team ? tr("Your team") : tr("Enemy team");
}

void DrawTicketOverlay(ImDrawList *dl, const Replay &r, uint32_t now, ImVec2 areaMin, ImVec2 areaMax) {
    int t1 = 0, t2 = 0;
    if (!r.TicketsAt(now, t1, t2) || (t1 == 0 && t2 == 0)) {
        return;
    }
    // Scale each bar by that team's starting tickets
    int max1 = 1, max2 = 1;
    for (const auto &s: r.tickets) {
        max1 = std::max(max1, s.team1);
        max2 = std::max(max2, s.team2);
    }
    const auto *recorder = r.findPlayer(r.recorderPid);
    const int own = recorder ? recorder->team : 1;
    const int ownTickets = own == 1 ? t1 : t2, enemyTickets = own == 1 ? t2 : t1;
    const int ownMax = own == 1 ? max1 : max2, enemyMax = own == 1 ? max2 : max1;

    const float width = std::min(420.0f, (areaMax.x - areaMin.x) - 20.0f);
    if (width < 120.0f) {
        return;
    }
    const float barH = 8.0f;
    const ImVec2 origin(areaMin.x + ((areaMax.x - areaMin.x) - width) * 0.5f, areaMin.y + 8.0f);
    const float half = width * 0.5f;
    const float textH = ImGui::GetTextLineHeight();
    dl->AddRectFilled(ImVec2(origin.x - 6, origin.y - 4), ImVec2(origin.x + width + 6, origin.y + textH + barH + 8),
                      IM_COL32(0, 0, 0, 150), 4.0f);

    const float barY = origin.y + textH + 3.0f;
    const float ownLen = (half - 4.0f) * std::clamp(float(ownTickets) / ownMax, 0.0f, 1.0f);
    const float enemyLen = (half - 4.0f) * std::clamp(float(enemyTickets) / enemyMax, 0.0f, 1.0f);
    const float mid = origin.x + half;
    dl->AddRectFilled(ImVec2(origin.x, barY), ImVec2(mid - 4, barY + barH), IM_COL32(255, 255, 255, 25));
    dl->AddRectFilled(ImVec2(mid + 4, barY), ImVec2(origin.x + width, barY + barH), IM_COL32(255, 255, 255, 25));
    dl->AddRectFilled(ImVec2(mid - 4 - ownLen, barY), ImVec2(mid - 4, barY + barH),
                      ImGui::ColorConvertFloat4ToU32(AlliedColor()));
    dl->AddRectFilled(ImVec2(mid + 4, barY), ImVec2(mid + 4 + enemyLen, barY + barH),
                      ImGui::ColorConvertFloat4ToU32(EnemyColor()));

    char ownText[96], enemyText[96];
    std::snprintf(ownText, sizeof(ownText), "%s  %d", TeamSideName(r, own), ownTickets);
    std::snprintf(enemyText, sizeof(enemyText), "%d  %s", enemyTickets, TeamSideName(r, own == 1 ? 2 : 1));
    dl->AddText(ImVec2(origin.x, origin.y), ImGui::ColorConvertFloat4ToU32(AlliedColor()), ownText);
    const float enemyW = ImGui::CalcTextSize(enemyText).x;
    dl->AddText(ImVec2(origin.x + width - enemyW, origin.y), ImGui::ColorConvertFloat4ToU32(EnemyColor()),
                enemyText);
}

void DrawGlyph(ImDrawList *dl, ImVec2 c, uint16_t glyph, ImU32 color, float scale, float rotation) {
    // wt_symbols characters are in the 0x2000-0x25FF range: three bytes of UTF-8
    const char text[4] = {static_cast<char>(0xE0 | (glyph >> 12)), static_cast<char>(0x80 | ((glyph >> 6) & 0x3F)),
                          static_cast<char>(0x80 | (glyph & 0x3F)), 0};
    ImFont *font = ImGui::GetFont();
    const float size = ImGui::GetFontSize() * scale;
    const ImVec2 extent = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
    const ImVec2 pos(c.x - extent.x * 0.5f, c.y - extent.y * 0.5f);
    const ImU32 outline = IM_COL32(0, 0, 0, 220);
    const int first = dl->VtxBuffer.Size;
    for (const ImVec2 offset: {ImVec2(-1, 0), ImVec2(1, 0), ImVec2(0, -1), ImVec2(0, 1), ImVec2(-1, -1), ImVec2(1, 1)}) {
        dl->AddText(font, size, ImVec2(pos.x + offset.x, pos.y + offset.y), outline, text);
    }
    dl->AddText(font, size, pos, color, text);
    if (rotation != 0.0f) {
        const float cs = std::cos(rotation), sn = std::sin(rotation);
        for (int i = first; i < dl->VtxBuffer.Size; ++i) {
            ImVec2 &p = dl->VtxBuffer[i].pos;
            const float dx = p.x - c.x, dy = p.y - c.y;
            p = ImVec2(c.x + dx * cs - dy * sn, c.y + dx * sn + dy * cs);
        }
    }
}

void StoreTooltip(const Replay &r, const replay_parser::Store &s, float altitude) {
    using Kind = replay_parser::StoreKind;
    const char *kind = s.kind == Kind::Rocket ? tr("Rocket or missile")
                     : s.kind == Kind::Bomb ? tr("Bomb")
                     : tr("Jettisoned store");
    const Player *owner = r.findPlayer(s.pid);
    std::string text = replay_parser::WeaponName(s.weapon);
    text += text.empty() ? kind : std::string("\n") + kind;
    text += std::string("\n") + (owner ? owner->name : tr("AI"));
    if (altitude >= 0.0f) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), tr("%.0f m ASL"), altitude);
        text += std::string("\n") + buf;
    }
    ImGui::SetTooltip("%s", text.c_str());
}

void DrawStoreGlyph(ImDrawList *dl, replay_parser::StoreKind kind, ImVec2 from, ImVec2 to, ImU32 color) {
    using Kind = replay_parser::StoreKind;
    // Direction each glyph points in the font (screen angle, y down)
    constexpr float PI = 3.14159265f;
    const float drawn = kind == Kind::Rocket ? -PI / 4 : kind == Kind::Bomb ? PI / 4 : -PI / 2;
    const float dx = to.x - from.x, dy = to.y - from.y;
    const float rotation = dx * dx + dy * dy < 0.25f ? 0.0f : std::atan2(dy, dx) - drawn;
    DrawGlyph(dl, to, StoreGlyph(kind), color, 1.0f, rotation);
}

bool OrdnanceFilter::Shows(replay_parser::StoreKind kind) const {
    using Kind = replay_parser::StoreKind;
    switch (kind) {
        case Kind::Rocket: return show && rockets;
        case Kind::Bomb: return show && bombs;
        default: return show && other;
    }
}

uint16_t StoreGlyph(replay_parser::StoreKind kind) {
    using Kind = replay_parser::StoreKind;
    switch (kind) {
        case Kind::Rocket: return 0x25A3;
        case Kind::Bomb: return 0x25A2;
        default: return 0x2514;
    }
}

bool StorePositionAt(const replay_parser::Store &s, uint32_t timeMs, float &x, float &z, float &y) {
    const auto &pts = s.points;
    if (pts.empty()) {
        return false;
    }
    if (timeMs <= pts.front().timeMs) {
        x = pts.front().x;
        z = pts.front().z;
        y = pts.front().y;
        return true;
    }
    auto it = std::upper_bound(pts.begin(), pts.end(), timeMs,
                               [](uint32_t v, const replay_parser::TrackPoint &p) { return v < p.timeMs; });
    if (it == pts.end()) {
        x = pts.back().x;
        z = pts.back().z;
        y = pts.back().y;
        return true;
    }
    const auto &b = *it;
    const auto &a = *(it - 1);
    const float f = b.timeMs == a.timeMs ? 0.0f : float(timeMs - a.timeMs) / float(b.timeMs - a.timeMs);
    x = a.x + (b.x - a.x) * f;
    z = a.z + (b.z - a.z) * f;
    y = a.y + (b.y - a.y) * f;
    return true;
}

ImVec4 StoreColor(const Replay &r, const replay_parser::Store &s) {
    return s.pid < 0 || !r.findPlayer(s.pid) ? ImVec4(0.85f, 0.85f, 0.85f, 1.0f) : UnitColor(r, s.pid);
}

void DrawUnitMarker(ImDrawList *dl, ImVec2 c, const Track &track, ImU32 color, bool highlight) {
    if (track.icon != 0) {
        DrawGlyph(dl, c, track.icon, color, highlight ? 1.6f : 1.3f);
    } else if (track.aircraft) {
        const ImVec2 a(c.x, c.y - 6), b(c.x - 5, c.y + 4), d(c.x + 5, c.y + 4);
        dl->AddTriangleFilled(a, b, d, color);
        dl->AddTriangle(a, b, d, IM_COL32(0, 0, 0, 255));
    } else {
        dl->AddCircleFilled(c, 4.5f, color);
        dl->AddCircle(c, 4.5f, IM_COL32(0, 0, 0, 255), 0, 1.5f);
    }
}

size_t FirstPointAt(const Track &t, uint32_t timeMs) {
    return static_cast<size_t>(std::lower_bound(t.points.begin(), t.points.end(), timeMs,
                                                [](const replay_parser::TrackPoint &p, uint32_t v) { return p.timeMs < v; }) -
                               t.points.begin());
}

void AppendTrailPoint(std::vector<ImVec2> &line, ImVec2 point) {
    if (!line.empty()) {
        const float dx = point.x - line.back().x, dy = point.y - line.back().y;
        if (dx * dx + dy * dy < 2.25f) {
            return;
        }
    }
    line.push_back(point);
}

void RunwayCorners(const replay_parser::Airfield &a, int runway, ImVec2 corners[4]) {
    constexpr float WIDTH = 60.0f, SPACING = 200.0f; // metres
    const float offset = (static_cast<float>(runway) - static_cast<float>(a.runways - 1) * 0.5f) * SPACING;
    const float px = -a.dirZ, pz = a.dirX;
    const float cx = a.x + px * offset, cz = a.z + pz * offset;
    const float lx = a.dirX * a.length * 0.5f, lz = a.dirZ * a.length * 0.5f;
    const float wx = px * WIDTH * 0.5f, wz = pz * WIDTH * 0.5f;
    corners[0] = ImVec2(cx - lx - wx, cz - lz - wz);
    corners[1] = ImVec2(cx + lx - wx, cz + lz - wz);
    corners[2] = ImVec2(cx + lx + wx, cz + lz + wz);
    corners[3] = ImVec2(cx - lx + wx, cz - lz + wz);
}

bool TrackPositionAt(const Track &t, uint32_t timeMs, float &x, float &z, float &y) {
    if (t.points.empty() || timeMs < t.spawnMs || timeMs >= t.deathMs) {
        return false;
    }
    const auto &pts = t.points;
    if (timeMs < pts.front().timeMs) {
        return false;
    }
    if (timeMs > pts.back().timeMs + 3000) {
        return false; // no updates for 3 s
    }
    auto it = std::upper_bound(pts.begin(), pts.end(), timeMs,
                               [](uint32_t v, const replay_parser::TrackPoint &p) { return v < p.timeMs; });
    if (it == pts.end()) {
        x = pts.back().x;
        z = pts.back().z;
        y = pts.back().y;
        return true;
    }
    const auto &b = *it;
    const auto &a = *(it - 1);
    const float f = b.timeMs == a.timeMs ? 0.0f : float(timeMs - a.timeMs) / float(b.timeMs - a.timeMs);
    x = a.x + (b.x - a.x) * f;
    z = a.z + (b.z - a.z) * f;
    y = a.y + (b.y - a.y) * f;
    return true;
}
} // namespace gui_replay

namespace {

enum class LogKind { Kill, Chat, Capture };

struct LogEntry {
    uint32_t timeMs;
    LogKind kind;
    size_t index; // into kills, chat or zones
    size_t event = 0; // capture: index into zone.events
};

std::vector<LogEntry> BuildLog(const Replay &r) {
    std::vector<LogEntry> log;
    for (size_t i = 0; i < r.kills.size(); ++i) {
        log.push_back({r.kills[i].timeMs, LogKind::Kill, i});
    }
    for (size_t i = 0; i < r.chat.size(); ++i) {
        log.push_back({r.chat[i].timeMs, LogKind::Chat, i});
    }
    for (size_t z = 0; z < r.zones.size(); ++z) {
        for (size_t e = 0; e < r.zones[z].events.size(); ++e) {
            log.push_back({r.zones[z].events[e].timeMs, LogKind::Capture, z, e});
        }
    }
    std::stable_sort(log.begin(), log.end(), [](const LogEntry &a, const LogEntry &b) { return a.timeMs < b.timeMs; });
    return log;
}

void DrawCross(ImDrawList *dl, ImVec2 c, float s, ImU32 color, float thickness) {
    dl->AddLine(ImVec2(c.x - s, c.y - s), ImVec2(c.x + s, c.y + s), IM_COL32(0, 0, 0, 200), thickness + 2.0f);
    dl->AddLine(ImVec2(c.x - s, c.y + s), ImVec2(c.x + s, c.y - s), IM_COL32(0, 0, 0, 200), thickness + 2.0f);
    dl->AddLine(ImVec2(c.x - s, c.y - s), ImVec2(c.x + s, c.y + s), color, thickness);
    dl->AddLine(ImVec2(c.x - s, c.y + s), ImVec2(c.x + s, c.y - s), color, thickness);
}

/// The tank map's area in the air map's 0..1 image coordinates
void DetailRectUV(const PlaybackMaps &maps, ImVec2 &uvMin, ImVec2 &uvMax) {
    const auto &d = maps.detail.bounds;
    const ImVec2 a = WorldToUV(maps.base.bounds, d.x0, d.z1), b = WorldToUV(maps.base.bounds, d.x1, d.z0);
    uvMin = ImVec2(std::min(a.x, b.x), std::min(a.y, b.y));
    uvMax = ImVec2(std::max(a.x, b.x), std::max(a.y, b.y));
}

float MaxZoom(const PlaybackMaps &maps) {
    if (!maps.hasDetail) {
        return 12.0f;
    }
    ImVec2 lo, hi;
    DetailRectUV(maps, lo, hi);
    return 12.0f / std::clamp(std::max(hi.x - lo.x, hi.y - lo.y), 0.01f, 1.0f);
}

void FrameBattleArea(const PlaybackMaps &maps) {
    g_zoom = 1.0f;
    g_panU = g_panV = 0.0f;
    if (!maps.hasDetail) {
        return;
    }
    ImVec2 lo, hi;
    DetailRectUV(maps, lo, hi);
    const float span = std::clamp(std::max(hi.x - lo.x, hi.y - lo.y), 0.01f, 1.0f);
    g_zoom = 1.0f / span;
    g_panU = (lo.x + hi.x) * 0.5f - span * 0.5f;
    g_panV = (lo.y + hi.y) * 0.5f - span * 0.5f;
}

template<typename ToScreen>
void DrawAirfields(ImDrawList *dl, const Replay &r, const ToScreen &toScreen) {
    for (const auto &airfield: r.airfields) {
        const ImU32 outline = WithAlpha(TeamSideColor(r, airfield.team), 0.9f);
        for (int runway = 0; runway < airfield.runways; ++runway) {
            ImVec2 corners[4];
            RunwayCorners(airfield, runway, corners);
            ImVec2 screen[4];
            for (int i = 0; i < 4; ++i) {
                screen[i] = toScreen(corners[i].x, corners[i].y);
            }
            dl->AddQuadFilled(screen[0], screen[1], screen[2], screen[3], IM_COL32(60, 60, 60, 200));
            dl->AddQuad(screen[0], screen[1], screen[2], screen[3], outline, 1.5f);
        }
    }
}

void DrawMap(const Replay &r, const PlaybackMaps &maps, uint32_t now) {
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    if (avail.x < 50 || avail.y < 50) {
        return;
    }
    SDL_Texture *baseTexture = MapTexture(maps.base.path);
    if (!baseTexture) {
        ImGui::TextDisabled(tr("Could not load %s"), maps.base.path.c_str());
        return;
    }
    SDL_Texture *detailTexture = maps.hasDetail ? MapTexture(maps.detail.path) : nullptr;

    const float side = std::min(avail.x, avail.y);
    ImVec2 pos = ImGui::GetCursorScreenPos();
    pos.x += (avail.x - side) * 0.5f;
    const ImVec2 size(side, side);
    ImGui::SetCursorScreenPos(pos);

    const float maxZoom = MaxZoom(maps);
    g_zoom = std::clamp(g_zoom, 1.0f, maxZoom);
    float visible = 1.0f / g_zoom;
    g_panU = std::clamp(g_panU, 0.0f, 1.0f - visible);
    g_panV = std::clamp(g_panV, 0.0f, 1.0f - visible);
    ImGui::Image((ImTextureID) (intptr_t) baseTexture, size, ImVec2(g_panU, g_panV), ImVec2(g_panU + visible, g_panV + visible));

    // An input surface over the map, so dragging pans the map instead of moving an undocked window
    ImGui::SetCursorScreenPos(pos);
    ImGui::InvisibleButton("##mapInput", size, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle);
    const bool hovered = ImGui::IsItemHovered();
    const bool dragging = ImGui::IsItemActive();
    ImGuiIO &io = ImGui::GetIO();
    if (hovered && io.MouseWheel != 0.0f) {
        const float lx = std::clamp((io.MousePos.x - pos.x) / size.x, 0.0f, 1.0f);
        const float ly = std::clamp((io.MousePos.y - pos.y) / size.y, 0.0f, 1.0f);
        const float anchorU = g_panU + lx * visible, anchorV = g_panV + ly * visible;
        g_zoom = std::clamp(g_zoom * (io.MouseWheel > 0 ? 1.2f : 1.0f / 1.2f), 1.0f, maxZoom);
        visible = 1.0f / g_zoom;
        g_panU = std::clamp(anchorU - lx * visible, 0.0f, 1.0f - visible);
        g_panV = std::clamp(anchorV - ly * visible, 0.0f, 1.0f - visible);
    }
    if (dragging && (ImGui::IsMouseDragging(ImGuiMouseButton_Left) || ImGui::IsMouseDragging(ImGuiMouseButton_Middle))) {
        g_panU = std::clamp(g_panU - io.MouseDelta.x / size.x * visible, 0.0f, 1.0f - visible);
        g_panV = std::clamp(g_panV - io.MouseDelta.y / size.y * visible, 0.0f, 1.0f - visible);
    }

    const auto toScreen = [&](float x, float z) {
        const ImVec2 uv = WorldToUV(maps.base.bounds, x, z);
        return ImVec2(pos.x + (uv.x - g_panU) / visible * size.x, pos.y + (uv.y - g_panV) / visible * size.y);
    };

    ImDrawList *dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(pos, ImVec2(pos.x + size.x, pos.y + size.y), true);
    if (detailTexture) {
        const auto &d = maps.detail.bounds;
        const ImVec2 topLeft = toScreen(d.x0, d.z1), bottomRight = toScreen(d.x1, d.z0);
        dl->AddImage((ImTextureID) (intptr_t) detailTexture, topLeft, bottomRight);
        dl->AddRect(ImVec2(std::min(topLeft.x, bottomRight.x), std::min(topLeft.y, bottomRight.y)),
                    ImVec2(std::max(topLeft.x, bottomRight.x), std::max(topLeft.y, bottomRight.y)), IM_COL32(0, 0, 0, 160));
    }
    DrawAirfields(dl, r, toScreen);

    // Capture zones: holder's color, arc = capture progress
    if (g_showZones) {
        for (const auto &zone: r.zones) {
            const ImVec2 c = toScreen(zone.x, zone.z);
            const ImVec2 edge = toScreen(zone.x + zone.radius, zone.z);
            const float rad = std::max(8.0f, std::fabs(edge.x - c.x));
            const int holder = zone.HolderAt(now);
            const int progress = zone.ProgressAt(now);
            const ImVec4 holdColor = TeamSideColor(r, holder);
            dl->AddCircleFilled(c, rad, WithAlpha(holdColor, holder ? 0.35f : 0.12f));
            dl->AddCircle(c, rad, WithAlpha(holdColor, 0.9f), 0, 2.0f);
            const int side = progress < 0 ? 1 : progress > 0 ? 2 : 0;
            if (side != 0 && side != holder) {
                const float start = -0.5f * 3.14159265f;
                dl->PathArcTo(c, rad + 3.0f, start, start + std::abs(progress) / 100.0f * 2.0f * 3.14159265f, 32);
                dl->PathStroke(WithAlpha(TeamSideColor(r, side), 1.0f), ImDrawFlags_None, 3.0f);
            }
            const ImVec2 ts = ImGui::CalcTextSize(zone.label.c_str());
            dl->AddText(ImVec2(c.x - ts.x * 0.5f, c.y - ts.y * 0.5f), IM_COL32(255, 255, 255, 255), zone.label.c_str());
        }
    }

    const int trailSeconds = TRAIL_SECONDS[g_trailIndex];
    std::vector<ImVec2> line;
    for (const auto &t: r.tracks) {
        if (t.aircraft && !g_showAircraft) {
            continue;
        }
        if (trailSeconds == 0 || t.spawnMs > now) {
            continue;
        }
        const uint32_t from = trailSeconds < 0 ? 0 : (now > uint32_t(trailSeconds) * 1000 ? now - trailSeconds * 1000 : 0);
        line.clear();
        for (size_t i = FirstPointAt(t, from); i < t.points.size() && t.points[i].timeMs <= now; ++i) {
            AppendTrailPoint(line, toScreen(t.points[i].x, t.points[i].z));
        }
        float x, z;
        if (PositionAt(t, now, x, z)) {
            line.push_back(toScreen(x, z));
        }
        if (line.size() >= 2) {
            dl->AddPolyline(line.data(), static_cast<int>(line.size()), WithAlpha(UnitColor(r, t.pid), t.aircraft ? 0.35f : 0.55f),
                            ImDrawFlags_None, TrailThickness(t.aircraft));
        }
    }

    if (g_showKills) {
        for (const auto &k: r.kills) {
            if (!k.hasPosition || k.timeMs > now) {
                continue;
            }
            const bool recent = now - k.timeMs < 10000;
            DrawCross(dl, toScreen(k.x, k.z), recent ? 6.0f : 3.5f, WithAlpha((k.victimPid == r.recorderPid ? UnitColor(r, k.victimPid) : KillSideColor(r, k, false)), recent ? 1.0f : 0.7f),
                      recent ? 2.5f : 1.5f);
        }
    }

    const replay_parser::Store *hoveredStore = nullptr;
    float hoveredStoreDist = 10.0f;
    for (const auto &s: r.stores) {
        if (!g_ordnance.Shows(s.kind) || now < s.launchMs || now > s.endMs + STORE_IMPACT_MS) {
            continue;
        }
        const ImVec4 color = StoreColor(r, s);
        float x, z, y;
        if (now > s.endMs) {
            if (StorePositionAt(s, s.endMs, x, z, y)) {
                const float f = float(now - s.endMs) / float(STORE_IMPACT_MS);
                dl->AddCircleFilled(toScreen(x, z), 4.0f + 10.0f * f, IM_COL32(255, 150, 40, int(200 * (1.0f - f))));
            }
            continue;
        }
        line.clear();
        const uint32_t from = now > s.launchMs + STORE_TRAIL_MS ? now - STORE_TRAIL_MS : s.launchMs;
        for (const auto &p: s.points) {
            if (p.timeMs >= from && p.timeMs <= now) {
                AppendTrailPoint(line, toScreen(p.x, p.z));
            }
        }
        if (StorePositionAt(s, now, x, z, y)) {
            const ImVec2 c = toScreen(x, z);
            line.push_back(c);
            if (line.size() >= 2) {
                dl->AddPolyline(line.data(), static_cast<int>(line.size()), WithAlpha(color, 0.6f), ImDrawFlags_None, 1.0f);
            }
            // heading: from a moment before to a moment after, on screen
            float ax, az, ay, bx, bz, by;
            StorePositionAt(s, now > s.launchMs + 150 ? now - 150 : s.launchMs, ax, az, ay);
            StorePositionAt(s, std::min(now + 150, s.endMs), bx, bz, by);
            const ImVec2 sa = toScreen(ax, az), sb = toScreen(bx, bz);
            DrawStoreGlyph(dl, s.kind, ImVec2(c.x - (sb.x - sa.x), c.y - (sb.y - sa.y)), c, WithAlpha(color, 1.0f));
            if (hovered) {
                const float d = std::hypot(io.MousePos.x - c.x, io.MousePos.y - c.y);
                if (d < hoveredStoreDist) {
                    hoveredStoreDist = d;
                    hoveredStore = &s;
                }
            }
        }
    }

    const replay_parser::Track *hoveredTrack = nullptr;
    float hoveredDist = 10.0f;
    for (const auto &t: r.tracks) {
        if (t.aircraft && !g_showAircraft) {
            continue;
        }
        float x, z;
        if (!PositionAt(t, now, x, z)) {
            continue;
        }
        const ImVec2 c = toScreen(x, z);
        DrawUnitMarker(dl, c, t, WithAlpha(UnitColor(r, t.pid), 1.0f), t.pid == r.recorderPid);
        if (g_showNames) {
            if (const auto *p = r.findPlayer(t.pid)) {
                dl->AddText(ImVec2(c.x + 7, c.y - 7), WithAlpha(UnitColor(r, t.pid), 0.9f), p->name.c_str());
            }
        }
        if (hovered) {
            const float d = std::hypot(io.MousePos.x - c.x, io.MousePos.y - c.y);
            if (d < hoveredDist) {
                hoveredDist = d;
                hoveredTrack = &t;
            }
        }
    }
    DrawTicketOverlay(dl, r, now, pos, ImVec2(pos.x + size.x, pos.y + size.y));
    dl->PopClipRect();

    if (hoveredStore && (!hoveredTrack || hoveredStoreDist < hoveredDist)) {
        StoreTooltip(r, *hoveredStore);
    } else if (hoveredTrack) {
        const auto *p = r.findPlayer(hoveredTrack->pid);
        ImGui::SetTooltip("%s\n%s", p ? p->name.c_str() : "?", replay_parser::VehicleName(hoveredTrack->vehicle).c_str());
    }
}

void DrawLog(const Replay &r, const std::vector<LogEntry> &log, uint32_t now, bool follow) {
    ImGui::Checkbox(tr("Kills"), &g_logKills);
    ImGui::SameLine();
    ImGui::Checkbox(tr("Chat"), &g_logChat);
    ImGui::SameLine();
    ImGui::Checkbox(tr("Zones"), &g_logZones);
    ImGui::Separator();
    if (ImGui::BeginChild("PlaybackLog")) {
        int row = 0;
        for (const auto &e: log) {
            if (e.timeMs > now) {
                break;
            }
            if ((e.kind == LogKind::Chat && !g_logChat) || (e.kind == LogKind::Kill && !g_logKills) ||
                (e.kind == LogKind::Capture && !g_logZones)) {
                continue;
            }
            ImGui::PushID(row++);
            ImGui::BeginGroup();
            ImGui::TextDisabled("%s", FormatClock(e.timeMs).c_str());
            ImGui::SameLine();
            if (e.kind == LogKind::Capture) {
                const auto &zone = r.zones[e.index];
                const int team = zone.events[e.event].team;
                if (team == 0) {
                    ImGui::TextDisabled(tr("Zone %s neutralized"), zone.label.c_str());
                } else {
                    ImGui::TextColored(TeamSideColor(r, team), tr("%s captured %s"), TeamSideName(r, team), zone.label.c_str());
                }
            } else if (e.kind == LogKind::Chat) {
                const auto &c = r.chat[e.index];
                ImGui::TextColored(UnitColor(r, PidByName(r, c.sender)), "%s:", c.sender.c_str());
                ImGui::SameLine();
                ImGui::TextWrapped("%s", StripMarkup(c.message).c_str());
            } else {
                const auto &k = r.kills[e.index];
                // AI units have no player slot
                const auto side = [&](bool offender) {
                    std::string name = KillSideName(r, k, offender);
                    if (KillSideIsAI(r, k, offender)) {
                        name += " " + replay_parser::VehicleName(offender ? k.offenderVehicle : k.victimVehicle);
                    }
                    const int pid = offender ? k.offenderPid : k.victimPid;
                    const ImVec4 color = pid == r.recorderPid ? UnitColor(r, pid) : KillSideColor(r, k, offender);
                    ImGui::TextColored(color, "%s", name.c_str());
                };
                side(true);
                ImGui::SameLine(0, 4);
                ImGui::TextDisabled(">");
                ImGui::SameLine(0, 4);
                side(false);
            }
            ImGui::EndGroup();
            if (ImGui::IsItemHovered()) {
                if (e.kind == LogKind::Kill) {
                    const auto &k = r.kills[e.index];
                    ImGui::SetTooltip(tr("%s destroyed %s\nClick to jump here"), replay_parser::VehicleName(k.offenderVehicle).c_str(),
                                      replay_parser::VehicleName(k.victimVehicle).c_str());
                } else {
                    ImGui::SetTooltip(tr("Click to jump here"));
                }
            }
            if (ImGui::IsItemClicked()) {
                g_timeMs = std::max(0.0, double(e.timeMs) - 5000.0);
            }
            ImGui::PopID();
        }
        if (follow) {
            ImGui::SetScrollHereY(1.0f);
        }
    }
    ImGui::EndChild();
}
} // namespace

void DrawPlaybackWindow() {
    if (!g_AppState.showPlaybackWindow) {
        g_AppState.isPlaying = false;
        return;
    }
    ImGui::SetNextWindowSize(ImVec2(1000, 760), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(tr("Playback###Playback"), &g_AppState.showPlaybackWindow)) {
        ImGui::End();
        return;
    }

    const ReplayFile *file = FindReplayById(g_AppState.selectedReplayId);
    const ReplayParseStatus status = file ? GetDisplayedReplay(file->id) : ReplayParseStatus{};
    if (!file || status.state != ReplayParseStatus::State::Ready) {
        g_AppState.isPlaying = false;
        if (!file) {
            ImGui::TextDisabled(tr("Select a replay in the Replays window."));
        } else if (status.state == ReplayParseStatus::State::Failed) {
            ImGui::TextDisabled(tr("This replay could not be read."));
        } else {
            ImGui::Text(tr("Parsing %s ..."), file->filename.c_str());
        }
        ImGui::End();
        return;
    }
    const Replay &r = *status.data;

    // logFor keeps the replay alive so a new one can't reuse its address
    static std::vector<LogEntry> log;
    static std::shared_ptr<const Replay> logFor;
    PlaybackMaps maps;
    const bool hasImage = FindPlaybackMaps(r, maps);
    if (g_shownReplayId != file->id) {
        g_shownReplayId = file->id;
        g_timeMs = 0.0;
        g_followPid = -1;
        g_AppState.isPlaying = false;
        FrameBattleArea(maps);
        g_exportMessage.clear();
    }
    if (logFor != status.data) {
        logFor = status.data;
        log = BuildLog(r);
        g_timeMs = std::min(g_timeMs, static_cast<double>(r.lengthMs));
    }

    const double length = r.lengthMs;
    const double before = g_timeMs;
    if (g_AppState.isPlaying) {
        g_timeMs += ImGui::GetIO().DeltaTime * 1000.0 * SPEEDS[g_speedIndex];
        if (g_timeMs >= length) {
            g_timeMs = length;
            g_AppState.isPlaying = false;
        }
    }
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && ImGui::IsKeyPressed(ImGuiKey_Space, false)) {
        g_AppState.isPlaying = !g_AppState.isPlaying;
    }
    const uint32_t now = static_cast<uint32_t>(g_timeMs);

    if (ImGui::RadioButton(tr("2D"), !g_mode3d)) {
        g_mode3d = false;
    }
    ImGui::SameLine();
    if (ImGui::RadioButton(tr("3D"), g_mode3d)) {
        g_mode3d = true;
    }
    if (ImGui::IsItemHovered() && !HasHeightmap(r)) {
        ImGui::SetTooltip(tr("No heightmap was extracted for this level, so the 3D terrain is flat."));
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(120);
    const char *trailLabels[IM_ARRAYSIZE(TRAIL_LABELS)];
    for (int i = 0; i < IM_ARRAYSIZE(TRAIL_LABELS); ++i) {
        trailLabels[i] = tr(TRAIL_LABELS[i]);
    }
    ImGui::Combo("##trails", &g_trailIndex, trailLabels, IM_ARRAYSIZE(trailLabels));
    ImGui::SameLine();
    ImGui::Checkbox(tr("Aircraft"), &g_showAircraft);
    ImGui::SameLine();
    ImGui::Checkbox(tr("Kills"), &g_showKills);
    ImGui::SameLine();
    ImGui::Checkbox(tr("Zones"), &g_showZones);
    ImGui::SameLine();
    ImGui::Checkbox(tr("Names"), &g_showNames);
    ImGui::SameLine();
    ImGui::Checkbox(tr("Ordnance"), &g_ordnance.show);
    ImGui::SameLine(0, 2);
    if (ImGui::ArrowButton("##ordnanceKinds", ImGuiDir_Down)) {
        ImGui::OpenPopup("OrdnanceKinds");
    }
    if (ImGui::BeginPopup("OrdnanceKinds")) {
        ImGui::Checkbox(tr("Rockets and missiles"), &g_ordnance.rockets);
        ImGui::Checkbox(tr("Bombs"), &g_ordnance.bombs);
        ImGui::Checkbox(tr("Jettisoned stores"), &g_ordnance.other);
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (g_mode3d) {
        const Player *followed = g_followPid >= 0 ? r.findPlayer(g_followPid) : nullptr;
        ImGui::SetNextItemWidth(170);
        if (ImGui::BeginCombo("##follow", followed ? followed->name.c_str() : tr("Free camera"))) {
            if (ImGui::Selectable(tr("Free camera"), !followed)) {
                g_followPid = -1;
            }
            // By team, the recorder first, then by name
            std::vector<const Player *> players;
            for (const auto &p: r.players) {
                if (p.team == 1 || p.team == 2) {
                    players.push_back(&p);
                }
            }
            const Player *recorder = r.findPlayer(r.recorderPid);
            const int ownTeam = recorder ? recorder->team : 1;
            std::sort(players.begin(), players.end(), [&](const Player *a, const Player *b) {
                const bool aOwn = a->team == ownTeam, bOwn = b->team == ownTeam;
                if (aOwn != bOwn) {
                    return aOwn;
                }
                if ((a->pid == r.recorderPid) != (b->pid == r.recorderPid)) {
                    return a->pid == r.recorderPid;
                }
                return a->name < b->name;
            });
            int lastTeam = -1;
            for (const Player *p: players) {
                if (p->team != lastTeam) {
                    ImGui::SeparatorText(TeamSideName(r, p->team));
                    lastTeam = p->team;
                }
                ImGui::PushID(p->pid);
                ImGui::PushStyleColor(ImGuiCol_Text, UnitColor(r, p->pid));
                if (ImGui::Selectable(p->name.c_str(), g_followPid == p->pid)) {
                    g_followPid = p->pid;
                }
                ImGui::PopStyleColor();
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(tr("Keep the camera on this player"));
        }

        ImGui::SameLine();
        ImGui::SetNextItemWidth(110);
        ImGui::SliderFloat("##exag", &g_heightExaggeration, 1.0f, 5.0f, tr("Height x%.1f"));
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(tr("Vertical exaggeration of terrain and altitudes"));
        }
    } else {
        if (ImGui::Button(tr("Reset view"))) {
            FrameBattleArea(maps);
        }
        if (maps.hasDetail) {
            ImGui::SameLine();
            if (ImGui::Button(tr("Whole map"))) {
                g_zoom = 1.0f;
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip(tr("Zoom out to the air map around the battle area"));
            }
        }
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Export plot"))) {
        std::string path, error;
        g_exportMessage = ExportReplayPlot(r, path, error) ? std::string(tr("Saved")) + " " + path
                                                            : std::string(tr("Export failed:")) + " " + error;
    }
    if (!g_exportMessage.empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", g_exportMessage.c_str());
    }

    const float footer = ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y;
    constexpr float SPLITTER = 6.0f;
    const float availWidth = ImGui::GetContentRegionAvail().x;
    g_logWidth = std::clamp(g_logWidth, 160.0f, std::max(160.0f, availWidth * 0.75f));
    const float mapWidth = std::max(50.0f, availWidth - g_logWidth - SPLITTER);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, ImGui::GetStyle().ItemSpacing.y));
    if (ImGui::BeginChild("PlaybackMap", ImVec2(mapWidth, -footer), false,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        if (!hasImage) {
            ImGui::TextDisabled(tr("No map image for %s."), replay_parser::LevelName(r).c_str());
        } else if (g_mode3d) {
            PlaybackOptions options;
            options.trailSeconds = TRAIL_SECONDS[g_trailIndex];
            options.aircraft = g_showAircraft;
            options.kills = g_showKills;
            options.zones = g_showZones;
            options.names = g_showNames;
            options.ordnance = g_ordnance;
            options.exaggeration = g_heightExaggeration;
            options.followPid = g_followPid;
            DrawPlayback3D(r, file->id, maps, now, options);
        } else {
            DrawMap(r, maps, now);
        }
    }
    ImGui::EndChild();
    ImGui::SameLine();
    {
        const float height = ImGui::GetContentRegionAvail().y - footer;
        ImGui::InvisibleButton("##logSplitter", ImVec2(SPLITTER, std::max(1.0f, height)));
        const bool active = ImGui::IsItemActive();
        if (ImGui::IsItemHovered() || active) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        }
        if (active) {
            g_logWidth -= ImGui::GetIO().MouseDelta.x;
        }
        const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(a.x + 2, a.y), ImVec2(b.x - 2, b.y),
                                                  ImGui::GetColorU32(active ? ImGuiCol_SeparatorActive
                                                                    : ImGui::IsItemHovered() ? ImGuiCol_SeparatorHovered
                                                                    : ImGuiCol_Separator));
    }
    ImGui::SameLine();
    if (ImGui::BeginChild("PlaybackSide", ImVec2(0, -footer), true)) {
        const bool follow = g_AppState.isPlaying && g_timeMs != before;
        DrawLog(r, log, now, follow);
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();

    if (ImGui::Button(g_AppState.isPlaying ? tr("Pause") : tr("Play"), ImVec2(60, 0))) {
        if (!g_AppState.isPlaying && g_timeMs >= length) {
            g_timeMs = 0.0;
        }
        g_AppState.isPlaying = !g_AppState.isPlaying;
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("-10s"))) {
        g_timeMs = std::max(0.0, g_timeMs - 10000.0);
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("+10s"))) {
        g_timeMs = std::min(length, g_timeMs + 10000.0);
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(70);
    ImGui::Combo("##speed", &g_speedIndex, SPEED_LABELS, IM_ARRAYSIZE(SPEED_LABELS));
    ImGui::SameLine();
    const std::string clock = FormatClock(now) + " / " + FormatClock(r.lengthMs);
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(clock.c_str()).x -
                            ImGui::GetStyle().ItemSpacing.x);
    float seconds = static_cast<float>(g_timeMs / 1000.0);
    if (ImGui::SliderFloat("##time", &seconds, 0.0f, static_cast<float>(length / 1000.0), "", ImGuiSliderFlags_NoInput)) {
        g_timeMs = seconds * 1000.0;
    }
    ImGui::SameLine();
    ImGui::TextUnformatted(clock.c_str());

    ImGui::End();
}

namespace gui_replay {
bool ExportReplayPlot(const Replay &r, std::string &outPath, std::string &error) {
    SDL_Renderer *renderer = g_AppState.renderer;
    MapImage image;
    SDL_Texture *mapTexture = renderer && FindMapImage(r, image) && image.bounds.valid ? MapTexture(image.path) : nullptr;
    if (!mapTexture) {
        error = tr("no map image with coordinates for this level");
        return false;
    }
    float w = 0, h = 0;
    SDL_GetTextureSize(mapTexture, &w, &h);
    SDL_Texture *target = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET,
                                            static_cast<int>(w), static_cast<int>(h));
    if (!target) {
        error = SDL_GetError();
        return false;
    }

    SDL_Texture *previous = SDL_GetRenderTarget(renderer);
    SDL_SetRenderTarget(renderer, target);
    SDL_RenderTexture(renderer, mapTexture, nullptr, nullptr);
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);

    const auto toPixel = [&](float x, float z) {
        const ImVec2 uv = WorldToUV(image.bounds, x, z);
        return SDL_FPoint{uv.x * w, uv.y * h};
    };
    const auto setColor = [&](ImVec4 c, float alpha) {
        SDL_SetRenderDrawColor(renderer, Uint8(c.x * 255), Uint8(c.y * 255), Uint8(c.z * 255), Uint8(alpha * 255));
    };
    const float thick = std::max(1.0f, w / 1024.0f);

    // Aircraft first so ground tracks stay on top
    std::vector<SDL_FPoint> pts, shifted;
    for (int pass = 0; pass < 2; ++pass) {
        for (const auto &t: r.tracks) {
            if (t.aircraft != (pass == 0)) {
                continue;
            }
            pts.clear();
            for (const auto &p: t.points) {
                pts.push_back(toPixel(p.x, p.z));
            }
            if (pts.size() < 2) {
                continue;
            }
            setColor(UnitColor(r, t.pid), t.aircraft ? 0.4f : 0.75f);
            const float width = std::max(1.0f, TrailThickness(t.aircraft) / 1.8f * (t.aircraft ? 1.8f : thick));
            for (float o = -width * 0.5f; o <= width * 0.5f + 0.01f; o += 1.0f) {
                shifted.assign(pts.begin(), pts.end());
                for (auto &p: shifted) {
                    p.x += o;
                    p.y += o;
                }
                SDL_RenderLines(renderer, shifted.data(), static_cast<int>(shifted.size()));
            }
        }
    }

    for (const auto &zone: r.zones) {
        const SDL_FPoint c = toPixel(zone.x, zone.z);
        const float rad = std::max(8.0f, std::fabs(toPixel(zone.x + zone.radius, zone.z).x - c.x));
        SDL_FPoint circle[49];
        for (int i = 0; i <= 48; ++i) {
            const float a = float(i) / 48.0f * 6.2831853f;
            circle[i] = {c.x + std::cos(a) * rad, c.y + std::sin(a) * rad};
        }
        const ImVec4 holdColor = TeamSideColor(r, zone.HolderAt(r.lengthMs));
        setColor(holdColor, 0.95f);
        for (float grow = 0.0f; grow < 2.5f * thick; grow += 1.0f) {
            SDL_FPoint thickRing[49];
            for (int i = 0; i <= 48; ++i) {
                const float a = float(i) / 48.0f * 6.2831853f;
                thickRing[i] = {c.x + std::cos(a) * (rad + grow), c.y + std::sin(a) * (rad + grow)};
            }
            SDL_RenderLines(renderer, thickRing, 49);
        }
        SDL_SetRenderDrawColor(renderer, 255, 255, 255, 230);
        SDL_SetRenderScale(renderer, 2.0f, 2.0f);
        SDL_RenderDebugText(renderer, c.x / 2.0f - 4.0f, c.y / 2.0f - 4.0f, zone.label.c_str());
        SDL_SetRenderScale(renderer, 1.0f, 1.0f);
    }

    for (const auto &k: r.kills) {
        if (!k.hasPosition) {
            continue;
        }
        const SDL_FPoint c = toPixel(k.x, k.z);
        const float s = 5.0f * thick;
        for (int pass = 0; pass < 2; ++pass) {
            if (pass == 0) {
                SDL_SetRenderDrawColor(renderer, 0, 0, 0, 220);
            } else {
                setColor((k.victimPid == r.recorderPid ? UnitColor(r, k.victimPid) : KillSideColor(r, k, false)), 1.0f);
            }
            const float o = pass == 0 ? 1.0f : 0.0f;
            for (float d = -o; d <= o; d += 1.0f) {
                SDL_RenderLine(renderer, c.x - s + d, c.y - s, c.x + s + d, c.y + s);
                SDL_RenderLine(renderer, c.x - s + d, c.y + s, c.x + s + d, c.y - s);
            }
        }
    }

    {
        const std::string caption = replay_parser::MapName(r) + " - " + replay_parser::ModeName(r) + " - " +
                                    FormatLocalDateTime(r.startTime) + " - " + ResultText(ResultFor(r));
        SDL_SetRenderScale(renderer, 2.0f, 2.0f);
        const float cw = float(caption.size()) * 8.0f + 8.0f;
        const SDL_FRect bg{4, 4, cw, 16};
        SDL_SetRenderDrawColor(renderer, 0, 0, 0, 170);
        SDL_RenderFillRect(renderer, &bg);
        SDL_SetRenderDrawColor(renderer, 255, 255, 255, 255);
        SDL_RenderDebugText(renderer, 8, 8, caption.c_str());
        SDL_SetRenderScale(renderer, 1.0f, 1.0f);
    }

    SDL_Surface *surface = SDL_RenderReadPixels(renderer, nullptr);
    SDL_SetRenderTarget(renderer, previous);
    SDL_DestroyTexture(target);
    if (!surface) {
        error = SDL_GetError();
        return false;
    }

    const std::filesystem::path dir = AppDataFolder() / "plots";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    char stamp[32] = "replay";
    if (r.startTime) {
        const std::time_t t = r.startTime;
        std::tm tm{};
#ifdef _WIN32
        localtime_s(&tm, &t);
#else
        localtime_r(&t, &tm);
#endif
        std::strftime(stamp, sizeof(stamp), "%Y-%m-%d_%H-%M", &tm);
    }
    const std::filesystem::path file = dir / (std::string(stamp) + "_" + replay_parser::LevelName(r) + "_" +
                                              r.sessionIdHex + ".png");
    const bool saved = IMG_SavePNG(surface, PathToUtf8(file).c_str());
    SDL_DestroySurface(surface);
    if (!saved) {
        error = SDL_GetError();
        return false;
    }
    outPath = PathToUtf8(file);
    return true;
}
} // namespace gui_replay
