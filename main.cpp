// WT Plotter: War Thunder replay viewer.

#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <iostream>

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h> // WinMain for the console-less Windows build
#include <curl/curl.h>

#include "imgui.h"
#include "imgui_impl_sdl3.h"
#include "imgui_impl_sdlrenderer3.h"

#ifdef WTPLOTTER_HAS_DISCORD
#define DISCORDPP_IMPLEMENTATION
#include "discordpp.h"
#endif

#include "src/app_paths.h"
#include "src/app_state.h"
#include "src/data_update.h"
#include "src/gui_replay_common.h"
#include "src/gui_windows.h"
#include "src/i18n.h"
#include "src/logger.h"
#include "src/preferences.h"
#include "src/replay_db.h"
#include "src/replay_manager.h"
#include "src/rpc_manager.h"
#include "src/server_replay.h"
#include "src/telemetry_thread.h"
#include "src/tray_support.h"

namespace {
    constexpr uint64_t DISCORD_APPLICATION_ID = 1338259195455344650;
    constexpr auto TELEMETRY_POLL_INTERVAL = std::chrono::milliseconds(2000);

    void UseExecutableFolderForAssets() {
        const char *base = SDL_GetBasePath(); // UTF-8
        if (!base) return;
        std::error_code ec;
        const std::filesystem::path exeDir(reinterpret_cast<const char8_t *>(base));
        if (!std::filesystem::exists("assets", ec) && std::filesystem::exists(exeDir / "assets", ec))
            std::filesystem::current_path(exeDir, ec);
    }

    void OpenReplayDatabase() {
        const std::filesystem::path dbFile = AppDataFolder() / "replays.sqlite3";
        std::string error;
        if (replay_db::Open(dbFile, &error)) app_log::info("Opened replay database " + PathToUtf8(dbFile));
        else app_log::error("Failed to open replay database: " + error);
    }

    // ImGui's default font is ASCII-only: merge fonts for other scripts and the game's icons
    void LoadFonts(ImGuiIO &io) {
        ImFontConfig baseConfig;
        baseConfig.OversampleH = 1;
        baseConfig.OversampleV = 1;
        io.Fonts->AddFontDefault(&baseConfig);

        const auto merge = [&io](const std::filesystem::path &path) {
            std::error_code ec;
            if (!std::filesystem::exists(path, ec)) return false;
            ImFontConfig config;
            config.MergeMode = true;
            config.OversampleH = 1;
            config.OversampleV = 1;
            return io.Fonts->AddFontFromFileTTF(PathToUtf8(path).c_str(), 0.0f, &config) != nullptr;
        };
        merge("assets/fonts/DroidSans.ttf");  // accented Latin, Greek, Cyrillic
        merge("assets/fonts/wt_symbols.ttf"); // game icons (U+2400-26FF, U+F0xx)

        // CJK and Hangul fonts come from the OS
#ifdef _WIN32
        const char *windowsDir = std::getenv("WINDIR");
        const std::filesystem::path fontsDir = std::filesystem::path(windowsDir ? windowsDir : "C:/Windows") / "Fonts";
        const std::filesystem::path cjkFonts[] = {fontsDir / "msyh.ttc", fontsDir / "simsun.ttc", fontsDir / "YuGothR.ttc"};
        const std::filesystem::path hangulFonts[] = {fontsDir / "malgun.ttf", fontsDir / "gulim.ttc"};
#else
        const std::filesystem::path cjkFonts[] = {
            "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
            "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
            "/usr/share/fonts/google-noto-cjk/NotoSansCJK-Regular.ttc",
            "/usr/share/fonts/truetype/wqy/wqy-microhei.ttc",
        };
        const std::filesystem::path hangulFonts[] = {"/usr/share/fonts/truetype/nanum/NanumGothic.ttf"};
#endif
        for (const auto &path: cjkFonts)
            if (merge(path)) break;
        for (const auto &path: hangulFonts)
            if (merge(path)) break;
    }

    void StartRichPresence() {
#ifdef WTPLOTTER_HAS_DISCORD
        if (!g_AppState.prefs.enableDiscordRichPresence) return;
        app_log::info("Initializing Discord SDK...");
        g_AppState.discordClient = std::make_shared<discordpp::Client>();
        g_AppState.discordClient->SetApplicationId(DISCORD_APPLICATION_ID);
        auto &activity = g_AppState.discordActivity;
        activity.SetApplicationId(DISCORD_APPLICATION_ID);
        activity.SetType(discordpp::ActivityTypes::Playing);
        activity.SetName(g_AppState.activityName);
        g_AppState.discordParty.SetId("crew");
        g_AppState.discordAssets.SetLargeImage(g_AppState.presenceImageKey);
        activity.SetAssets(g_AppState.discordAssets);
        g_AppState.discordTimestamps.SetStart(static_cast<uint64_t>(std::time(nullptr)));
        activity.SetTimestamps(g_AppState.discordTimestamps);
        g_AppState.discordClient->UpdateRichPresence(activity, [](const discordpp::ClientResult &result) {
            if (result.Successful()) app_log::info("Rich Presence updated successfully");
            else app_log::error("Rich Presence update failed: " + result.Error());
        });
#else
        app_log::info("Built without the Discord Social SDK: Rich Presence is disabled");
#endif
    }

    void SetUpImGui(SDL_Window *window, SDL_Renderer *renderer) {
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGuiIO &io = ImGui::GetIO();
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
        io.Fonts->TexMaxWidth = 512;
        LoadFonts(io);
        ImGui::StyleColorsDark();

        ImGuiStyle &style = ImGui::GetStyle();
        style.Colors[ImGuiCol_WindowBg].w = 1.0f;
        style.Colors[ImGuiCol_ChildBg].w = 1.0f;
        style.Colors[ImGuiCol_PopupBg].w = 1.0f;
        style.Colors[ImGuiCol_MenuBarBg].w = 1.0f;

        ImGui_ImplSDL3_InitForSDLRenderer(window, renderer);
        ImGui_ImplSDLRenderer3_Init(renderer);
    }

