#ifndef PREFERENCES_H
#define PREFERENCES_H

#include <array>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

struct Preferences {
    std::string replayPath; // UTF-8
    std::string gamePath; // UTF-8; empty = parent of replayPath
    std::string language = "en";
    bool autoDownloadServerReplay = false; // for battles from the last 30 days
    bool enableDiscordRichPresence = true;
    std::vector<std::string> openedReplays;
    std::array<float, 4> alliedColor{0.0f, 0.0f, 1.0f, 1.0f}; // RGBA, the recorder's team
    std::array<float, 4> enemyColor{1.0f, 0.0f, 0.0f, 1.0f};
    float trailThickness = 1.8f; // px, ground units; aircraft trails are thinner

    [[nodiscard]] nlohmann::json ToJson() const;
    // Missing keys keep their current value.
    void FromJson(const nlohmann::json &j);
};

void SavePreferences(const Preferences &prefs);
// Also reads the file older versions wrote next to the executable.
void LoadPreferences(Preferences &prefs);

#endif // PREFERENCES_H
