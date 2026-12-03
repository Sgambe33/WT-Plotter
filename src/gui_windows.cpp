#include "i18n.h"
#include "gui_windows.h"

#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>

#include <SDL3/SDL.h>
#include <imgui_internal.h> // BeginViewportSideBar

#include "app_paths.h"
#include "app_state.h"
#include "constants.h"
#include "data_update.h"
#include "preferences.h"
#include "replay_manager.h"
#include "server_replay.h"
#include "rpc_manager.h"
#include "version.h"

void DrawReplaysWindow() {
    if (!g_AppState.showReplaysWindow) {
        return;
    }

    ImGui::SetNextWindowPos(ImVec2(20, 40), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(620, 560), ImGuiCond_FirstUseEver);

    if (ImGui::Begin(tr("Replays###Replays"), &g_AppState.showReplaysWindow)) {
        DrawReplayListPanel();
    }
    ImGui::End();
}

void DrawDetailsWindow() {
    if (!g_AppState.showDetailsWindow) {
        return;
    }

    ImGui::SetNextWindowPos(ImVec2(340, 40), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(540, 500), ImGuiCond_FirstUseEver);

    if (ImGui::Begin(tr("Details###Details"), &g_AppState.showDetailsWindow)) {
        DrawReplayDetails();
    }
    ImGui::End();
}

void DrawRichPresenceWindow() {
    if (!g_AppState.showRichPresenceWindow) {
        return;
    }
    ImGui::SetNextWindowPos(ImVec2(300, 200), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(400, 450), ImGuiCond_FirstUseEver);
    if (ImGui::Begin(tr("Discord Rich Presence###RichPresence"), &g_AppState.showRichPresenceWindow)) {
        ImGui::Text(tr("Application: %s"), g_AppState.activityName.c_str());
        ImGui::Text(tr("Details: %s"), g_AppState.activityDetails.c_str());
        ImGui::Text(tr("State: %s"), g_AppState.activityState.c_str());
#ifdef WTPLOTTER_HAS_DISCORD
        if (g_AppState.discordParty.MaxSize() > 1) {
            ImGui::Text(tr("Crew: %d / %d"), g_AppState.discordParty.CurrentSize(), g_AppState.discordParty.MaxSize());
        }
        if (g_AppState.matchStartUnixSeconds > 0) {
            const auto nowSeconds = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count());
            const uint64_t elapsed = nowSeconds >= g_AppState.matchStartUnixSeconds ? nowSeconds - g_AppState.matchStartUnixSeconds : 0;
            ImGui::Text(tr("Match Elapsed: %02llu:%02llu"), static_cast<unsigned long long>(elapsed / 60),
                        static_cast<unsigned long long>(elapsed % 60));
        }
#else
        ImGui::TextDisabled(tr("This build has no Discord support."));
#endif

        ImGui::Separator();
        ImGui::Text(tr("Asset Image: %s"), g_AppState.presenceImageKey.c_str());

        static std::string loadedImageKey;
        if (!g_AppState.presenceImageKey.empty() && loadedImageKey != g_AppState.presenceImageKey) {
            LoadPresenceImage(g_AppState.presenceImageKey);
            loadedImageKey = g_AppState.presenceImageKey;
        }

        if (g_AppState.presenceImageTexture) {
            ImGui::Separator();
            ImGui::Text(tr("Asset Preview:"));

            ImGui::Image((ImTextureID) (intptr_t) g_AppState.presenceImageTexture,
                         ImVec2(60.0f, 60.0f));
        } else {
            ImGui::TextDisabled(tr("No image loaded"));
            if (ImGui::Button(tr("Load Image"))) {
                LoadPresenceImage(g_AppState.presenceImageKey);
            }
        }
    }
    ImGui::End();
}

