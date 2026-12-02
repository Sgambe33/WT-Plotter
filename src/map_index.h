#ifndef MAP_INDEX_H
#define MAP_INDEX_H

// Recognises the live battle's map from its telemetry image and area, using assets/map_index.json
// (tools/build_map_index).

#include <optional>
#include <string>
#include <vector>

namespace map_index {
    // any corner order
    struct Area {
        float x0 = 0, z0 = 0, x1 = 0, z1 = 0;
    };

    struct ImageSignature {
        std::string phash;
        float meanColor[3] = {0, 0, 0};
    };

    struct Match {
        std::string image;      // map image name, e.g. "avg_alaska_town_tankmap"
        std::string level;
        int hashDistance = 0;   // bits differing from the live image
    };

    // Thread-safe; false if assets/map_index.json is missing or invalid.
    bool Load(const std::string &path = "");

    // Empty when nothing is close enough to be trusted.
    std::optional<Match> Identify(const ImageSignature &image, const std::optional<Area> &area);
}

#endif // MAP_INDEX_H
