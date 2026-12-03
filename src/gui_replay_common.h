#ifndef GUI_REPLAY_COMMON_H
#define GUI_REPLAY_COMMON_H

#include <cstdint>
#include <string>
#include <vector>

#include "imgui.h"

struct SDL_Texture;
#include "replay_db.h"
#include "replay_parser.h"

namespace gui_replay {
    std::string FormatDuration(uint32_t ms);       // "08:16", or "1:02:03" past an hour
    std::string FormatClock(uint32_t ms);          // "08:16"
    std::string FormatLocalDateTime(uint32_t epochSeconds); // "2026-11-23 19:31:31" in local time, "-" for 0
    std::string StripMarkup(const std::string &text); // drops the game's <color=...> tags
    const char *ChatChannelName(int channel);
    const char *ResultText(replay_db::Result r);
    ImVec4 ResultColor(replay_db::Result r);
    replay_db::Result ResultFor(const replay_parser::Replay &r);
    ImVec4 TeamColor(const replay_parser::Replay &r, int pid);
    // Team colors and trail width from the preferences
    ImVec4 AlliedColor();
    ImVec4 EnemyColor();
    float TrailThickness(bool aircraft);
    bool KillSideIsAI(const replay_parser::Replay &r, const replay_parser::Kill &k, bool offender);
    std::string KillSideName(const replay_parser::Replay &r, const replay_parser::Kill &k, bool offender);
    // An AI unit takes the team opposite the other side of the kill
    ImVec4 KillSideColor(const replay_parser::Replay &r, const replay_parser::Kill &k, bool offender);
    // Chat names the sender, not the slot
    int PidByName(const replay_parser::Replay &r, const std::string &name);

    struct MapImage {
        std::string path;
        replay_parser::MapBounds bounds;
        bool tankMap = false;
    };
    bool FindMapImage(const replay_parser::Replay &r, MapImage &out);

    // Air map as the base, tank map laid over it
    struct PlaybackMaps {
        MapImage base;
        bool hasDetail = false;
        MapImage detail;
    };
    bool FindPlaybackMaps(const replay_parser::Replay &r, PlaybackMaps &out);

    SDL_Texture *MapTexture(const std::string &path);
    void ReleaseMapTextures();

    void RunwayCorners(const replay_parser::Airfield &airfield, int runway, ImVec2 corners[4]);

    // u to the right, v down
    ImVec2 WorldToUV(const replay_parser::MapBounds &b, float x, float z);

    ImU32 WithAlpha(ImVec4 color, float alpha);

    ImVec4 UnitColor(const replay_parser::Replay &r, int pid);

    ImVec4 TeamSideColor(const replay_parser::Replay &r, int team);
    const char *TeamSideName(const replay_parser::Replay &r, int team);

    void DrawTicketOverlay(ImDrawList *dl, const replay_parser::Replay &r, uint32_t now, ImVec2 areaMin, ImVec2 areaMax);

    void DrawUnitMarker(ImDrawList *dl, ImVec2 center, const replay_parser::Track &track, ImU32 color, bool highlight);

    size_t FirstPointAt(const replay_parser::Track &track, uint32_t timeMs);

    void AppendTrailPoint(std::vector<ImVec2> &line, ImVec2 point);

    bool TrackPositionAt(const replay_parser::Track &t, uint32_t timeMs, float &x, float &z, float &y);

    // Ordnance: which kinds are drawn
    struct OrdnanceFilter {
        bool show = true;
        bool rockets = true;
        bool bombs = true;
        bool other = false; // jettisoned stores
        bool Shows(replay_parser::StoreKind kind) const;
    };
    constexpr uint32_t STORE_TRAIL_MS = 3000;
    constexpr uint32_t STORE_IMPACT_MS = 1500; // impact flash after a store ends
    uint16_t StoreGlyph(replay_parser::StoreKind kind); // wt_symbols character
    // Position at timeMs, clamped to the store's recorded points
    bool StorePositionAt(const replay_parser::Store &s, uint32_t timeMs, float &x, float &z, float &y);
    ImVec4 StoreColor(const replay_parser::Replay &r, const replay_parser::Store &s);
    // A wt_symbols character centred on a point, outlined for contrast
    // rotation: radians, clockwise on screen
    void DrawGlyph(ImDrawList *dl, ImVec2 center, uint16_t glyph, ImU32 color, float scale, float rotation = 0.0f);
    // A store's glyph turned to point from `from` to `to` (screen positions); unturned if they coincide
    void DrawStoreGlyph(ImDrawList *dl, replay_parser::StoreKind kind, ImVec2 from, ImVec2 to, ImU32 color);
    // Weapon, kind and owner of a store; altitude when it is >= 0
    void StoreTooltip(const replay_parser::Replay &r, const replay_parser::Store &s, float altitude = -1.0f);

    struct PlaybackOptions {
        int trailSeconds = 60;      // -1 full tracks, 0 none
        bool aircraft = true;
        bool kills = true;
        bool zones = true;
        bool names = false;
        float exaggeration = 1.0f; // 3D only
        int followPid = -1; // 3D only: the player the camera follows, -1 = free camera
        OrdnanceFilter ordnance;
    };

    void DrawPlayback3D(const replay_parser::Replay &r, int replayId, const PlaybackMaps &maps, uint32_t now,
                        const PlaybackOptions &options);
    bool HasHeightmap(const replay_parser::Replay &r);

    // PNG of the map with every track, kill and zone, in Documents/wtplotter/plots
    bool ExportReplayPlot(const replay_parser::Replay &r, std::string &outPath, std::string &error);
}

#endif // GUI_REPLAY_COMMON_H
