#include "telemetry_thread.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <optional>
#include <type_traits>
#include <vector>

#include <curl/curl.h>
#include <nlohmann/json.hpp>

#include "image_utils.h"
#include "logger.h"

#define STB_IMAGE_IMPLEMENTATION // the one translation unit that compiles stb_image
#define STBI_WINDOWS_UTF8 // file names are UTF-8
#include "stb_image.h"

using json = nlohmann::json;

namespace {
    constexpr const char *INDICATORS_URL = "http://127.0.0.1:8111/indicators";
    constexpr const char *STATE_URL = "http://127.0.0.1:8111/state";
    constexpr const char *MAP_INFO_URL = "http://127.0.0.1:8111/map_info.json";
    constexpr const char *MISSION_URL = "http://127.0.0.1:8111/mission.json";
    constexpr const char *MAP_IMAGE_URL = "http://127.0.0.1:8111/map.img";

    constexpr size_t MAX_QUEUED_UPDATES = 16;
    constexpr int MAX_MAP_IMAGE_ATTEMPTS = 5;
    constexpr int LOG_EVERY_N_FAILURES = 10;

    size_t AppendToString(void *data, size_t size, size_t count, void *out) {
        static_cast<std::string *>(out)->append(static_cast<char *>(data), size * count);
        return size * count;
    }

    size_t AppendToBytes(void *data, size_t size, size_t count, void *out) {
        auto *bytes = static_cast<uint8_t *>(data);
        static_cast<std::vector<uint8_t> *>(out)->insert(static_cast<std::vector<uint8_t> *>(out)->end(), bytes,
                                                         bytes + size * count);
        return size * count;
    }

    // true on a 2xx response with content
    template<typename Body>
    bool Fetch(CURL *curl, const char *url, Body &body) {
        body.clear();
        constexpr bool isText = std::is_same_v<Body, std::string>;
        const auto writer = isText ? &AppendToString : &AppendToBytes;
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writer);
        curl_easy_setopt(curl, CURLOPT_URL, url);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
        if (curl_easy_perform(curl) != CURLE_OK) {
            return false;
        }
        long status = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
        return status >= 200 && status < 300 && !body.empty();
    }

    json ParseJson(const std::string &body, const char *endpoint) {
        if (body.empty()) {
            return nullptr;
        }
        try {
            return json::parse(body);
        } catch (const std::exception &e) {
            app_log::error(std::string("telemetry: ") + endpoint + " JSON parse error: " + e.what());
            return nullptr;
        }
    }

    void ReadIndicators(const json &j, TelemetryUpdate &update) {
        if (!j.is_object()) {
            return;
        }
        update.unitName = j.value("type", "");
        update.currentCrew = j.value("crew_current", 0);
        update.totalCrew = j.value("crew_total", 0);
        if (update.speedKmh == 0) {
            update.speedKmh = static_cast<int>(std::abs(j.value("speed", 0.0f)));
        }
    }

    void ReadFlightState(const json &j, TelemetryUpdate &update) {
        if (!j.is_object()) {
            return;
        }
        update.altitudeM = j.value("H, m", 0);
        const int trueAirspeed = j.value("TAS, km/h", 0), indicatedAirspeed = j.value("IAS, km/h", 0);
        if (trueAirspeed > 0) {
            update.speedKmh = trueAirspeed;
        } else if (indicatedAirspeed > 0) {
            update.speedKmh = indicatedAirspeed;
        }
    }

    // map_info sends numbers as strings
    std::optional<float> NumberOf(const json &v) {
        if (v.is_number()) {
            return v.get<float>();
        }
        if (v.is_string()) {
            try {
                return std::stof(v.get<std::string>());
            } catch (...) {
            }
        }
        return std::nullopt;
    }

    // Present only while a battle map is loaded
    std::optional<map_index::Area> ReadMapArea(const json &j) {
        if (!j.is_object() || !j.contains("map_min") || !j.contains("map_max")) {
            return std::nullopt;
        }
        const json &lo = j["map_min"], &hi = j["map_max"];
        if (!lo.is_array() || !hi.is_array() || lo.size() < 2 || hi.size() < 2) {
            return std::nullopt;
        }
        const auto x0 = NumberOf(lo[0]), z0 = NumberOf(lo[1]), x1 = NumberOf(hi[0]), z1 = NumberOf(hi[1]);
        if (!x0 || !z0 || !x1 || !z1 || *x0 == *x1 || *z0 == *z1) {
            return std::nullopt;
        }
        return map_index::Area{*x0, *z0, *x1, *z1};
    }

    void ReadMission(const json &j, TelemetryUpdate &update) {
        if (!j.is_object()) {
            return;
        }
        if (const auto it = j.find("objectives"); it != j.end() && it->is_array()) {
            for (const auto &objective: *it) {
                if (objective.value("primary", false)) {
                    update.missionObjective = objective.value("text", "");
                    break;
                }
            }
        }
    }

    // Empty hash when it can't be decoded
    map_index::ImageSignature SignMapImage(const std::vector<uint8_t> &encoded) {
        map_index::ImageSignature signature;
        int width = 0, height = 0, channels = 0;
        unsigned char *pixels =
            stbi_load_from_memory(encoded.data(), static_cast<int>(encoded.size()), &width, &height, &channels, 0);
        if (!pixels) {
            app_log::warn(std::string("telemetry: could not decode map.img: ") + stbi_failure_reason());
            return signature;
        }
        signature.phash = ImageUtils::PerceptualHash(pixels, width, height, channels);
        ImageUtils::MeanColor(pixels, width, height, channels, signature.meanColor);
        stbi_image_free(pixels);
        return signature;
    }
} // namespace

