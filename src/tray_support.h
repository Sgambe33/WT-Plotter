#pragma once

// System tray icon (Windows only): closing the main window hides it to the tray.

#include <SDL3/SDL.h>

namespace TraySupport {
    // False when there is no tray
    bool Init(SDL_Window *window);
    // Call once per frame
    void Poll();
    void HandleWindowClose();
    bool ConsumeQuitRequest();
    void Shutdown();
}
