// Started by Steam: X11 (XWayland) before Wayland, so Steam sees our window. SDL 3.4 picks native Wayland on
// compositors with fifo-v1 (e.g. KDE Plasma 6), and Steam then cannot tie the window to the game: Steam Input keeps
// the desktop controller configuration (bug report 34, Fedora 44 KDE). Only when the player has not chosen a driver
// (SDL_VIDEO_DRIVER, e.g. "wayland" in Steam's launch options) and an X server is there ($DISPLAY); set in the
// environment, so the launcher's dcp_run inherits it. Call before SDL_Init(SDL_INIT_VIDEO).
#pragma once
#include <cstdlib>
#include <cstring>

inline bool steam_video_env_on(const char* k) {
    const char* v = std::getenv(k);
    return v && *v && std::strcmp(v, "0") != 0;
}

// True when it set the driver order.
inline bool steam_prefer_x11() {
    const bool steam = steam_video_env_on("SteamGameId") || steam_video_env_on("SteamAppId") ||
                       steam_video_env_on("SteamDeck");
    const char* chosen = std::getenv("SDL_VIDEO_DRIVER");
    if (!steam || (chosen && *chosen) || !steam_video_env_on("DISPLAY")) return false;
    return setenv("SDL_VIDEO_DRIVER", "x11,wayland", 0) == 0;
}
