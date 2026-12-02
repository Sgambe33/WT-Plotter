#ifndef SERVER_REPLAY_H
#define SERVER_REPLAY_H

// Server replays: https://wt-game-replays.warthunder.com/<session id>/0000.wrpl plus the odd parts
// (the parser doesn't need the even ones). Downloaded into Documents/wtplotter/server_replays/<session id>/
// and deleted once in the replay cache.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

namespace server_replay {
    struct DownloadStatus {
        enum class State {
            None,
            Queued,
            Downloading,
            Ready,
            NotAvailable, // yet, or any more
            Failed,
        };
        State state = State::None;
        int parts = 0;
        int64_t bytes = 0;
        std::string error;
    };

    struct Activity {
        std::string session; // "" = none
        int parts = 0;
        int64_t bytes = 0;
        int queued = 0; // waiting
    };
    Activity CurrentActivity();

    void Start();
    void Stop();

    std::filesystem::path Folder(const std::string &sessionHex);

    // Checks the disk the first time a session is asked about.
    DownloadStatus Status(const std::string &sessionHex);

    // Does nothing if ready or already queued.
    void Request(const std::string &sessionHex);

    // Called on the download thread.
    void SetOnDownloaded(std::function<void(const std::string &sessionHex)> callback);

    bool Busy();

    // Does nothing while the session is queued or downloading.
    void Remove(const std::string &sessionHex);
}

#endif // SERVER_REPLAY_H
