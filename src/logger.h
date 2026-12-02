#pragma once

#include <filesystem>
#include <string>

namespace app_log {
    bool init(const std::filesystem::path &logFile);

    // Flushes and closes the log file.
    void shutdown();

    // Logging helpers.
    void info(const std::string &message);
    void warn(const std::string &message);
    void error(const std::string &message);
}

