#include "data_update.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>
#include <vector>

#include <curl/curl.h>
#include <nlohmann/json.hpp>

#include "app_paths.h"
#include "logger.h"

namespace data_update {
    namespace {
        namespace fs = std::filesystem;

        constexpr const char *REPOSITORY = "Sgambe33/WT-Plotter";
        constexpr const char *BRANCH = "main";
        constexpr const char *UPDATED_PREFIXES[] = {"map_images/", "heightmaps/", "map_index.json", "locales/vehicles_", "locales/game_"};

        struct RemoteFile {
            std::string path; // path inside assets/
            std::string sha;    // Git blob hash
            int64_t size = 0;
        };

        std::mutex g_mutex;
        Status g_status;
        std::vector<RemoteFile> g_pending;
        std::thread g_worker;
        std::atomic<bool> g_stop{false};

        void SetStatus(const Status &status) {
            std::lock_guard lock(g_mutex);
            g_status = status;
        }

        class Sha1 {
        public:
            void Update(const uint8_t *data, size_t size) {
                m_totalBytes += size;
                while (size > 0) {
                    const size_t take = std::min(size, sizeof(m_block) - m_blockSize);
                    std::memcpy(m_block + m_blockSize, data, take);
                    m_blockSize += take;
                    data += take;
                    size -= take;
                    if (m_blockSize == sizeof(m_block)) {
                        Transform();
                        m_blockSize = 0;
                    }
                }
            }

            std::string HexDigest() {
                const uint64_t totalBits = m_totalBytes * 8;
                const uint8_t one = 0x80, zero = 0;
                Update(&one, 1);
                while (m_blockSize != 56) {
                    Update(&zero, 1);
                }
                uint8_t length[8];
                for (int i = 0; i < 8; ++i) {
                    length[i] = static_cast<uint8_t>(totalBits >> (56 - 8 * i));
                }
                Update(length, 8);
                char hex[41];
                for (int i = 0; i < 5; ++i) {
                    std::snprintf(hex + i * 8, 9, "%08x", m_state[i]);
                }
                return hex;
            }

        private:
            static uint32_t Rotate(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }

            void Transform() {
                uint32_t w[80];
                for (int i = 0; i < 16; ++i) {
                    w[i] = uint32_t(m_block[i * 4]) << 24 | uint32_t(m_block[i * 4 + 1]) << 16 | uint32_t(m_block[i * 4 + 2]) << 8 |
                           uint32_t(m_block[i * 4 + 3]);
                }
                for (int i = 16; i < 80; ++i) {
                    w[i] = Rotate(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
                }
                uint32_t a = m_state[0], b = m_state[1], c = m_state[2], d = m_state[3], e = m_state[4];
                for (int i = 0; i < 80; ++i) {
                    uint32_t f, k;
                    if (i < 20) {
                        f = (b & c) | (~b & d), k = 0x5A827999;
                    } else if (i < 40) {
                        f = b ^ c ^ d, k = 0x6ED9EBA1;
                    } else if (i < 60) {
                        f = (b & c) | (b & d) | (c & d), k = 0x8F1BBCDC;
                    } else {
                        f = b ^ c ^ d, k = 0xCA62C1D6;
                    }
                    const uint32_t t = Rotate(a, 5) + f + e + k + w[i];
                    e = d, d = c, c = Rotate(b, 30), b = a, a = t;
                }
                m_state[0] += a, m_state[1] += b, m_state[2] += c, m_state[3] += d, m_state[4] += e;
            }

            std::array<uint32_t, 5> m_state{0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
            uint8_t m_block[64]{};
            size_t m_blockSize = 0;
            uint64_t m_totalBytes = 0;
        };

        /// Git's hash of a file's content: SHA-1 of "blob <size>\0" followed by the bytes
        std::string GitBlobHash(const fs::path &file) {
            std::ifstream in(file, std::ios::binary);
            if (!in) {
                return {};
            }
            std::error_code ec;
            const auto size = fs::file_size(file, ec);
            Sha1 sha;
            const std::string header = "blob " + std::to_string(size);
            sha.Update(reinterpret_cast<const uint8_t *>(header.c_str()), header.size() + 1);
            std::vector<char> buffer(1 << 16);
            while (in) {
                in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
                sha.Update(reinterpret_cast<const uint8_t *>(buffer.data()), static_cast<size_t>(in.gcount()));
            }
            return sha.HexDigest();
        }

        fs::path HashCacheFile() { return AppDataFolder() / "data_hashes.json"; }

        class LocalHashes {
        public:
            LocalHashes() {
                std::ifstream in(HashCacheFile());
                if (in) {
                    m_cache = nlohmann::json::parse(in, nullptr, false);
                }
                if (!m_cache.is_object()) {
                    m_cache = nlohmann::json::object();
                }
            }

            std::string Of(const std::string &relative) {
                const fs::path file = AssetPath(relative);
                std::error_code ec;
                if (!fs::exists(file, ec)) {
                    return {};
                }
                const auto size = static_cast<int64_t>(fs::file_size(file, ec));
                const auto mtime = static_cast<int64_t>(fs::last_write_time(file, ec).time_since_epoch().count());
                const std::string key = file.generic_string();
                if (auto it = m_cache.find(key); it != m_cache.end() && it->value("size", int64_t{-1}) == size &&
                                                 it->value("mtime", int64_t{-1}) == mtime) {
                    return it->value("sha", "");
                }
                const std::string sha = GitBlobHash(file);
                m_cache[key] = {{"size", size}, {"mtime", mtime}, {"sha", sha}};
                return sha;
            }

            void Save() const {
                std::error_code ec;
                fs::create_directories(AppDataFolder(), ec);
                std::ofstream(HashCacheFile()) << m_cache.dump();
            }

        private:
            nlohmann::json m_cache;
        };

        size_t AppendToString(void *data, size_t size, size_t count, void *out) {
            static_cast<std::string *>(out)->append(static_cast<char *>(data), size * count);
            return size * count;
        }

        size_t WriteToFile(void *data, size_t size, size_t count, void *file) {
            return std::fwrite(data, size, count, static_cast<FILE *>(file));
        }

        int AbortIfStopping(void *, curl_off_t, curl_off_t, curl_off_t, curl_off_t) { return g_stop.load() ? 1 : 0; }

        CURL *NewRequest(const std::string &url) {
            CURL *curl = curl_easy_init();
            if (!curl) {
                return nullptr;
            }
            curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
            curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
            curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
            curl_easy_setopt(curl, CURLOPT_USERAGENT, "wtplotter"); // the GitHub API requires one
            curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, 10000L);
            curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
            curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 30L);
            curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, AbortIfStopping);
            curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
            return curl;
        }