void DrawAboutDialog() {
    if (!g_AppState.showAboutDialog) {
        return;
    }

    ImGui::SetNextWindowPos(ImVec2(400, 300), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(500, 300), ImGuiCond_Always);

    if (ImGui::Begin(tr("About WT Plotter###About"), &g_AppState.showAboutDialog, ImGuiWindowFlags_NoResize)) {
        ImGui::PushFont(ImGui::GetIO().Fonts->Fonts[0]);

        ImGui::SetCursorPosX((ImGui::GetWindowWidth() - ImGui::CalcTextSize("WT Plotter").x) * 0.5f);
        ImGui::Text(tr("WT Plotter"));

        ImGui::PopFont();

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        ImGui::Text(tr("Version: %d.%d.%d"), APP_VERSION_MAJOR, APP_VERSION_MINOR, APP_VERSION_PATCH);
        ImGui::Text(tr("Build Date: %s"), __DATE__);

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        ImGui::TextWrapped(tr("WT Plotter is a replay viewer and analyzer for War Thunder. "
            "It allows you to view replays, analyze battles, and integrate with Discord Rich Presence."));

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        ImGui::Text(tr("Technologies:"));
        ImGui::BulletText(tr("Dear ImGui - UI Framework"));
        ImGui::BulletText(tr("SDL3 - Graphics and Input"));
        ImGui::BulletText(tr("nlohmann/json - JSON parsing"));
        ImGui::BulletText(tr("Discord SDK - Rich Presence"));
        ImGui::Spacing();

        ImGui::SetCursorPosX((ImGui::GetWindowWidth() - 100) * 0.5f);
        if (ImGui::Button(tr("Close"), ImVec2(100, 0))) {
            g_AppState.showAboutDialog = false;
        }
    }
    ImGui::End();
}

// SDL may call back on another thread: the result is handed over under a mutex
namespace {
enum class FolderField { None, ReplayFolder, GameFolder, ReplayFile, ServerReplayFolder };

std::mutex g_folderPickMutex;
std::string g_pickedFolder;
FolderField g_pickedFolderField = FolderField::None;

void SDLCALL OnFolderPicked(void *field, const char *const *paths, int) {
    if (paths == nullptr || paths[0] == nullptr) {
        return;
    }
    std::lock_guard lock(g_folderPickMutex);
    g_pickedFolder = paths[0];
    g_pickedFolderField = static_cast<FolderField>(reinterpret_cast<intptr_t>(field));
}

void PickFolder(FolderField field, const std::string &current) {
    SDL_Window *window = g_AppState.renderer ? SDL_GetRenderWindow(g_AppState.renderer) : nullptr;
    SDL_ShowOpenFolderDialog(OnFolderPicked, reinterpret_cast<void *>(static_cast<intptr_t>(field)), window,
                             current.empty() ? nullptr : current.c_str(), false);
}

void PickReplayFile() {
    static const SDL_DialogFileFilter filters[] = {{"War Thunder replay (*.wrpl)", "wrpl"}};
    SDL_Window *window = g_AppState.renderer ? SDL_GetRenderWindow(g_AppState.renderer) : nullptr;
    const std::string &folder = g_AppState.prefs.replayPath;
    SDL_ShowOpenFileDialog(OnFolderPicked, reinterpret_cast<void *>(static_cast<intptr_t>(FolderField::ReplayFile)),
                           window, filters, 1, folder.empty() ? nullptr : folder.c_str(), false);
}

bool TakePickedFolder(FolderField field, std::string &out) {
    std::lock_guard lock(g_folderPickMutex);
    if (g_pickedFolderField != field || g_pickedFolder.empty()) {
        return false;
    }
    out = std::move(g_pickedFolder);
    g_pickedFolder.clear();
    g_pickedFolderField = FolderField::None;
    return true;
}

void CopyToBuffer(char *buffer, size_t size, const std::string &value) {
    std::strncpy(buffer, value.c_str(), size - 1);
    buffer[size - 1] = '\0';
}
}

