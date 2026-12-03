#include "preferences.h"

#include <fstream>

#include "app_paths.h"
#include "logger.h"

namespace {
    // The executable's folder may be read-only (AppImage, Program Files)
    std::filesystem::path PreferencesFile() { return AppDataFolder() / "preferences.json"; }

    // Older versions kept them next to the executable
    constexpr const char *LEGACY_PREFERENCES_FILE = "preferences.json";
}

nlohmann::json Preferences::ToJson() const {
    return nlohmann::json{
        {"replayPath", replayPath},
        {"gamePath", gamePath},
        {"language", language},
        {"autoDownloadServerReplay", autoDownloadServerReplay},
        {"enableDiscordRichPresence", enableDiscordRichPresence},
        {"openedReplays", openedReplays},
        {"alliedColor", alliedColor},
        {"enemyColor", enemyColor},
        {"trailThickness", trailThickness},
    };
}

void Preferences::FromJson(const nlohmann::json &j) {
    const auto read = [&j](const char *key, auto &value) {
        if (auto it = j.find(key); it != j.end() && !it->is_null()) {
            it->get_to(value);
        }
    };
    read("replayPath", replayPath);
    read("gamePath", gamePath);
    read("language", language);
    read("autoDownloadServerReplay", autoDownloadServerReplay);
    read("enableDiscordRichPresence", enableDiscordRichPresence);
    read("openedReplays", openedReplays);
    read("alliedColor", alliedColor);
    read("enemyColor", enemyColor);
    read("trailThickness", trailThickness);
}

void SavePreferences(const Preferences &prefs) {
    try {
        std::error_code ec;
        std::filesystem::create_directories(AppDataFolder(), ec);
        std::ofstream file(PreferencesFile());
        if (file) {
            file << prefs.ToJson().dump(4);
        } else {
            app_log::error("Cannot write " + PathToUtf8(PreferencesFile()));
        }
    } catch (const std::exception &e) {
        app_log::error(std::string("Error saving preferences: ") + e.what());
    }
}

void LoadPreferences(Preferences &prefs) {
    try {
        std::ifstream file(PreferencesFile());
        if (!file) {
            file.open(LEGACY_PREFERENCES_FILE);
        }
        if (!file) {
            return;
        }
        prefs.FromJson(nlohmann::json::parse(file));
    } catch (const std::exception &e) {
        app_log::error(std::string("Error loading preferences: ") + e.what());
    }
}
