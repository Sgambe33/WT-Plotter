#include "terrain.h"

#include <algorithm>
#include <fstream>
#include <mutex>
#include <unordered_map>

#include <nlohmann/json.hpp>

#include "app_paths.h"
#include "logger.h"
#include "stb_image.h" // implementation compiled in telemetry_thread.cpp

namespace terrain {
    namespace {
        std::mutex g_mutex;
        nlohmann::json g_index;
        bool g_indexLoaded = false;
        std::unordered_map<std::string, std::shared_ptr<const Heightmap>> g_cache; // null = not available

        const nlohmann::json *IndexEntry(const std::string &level) {
            if (!g_indexLoaded) {
                g_indexLoaded = true;
                try {
                    std::ifstream in(AssetPath("heightmaps/index.json"));
                    if (in) {
                        g_index = nlohmann::json::parse(in);
                    }
                } catch (const std::exception &e) {
                    app_log::error(std::string("Bad heightmap index: ") + e.what());
                }
            }
            if (!g_index.contains("levels")) {
                return nullptr;
            }
            const auto &levels = g_index["levels"];
            auto it = levels.find(level);
            return it == levels.end() ? nullptr : &*it;
        }

        std::shared_ptr<const Heightmap> LoadUncached(const std::string &level) {
            const nlohmann::json *entry = IndexEntry(level);
            if (!entry) {
                return nullptr;
            }
            int w = 0, h = 0, comp = 0;
            const std::string file = PathToUtf8(AssetPath("heightmaps/" + level + ".png"));
            stbi_us *pixels = stbi_load_16(file.c_str(), &w, &h, &comp, 1);
            if (!pixels) {
                app_log::error("Could not read heightmap " + file);
                return nullptr;
            }
            auto hm = std::make_shared<Heightmap>();
            hm->width = w;
            hm->height = h;
            hm->originX = entry->value("originX", 0.f);
            hm->originZ = entry->value("originZ", 0.f);
            hm->cellSize = entry->value("cellSize", 1.f);
            const float lo = entry->value("minHeight", 0.f);
            const float span = entry->value("maxHeight", 0.f) - lo;
            hm->heights.resize(static_cast<size_t>(w) * h);
            for (size_t i = 0; i < hm->heights.size(); ++i) {
                hm->heights[i] = lo + pixels[i] / 65535.0f * span;
            }
            stbi_image_free(pixels);
            return hm;
        }
    }

    float Heightmap::Sample(float x, float z) const {
        if (width < 2 || height < 2) {
            return 0.f;
        }
        const float cx = std::clamp((x - originX) / cellSize, 0.f, width - 1.001f);
        const float cz = std::clamp((z - originZ) / cellSize, 0.f, height - 1.001f);
        const int i = static_cast<int>(cx), j = static_cast<int>(cz);
        const float fx = cx - i, fz = cz - j;
        const float *row0 = &heights[static_cast<size_t>(j) * width];
        const float *row1 = row0 + width;
        return row0[i] * (1 - fx) * (1 - fz) + row0[i + 1] * fx * (1 - fz) + row1[i] * (1 - fx) * fz +
               row1[i + 1] * fx * fz;
    }

    std::shared_ptr<const Heightmap> Load(const std::string &levelName) {
        std::lock_guard lock(g_mutex);
        if (auto it = g_cache.find(levelName); it != g_cache.end()) {
            return it->second;
        }
        auto hm = LoadUncached(levelName);
        g_cache[levelName] = hm;
        return hm;
    }
}