void DrawPreferencesDialog() {
    static bool wasOpen = false;
    if (!g_AppState.showPreferencesDialog) {
        wasOpen = false;
        return;
    }

    ImGui::SetNextWindowPos(ImVec2(350, 200), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(600, 460), ImGuiCond_FirstUseEver);

    if (ImGui::Begin(tr("Preferences###Preferences"), &g_AppState.showPreferencesDialog)) {
        // Edits go to a copy, applied on OK/Apply
        static Preferences tempPrefs;
        static char replayPathBuffer[512];
        static char gamePathBuffer[512];
        if (!wasOpen) {
            tempPrefs = g_AppState.prefs;
            CopyToBuffer(replayPathBuffer, sizeof(replayPathBuffer), tempPrefs.replayPath);
            CopyToBuffer(gamePathBuffer, sizeof(gamePathBuffer), tempPrefs.gamePath);
            wasOpen = true;
        }
        if (std::string picked; TakePickedFolder(FolderField::ReplayFolder, picked)) {
            tempPrefs.replayPath = picked;
            CopyToBuffer(replayPathBuffer, sizeof(replayPathBuffer), picked);
        }
        if (std::string picked; TakePickedFolder(FolderField::GameFolder, picked)) {
            tempPrefs.gamePath = picked;
            CopyToBuffer(gamePathBuffer, sizeof(gamePathBuffer), picked);
        }

        ImGui::Text(tr("General Settings"));
        ImGui::Separator();
        ImGui::Spacing();

        ImGui::Text(tr("Replay Folder Path:"));
        ImGui::SetNextItemWidth(-100);
        if (ImGui::InputText("##replayPath", replayPathBuffer, sizeof(replayPathBuffer))) {
            tempPrefs.replayPath = replayPathBuffer;
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("Browse...##replay"))) {
            PickFolder(FolderField::ReplayFolder, tempPrefs.replayPath);
        }

        ImGui::Spacing();

        ImGui::Text(tr("War Thunder Folder:"));
        ImGui::SetNextItemWidth(-100);
        if (ImGui::InputTextWithHint("##gamePath", tr("Leave empty to use the Replays folder's parent"), gamePathBuffer,
                                     sizeof(gamePathBuffer))) {
            tempPrefs.gamePath = gamePathBuffer;
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("Browse...##game"))) {
            PickFolder(FolderField::GameFolder, tempPrefs.gamePath);
        }
        {
            const std::filesystem::path gameDir = tempPrefs.gamePath.empty()
                                                      ? PathFromUtf8(tempPrefs.replayPath).parent_path()
                                                      : PathFromUtf8(tempPrefs.gamePath);
            std::error_code ec;
            if (std::filesystem::exists(gameDir / "aces.vromfs.bin", ec)) {
                ImGui::TextDisabled(tr("Game data found in %s"), PathToUtf8(gameDir).c_str());
            } else {
                ImGui::TextColored(Constants::COLOR_AXIS, tr("No War Thunder data (aces.vromfs.bin) in %s"),
                                   PathToUtf8(gameDir).c_str());
            }
        }

        ImGui::Spacing();

        ImGui::Text(tr("Language:"));
        ImGui::SetNextItemWidth(200);
        int languageIndex = 0;
        for (int i = 0; i < IM_ARRAYSIZE(i18n::LANGUAGE_CODES); i++) {
            if (tempPrefs.language == i18n::LANGUAGE_CODES[i]) {
                languageIndex = i;
                break;
            }
        }
        if (ImGui::Combo("##language", &languageIndex, i18n::LANGUAGE_NAMES, IM_ARRAYSIZE(i18n::LANGUAGE_NAMES))) {
            tempPrefs.language = i18n::LANGUAGE_CODES[languageIndex];
        }

        ImGui::Spacing();

        ImGui::Checkbox(tr("Auto-download server replay when available"), &tempPrefs.autoDownloadServerReplay);
        ImGui::TextDisabled(tr("If enabled, server replays will be automatically downloaded when you select a replay."));

        ImGui::Spacing();

        ImGui::Checkbox(tr("Enable Discord Rich Presence"), &tempPrefs.enableDiscordRichPresence);
        ImGui::TextDisabled(tr("Shows your vehicle and map on your Discord profile while you play (applies on restart)."));

        ImGui::Spacing();
        ImGui::Text(tr("Playback"));
        ImGui::Separator();
        constexpr ImGuiColorEditFlags colorFlags = ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoAlpha;
        ImGui::ColorEdit3(tr("Allied team"), tempPrefs.alliedColor.data(), colorFlags);
        ImGui::SameLine(0, 24);
        ImGui::ColorEdit3(tr("Enemy team"), tempPrefs.enemyColor.data(), colorFlags);
        ImGui::SameLine(0, 24);
        if (ImGui::SmallButton(tr("Default colors"))) {
            tempPrefs.alliedColor = Preferences{}.alliedColor;
            tempPrefs.enemyColor = Preferences{}.enemyColor;
        }
        ImGui::SetNextItemWidth(200);
        ImGui::SliderFloat(tr("Trail thickness"), &tempPrefs.trailThickness, 0.5f, 6.0f, "%.1f px");

        ImGui::Separator();
        ImGui::Spacing();

        if (ImGui::Button(tr("OK"), ImVec2(100, 0))) {
            g_AppState.prefs = tempPrefs;
            SavePreferences(g_AppState.prefs);
            g_AppState.showPreferencesDialog = false;
            i18n::SetLanguage(g_AppState.prefs.language);
            SetNamesLanguage(g_AppState.prefs.language);
            LoadReplaysFromDisk();
        }

        ImGui::SameLine();
        if (ImGui::Button(tr("Cancel"), ImVec2(100, 0))) {
            tempPrefs = g_AppState.prefs;
            CopyToBuffer(replayPathBuffer, sizeof(replayPathBuffer), tempPrefs.replayPath);
            CopyToBuffer(gamePathBuffer, sizeof(gamePathBuffer), tempPrefs.gamePath);
            g_AppState.showPreferencesDialog = false;
        }

        ImGui::SameLine();
        if (ImGui::Button(tr("Apply"), ImVec2(100, 0))) {
            g_AppState.prefs = tempPrefs;
            SavePreferences(g_AppState.prefs);
            i18n::SetLanguage(g_AppState.prefs.language);
            SetNamesLanguage(g_AppState.prefs.language);
            LoadReplaysFromDisk();
        }
    }
    ImGui::End();
}

