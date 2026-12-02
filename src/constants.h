#ifndef CONSTANTS_H
#define CONSTANTS_H

#include "imgui.h"

namespace Constants {
    constexpr float TOOLBAR_HEIGHT = 35.0f;         // bottom toolbar of the Replays window
    constexpr float MAP_PREVIEW_WIDTH = 120.0f;     // map thumbnail in Details
    constexpr float MAP_PREVIEW_HEIGHT = 120.0f;

    constexpr ImVec4 COLOR_VICTORY = ImVec4(0.0f, 1.0f, 0.0f, 1.0f);
    constexpr ImVec4 COLOR_LEFT = ImVec4(1.0f, 1.0f, 0.0f, 1.0f); // left early; also warnings
    constexpr ImVec4 COLOR_ALLIES = ImVec4(0.0f, 0.0f, 1.0f, 1.0f);  // the recorder's team
    constexpr ImVec4 COLOR_AXIS = ImVec4(1.0f, 0.0f, 0.0f, 1.0f);    // the enemy team; also defeats and errors
}

#endif // CONSTANTS_H