    void DrawAllWindows() {
        DrawStatusBar(); // must come before the dock space
        ImGui::DockSpaceOverViewport(static_cast<ImGuiID>(1), ImGui::GetMainViewport());
        DrawMenuBar();
        DrawReplaysWindow();
        DrawDetailsWindow();
        DrawPlayerWindow();
        DrawPlaybackWindow();
        DrawRichPresenceWindow();
        DrawAboutDialog();
        DrawPreferencesDialog();
    }
} // namespace

int main(int, char *[]) {
    UseExecutableFolderForAssets();
    curl_global_init(CURL_GLOBAL_DEFAULT); // before any thread uses curl
    if (!app_log::init(AppDataFolder() / "logs" / "wt_plotter.log")) std::cerr << "Logger initialization failed\n";

    std::error_code ec;
    std::filesystem::create_directories(AppDataFolder() / "plots", ec);
    OpenReplayDatabase();
    LoadPreferences(g_AppState.prefs);
    i18n::SetLanguage(g_AppState.prefs.language);
    SetNamesLanguage(g_AppState.prefs.language);
    data_update::CheckInBackground();
    StartRichPresence();

    // Join the data update thread before returning
    const auto fail = [](const char *what) {
        app_log::error(std::string(what) + " failed: " + SDL_GetError());
        data_update::Stop();
        replay_db::Close();
        SDL_Quit();
        app_log::shutdown();
        return 1;
    };
    if (!SDL_Init(SDL_INIT_VIDEO)) return fail("SDL_Init");
    const float displayScale = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
    SDL_Window *window = SDL_CreateWindow("WT Plotter", static_cast<int>(600 * displayScale), static_cast<int>(480 * displayScale),
                                          SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!window) return fail("SDL_CreateWindow");
    SDL_Renderer *renderer = SDL_CreateRenderer(window, nullptr);
    if (!renderer) return fail("SDL_CreateRenderer");
    g_AppState.renderer = renderer;
    const bool vsync = SDL_SetRenderVSync(renderer, 1);
    if (!vsync) app_log::warn(std::string("VSync unavailable, pacing frames with a timer: ") + SDL_GetError());

    const Uint32 telemetryEvent = SDL_RegisterEvents(1);
    TelemetryManager telemetry;
    telemetry.Start(TELEMETRY_POLL_INTERVAL, [telemetryEvent](const TelemetryUpdate &) {
        SDL_Event event{};
        event.type = telemetryEvent;
        SDL_PushEvent(&event);
    });

    LoadReplaysFromDisk();
    StartReplayParser();
    server_replay::Start();
    SetUpImGui(window, renderer);
    TraySupport::Init(window);

    bool quit = false;
    while (!quit) {
        TraySupport::Poll();
        if (TraySupport::ConsumeQuitRequest()) quit = true;
#ifdef WTPLOTTER_HAS_DISCORD
        discordpp::RunCallbacks();
#endif
        // Redraw continuously only while something changes on its own
        const auto dataUpdate = data_update::CurrentStatus().state;
        const bool shown = !(SDL_GetWindowFlags(window) & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED));
        const bool animating = shown && (g_AppState.isPlaying || IsReplayParserBusy() || server_replay::Busy() ||
                                         dataUpdate == data_update::Status::State::Checking ||
                                         dataUpdate == data_update::Status::State::Downloading);
        const Uint64 frameStart = SDL_GetTicksNS();
        SDL_Event event;
        if (animating ? SDL_PollEvent(&event) : SDL_WaitEventTimeout(&event, 250)) {
            do {
                ImGui_ImplSDL3_ProcessEvent(&event);
                if (event.type == SDL_EVENT_QUIT) quit = true;
                if (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && event.window.windowID == SDL_GetWindowID(window))
                    TraySupport::HandleWindowClose(); // hides to the tray on Windows, quits elsewhere
                if (event.type == telemetryEvent) {
                    TelemetryUpdate latest;
                    bool any = false;
                    while (telemetry.TryPopUpdate(latest)) any = true;
                    if (any) UpdateRichPresence(latest);
                }
            } while (SDL_PollEvent(&event));
        }

        ImGui_ImplSDLRenderer3_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();
        DrawAllWindows();
        ImGui::Render();
        const ImGuiIO &io = ImGui::GetIO();
        SDL_SetRenderScale(renderer, io.DisplayFramebufferScale.x, io.DisplayFramebufferScale.y);
        SDL_SetRenderDrawColor(renderer, 114, 140, 153, 255);
        SDL_RenderClear(renderer);
        ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer);
        SDL_RenderPresent(renderer);
        if (!vsync && animating) {
            const SDL_DisplayMode *mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window));
            const float hz = mode && mode->refresh_rate > 0.0f ? mode->refresh_rate : 60.0f;
            const auto frameNs = static_cast<Uint64>(1e9 / hz);
            const Uint64 elapsed = SDL_GetTicksNS() - frameStart;
            if (elapsed < frameNs) SDL_DelayPrecise(frameNs - elapsed);
        }
    }

    telemetry.Stop();
    data_update::Stop();
    server_replay::Stop();
    StopReplayParser();
    replay_db::Close();

    if (g_AppState.presenceImageTexture) SDL_DestroyTexture(g_AppState.presenceImageTexture);
    gui_replay::ReleaseMapTextures();
    ImGui_ImplSDLRenderer3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    TraySupport::Shutdown();
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    app_log::shutdown();
    return 0;
}
