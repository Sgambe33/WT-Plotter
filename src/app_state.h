#ifndef APP_STATE_H
#define APP_STATE_H

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <SDL3/SDL.h>

#include "preferences.h"
#include "replay_db.h"

#ifdef WTPLOTTER_HAS_DISCORD
#include "discordpp.h"
#endif

struct ReplayFile {
    std::filesystem::path fullPath;
    std::string filename;
    std::string date;               // "2026.01.21"
    std::string time;               // "22.57.15"
    int id = 0; // hash of the cache key
    bool isServerReplay = false; // no leading '#' in the name
    replay_db::Summary summary;
};

struct AppState {
    Preferences prefs;
    SDL_Renderer *renderer = nullptr;

    std::map<std::string, std::vector<ReplayFile>> replaysByDate; // oldest first
    bool replaysLoaded = false;
    int selectedReplayId = -1;
    bool isPlaying = false;

    bool showReplaysWindow = true;
    bool showDetailsWindow = true;
    bool showPlayerWindow = false;
    bool showPlaybackWindow = false;
    bool showRichPresenceWindow = false;
    bool showAboutDialog = false;
    bool showPreferencesDialog = false;

    std::string activityName = "War Thunder";
    std::string activityState = "In hangar";
    std::string activityDetails = "Idle";
    std::string presenceImageKey = "logowt_stripe_flat";
    uint64_t matchStartUnixSeconds = 0;  // 0 = not in a match
    SDL_Texture *presenceImageTexture = nullptr;

#ifdef WTPLOTTER_HAS_DISCORD
    std::shared_ptr<discordpp::Client> discordClient; // null when disabled
    discordpp::Activity discordActivity;
    discordpp::ActivityAssets discordAssets;
    discordpp::ActivityTimestamps discordTimestamps;
    discordpp::ActivityParty discordParty;
#endif
};

extern AppState g_AppState;

#endif // APP_STATE_H