        long GetText(const std::string &url, std::string &body) {
            CURL *curl = NewRequest(url);
            if (!curl) {
                return 0;
            }
            curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, AppendToString);
            curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
            long status = 0;
            if (curl_easy_perform(curl) == CURLE_OK) {
                curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
            }
            curl_easy_cleanup(curl);
            return status;
        }

        bool IsUpdatedPath(const std::string &relative) {
            for (const char *prefix: UPDATED_PREFIXES) {
                if (relative.rfind(prefix, 0) == 0) {
                    return true;
                }
            }
            return false;
        }

        void Check() {
            std::string body;
            const long status = GetText(std::string("https://api.github.com/repos/") + REPOSITORY + "/git/trees/" + BRANCH +
                                            "?recursive=1",
                                        body);
            if (status != 200) {
                SetStatus({Status::State::Failed, 0, 0, 0, "GitHub replied " + std::to_string(status)});
                app_log::warn("Data update check failed: HTTP " + std::to_string(status));
                return;
            }
            const auto tree = nlohmann::json::parse(body, nullptr, false);
            if (!tree.is_object() || !tree.contains("tree")) {
                SetStatus({Status::State::Failed, 0, 0, 0, "unexpected reply from GitHub"});
                return;
            }
            LocalHashes local;
            std::vector<RemoteFile> changed;
            int64_t bytes = 0;
            for (const auto &item: tree["tree"]) {
                if (g_stop.load()) {
                    return;
                }
                const std::string path = item.value("path", "");
                if (item.value("type", "") != "blob" || path.rfind("assets/", 0) != 0) {
                    continue;
                }
                const std::string relative = path.substr(7);
                if (!IsUpdatedPath(relative)) {
                    continue;
                }
                const std::string sha = item.value("sha", "");
                if (local.Of(relative) == sha) {
                    continue;
                }
                const int64_t size = item.value("size", int64_t{0});
                changed.push_back({relative, sha, size});
                bytes += size;
            }
            local.Save();
            {
                std::lock_guard lock(g_mutex);
                g_pending = changed;
                g_status = changed.empty() ? Status{Status::State::UpToDate}
                                           : Status{Status::State::Available, static_cast<int>(changed.size()), 0, bytes, {}};
            }
            app_log::info("Data update check: " + std::to_string(changed.size()) + " files changed (" +
                          std::to_string(bytes / 1024) + " KiB)");
        }

        void Download() {
            std::vector<RemoteFile> files;
            {
                std::lock_guard lock(g_mutex);
                files = g_pending;
            }
            Status status{Status::State::Downloading, static_cast<int>(files.size()), 0, 0, {}};
            for (const auto &f: files) {
                status.bytes += f.size;
            }
            SetStatus(status);

            for (const auto &f: files) {
                if (g_stop.load()) {
                    return;
                }
                const fs::path target = UpdatedAssetsFolder() / f.path;
                fs::path temp = target;
                temp += ".download";
                std::error_code ec;
                fs::create_directories(target.parent_path(), ec);
                FILE *out = nullptr;
#ifdef _WIN32
                _wfopen_s(&out, temp.c_str(), L"wb");
#else
                out = std::fopen(temp.c_str(), "wb");
#endif
                CURL *curl = out ? NewRequest(std::string("https://raw.githubusercontent.com/") + REPOSITORY + "/" + BRANCH +
                                              "/assets/" + f.path)
                                 : nullptr;
                long http = 0;
                if (curl) {
                    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteToFile);
                    curl_easy_setopt(curl, CURLOPT_WRITEDATA, out);
                    if (curl_easy_perform(curl) == CURLE_OK) {
                        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http);
                    }
                    curl_easy_cleanup(curl);
                }
                if (out) {
                    std::fclose(out);
                }
                if (http == 200 && GitBlobHash(temp) == f.sha) {
                    fs::rename(temp, target, ec);
                } else {
                    ec = std::make_error_code(std::errc::io_error);
                }
                if (ec) {
                    fs::remove(temp, ec);
                    status.state = Status::State::Failed;
                    status.error = "could not download " + f.path;
                    SetStatus(status);
                    app_log::error("Data update: " + status.error + " (HTTP " + std::to_string(http) + ")");
                    return;
                }
                ++status.done;
                SetStatus(status);
            }
            status.state = Status::State::Done;
            SetStatus(status);
            {
                std::lock_guard lock(g_mutex);
                g_pending.clear();
            }
            app_log::info("Data update: downloaded " + std::to_string(files.size()) + " files");
        }

        bool Busy() {
            std::lock_guard lock(g_mutex);
            return g_status.state == Status::State::Checking || g_status.state == Status::State::Downloading;
        }

        void RunInBackground(Status::State state, void (*work)()) {
            if (Busy()) {
                return;
            }
            if (g_worker.joinable()) {
                g_worker.join();
            }
            SetStatus({state});
            g_worker = std::thread(work);
        }
    } // namespace

    void CheckInBackground() { RunInBackground(Status::State::Checking, Check); }

    void DownloadInBackground() {
        {
            std::lock_guard lock(g_mutex);
            if (g_pending.empty()) {
                return;
            }
        }
        RunInBackground(Status::State::Downloading, Download);
    }

    Status CurrentStatus() {
        std::lock_guard lock(g_mutex);
        return g_status;
    }

    void Stop() {
        g_stop.store(true);
        if (g_worker.joinable()) {
            g_worker.join();
        }
    }
}
