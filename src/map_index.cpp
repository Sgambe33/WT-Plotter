#include "map_index.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <mutex>

#include <nlohmann/json.hpp>

#include "app_paths.h"
#include "logger.h"

namespace map_index {
    namespace {
        constexpr int MAX_HASH_DISTANCE = 20; // of 64 bits
        constexpr int COLOR_TIE_BITS = 6; // ties within this many bits are broken by colour
        constexpr float AREA_TOLERANCE_M = 1.0f;

        struct Entry {
            std::string image, level;
            bool hasArea = false;
            float minX = 0, maxX = 0, minZ = 0, maxZ = 0;
            uint64_t hash = 0;
            float color[3] = {0, 0, 0};
        };

        std::once_flag g_loadOnce;
        bool g_loaded = false;
        std::vector<Entry> g_entries;

        uint64_t ParseHash(const std::string &hex) {
            try {
                return hex.size() == 16 ? std::stoull(hex, nullptr, 16) : 0;
            } catch (...) {
                return 0;
            }
        }

        int BitDistance(uint64_t a, uint64_t b) { return __builtin_popcountll(a ^ b); }

        float ColorDistance(const float a[3], const float b[3]) {
            return std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
        }

        bool Near(float a, float b) { return std::fabs(a - b) <= AREA_TOLERANCE_M; }

        // The live map's z axis may run the other way, so a mirrored z range matches too
        bool CoversArea(const Entry &e, const Area &area) {
            if (!e.hasArea) {
                return false;
            }
            const float minX = std::min(area.x0, area.x1), maxX = std::max(area.x0, area.x1);
            const float minZ = std::min(area.z0, area.z1), maxZ = std::max(area.z0, area.z1);
            if (!Near(minX, e.minX) || !Near(maxX, e.maxX)) {
                return false;
            }
            return (Near(minZ, e.minZ) && Near(maxZ, e.maxZ)) || (Near(-maxZ, e.minZ) && Near(-minZ, e.maxZ));
        }

        void LoadFile(const std::filesystem::path &path) {
            std::ifstream in(path);
            if (!in) {
                app_log::warn("Map index " + PathToUtf8(path) + " not found: maps in live battles won't be recognised");
                return;
            }
            try {
                const auto json = nlohmann::json::parse(in);
                for (const auto &m: json.at("maps")) {
                    Entry e;
                    e.image = m.value("image", "");
                    e.level = m.value("level", "");
                    e.hash = ParseHash(m.value("phash", ""));
                    if (const auto b = m.find("bounds"); b != m.end() && b->is_array() && b->size() == 4) {
                        const float x0 = (*b)[0], z0 = (*b)[1], x1 = (*b)[2], z1 = (*b)[3];
                        e.hasArea = true;
                        e.minX = std::min(x0, x1), e.maxX = std::max(x0, x1);
                        e.minZ = std::min(z0, z1), e.maxZ = std::max(z0, z1);
                    }
                    if (const auto c = m.find("color"); c != m.end() && c->is_array() && c->size() == 3) {
                        for (int i = 0; i < 3; ++i) {
                            e.color[i] = (*c)[i];
                        }
                    }
                    if (!e.image.empty() && e.hash != 0) {
                        g_entries.push_back(std::move(e));
                    }
                }
                g_loaded = !g_entries.empty();
                app_log::info("Map index: " + std::to_string(g_entries.size()) + " maps");
            } catch (const std::exception &ex) {
                app_log::error("Map index " + PathToUtf8(path) + " is invalid: " + ex.what());
                g_entries.clear();
            }
        }
    } // namespace

    bool Load(const std::string &path) {
        std::call_once(g_loadOnce, LoadFile, path.empty() ? AssetPath("map_index.json") : PathFromUtf8(path));
        return g_loaded;
    }

    std::optional<Match> Identify(const ImageSignature &image, const std::optional<Area> &area) {
        if (!Load()) {
            return std::nullopt;
        }
        const uint64_t liveHash = ParseHash(image.phash);
        if (liveHash == 0) {
            return std::nullopt;
        }

        // No map covers the area: the index is out of date, try them all
        std::vector<const Entry *> candidates;
        if (area) {
            for (const auto &e: g_entries) {
                if (CoversArea(e, *area)) {
                    candidates.push_back(&e);
                }
            }
        }
        if (candidates.empty()) {
            for (const auto &e: g_entries) {
                candidates.push_back(&e);
            }
        }

        int bestDistance = 65;
        for (const Entry *e: candidates) {
            bestDistance = std::min(bestDistance, BitDistance(liveHash, e->hash));
        }
        if (bestDistance > MAX_HASH_DISTANCE) {
            return std::nullopt;
        }

        // Near-identical layouts (seasons): the closest colour wins
        const Entry *best = nullptr;
        float bestColor = 1e9f;
        for (const Entry *e: candidates) {
            const int distance = BitDistance(liveHash, e->hash);
            if (distance > bestDistance + COLOR_TIE_BITS) {
                continue;
            }
            const float color = ColorDistance(image.meanColor, e->color);
            if (!best || color < bestColor) {
                best = e;
                bestColor = color;
            }
        }
        return Match{best->image, best->level, BitDistance(liveHash, best->hash)};
    }
}
