#ifndef TERRAIN_H
#define TERRAIN_H

// Level heightmaps from assets/heightmaps (tools/extract_heightmaps.py).

#include <memory>
#include <string>
#include <vector>

namespace terrain {
    struct Heightmap {
        int width = 0;
        int height = 0;
        float originX = 0.f;    // world x of sample column 0
        float originZ = 0.f;    // world z of sample row 0
        float cellSize = 1.f;   // metres between samples
        std::vector<float> heights; // row-major, metres

        // Bilinear, clamped to the grid edges
        float Sample(float x, float z) const;
    };

    // Loaded once and cached; null if none was extracted.
    std::shared_ptr<const Heightmap> Load(const std::string &levelName);
}

#endif // TERRAIN_H