void TelemetryManager::Start(std::chrono::milliseconds pollInterval, UpdateCallback onUpdate) {
    if (m_running.load()) {
        return;
    }
    m_onUpdate = std::move(onUpdate);
    m_interval = pollInterval;
    m_running.store(true);
    m_worker = std::thread(&TelemetryManager::WorkerLoop, this);
}

void TelemetryManager::Stop() {
    if (!m_running.load()) {
        return;
    }
    m_running.store(false);
    m_wakeUp.notify_all();
    if (m_worker.joinable()) {
        m_worker.join();
    }
}

bool TelemetryManager::TryPopUpdate(TelemetryUpdate &out) {
    std::lock_guard lock(m_mutex);
    if (m_queue.empty()) {
        return false;
    }
    out = std::move(m_queue.front());
    m_queue.pop_front();
    return true;
}

void TelemetryManager::Publish(const TelemetryUpdate &update) {
    {
        std::lock_guard lock(m_mutex);
        m_queue.push_back(update);
        if (m_queue.size() > MAX_QUEUED_UPDATES) {
            m_queue.pop_front();
        }
    }
    if (!m_onUpdate) {
        return;
    }
    try {
        m_onUpdate(update);
    } catch (const std::exception &e) {
        app_log::error(std::string("telemetry: update callback threw: ") + e.what());
    }
}

void TelemetryManager::WorkerLoop() {
    CURL *curl = curl_easy_init();
    if (!curl) {
        app_log::error("telemetry: curl_easy_init failed");
        return;
    }
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, 1500L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, 500L);
    map_index::Load();

    int failedPolls = 0;
    std::string indicatorsBody, stateBody, mapInfoBody, missionBody;
    std::vector<uint8_t> imageBytes;
    map_index::ImageSignature mapSignature;

    while (m_running.load()) {
        bool gameResponded = false;
        gameResponded |= Fetch(curl, INDICATORS_URL, indicatorsBody);
        gameResponded |= Fetch(curl, STATE_URL, stateBody);
        gameResponded |= Fetch(curl, MAP_INFO_URL, mapInfoBody);
        gameResponded |= Fetch(curl, MISSION_URL, missionBody);

        if (gameResponded) {
            failedPolls = 0;
            TelemetryUpdate update;
            ReadIndicators(ParseJson(indicatorsBody, "indicators"), update);
            ReadFlightState(ParseJson(stateBody, "state"), update);
            ReadMission(ParseJson(missionBody, "mission"), update);
            // Only a battle has a map: the hangar vehicle also reports indicators
            const std::optional<map_index::Area> mapArea = ReadMapArea(ParseJson(mapInfoBody, "map_info"));

            if (mapArea) {
                update.playerState = TelemetryUpdate::PlayerState::InMatch;
                if (m_lastPlayerState != TelemetryUpdate::PlayerState::InMatch) {
                    m_currentMap.clear();
                    m_mapImage.reset();
                    m_mapImageAttempts = 0;
                }
                // Fetched once per battle (retried while the map loads)
                if (!m_mapImage && m_mapImageAttempts < MAX_MAP_IMAGE_ATTEMPTS) {
                    ++m_mapImageAttempts;
                    if (Fetch(curl, MAP_IMAGE_URL, imageBytes)) {
                        m_mapImage = std::make_shared<const std::vector<uint8_t>>(imageBytes);
                        mapSignature = SignMapImage(imageBytes);
                    }
                }
                if (m_currentMap.empty() && m_mapImage && !mapSignature.phash.empty()) {
                    if (const auto match = map_index::Identify(mapSignature, mapArea)) {
                        m_currentMap = match->image;
                        app_log::info("telemetry: map recognised as " + match->image + " (" +
                                      std::to_string(match->hashDistance) + " bits from the index)");
                    } else if (m_mapImageAttempts == 1) {
                        app_log::warn("telemetry: map not recognised (area " + std::to_string(mapArea->x0) + ", " +
                                      std::to_string(mapArea->z0) + " to " + std::to_string(mapArea->x1) +
                                      ", " + std::to_string(mapArea->z1) + ")");
                        m_mapImageAttempts = MAX_MAP_IMAGE_ATTEMPTS;
                    }
                }
                update.mapName = m_currentMap;
            } else {
                update.playerState = TelemetryUpdate::PlayerState::InHangar;
            }
            m_lastPlayerState = update.playerState;
            Publish(update);
        } else {
            // Nothing on port 8111: the game isn't running
            if (m_lastPlayerState != TelemetryUpdate::PlayerState::Unknown) {
                m_lastPlayerState = TelemetryUpdate::PlayerState::Unknown;
                Publish(TelemetryUpdate{});
            }
            if (++failedPolls % LOG_EVERY_N_FAILURES == 0) {
                app_log::warn("telemetry: game not reachable on port 8111 (closed?)");
            }
        }

        std::unique_lock lock(m_mutex);
        m_wakeUp.wait_for(lock, m_interval, [this] { return !m_running.load(); });
    }
    curl_easy_cleanup(curl);
}
