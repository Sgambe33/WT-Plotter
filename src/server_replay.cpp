#include "server_replay.h"

#include <cctype>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <fstream>
#include <mutex>
#include <thread>
#include <unordered_map>

#include <curl/curl.h>

#include "app_paths.h"
#include "logger.h"

namespace server_replay {
    namespace {
        constexpr const char *BASE_URL = "https://wt-game-replays.warthunder.com/";
        constexpr const char *COMPLETE_MARKER = ".complete";
        constexpr int MAX_PARTS = 200; // a 25 min battle is ~15 parts

        std::mutex g_mutex;
        std::condition_variable g_cv;
        std::thread g_worker;
        bool g_stop = false;
        std::deque<std::string> g_queue;
        std::unordered_map<std::string, DownloadStatus> g_status;
        std::function<void(const std::string &)> g_onDownloaded;

        using State = DownloadStatus::State;

        size_t WriteToFile(char *data, size_t size, size_t count, void *file) {
            return std::fwrite(data, size, count, static_cast<FILE *>(file));
        }

        int AbortIfStopping(void *, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
            std::lock_guard lock(g_mutex);
            return g_stop ? 1 : 0;
        }

        enum class PartResult { Ok, Missing, Error };

        // Through a temporary file, so a cut-off download never looks complete
        PartResult DownloadPart(CURL *curl, const std::string &url, const std::filesystem::path &file,
                                int64_t &bytes, std::string &error) {
            std::filesystem::path tmp = file;
            tmp += ".tmp";
            FILE *out = nullptr;
#ifdef _WIN32
            _wfopen_s(&out, tmp.c_str(), L"wb");
#else
            out = std::fopen(tmp.c_str(), "wb");
#endif
            if (!out) {
                error = "cannot write " + PathToUtf8(tmp);
                return PartResult::Error;
            }
            curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
            curl_easy_setopt(curl, CURLOPT_WRITEDATA, out);
            const CURLcode res = curl_easy_perform(curl);
            std::fclose(out);
            long http = 0;
            curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http);
            std::error_code ec;
            if (res != CURLE_OK) {
                std::filesystem::remove(tmp, ec);
                error = curl_easy_strerror(res);
                return PartResult::Error;
            }
            if (http == 404) {
                std::filesystem::remove(tmp, ec);
                return PartResult::Missing;
            }
            if (http != 200) {
                std::filesystem::remove(tmp, ec);
                error = "HTTP " + std::to_string(http);
                return PartResult::Error;
            }
            bytes += static_cast<int64_t>(std::filesystem::file_size(tmp, ec));
            std::filesystem::rename(tmp, file, ec);
            if (ec) {
                error = "cannot write " + PathToUtf8(file) + ": " + ec.message();
                return PartResult::Error;
            }
            return PartResult::Ok;
        }

        bool LooksLikeReplay(const std::filesystem::path &file) {
            unsigned char magic[4] = {};
            FILE *in = nullptr;
#ifdef _WIN32
            _wfopen_s(&in, file.c_str(), L"rb");
#else
            in = std::fopen(file.c_str(), "rb");
#endif
            if (!in) {
                return false;
            }
            const size_t n = std::fread(magic, 1, sizeof(magic), in);
            std::fclose(in);
            return n == 4 && magic[0] == 0xE5 && magic[1] == 0xAC && magic[2] == 0x00 && magic[3] == 0x10;
        }

        void Update(const std::string &session, const DownloadStatus &status) {
            std::lock_guard lock(g_mutex);
            g_status[session] = status;
        }

        void Download(CURL *curl, const std::string &session) {
            DownloadStatus status;
            status.state = State::Downloading;
            Update(session, status);

            const std::filesystem::path dir = Folder(session);
            std::error_code ec;
            std::filesystem::remove_all(dir, ec);
            std::filesystem::create_directories(dir, ec);
            if (ec) {
                status.state = State::Failed;
                status.error = "cannot create " + PathToUtf8(dir) + ": " + ec.message();
                Update(session, status);
                return;
            }

            // 0000, then the odd-numbered parts
            for (int i = 0; i < MAX_PARTS; i = i == 0 ? 1 : i + 2) {
                char name[16];
                std::snprintf(name, sizeof(name), "%04d.wrpl", i);
                const PartResult part = DownloadPart(curl, BASE_URL + session + "/" + name, dir / name,
                                                     status.bytes, status.error);
                if (part == PartResult::Error) {
                    status.state = State::Failed;
                    break;
                }
                if (part == PartResult::Missing) {
                    status.state = i == 0 ? State::NotAvailable : State::Ready;
                    break;
                }
                if (i == 0 && !LooksLikeReplay(dir / name)) {
                    status.state = State::Failed;
                    status.error = "the server sent something that is not a replay";
                    break;
                }
                ++status.parts;
                Update(session, status);
            }
            if (status.state == State::Ready) {
                std::ofstream(dir / COMPLETE_MARKER).flush();
                app_log::info("Server replay " + session + " downloaded: " + std::to_string(status.parts) + " parts, " +
                              std::to_string(status.bytes / 1024) + " KiB");
            } else {
                std::filesystem::remove_all(dir, ec);
                if (status.state == State::Failed) {
                    app_log::error("Server replay " + session + " download failed: " + status.error);
                }
                status.parts = 0;
                status.bytes = 0;
            }
            Update(session, status);
            if (status.state == State::Ready) {
                std::function<void(const std::string &)> onDownloaded;
                {
                    std::lock_guard lock(g_mutex);
                    onDownloaded = g_onDownloaded;
                }
                if (onDownloaded) {
                    onDownloaded(session);
                }
            }
        }

