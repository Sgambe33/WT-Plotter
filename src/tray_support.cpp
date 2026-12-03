#include "tray_support.h"
#include "logger.h"

#ifdef _WIN32
extern "C" {
#include "tray.h"
}

#include <atomic>

namespace TraySupport {
    namespace {
        SDL_Window *g_window = nullptr;
        std::atomic<bool> g_quitRequested{false};
        bool g_initialized = false;

        constexpr auto TRAY_ICON_PATH = "assets/icon.ico";
        constexpr auto SHOW_LABEL = "Show";
        constexpr auto HIDE_LABEL = "Hide";
        constexpr int SHOW_HIDE_ITEM = 0; // index of the Show/Hide entry in g_menu

        void BringWindowToFront() {
            if (!g_window) {
                return;
            }
            SDL_ShowWindow(g_window);
            SDL_RaiseWindow(g_window);
        }

        void HideToTray() {
            if (!g_window) {
                return;
            }
            SDL_HideWindow(g_window);
        }

        void OnTrayIconClicked(struct tray *tray) {
            (void) tray;
            BringWindowToFront();
        }

        void OnShowHideClicked(struct tray_menu_item *item) {
            if (!g_window || !item) {
                return;
            }

            if (SDL_GetWindowFlags(g_window) & SDL_WINDOW_HIDDEN) {
                BringWindowToFront();
                item->text = HIDE_LABEL;
            } else {
                HideToTray();
                item->text = SHOW_LABEL;
            }

            struct tray *tray = tray_get_instance();
            if (tray != nullptr) {
                tray_update(tray);
            }
        }

        void OnQuitClicked(struct tray_menu_item *item) {
            (void) item;
            g_quitRequested.store(true);
        }

        struct tray_menu_item g_menu[4]{};
        struct tray g_tray{};

        void BuildTrayMenu() {
            g_menu[SHOW_HIDE_ITEM].text = HIDE_LABEL;
            g_menu[SHOW_HIDE_ITEM].cb = OnShowHideClicked;
            g_menu[1].text = "-"; // separator
            g_menu[2].text = "Quit";
            g_menu[2].cb = OnQuitClicked;
            g_menu[3].text = nullptr; // end of menu

            g_tray.icon_filepath = TRAY_ICON_PATH;
            g_tray.tooltip = "WT Plotter";
            g_tray.cb = OnTrayIconClicked;
            g_tray.menu = g_menu;
        }
    }

    bool Init(SDL_Window *window) {
        g_window = window;
        BuildTrayMenu();

        if (tray_init(&g_tray) < 0) {
            // Fallback without custom icon path if assets/icon.ico is missing.
            g_tray.icon_filepath = nullptr;
            if (tray_init(&g_tray) < 0) {
                app_log::warn("Failed to initialize tray icon");
                return false;
            }
        }

        g_initialized = true;
        app_log::info("Tray initialized");
        return true;
    }

    void Poll() {
        if (!g_initialized) {
            return;
        }

        if (tray_loop(0) != 0) {
            g_quitRequested.store(true);
        }
    }

    void HandleWindowClose() {
        HideToTray();
        g_menu[SHOW_HIDE_ITEM].text = SHOW_LABEL;

        struct tray *tray = tray_get_instance();
        if (tray != nullptr) {
            tray_update(tray);
        }
    }

    bool ConsumeQuitRequest() {
        return g_quitRequested.exchange(false);
    }

    void Shutdown() {
        if (!g_initialized) {
            return;
        }

        tray_exit();
        g_initialized = false;
        app_log::info("Tray shutdown");
    }
}

#else

// No tray outside Windows: closing the window quits
namespace TraySupport {
    namespace {
        SDL_Window *g_window = nullptr;
        bool g_quitRequested = false;
    }

    bool Init(SDL_Window *window) {
        g_window = window;
        return false;
    }

    void Poll() {}

    void HandleWindowClose() { g_quitRequested = true; }

    bool ConsumeQuitRequest() {
        const bool requested = g_quitRequested;
        g_quitRequested = false;
        return requested;
    }

    void Shutdown() { g_window = nullptr; }
}

#endif

