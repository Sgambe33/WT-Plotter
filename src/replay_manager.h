#ifndef REPLAY_MANAGER_H
#define REPLAY_MANAGER_H

#include <filesystem>
#include <memory>
#include <optional>
#include <string>

#include "app_state.h"
#include "replay_db.h"
#include "replay_parser.h"

// Scans the replay folder: queues new/changed files for parsing, drops cache rows of deleted ones.
void LoadReplaysFromDisk();

// Rebuilds AppState::replaysByDate from the cache; cheap when nothing changed.
void RefreshReplayList();

struct ReplayParseStatus {
    enum class State { None, Parsing, Ready, Failed };
    State state = State::None;
    std::string error;
    bool oldFormat = false;
    std::shared_ptr<const replay_parser::Replay> data;
};

struct ReplayScanProgress {
    int total = 0;
    int done = 0;
    std::string current; // "" = none
    bool running() const { return done < total; }
};

void StartReplayParser();
void StopReplayParser();

// Queues the replay with priority if it isn't parsed yet. Safe to call every frame.
ReplayParseStatus GetReplayParseStatus(int replayId);

ReplayScanProgress GetReplayScanProgress();

bool IsReplayParserBusy();

// The server's recording of the same battle, merged with the local replay.

struct ServerReplayStatus {
    // Incomplete: downloaded before the battle ended
    enum class State { None, Downloading, NotAvailable, DownloadFailed, Parsing, Ready, Failed, Incomplete };
    State state = State::None; // None: not downloaded, or the local replay isn't parsed yet
    std::string error;
    int parts = 0;
    int64_t bytes = 0;
    std::shared_ptr<const replay_parser::Replay> data; // merged with the local replay
};

// Queues the parse once downloaded; doesn't download.
ServerReplayStatus GetServerReplayStatus(int replayId);

void RequestServerReplay(int replayId);

// The merged server replay once it is ready, else the local replay.
ReplayParseStatus GetDisplayedReplay(int replayId);

// The .wrpl stays in the folder, so the next scan parses it again.
void DeleteReplayFromCache(int replayId);

const ReplayFile *FindReplayById(int replayId);

// Adds a .wrpl file, a server replay folder or "server/<session hex>" from outside the replay folder.
// Returns its id, or -1 if it is missing.
int OpenReplay(const std::string &entry);

void ForgetOpenedReplay(const std::string &entry);

void SetNamesLanguage(const std::string &code);

// The preference, or the Replays folder's parent.
std::filesystem::path GetGameDirectory();

#endif // REPLAY_MANAGER_H
