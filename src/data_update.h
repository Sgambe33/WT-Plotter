#ifndef DATA_UPDATE_H
#define DATA_UPDATE_H

// Downloads newer map images, heightmaps and the map index from GitHub into
// Documents/wtplotter/assets. Files are compared by Git blob hash.

#include <cstdint>
#include <string>

namespace data_update {
    struct Status {
        enum class State {
            Idle,
            Checking,
            UpToDate,
            Available,      // `files` files, `bytes` bytes to download
            Downloading,    // `done` of `files` downloaded
            Done, // map images apply at once, the map index after a restart
            Failed,
        };
        State state = State::Idle;
        int files = 0;
        int done = 0;
        int64_t bytes = 0;
        std::string error;
    };

    // Checks once in the background
    void CheckInBackground();
    void DownloadInBackground();
    Status CurrentStatus();
    // Call before exiting
    void Stop();
}

#endif // DATA_UPDATE_H
