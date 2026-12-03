#pragma once

// Polls War Thunder's local web server (localhost:8111) on a background thread.
// API reference: https://github.com/lucasvmx/WarThunder-localhost-documentation

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "map_index.h"

struct TelemetryUpdate {
    enum class PlayerState { Unknown = 0, InHangar = 1, InMatch = 2 }; // Unknown = game not running

    PlayerState playerState = PlayerState::Unknown;

    std::string unitName;           // vehicle type, e.g. "tankModels/germ_pzkpfw_vi_ausf_b_tiger_iip"
    int totalCrew = 0;
    int currentCrew = 0;
    int speedKmh = 0; // true airspeed for aircraft, else ground speed
    int altitudeM = 0;
    std::string missionObjective;

    std::string mapName; // empty until recognised
};

class TelemetryManager {
public:
    // Called on the polling thread
    using UpdateCallback = std::function<void(const TelemetryUpdate &)>;

    TelemetryManager() = default;
    ~TelemetryManager() { Stop(); }
    TelemetryManager(const TelemetryManager &) = delete;
    TelemetryManager &operator=(const TelemetryManager &) = delete;

    void Start(std::chrono::milliseconds pollInterval, UpdateCallback onUpdate = nullptr);
    void Stop();
    bool TryPopUpdate(TelemetryUpdate &out);

private:
    void WorkerLoop();
    // Keeps only the latest few
    void Publish(const TelemetryUpdate &update);

    std::thread m_worker;
    std::atomic<bool> m_running{false};
    std::mutex m_mutex;
    std::condition_variable m_wakeUp;
    std::chrono::milliseconds m_interval{2000};

    std::deque<TelemetryUpdate> m_queue;
    UpdateCallback m_onUpdate;

    TelemetryUpdate::PlayerState m_lastPlayerState = TelemetryUpdate::PlayerState::Unknown;
    std::string m_currentMap;
    std::shared_ptr<const std::vector<uint8_t>> m_mapImage;
    int m_mapImageAttempts = 0;
};
