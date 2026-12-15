// Started by Steam, SDL hides the real controllers listed in SDL_GAMECONTROLLER_IGNORE_DEVICES and shows Steam
// Input's virtual gamepad instead. When Steam sets that list but no virtual gamepad is there for us (bug report
// 2026-11-16: AppImage as a non-Steam game, Xbox / 8BitDo / Steam Controllers, no controller in game), the game sees
// none at all. Then drop the list and use the real controllers. Call right after SDL_INIT_GAMEPAD; true when it
// switched. Always logs the Steam controller environment once (stderr -> logs/last_run.log).
#pragma once
#include <SDL3/SDL.h>
#include <cstdio>
#include <cstdlib>

inline int steam_pads_count() {
    int n = 0;
    if (SDL_JoystickID* ids = SDL_GetGamepads(&n)) SDL_free(ids);
    return n;
}

inline bool steam_pads_fallback(const char* who) {
    const char* ignore = std::getenv("SDL_GAMECONTROLLER_IGNORE_DEVICES");
    if (!ignore || !*ignore) return false;
    const char* allow = std::getenv("SDL_GAMECONTROLLER_ALLOW_STEAM_VIRTUAL_GAMEPAD");
    const char* info = std::getenv("SteamVirtualGamepadInfo");
    const int n = steam_pads_count();
    std::fprintf(stderr, "%s: Steam hides controllers [%s], virtual gamepad allowed %s, info %s, %d gamepad(s)\n", who,
                 ignore, allow && *allow ? allow : "-", info && *info ? "yes" : "no", n);
    if (n > 0) return false;
    SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
    SDL_SetHintWithPriority(SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES, "", SDL_HINT_OVERRIDE);
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) {
        std::fprintf(stderr, "%s: gamepads unavailable: %s\n", who, SDL_GetError());
        return false;
    }
    std::fprintf(stderr, "%s: no Steam virtual gamepad, using the real controllers: %d gamepad(s)\n", who,
                 steam_pads_count());
    return true;
}
