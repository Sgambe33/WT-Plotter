// 3D playback view: terrain draped with the map image, drawn with ImGui triangles
// (projected on the CPU, painter-sorted).

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "i18n.h"
#include "app_state.h"
#include "gui_replay_common.h"
#include "terrain.h"

#include <SDL3/SDL.h>

using namespace gui_replay;
using replay_parser::Replay;

namespace {
constexpr float PI = 3.14159265f;

struct Vec3 {
    float x = 0, y = 0, z = 0;
};

Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 operator*(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float Dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 Cross(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
Vec3 Normalize(Vec3 a) {
    const float l = std::sqrt(Dot(a, a));
    return l > 0 ? a * (1.0f / l) : a;
}

struct Camera {
    Vec3 target;
    float yaw = 0.0f;           // 0 = looking north
    float pitch = 0.75f;        // radians above the horizon
    float distance = 3000.0f;
    float fov = 50.0f * PI / 180.0f;

    Vec3 eye, right, up, forward;
    ImVec2 center;
    float focal = 1.0f;

    void Update(ImVec2 viewPos, ImVec2 viewSize) {
        const Vec3 offset{std::sin(yaw) * std::cos(pitch), std::sin(pitch), -std::cos(yaw) * std::cos(pitch)};
        eye = target + offset * distance;
        forward = Normalize(target - eye);
        right = Normalize(Cross({0, 1, 0}, forward));
        up = Cross(forward, right);
        center = ImVec2(viewPos.x + viewSize.x * 0.5f, viewPos.y + viewSize.y * 0.5f);
        focal = viewSize.y * 0.5f / std::tan(fov * 0.5f);
    }

    bool Project(Vec3 p, ImVec2 &out, float &depth) const {
        const Vec3 d = p - eye;
        depth = Dot(d, forward);
        if (depth < 1.0f) {
            return false;
        }
        out = ImVec2(center.x + Dot(d, right) / depth * focal, center.y - Dot(d, up) / depth * focal);
        return true;
    }
};

// Terrain layers: the air map's over the whole level, the tank map's over the ground battle area.
// One step per layer keeps its chunks aligned (no cracks).
constexpr int MAX_GRID = 1024;      // cells per side at most
constexpr int CHUNK = 32;           // cells per chunk side (visibility is decided per chunk)
constexpr int QUAD_BUDGET = 60000;  // quads drawn per frame at most (both layers)

struct TerrainLayer {
    replay_parser::MapBounds bounds;
    std::shared_ptr<const terrain::Heightmap> heightmap;
    std::string imagePath;

    // (grid+1)^2 vertices, unexaggerated
    int grid = 0;
    float cellX = 0, cellZ = 0;
    std::vector<float> heights;
    std::vector<ImU32> shade;
    std::vector<ImVec2> uv;
    std::vector<float> chunkMin, chunkMax;

    std::vector<ImVec2> screen;
    std::vector<float> depth;
    std::vector<uint32_t> projectedFrame;
    std::vector<uint8_t> inFront;
    int step = 1;

    int Vertex(int i, int j) const { return j * (grid + 1) + i; }

    bool Contains(float x, float z) const {
        return x >= std::min(bounds.x0, bounds.x1) && x <= std::max(bounds.x0, bounds.x1) &&
               z >= std::min(bounds.z0, bounds.z1) && z <= std::max(bounds.z0, bounds.z1);
    }
};

struct ViewState {
    int replayId = -1;
    std::string key;
    float seaLevel = 0.0f;
    float exaggeration = 1.0f;
    std::vector<TerrainLayer> layers; // base, then detail if there is one
    uint32_t frame = 0;

    Camera camera;
    bool follow = false;

    // Track points as drawn; rebuilt when the replay, terrain or exaggeration changes
    const Replay *placedFor = nullptr;
    int placedReplayId = -1;
    std::string placedKey;
    float placedExaggeration = 0.0f;
    std::vector<std::vector<Vec3>> placed;
};
ViewState g_view;

// Exaggerate heights relative to sea level so the coast stays put
float Scaled(float y) { return g_view.seaLevel + (y - g_view.seaLevel) * g_view.exaggeration; }

float LayerGroundHeight(const TerrainLayer &layer, float x, float z) {
    if (!layer.heightmap) {
        return g_view.seaLevel;
    }
    return std::max(layer.heightmap->Sample(x, z), g_view.seaLevel); // water is flat
}

const TerrainLayer *LayerAt(float x, float z) {
    if (g_view.layers.empty()) {
        return nullptr;
    }
    if (g_view.layers.size() > 1 && g_view.layers[1].Contains(x, z)) {
        return &g_view.layers[1];
    }
    return &g_view.layers[0];
}

float GroundHeight(float x, float z) {
    const TerrainLayer *layer = LayerAt(x, z);
    return layer ? LayerGroundHeight(*layer, x, z) : g_view.seaLevel;
}

Vec3 VertexPosition(const TerrainLayer &layer, int k) {
    const int n = layer.grid + 1;
    return {layer.bounds.x0 + (k % n) * layer.cellX, Scaled(layer.heights[k]), layer.bounds.z0 + (k / n) * layer.cellZ};
}

// Power of two, 32..MAX_GRID; coarse when flat
int GridSize(const TerrainLayer &layer) {
    if (!layer.heightmap) {
        return CHUNK;
    }
    const auto &b = layer.bounds;
    const float side = std::max(std::fabs(b.x1 - b.x0), std::fabs(b.z1 - b.z0));
    const float wanted = side / std::max(layer.heightmap->cellSize, 0.1f);
    int grid = CHUNK;
    while (grid < MAX_GRID && grid < wanted) {
        grid *= 2;
    }
    return grid;
}

void BuildMesh(TerrainLayer &layer) {
    const auto &b = layer.bounds;
    const int grid = GridSize(layer), n = grid + 1;
    layer.grid = grid;
    layer.cellX = (b.x1 - b.x0) / grid;
    layer.cellZ = (b.z1 - b.z0) / grid;
    layer.heights.resize(static_cast<size_t>(n) * n);
    for (int j = 0; j < n; ++j) {
        for (int i = 0; i < n; ++i) {
            layer.heights[layer.Vertex(i, j)] = LayerGroundHeight(layer, b.x0 + i * layer.cellX, b.z0 + j * layer.cellZ);
        }
    }

    // Lambert shading from a north-west sun
    const Vec3 sun = Normalize({-0.5f, 0.8f, 0.4f});
    layer.shade.resize(layer.heights.size());
    for (int j = 0; j < n; ++j) {
        for (int i = 0; i < n; ++i) {
            const float dx = layer.heights[layer.Vertex(std::min(i + 1, grid), j)] - layer.heights[layer.Vertex(std::max(i - 1, 0), j)];
            const float dz = layer.heights[layer.Vertex(i, std::min(j + 1, grid))] - layer.heights[layer.Vertex(i, std::max(j - 1, 0))];
            const Vec3 normal = Normalize({-dx / (2 * layer.cellX), 1.0f, -dz / (2 * layer.cellZ)});
            const float light = 0.55f + 0.45f * std::max(0.0f, Dot(normal, sun));
            const auto c = static_cast<ImU8>(std::clamp(light, 0.0f, 1.0f) * 255);
            layer.shade[layer.Vertex(i, j)] = IM_COL32(c, c, c, 255);
        }
    }

    const int chunks = grid / CHUNK;
    layer.chunkMin.assign(static_cast<size_t>(chunks) * chunks, 1e9f);
    layer.chunkMax.assign(static_cast<size_t>(chunks) * chunks, -1e9f);
    for (int j = 0; j < n; ++j) {
        for (int i = 0; i < n; ++i) {
            const float h = layer.heights[layer.Vertex(i, j)];
            // a vertex on a chunk border belongs to the chunks on both sides
            for (int cj = std::max(0, (j - 1) / CHUNK); cj <= std::min(chunks - 1, j / CHUNK); ++cj) {
                for (int ci = std::max(0, (i - 1) / CHUNK); ci <= std::min(chunks - 1, i / CHUNK); ++ci) {
                    float &lo = layer.chunkMin[cj * chunks + ci], &hi = layer.chunkMax[cj * chunks + ci];
                    lo = std::min(lo, h);
                    hi = std::max(hi, h);
                }
            }
        }
    }
    layer.screen.resize(layer.heights.size());
    layer.depth.resize(layer.heights.size());
    layer.inFront.resize(layer.heights.size());
    layer.projectedFrame.assign(layer.heights.size(), 0);
    layer.uv.resize(layer.heights.size());
    for (int k = 0; k < static_cast<int>(layer.uv.size()); ++k) {
        layer.uv[k] = ImVec2(static_cast<float>(k % n) / grid, 1.0f - static_cast<float>(k / n) / grid);
    }
}

void ResetCamera() {
    if (g_view.layers.empty()) {
        return;
    }
    const auto &b = g_view.layers.back().bounds;
    const float cx = (b.x0 + b.x1) * 0.5f, cz = (b.z0 + b.z1) * 0.5f;
    g_view.camera.target = {cx, Scaled(GroundHeight(cx, cz)), cz};
    g_view.camera.distance = std::max(std::fabs(b.x1 - b.x0), std::fabs(b.z1 - b.z0)) * 0.85f;
    g_view.camera.yaw = 0.0f;
    g_view.camera.pitch = 0.75f;
}

// Levels whose heightmap was extracted under the name of the level that replaced them in the game files
constexpr std::pair<const char *, const char *> HEIGHTMAP_ALIASES[] = {
    {"arcade_phiphi_crater", "arcade_phiphi_crater_rocks"},
    {"avg_lazzaro_italy", "avg_lazzaro_italy_new_city"},
    {"avg_maginot", "avg_maginot_rework"},
};

// Air maps use the coarser land-mesh heightmap (<level>_lmesh), which covers the whole level;
// ground maps the finer one.
std::shared_ptr<const terrain::Heightmap> HeightmapFor(const std::string &level, bool tankMap) {
    std::string name = level;
    for (const auto &[from, to]: HEIGHTMAP_ALIASES) {
        if (level == from) {
            name = to;
            break;
        }
    }
    const std::string first = tankMap ? name : name + "_lmesh", second = tankMap ? name + "_lmesh" : name;
    if (auto heightmap = terrain::Load(first)) {
        return heightmap;
    }
    return terrain::Load(second);
}

void Prepare(const Replay &r, int replayId, const PlaybackMaps &maps) {
    const std::string level = replay_parser::LevelName(r);
    const std::string key = level + "|" + maps.base.path + "|" + (maps.hasDetail ? maps.detail.path : "");
    if (g_view.replayId == replayId && g_view.key == key) {
        return;
    }
    g_view.replayId = replayId;
    g_view.key = key;
    g_view.seaLevel = r.seaLevel;
    g_view.layers.clear();
    const auto addLayer = [&](const MapImage &image) {
        TerrainLayer &layer = g_view.layers.emplace_back();
        layer.bounds = image.bounds;
        layer.heightmap = HeightmapFor(level, image.tankMap);
        layer.imagePath = image.path;
        BuildMesh(layer);
    };
    addLayer(maps.base);
    if (maps.hasDetail) {
        addLayer(maps.detail);
    }
    ResetCamera();
}

void HandleInput(ImVec2 size) {
    ImGuiIO &io = ImGui::GetIO();
    Camera &cam = g_view.camera;
    if (!ImGui::IsItemHovered() && !ImGui::IsItemActive()) {
        return;
    }
    if (io.MouseWheel != 0.0f) {
        cam.distance = std::clamp(cam.distance * std::pow(0.85f, io.MouseWheel), 50.0f, 200000.0f);
    }
    if (ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
        cam.yaw += io.MouseDelta.x * 0.008f;
        cam.pitch = std::clamp(cam.pitch + io.MouseDelta.y * 0.006f, 0.08f, 1.55f);
    }
    if (ImGui::IsMouseDragging(ImGuiMouseButton_Right) || ImGui::IsMouseDragging(ImGuiMouseButton_Middle)) {
        const float metresPerPixel = cam.distance / (size.y * 0.5f / std::tan(cam.fov * 0.5f));
        const Vec3 groundRight = Normalize({cam.right.x, 0, cam.right.z});
        const Vec3 groundForward = Normalize({cam.forward.x, 0, cam.forward.z});
        cam.target = cam.target - groundRight * (io.MouseDelta.x * metresPerPixel) +
                     groundForward * (io.MouseDelta.y * metresPerPixel / std::max(std::sin(cam.pitch), 0.3f));
        cam.target.y = Scaled(GroundHeight(cam.target.x, cam.target.z));
        g_view.follow = false;
    }
}

void CellRect(const TerrainLayer &layer, int i, int j, int count, float &x0, float &z0, float &x1, float &z1) {
    x0 = layer.bounds.x0 + i * layer.cellX;
    x1 = x0 + count * layer.cellX;
    z0 = layer.bounds.z0 + j * layer.cellZ;
    z1 = z0 + count * layer.cellZ;
}

bool UnderDetail(int layerIndex, int i, int j, int count) {
    if (layerIndex != 0 || g_view.layers.size() < 2) {
        return false;
    }
    float x0, z0, x1, z1;
    CellRect(g_view.layers[0], i, j, count, x0, z0, x1, z1);
    const TerrainLayer &detail = g_view.layers[1];
    return detail.Contains(x0, z0) && detail.Contains(x1, z1);
}

bool ChunkVisible(const TerrainLayer &layer, int ci, int cj, ImVec2 viewMin, ImVec2 viewMax) {
    const Camera &cam = g_view.camera;
    const int chunks = layer.grid / CHUNK;
    float x0, z0, x1, z1;
    CellRect(layer, ci * CHUNK, cj * CHUNK, CHUNK, x0, z0, x1, z1);
    const float y0 = Scaled(layer.chunkMin[cj * chunks + ci]), y1 = Scaled(layer.chunkMax[cj * chunks + ci]);
    ImVec2 lo(1e9f, 1e9f), hi(-1e9f, -1e9f);
    int inFront = 0;
    for (float x: {x0, x1}) {
        for (float y: {y0, y1}) {
            for (float z: {z0, z1}) {
                ImVec2 s;
                float depth;
                if (!cam.Project({x, y, z}, s, depth)) {
                    continue;
                }
                ++inFront;
                lo = ImVec2(std::min(lo.x, s.x), std::min(lo.y, s.y));
                hi = ImVec2(std::max(hi.x, s.x), std::max(hi.y, s.y));
            }
        }
    }
    if (inFront == 0) {
        return false;
    }
    if (inFront < 8) {
        return true; // straddles the camera plane: can't bound it on screen, keep it
    }
    return hi.x >= viewMin.x && lo.x <= viewMax.x && hi.y >= viewMin.y && lo.y <= viewMax.y;
}

std::vector<int> VisibleChunks(int layerIndex, ImVec2 viewMin, ImVec2 viewMax) {
    const TerrainLayer &layer = g_view.layers[layerIndex];
    const int chunks = layer.grid / CHUNK;
    std::vector<int> visible;
    for (int cj = 0; cj < chunks; ++cj) {
        for (int ci = 0; ci < chunks; ++ci) {
            if (!UnderDetail(layerIndex, ci * CHUNK, cj * CHUNK, CHUNK) && ChunkVisible(layer, ci, cj, viewMin, viewMax)) {
                visible.push_back(cj * chunks + ci);
            }
        }
    }
    return visible;
}

void FarToNear(int first, int step, float camera, std::vector<int> &out) {
    out.clear();
    for (int k = first; k < first + CHUNK; k += step) {
        out.push_back(k);
    }
    std::sort(out.begin(), out.end(), [camera, step](int a, int b) {
        return std::fabs(a + step * 0.5f - camera) > std::fabs(b + step * 0.5f - camera);
    });
}

// Terrain is a height field: chunks and rows far to near draw in order without sorting quads.
void DrawLayer(ImDrawList *dl, int layerIndex, std::vector<int> visibleChunks, long long budget, SDL_Texture *texture) {
    TerrainLayer &layer = g_view.layers[layerIndex];
    if (visibleChunks.empty() || !texture) {
        return;
    }
    const Camera &cam = g_view.camera;
    const int chunks = layer.grid / CHUNK;
    int step = 1;
    while (step < CHUNK && static_cast<long long>(visibleChunks.size()) * (CHUNK / step) * (CHUNK / step) > budget) {
        step *= 2;
    }
    layer.step = step;

    const float camI = (cam.eye.x - layer.bounds.x0) / layer.cellX, camJ = (cam.eye.z - layer.bounds.z0) / layer.cellZ;
    const auto chunkDistance = [&](int chunk) {
        const float ci = (chunk % chunks + 0.5f) * CHUNK - camI, cj = (chunk / chunks + 0.5f) * CHUNK - camJ;
        return ci * ci * layer.cellX * layer.cellX + cj * cj * layer.cellZ * layer.cellZ;
    };
    std::sort(visibleChunks.begin(), visibleChunks.end(),
              [&](int a, int b) { return chunkDistance(a) > chunkDistance(b); });

    const auto project = [&](int k) {
        if (layer.projectedFrame[k] != g_view.frame) {
            layer.projectedFrame[k] = g_view.frame;
            layer.inFront[k] = cam.Project(VertexPosition(layer, k), layer.screen[k], layer.depth[k]);
        }
        return layer.inFront[k] != 0;
    };

    dl->PushTexture(ImTextureRef((ImTextureID) (intptr_t) texture));
    // 16-bit indices: reserve in batches below 64k vertices
    constexpr int BATCH = 8192;
    int reserved = 0;
    std::vector<int> rows, columns;
    for (const int chunk: visibleChunks) {
        const int ci = chunk % chunks, cj = chunk / chunks;
        FarToNear(cj * CHUNK, step, camJ, rows);
        FarToNear(ci * CHUNK, step, camI, columns);
        for (const int j: rows) {
            for (const int i: columns) {
                if (UnderDetail(layerIndex, i, j, step)) {
                    continue;
                }
                const int a = layer.Vertex(i, j), b = layer.Vertex(i + step, j);
                const int c = layer.Vertex(i + step, j + step), d = layer.Vertex(i, j + step);
                if (!project(a) || !project(b) || !project(c) || !project(d)) {
                    continue;
                }
                if (reserved == 0) {
                    dl->PrimReserve(BATCH * 6, BATCH * 4);
                    reserved = BATCH;
                }
                --reserved;
                const auto base = static_cast<ImDrawIdx>(dl->_VtxCurrentIdx);
                for (const int k: {a, b, c, d}) {
                    dl->PrimWriteVtx(layer.screen[k], layer.uv[k], layer.shade[k]);
                }
                dl->PrimWriteIdx(base);
                dl->PrimWriteIdx(base + 1);
                dl->PrimWriteIdx(base + 2);
                dl->PrimWriteIdx(base);
                dl->PrimWriteIdx(base + 2);
                dl->PrimWriteIdx(base + 3);
            }
        }
    }
    if (reserved > 0) {
        dl->PrimUnreserve(reserved * 6, reserved * 4);
    }
    dl->PopTexture();
}

// Adapts the quad budget to the frame time (~30 FPS)
long long TerrainBudget() {
    static double budget = 30000.0;
    const float frameSeconds = ImGui::GetIO().DeltaTime;
    if (frameSeconds > 1.0f / 32.0f) {
        budget *= 0.8;
    } else if (frameSeconds < 1.0f / 50.0f) {
        budget *= 1.05;
    }
    budget = std::clamp(budget, 4000.0, static_cast<double>(QUAD_BUDGET));
    return static_cast<long long>(budget);
}

// The detail layer gets the budget first, up to half
void DrawTerrain(ImDrawList *dl, ImVec2 viewMin, ImVec2 viewMax) {
    ++g_view.frame;
    const long long budget = TerrainBudget();
    const int layerCount = static_cast<int>(g_view.layers.size());
    std::vector<std::vector<int>> visible(layerCount);
    long long fullDetail[2] = {0, 0};
    for (int l = 0; l < layerCount; ++l) {
        visible[l] = VisibleChunks(l, viewMin, viewMax);
        fullDetail[l] = static_cast<long long>(visible[l].size()) * CHUNK * CHUNK;
    }
    long long share[2] = {budget, 0};
    if (layerCount > 1) {
        const long long detail = std::min(fullDetail[1], std::max(budget / 2, budget - fullDetail[0]));
        share[1] = std::max(detail, 1000LL);
        share[0] = std::max(budget - detail, 1000LL);
    }
    for (int l = 0; l < layerCount; ++l) {
        DrawLayer(dl, l, visible[l], share[l], MapTexture(g_view.layers[l].imagePath));
    }
}

float MeshHeight(float x, float z) {
    const TerrainLayer *layer = LayerAt(x, z);
    if (!layer || layer->grid == 0) {
        return Scaled(g_view.seaLevel);
    }
    const auto &b = layer->bounds;
    const int grid = layer->grid;
    const float gx = std::clamp((x - b.x0) / (b.x1 - b.x0) * grid, 0.0f, grid - 0.001f);
    const float gz = std::clamp((z - b.z0) / (b.z1 - b.z0) * grid, 0.0f, grid - 0.001f);
    const int i = static_cast<int>(gx), j = static_cast<int>(gz);
    const float fx = gx - i, fz = gz - j;
    const auto h = [layer](int col, int row) { return layer->heights[layer->Vertex(col, row)]; };
    return Scaled(h(i, j) * (1 - fx) * (1 - fz) + h(i + 1, j) * fx * (1 - fz) + h(i, j + 1) * (1 - fx) * fz +
                  h(i + 1, j + 1) * fx * fz);
}

// Ground units never below the drawn mesh
Vec3 Place(bool aircraft, float x, float z, float y) {
    if (aircraft) {
        return {x, Scaled(y), z};
    }
    return {x, std::max(Scaled(y), MeshHeight(x, z)) + 1.5f * g_view.exaggeration, z};
}

Vec3 OnGround(float x, float z, float lift) { return {x, MeshHeight(x, z) + lift, z}; }

const std::vector<std::vector<Vec3>> &PlacedTracks(const Replay &r) {
    if (g_view.placedFor == &r && g_view.placedReplayId == g_view.replayId && g_view.placedKey == g_view.key &&
        g_view.placedExaggeration == g_view.exaggeration && g_view.placed.size() == r.tracks.size()) {
        return g_view.placed;
    }
    g_view.placedFor = &r;
    g_view.placedReplayId = g_view.replayId;
    g_view.placedKey = g_view.key;
    g_view.placedExaggeration = g_view.exaggeration;
    g_view.placed.assign(r.tracks.size(), {});
    for (size_t t = 0; t < r.tracks.size(); ++t) {
        const auto &track = r.tracks[t];
        auto &points = g_view.placed[t];
        points.reserve(track.points.size());
        for (const auto &p: track.points) {
            points.push_back(Place(track.aircraft, p.x, p.z, p.y));
        }
    }
    return g_view.placed;
}

bool AnyHeightmap() {
    return std::any_of(g_view.layers.begin(), g_view.layers.end(), [](const TerrainLayer &l) { return l.heightmap != nullptr; });
}

} // namespace

namespace gui_replay {
void DrawPlayback3D(const Replay &r, int replayId, const PlaybackMaps &maps, uint32_t now, const PlaybackOptions &opt) {
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const ImVec2 size = ImGui::GetContentRegionAvail();
    if (size.x < 50 || size.y < 50) {
        return;
    }
    if (!maps.base.bounds.valid || !MapTexture(maps.base.path)) {
        ImGui::TextDisabled(tr("No map image with coordinates for this level."));
        return;
    }

    g_view.exaggeration = opt.exaggeration;
    Prepare(r, replayId, maps);

    ImGui::InvisibleButton("##view3d", size, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight |
                                                 ImGuiButtonFlags_MouseButtonMiddle);
    const bool hovered = ImGui::IsItemHovered();
    HandleInput(size);
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        ResetCamera();
    }

    Camera &cam = g_view.camera;
    if (opt.followPid >= 0) {
        for (const auto &t: r.tracks) {
            float x, z, y;
            if (t.pid == opt.followPid && TrackPositionAt(t, now, x, z, y)) {
                const Vec3 p = Place(t.aircraft, x, z, y);
                cam.target = cam.target + (p - cam.target) * 0.15f;
                break;
            }
        }
    }
    cam.Update(pos, size);

    ImDrawList *dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(pos, ImVec2(pos.x + size.x, pos.y + size.y), true);
    dl->AddRectFilled(pos, ImVec2(pos.x + size.x, pos.y + size.y), IM_COL32(28, 33, 40, 255));
    DrawTerrain(dl, pos, ImVec2(pos.x + size.x, pos.y + size.y));

    ImVec2 s;
    float depth;

    for (const auto &airfield: r.airfields) {
        const ImU32 outline = WithAlpha(TeamSideColor(r, airfield.team), 0.9f);
        for (int runway = 0; runway < airfield.runways; ++runway) {
            ImVec2 corners[4], screen[4];
            RunwayCorners(airfield, runway, corners);
            bool visible = true;
            for (int i = 0; i < 4 && visible; ++i) {
                visible = cam.Project(OnGround(corners[i].x, corners[i].y, 2.0f), screen[i], depth);
            }
            if (!visible) {
                continue;
            }
            dl->AddQuadFilled(screen[0], screen[1], screen[2], screen[3], IM_COL32(60, 60, 60, 220));
            dl->AddQuad(screen[0], screen[1], screen[2], screen[3], outline, 1.5f);
        }
    }

    if (opt.zones) {
        const auto ringPoints = [&](const replay_parser::CaptureZone &zone, float radius, float fraction,
                                    std::vector<ImVec2> &out) {
            out.clear();
            const int steps = std::max(2, static_cast<int>(48 * fraction));
            for (int k = 0; k <= steps; ++k) {
                // clockwise from north, like a capture bar
                const float a = k / float(steps) * fraction * 2 * PI;
                const float x = zone.x + std::sin(a) * radius, z = zone.z + std::cos(a) * radius;
                if (!cam.Project(OnGround(x, z, 1.0f), s, depth)) {
                    return false;
                }
                out.push_back(s);
            }
            return true;
        };
        std::vector<ImVec2> ring;
        for (const auto &zone: r.zones) {
            const int holder = zone.HolderAt(now);
            const int progress = zone.ProgressAt(now);
            if (!ringPoints(zone, zone.radius, 1.0f, ring)) {
                continue;
            }
            dl->AddConvexPolyFilled(ring.data(), static_cast<int>(ring.size()) - 1,
                                    WithAlpha(TeamSideColor(r, holder), holder ? 0.35f : 0.12f));
            dl->AddPolyline(ring.data(), static_cast<int>(ring.size()), WithAlpha(TeamSideColor(r, holder), 0.9f),
                            ImDrawFlags_Closed, 2.0f);
            const int side = progress < 0 ? 1 : progress > 0 ? 2 : 0;
            if (side != 0 && side != holder && ringPoints(zone, zone.radius * 1.2f, std::abs(progress) / 100.0f, ring)) {
                dl->AddPolyline(ring.data(), static_cast<int>(ring.size()), WithAlpha(TeamSideColor(r, side), 1.0f),
                                ImDrawFlags_None, 3.0f);
            }
            if (cam.Project(OnGround(zone.x, zone.z, 15.0f * g_view.exaggeration), s, depth)) {
                dl->AddText(ImVec2(s.x - 4, s.y - 7), IM_COL32(255, 255, 255, 255), zone.label.c_str());
            }
        }
    }

    const auto &placed = PlacedTracks(r);
    std::vector<ImVec2> line;
    for (size_t ti = 0; ti < r.tracks.size(); ++ti) {
        const auto &t = r.tracks[ti];
        if ((t.aircraft && !opt.aircraft) || opt.trailSeconds == 0 || t.spawnMs > now) {
            continue;
        }
        const uint32_t from = opt.trailSeconds < 0 ? 0 : (now > uint32_t(opt.trailSeconds) * 1000 ? now - opt.trailSeconds * 1000 : 0);
        const ImU32 color = WithAlpha(UnitColor(r, t.pid), t.aircraft ? 0.45f : 0.75f);
        line.clear();
        const auto flush = [&] {
            if (line.size() >= 2) {
                dl->AddPolyline(line.data(), static_cast<int>(line.size()), color, ImDrawFlags_None, TrailThickness(t.aircraft) * 1.1f);
            }
            line.clear();
        };
        for (size_t pi = FirstPointAt(t, from); pi < t.points.size() && t.points[pi].timeMs <= now; ++pi) {
            if (cam.Project(placed[ti][pi], s, depth)) {
                AppendTrailPoint(line, s);
            } else {
                flush();
            }
        }
        float x, z, y;
        if (TrackPositionAt(t, now, x, z, y) && cam.Project(Place(t.aircraft, x, z, y), s, depth)) {
            line.push_back(s);
        }
        flush();
    }

    if (opt.kills) {
        for (const auto &k: r.kills) {
            if (!k.hasPosition || k.timeMs > now) {
                continue;
            }
            if (!cam.Project(OnGround(k.x, k.z, 2.0f), s, depth)) {
                continue;
            }
            const bool recent = now - k.timeMs < 10000;
            const float sz = recent ? 6.0f : 3.5f;
            const ImU32 c = WithAlpha((k.victimPid == r.recorderPid ? UnitColor(r, k.victimPid) : KillSideColor(r, k, false)), recent ? 1.0f : 0.7f);
            dl->AddLine(ImVec2(s.x - sz, s.y - sz), ImVec2(s.x + sz, s.y + sz), c, recent ? 2.5f : 1.5f);
            dl->AddLine(ImVec2(s.x - sz, s.y + sz), ImVec2(s.x + sz, s.y - sz), c, recent ? 2.5f : 1.5f);
        }
    }

    // Ordnance: stores stop where they reach the drawn ground (rebuilt arcs can run on below it)
    const replay_parser::Store *hoveredStore = nullptr;
    float hoveredStoreDist = 10.0f, hoveredStoreAltitude = 0.0f;
    for (const auto &st: r.stores) {
        if (!opt.ordnance.Shows(st.kind) || now < st.launchMs || now > st.endMs + STORE_IMPACT_MS) {
            continue;
        }
        const ImU32 color = WithAlpha(StoreColor(r, st), 1.0f);
        const auto place = [](const replay_parser::TrackPoint &p, bool &underground) {
            const float ground = MeshHeight(p.x, p.z);
            underground = Scaled(p.y) < ground - 1.0f;
            return Vec3{p.x, std::max(Scaled(p.y), ground), p.z};
        };
        std::vector<ImVec2> trail;
        Vec3 last{};
        bool any = false, landed = false;
        const uint32_t from = now > st.launchMs + STORE_TRAIL_MS ? now - STORE_TRAIL_MS : st.launchMs;
        for (const auto &p: st.points) {
            if (p.timeMs > std::min(now, st.endMs)) {
                break;
            }
            bool underground = false;
            const Vec3 v = place(p, underground);
            if (underground) {
                landed = true;
                last = v;
                any = true;
                break;
            }
            last = v;
            any = true;
            if (p.timeMs >= from && cam.Project(v, s, depth)) {
                AppendTrailPoint(trail, s);
            }
        }
        if (!any) {
            continue;
        }
        float x, z, y;
        const bool flying = !landed && now <= st.endMs && StorePositionAt(st, now, x, z, y);
        if (flying) {
            bool underground = false;
            last = place({now, x, z, y}, underground);
        }
        if (!cam.Project(last, s, depth)) {
            continue;
        }
        if (flying) {
            trail.push_back(s);
            if (trail.size() >= 2) {
                dl->AddPolyline(trail.data(), static_cast<int>(trail.size()), WithAlpha(StoreColor(r, st), 0.6f),
                                ImDrawFlags_None, 1.0f);
            }
            // heading: from a moment before to a moment after, on screen
            float ax, az, ay, bx, bz, by;
            StorePositionAt(st, now > st.launchMs + 150 ? now - 150 : st.launchMs, ax, az, ay);
            StorePositionAt(st, std::min(now + 150, st.endMs), bx, bz, by);
            bool ignored = false;
            ImVec2 sa, sb;
            float da, db;
            if (cam.Project(place({now, ax, az, ay}, ignored), sa, da) && cam.Project(place({now, bx, bz, by}, ignored), sb, db)) {
                DrawStoreGlyph(dl, st.kind, ImVec2(s.x - (sb.x - sa.x), s.y - (sb.y - sa.y)), s, color);
            } else {
                DrawGlyph(dl, s, StoreGlyph(st.kind), color, 1.0f);
            }
            if (hovered) {
                const ImVec2 m = ImGui::GetIO().MousePos;
                const float d = std::hypot(m.x - s.x, m.y - s.y);
                if (d < hoveredStoreDist) {
                    hoveredStoreDist = d;
                    hoveredStore = &st;
                    hoveredStoreAltitude = y;
                }
            }
        } else {
            const uint32_t end = landed ? now : st.endMs;
            const float f = std::clamp(float(now - std::min(now, end)) / float(STORE_IMPACT_MS), 0.0f, 1.0f);
            dl->AddCircleFilled(s, 4.0f + 10.0f * f, IM_COL32(255, 150, 40, int(200 * (1.0f - f))));
        }
    }

    struct Marker {
        const replay_parser::Track *track;
        ImVec2 screen, ground;
        float depth;
        bool hasGround;
    };
    std::vector<Marker> markers;
    for (const auto &t: r.tracks) {
        if (t.aircraft && !opt.aircraft) {
            continue;
        }
        float x, z, y;
        if (!TrackPositionAt(t, now, x, z, y)) {
            continue;
        }
        Marker m{&t, {}, {}, 0, false};
        if (!cam.Project(Place(t.aircraft, x, z, y), m.screen, m.depth)) {
            continue;
        }
        float groundDepth;
        if (t.aircraft) {
            m.hasGround = cam.Project(OnGround(x, z, 0.0f), m.ground, groundDepth);
        }
        markers.push_back(m);
    }
    std::sort(markers.begin(), markers.end(), [](const Marker &a, const Marker &b) { return a.depth > b.depth; });

    const replay_parser::Track *hoveredTrack = nullptr;
    float hoveredDist = 10.0f;
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    for (const auto &m: markers) {
        const ImVec2 c = m.screen;
        if (m.track->aircraft && m.hasGround) {
            dl->AddLine(c, m.ground, WithAlpha(UnitColor(r, m.track->pid), 0.35f), 1.0f);
        }
        DrawUnitMarker(dl, c, *m.track, WithAlpha(UnitColor(r, m.track->pid), 1.0f), m.track->pid == r.recorderPid);
        if (opt.names) {
            if (const auto *p = r.findPlayer(m.track->pid)) {
                dl->AddText(ImVec2(c.x + 7, c.y - 7), WithAlpha(UnitColor(r, m.track->pid), 0.9f), p->name.c_str());
            }
        }
        if (hovered) {
            const float d = std::hypot(mouse.x - c.x, mouse.y - c.y);
            if (d < hoveredDist) {
                hoveredDist = d;
                hoveredTrack = m.track;
            }
        }
    }

    {
        const ImVec2 base(pos.x + size.x - 40, pos.y + 40);
        const ImVec2 north(base.x - std::sin(cam.yaw) * 22, base.y - std::cos(cam.yaw) * 22);
        dl->AddCircleFilled(base, 26, IM_COL32(0, 0, 0, 120));
        dl->AddLine(base, north, IM_COL32(230, 80, 80, 255), 2.5f);
        dl->AddText(ImVec2(north.x - 4, north.y - 7), IM_COL32(255, 255, 255, 255), "N");
        char fps[32];
        std::snprintf(fps, sizeof(fps), "%.0f FPS", ImGui::GetIO().Framerate);
        dl->AddText(ImVec2(base.x - ImGui::CalcTextSize(fps).x * 0.5f, base.y + 30), IM_COL32(200, 200, 200, 160), fps);
        dl->AddText(ImVec2(pos.x + 8, pos.y + size.y - 20), IM_COL32(200, 200, 200, 160),
                    AnyHeightmap() ? tr("Left drag: rotate  Right drag: pan  Wheel: zoom  Double-click: reset")
                                     : tr("No heightmap extracted for this level: terrain is flat"));
    }
    DrawTicketOverlay(dl, r, now, pos, ImVec2(pos.x + size.x, pos.y + size.y));
    dl->PopClipRect();

    if (hoveredStore && (!hoveredTrack || hoveredStoreDist < hoveredDist)) {
        StoreTooltip(r, *hoveredStore, std::max(0.0f, hoveredStoreAltitude));
    } else if (hoveredTrack) {
        const auto *p = r.findPlayer(hoveredTrack->pid);
        float x, z, y;
        TrackPositionAt(*hoveredTrack, now, x, z, y);
        if (hoveredTrack->aircraft) {
            ImGui::SetTooltip(tr("%s\n%s\n%.0f m ASL"), p ? p->name.c_str() : "?",
                              replay_parser::VehicleName(hoveredTrack->vehicle).c_str(), y);
        } else {
            ImGui::SetTooltip("%s\n%s", p ? p->name.c_str() : "?", replay_parser::VehicleName(hoveredTrack->vehicle).c_str());
        }
    }
}

bool HasHeightmap(const replay_parser::Replay &r) {
    PlaybackMaps maps;
    if (!FindPlaybackMaps(r, maps)) {
        return false;
    }
    const std::string level = replay_parser::LevelName(r);
    return HeightmapFor(level, maps.base.tankMap) || (maps.hasDetail && HeightmapFor(level, true));
}
} // namespace gui_replay