namespace {
bool g_showDownloadDialog = false;
char g_sessionInput[32] = {};
std::string g_sessionError;
std::string g_downloadSession; // "" = none
int g_downloadReplayId = -1;
bool g_downloadForgotten = false;
std::string g_openError;

// 16 hex digits (optionally 0x...) or a decimal number; empty if neither
std::string SessionHex(const std::string &input) {
    std::string text;
    for (char c: input) {
        if (!std::isspace(static_cast<unsigned char>(c))) {
            text += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
    }
    if (text.starts_with("0x")) {
        text.erase(0, 2);
    }
    const bool hex = text.size() == 16 && text.find_first_not_of("0123456789abcdef") == std::string::npos;
    if (hex) {
        return text;
    }
    if (text.empty() || text.size() > 20 || text.find_first_not_of("0123456789") != std::string::npos) {
        return {};
    }
    try {
        char buffer[32];
        std::snprintf(buffer, sizeof(buffer), "%016llx", std::stoull(text));
        return buffer;
    } catch (...) {
        return {};
    }
}

void OpenPicked(const std::string &path, bool serverFolder) {
    if (serverFolder) {
        std::error_code ec;
        if (!std::filesystem::exists(PathFromUtf8(path) / "0000.wrpl", ec)) {
            g_openError = path;
            return;
        }
    }
    const int id = OpenReplay(path);
    if (id == -1) {
        return;
    }
    g_AppState.selectedReplayId = id;
    g_AppState.showDetailsWindow = true;
}

void DrawOpenErrorPopup() {
    if (!g_openError.empty()) {
        ImGui::OpenPopup(tr("Not a server replay###OpenError"));
    }
    if (ImGui::BeginPopupModal(tr("Not a server replay###OpenError"), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text(tr("%s has no 0000.wrpl."), g_openError.c_str());
        ImGui::TextDisabled(tr("Pick the folder that holds the server replay's parts (0000.wrpl, 0001.wrpl, ...)."));
        if (ImGui::Button(tr("OK"), ImVec2(100, 0))) {
            g_openError.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

void DrawDownloadDialog() {
    if (g_showDownloadDialog) {
        ImGui::OpenPopup(tr("Download Server Replay###DownloadServerReplay"));
        g_showDownloadDialog = false;
    }
    if (!ImGui::BeginPopupModal(tr("Download Server Replay###DownloadServerReplay"), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        return;
    }
    ImGui::TextUnformatted(tr("Session ID of the battle (16 hex digits, or the decimal number):"));
    ImGui::SetNextItemWidth(260);
    const bool entered = ImGui::InputText("##session", g_sessionInput, sizeof(g_sessionInput), ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    if ((ImGui::Button(tr("Download")) || entered) && g_downloadSession.empty()) {
        const std::string session = SessionHex(g_sessionInput);
        if (session.empty()) {
            g_sessionError = tr("Not a session ID");
        } else {
            g_sessionError.clear();
            g_downloadSession = session;
            g_downloadForgotten = false;
            g_downloadReplayId = OpenReplay("server/" + session);
        }
    }
    if (!g_sessionError.empty()) {
        ImGui::TextColored(Constants::COLOR_AXIS, "%s", g_sessionError.c_str());
    }

    if (!g_downloadSession.empty()) {
        using State = server_replay::DownloadStatus::State;
        const server_replay::DownloadStatus status = server_replay::Status(g_downloadSession);
        if (FindReplayById(g_downloadReplayId)) {
            g_AppState.selectedReplayId = g_downloadReplayId;
            g_AppState.showDetailsWindow = true;
            g_downloadSession.clear();
            g_sessionInput[0] = '\0';
            ImGui::CloseCurrentPopup();
        } else if (status.state == State::NotAvailable || status.state == State::Failed) {
            if (!g_downloadForgotten) {
                g_downloadForgotten = true;
                ForgetOpenedReplay("server/" + g_downloadSession);
            }
            ImGui::TextColored(Constants::COLOR_AXIS, "%s", status.state == State::NotAvailable
                                                                ? tr("The server has no replay for this session.")
                                                                : status.error.c_str());
        } else if (status.state == State::Ready) {
            ImGui::TextDisabled("%s", tr("Reading server replay..."));
        } else {
            ImGui::TextDisabled(tr("Downloading... %d parts, %.1f MB"), status.parts,
                                static_cast<double>(status.bytes) / (1024.0 * 1024.0));
        }
    }
    ImGui::Spacing();
    if (ImGui::Button(tr("Close"), ImVec2(100, 0))) {
        g_downloadSession.clear();
        g_sessionError.clear();
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}
} // namespace

void DrawStatusBar() {
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_MenuBar;
    if (ImGui::BeginViewportSideBar("##StatusBar", ImGui::GetMainViewport(), ImGuiDir_Down, ImGui::GetFrameHeight(), flags)) {
        if (ImGui::BeginMenuBar()) {
            char text[256];
            const auto separator = [] {
                ImGui::SameLine(0, 12);
                ImGui::TextDisabled("|");
                ImGui::SameLine(0, 12);
            };

            const ReplayScanProgress progress = GetReplayScanProgress();
            if (progress.running() || !progress.current.empty()) {
                std::snprintf(text, sizeof(text), tr("Reading replays %d / %d"), progress.done, progress.total);
                ImGui::TextUnformatted(text);
                if (!progress.current.empty()) {
                    ImGui::SameLine();
                    ImGui::TextDisabled("%s", progress.current.c_str());
                }
            } else {
                size_t count = 0;
                for (const auto &[date, replays]: g_AppState.replaysByDate) {
                    count += replays.size();
                }
                std::snprintf(text, sizeof(text), tr("%d replays"), static_cast<int>(count));
                ImGui::TextDisabled("%s", text);
            }

            separator();
            const server_replay::Activity downloads = server_replay::CurrentActivity();
            if (!downloads.session.empty()) {
                std::snprintf(text, sizeof(text), tr("Downloading server replay %s: %d parts, %.1f MB"), downloads.session.c_str(),
                              downloads.parts, static_cast<double>(downloads.bytes) / (1024.0 * 1024.0));
                ImGui::TextUnformatted(text);
                if (downloads.queued > 0) {
                    ImGui::SameLine();
                    std::snprintf(text, sizeof(text), tr("(%d more queued)"), downloads.queued);
                    ImGui::TextDisabled("%s", text);
                }
            } else if (downloads.queued > 0) {
                std::snprintf(text, sizeof(text), tr("%d server replays queued"), downloads.queued);
                ImGui::TextUnformatted(text);
            } else {
                ImGui::TextDisabled("%s", g_AppState.prefs.autoDownloadServerReplay ? tr("Server replays: up to date")
                                                                                      : tr("Server replay auto-download is off"));
            }

            const data_update::Status update = data_update::CurrentStatus();
            using UpdateState = data_update::Status::State;
            if (update.state == UpdateState::Checking) {
                separator();
                ImGui::TextDisabled("%s", tr("Checking for map data updates..."));
            } else if (update.state == UpdateState::Downloading) {
                separator();
                std::snprintf(text, sizeof(text), tr("Updating map data %d / %d"), update.done, update.files);
                ImGui::TextUnformatted(text);
            } else if (update.state == UpdateState::Failed) {
                separator();
                ImGui::TextColored(Constants::COLOR_AXIS, "%s", tr("Map data update failed"));
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("%s", update.error.c_str());
                }
            }
            ImGui::EndMenuBar();
        }
    }
    ImGui::End();
}

void DrawMenuBar() {
    if (std::string picked; TakePickedFolder(FolderField::ReplayFile, picked)) {
        OpenPicked(picked, false);
    }
    if (std::string picked; TakePickedFolder(FolderField::ServerReplayFolder, picked)) {
        OpenPicked(picked, true);
    }
    if (ImGui::BeginMainMenuBar()) {
        if (ImGui::BeginMenu(tr("File"))) {
            if (ImGui::MenuItem(tr("Open Replay..."))) {
                PickReplayFile();
            }
            if (ImGui::MenuItem(tr("Open Server Replay..."))) {
                PickFolder(FolderField::ServerReplayFolder, PathToUtf8(AppDataFolder() / "server_replays"));
            }
            if (ImGui::MenuItem(tr("Download Server Replay..."))) {
                g_showDownloadDialog = true;
            }
            ImGui::Separator();
            if (ImGui::MenuItem(tr("Preferences"))) {
                g_AppState.showPreferencesDialog = true;
            }
            if (ImGui::MenuItem(tr("Quit"))) {
                SDL_Event quit_event;
                quit_event.type = SDL_EVENT_QUIT;
                SDL_PushEvent(&quit_event);
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu(tr("View"))) {
            ImGui::MenuItem(tr("Replays"), nullptr, &g_AppState.showReplaysWindow);
            ImGui::MenuItem(tr("Details"), nullptr, &g_AppState.showDetailsWindow);
            ImGui::MenuItem(tr("Playback"), nullptr, &g_AppState.showPlaybackWindow);
            ImGui::MenuItem(tr("Discord Rich Presence"), nullptr, &g_AppState.showRichPresenceWindow);
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu(tr("Help"))) {
            if (ImGui::MenuItem(tr("Check for data updates"))) {
                data_update::CheckInBackground();
            }
            if (ImGui::MenuItem(tr("About"))) {
                g_AppState.showAboutDialog = true;
            }
            ImGui::EndMenu();
        }
        ImGui::EndMainMenuBar();
    }
    DrawDownloadDialog();
    DrawOpenErrorPopup();
}