        void WorkerLoop() {
            CURL *curl = curl_easy_init();
            if (curl) {
                curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L); // redirects to a CDN
                curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
                curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, 10000L);
                curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
                curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 30L);
                curl_easy_setopt(curl, CURLOPT_USERAGENT, "wtplotter");
                curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteToFile);
                curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, AbortIfStopping);
                curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
            }
            for (;;) {
                std::string session;
                {
                    std::unique_lock lock(g_mutex);
                    g_cv.wait(lock, [] { return g_stop || !g_queue.empty(); });
                    if (g_stop) {
                        break;
                    }
                    session = std::move(g_queue.front());
                    g_queue.pop_front();
                }
                if (!curl) {
                    Update(session, {State::Failed, 0, 0, "curl could not be initialized"});
                    continue;
                }
                Download(curl, session);
            }
            if (curl) {
                curl_easy_cleanup(curl);
            }
        }

        bool IsValidSession(const std::string &s) {
            if (s.size() != 16) {
                return false;
            }
            for (char c: s) {
                if (!std::isxdigit(static_cast<unsigned char>(c))) {
                    return false;
                }
            }
            return true;
        }
    } // namespace

    void SetOnDownloaded(std::function<void(const std::string &)> callback) {
        std::lock_guard lock(g_mutex);
        g_onDownloaded = std::move(callback);
    }

    void Start() {
        std::lock_guard lock(g_mutex);
        if (g_worker.joinable()) {
            return;
        }
        g_stop = false;
        g_worker = std::thread(WorkerLoop);
    }

    void Stop() {
        {
            std::lock_guard lock(g_mutex);
            g_stop = true;
        }
        g_cv.notify_all();
        if (g_worker.joinable()) {
            g_worker.join();
        }
    }

    std::filesystem::path Folder(const std::string &sessionHex) {
        return AppDataFolder() / "server_replays" / sessionHex;
    }

    DownloadStatus Status(const std::string &sessionHex) {
        std::lock_guard lock(g_mutex);
        if (auto it = g_status.find(sessionHex); it != g_status.end()) {
            return it->second;
        }
        DownloadStatus status;
        std::error_code ec;
        const auto dir = Folder(sessionHex);
        if (std::filesystem::exists(dir / COMPLETE_MARKER, ec)) {
            status.state = State::Ready;
            for (const auto &e: std::filesystem::directory_iterator(dir, ec)) {
                if (e.path().extension() != ".wrpl") {
                    continue;
                }
                ++status.parts;
                status.bytes += static_cast<int64_t>(e.file_size(ec));
            }
        }
        g_status[sessionHex] = status;
        return status;
    }

    void Request(const std::string &sessionHex) {
        if (!IsValidSession(sessionHex)) {
            return;
        }
        Status(sessionHex);
        std::lock_guard lock(g_mutex);
        auto &status = g_status[sessionHex];
        if (status.state == State::Ready || status.state == State::Queued || status.state == State::Downloading) {
            return;
        }
        status = {State::Queued, 0, 0, {}};
        g_queue.push_back(sessionHex);
        g_cv.notify_one();
    }

    void Remove(const std::string &sessionHex) {
        if (!IsValidSession(sessionHex)) {
            return;
        }
        std::lock_guard lock(g_mutex);
        if (auto it = g_status.find(sessionHex); it != g_status.end()) {
            if (it->second.state == State::Queued || it->second.state == State::Downloading) {
                return;
            }
            g_status.erase(it);
        }
        std::error_code ec;
        std::filesystem::remove_all(Folder(sessionHex), ec);
        if (ec) {
            app_log::error("Could not delete server replay " + sessionHex + ": " + ec.message());
        }
    }

    Activity CurrentActivity() {
        std::lock_guard lock(g_mutex);
        Activity a;
        a.queued = static_cast<int>(g_queue.size());
        for (const auto &[session, status]: g_status) {
            if (status.state != State::Downloading) {
                continue;
            }
            a.session = session;
            a.parts = status.parts;
            a.bytes = status.bytes;
        }
        return a;
    }

    bool Busy() {
        std::lock_guard lock(g_mutex);
        if (!g_queue.empty()) {
            return true;
        }
        for (const auto &[session, status]: g_status) {
            if (status.state == State::Downloading) {
                return true;
            }
        }
        return false;
    }
}
