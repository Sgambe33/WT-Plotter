#include "rpc_manager.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <optional>

#include <SDL3/SDL.h>
#include <SDL3_image/SDL_image.h>

#include "app_paths.h"
#include "app_state.h"
#include "logger.h"

namespace {
#ifdef WTPLOTTER_HAS_DISCORD
    constexpr const char *GAME_NAME = "War Thunder";
    constexpr const char *DEFAULT_IMAGE_KEY = "logowt_stripe_flat"; // the War Thunder logo
    constexpr const char *UNKNOWN_MAP = "unknownmap";

    bool StartsWith(const std::string &s, const std::string &prefix) { return s.rfind(prefix, 0) == 0; }

    bool EndsWith(const std::string &s, const std::string &suffix) {
        return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
    }

    std::string UnderscoresToTitleCase(std::string text) {
        bool wordStart = true;
        for (char &c: text) {
            if (c == '_') {
                c = ' ';
                wordStart = true;
            } else {
                if (wordStart) {
                    c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
                }
                wordStart = false;
            }
        }
        return text;
    }

    // "avg_alaska_town_tankmap" -> "Alaska Town"; empty when unknown
    std::string ReadableMapName(const std::string &mapKey) {
        if (mapKey.empty() || mapKey == UNKNOWN_MAP) {
            return {};
        }
        std::string name = mapKey;
        for (const char *prefix: {"avg_", "air_", "arcade_"}) {
            if (StartsWith(name, prefix)) {
                name.erase(0, std::char_traits<char>::length(prefix));
                break;
            }
        }
        for (const char *suffix: {"_tankmap", "_map"}) {
            if (EndsWith(name, suffix)) {
                name.erase(name.size() - std::char_traits<char>::length(suffix));
                break;
            }
        }
        return UnderscoresToTitleCase(name);
    }

    struct VehicleName {
        std::string display;    // "Tiger II H"
        std::string imageId; // for the encyclopedia image URL
    };

    // "tankModels/germ_pzkpfw_vi_ausf_b_tiger_iip" -> readable name and image id
    VehicleName ReadableVehicleName(const std::string &vehicleType) {
        VehicleName out;
        if (vehicleType.empty()) {
            return out;
        }
        std::string id = vehicleType;
        for (const char *folder: {"tankModels/", "shipModels/", "aircraftModels/"}) {
            if (const auto at = id.find(folder); at != std::string::npos) {
                id.erase(at, std::char_traits<char>::length(folder));
            }
        }
        out.imageId = id;
        std::transform(out.imageId.begin(), out.imageId.end(), out.imageId.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

        std::string display = id;
        for (const char *nation: {"germ_", "ussr_", "us_", "uk_", "jp_", "it_", "fr_", "cn_", "sw_", "il_"}) {
            if (StartsWith(display, nation)) {
                display.erase(0, std::char_traits<char>::length(nation));
                break;
            }
        }
        display = UnderscoresToTitleCase(display);
        // Roman numerals and abbreviations the title casing gets wrong
        const std::pair<const char *, const char *> fixes[] = {
            {" Vi ", " VI "}, {" Iv ", " IV "}, {" Iii ", " III "}, {" Ii ", " II "}, {" Ix ", " IX "},
            {" Vii ", " VII "}, {" Viii ", " VIII "}, {" Ausf ", " Ausf. "}, {" Pz ", " Pz. "}, {" Kpfw ", " Kpfw. "},
        };
        for (const auto &[wrong, right]: fixes) {
            const std::string from = wrong, to = right;
            for (size_t at = display.find(from); at != std::string::npos; at = display.find(from, at + to.size())) {
                display.replace(at, from.size(), to);
            }
        }
        out.display = display;
        return out;
    }

    void SendActivity() {
        g_AppState.discordClient->UpdateRichPresence(g_AppState.discordActivity, [](const discordpp::ClientResult &result) {
            if (!result.Successful()) {
                app_log::error("Rich Presence update failed: " + result.Error());
            }
        });
    }

    void ShowGameClosed() {
        g_AppState.activityName = GAME_NAME;
        g_AppState.activityState = "Game closed";
        g_AppState.activityDetails = "Waiting for War Thunder...";
        g_AppState.presenceImageKey = DEFAULT_IMAGE_KEY;
        g_AppState.matchStartUnixSeconds = 0;
        g_AppState.discordClient->ClearRichPresence();
    }

    void ShowInHangar(const VehicleName &vehicle) {
        const std::string details = "In Hangar";
        const std::string state = vehicle.display.empty() ? "In Menu" : "Selected: " + vehicle.display;
        g_AppState.activityName = GAME_NAME;
        g_AppState.activityState = state;
        g_AppState.activityDetails = details;
        g_AppState.presenceImageKey = DEFAULT_IMAGE_KEY;
        g_AppState.matchStartUnixSeconds = 0;

        auto &activity = g_AppState.discordActivity;
        activity.SetName(GAME_NAME);
        activity.SetDetails(details);
        activity.SetState(state);
        activity.SetParty(std::nullopt);
        activity.SetTimestamps(std::nullopt);

        auto &assets = g_AppState.discordAssets;
        assets.SetLargeImage(DEFAULT_IMAGE_KEY);
        assets.SetLargeText(GAME_NAME);
        assets.SetSmallImage(std::nullopt);
        assets.SetSmallText(std::nullopt);
        activity.SetAssets(assets);
        SendActivity();
    }

    void ShowInBattle(const TelemetryUpdate &telemetry, const VehicleName &vehicle) {
        if (g_AppState.matchStartUnixSeconds == 0) {
            g_AppState.matchStartUnixSeconds = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count());
        }
        const std::string mapName = ReadableMapName(telemetry.mapName);
        const std::string details = vehicle.display.empty() ? "In Battle" : "In Battle: " + vehicle.display;
        std::string state;
        if (!mapName.empty()) {
            state = "Map: " + mapName;
        } else if (!telemetry.missionObjective.empty()) {
            state = telemetry.missionObjective;
        } else if (telemetry.altitudeM > 0 && telemetry.speedKmh > 0) {
            state = "Alt: " + std::to_string(telemetry.altitudeM) + "m | " + std::to_string(telemetry.speedKmh) + " km/h";
        } else if (telemetry.speedKmh > 0) {
            state = "Speed: " + std::to_string(telemetry.speedKmh) + " km/h";
        } else {
            state = "Playing Match";
        }

        g_AppState.activityName = GAME_NAME;
        g_AppState.activityState = state;
        g_AppState.activityDetails = details;

        auto &activity = g_AppState.discordActivity;
        activity.SetName(GAME_NAME);
        activity.SetDetails(details);
        activity.SetState(state);

        // Crew shown as party size
        if (telemetry.totalCrew > 1) {
            g_AppState.discordParty.SetCurrentSize(telemetry.currentCrew ? telemetry.currentCrew : 1);
            g_AppState.discordParty.SetMaxSize(telemetry.totalCrew);
            activity.SetParty(g_AppState.discordParty);
        } else {
            activity.SetParty(std::nullopt);
        }

        g_AppState.discordTimestamps.SetStart(g_AppState.matchStartUnixSeconds * 1000ULL);
        activity.SetTimestamps(g_AppState.discordTimestamps);

        // Map images are uploaded to the Discord application under their map key
        const std::string imageKey =
            telemetry.mapName.empty() || telemetry.mapName == UNKNOWN_MAP ? DEFAULT_IMAGE_KEY : telemetry.mapName;
        g_AppState.presenceImageKey = imageKey;
        auto &assets = g_AppState.discordAssets;
        assets.SetLargeImage(imageKey);
        assets.SetLargeText(mapName.empty() ? GAME_NAME : mapName);
        if (!vehicle.imageId.empty()) {
            assets.SetSmallImage("https://static.encyclopedia.warthunder.com/images/" + vehicle.imageId + ".png");
            assets.SetSmallText(vehicle.display.empty() ? "Vehicle" : vehicle.display);
        } else {
            assets.SetSmallImage(std::nullopt);
            assets.SetSmallText(std::nullopt);
        }
        activity.SetAssets(assets);
        SendActivity();
    }
#endif
} // namespace

void LoadPresenceImage(const std::string &imageKey) {
    if (!g_AppState.renderer) {
        app_log::error("Renderer not initialized");
        return;
    }
    if (g_AppState.presenceImageTexture) {
        SDL_DestroyTexture(g_AppState.presenceImageTexture);
        g_AppState.presenceImageTexture = nullptr;
    }

    std::string imagePath = FindImageAsset(imageKey);
    if (imagePath.empty()) {
        imagePath = FindImageAsset(imageKey + "_map");
    }
    if (imagePath.empty()) {
        app_log::error("No Rich Presence image found for " + imageKey);
        return;
    }
    SDL_Surface *surface = IMG_Load(imagePath.c_str());
    if (!surface) {
        app_log::error("Failed to load Rich Presence image: " + imagePath + " - " + SDL_GetError());
        return;
    }
    g_AppState.presenceImageTexture = SDL_CreateTextureFromSurface(g_AppState.renderer, surface);
    const std::string size = std::to_string(surface->w) + "x" + std::to_string(surface->h);
    SDL_DestroySurface(surface);
    if (g_AppState.presenceImageTexture) {
        app_log::info("Rich Presence image loaded: " + imagePath + " (" + size + ")");
    } else {
        app_log::error("Failed to create texture from surface: " + std::string(SDL_GetError()));
    }
}

void UpdateRichPresence(const TelemetryUpdate &telemetry) {
#ifdef WTPLOTTER_HAS_DISCORD
    if (!g_AppState.prefs.enableDiscordRichPresence || !g_AppState.discordClient) {
        return;
    }
    switch (telemetry.playerState) {
        case TelemetryUpdate::PlayerState::Unknown: ShowGameClosed(); break;
        case TelemetryUpdate::PlayerState::InHangar: ShowInHangar(ReadableVehicleName(telemetry.unitName)); break;
        case TelemetryUpdate::PlayerState::InMatch: ShowInBattle(telemetry, ReadableVehicleName(telemetry.unitName)); break;
    }
#else
    (void) telemetry;
#endif
}
