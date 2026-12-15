#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include <pthread.h>

class SdlInputPump;

struct RenderOptions {
    bool window = false;                                    // show the window (else hidden: screenshots only)
    std::vector<std::pair<uint64_t, std::string>> shots;    // (vblank, png path), ascending
    bool fullscreen = false;                                // borderless desktop fullscreen (with window)
    int width = 1280, height = 720;                         // initial window size
    SdlInputPump* input = nullptr;                          // live keyboard/mouse/gamepad source, or null
    std::string input_dir;                                  // folder of input.ini (button-prompt labels)
    std::string renderer = "auto";                          // auto (SDL GPU, OpenGL fallback) | gpu | gl
    bool vsync = false;                                     // vsync present; on a ~60 Hz display the game follows it
    bool fsr = false;                                       // FSR 1 upscale when the window is larger (SDL GPU only)
    float sharpness = -1;                                   // RCAS sharpening stops (0 = sharpest), < 0 = off
    float scale = 1;                                        // render targets at scale x the game's size
    bool scale_window = false;                              // scale = the window's size / the game's (overrides scale)
    int game_w = 1920, game_h = 1080;                       // the game's output size (3840x2160 with --4k)
};

// Runs on the process main thread until the game exits or the window closes (calls finish, never returns normally).
// game_thread: the eboot entry thread; once it has returned, the loop joins it and calls finish(0).
int run_render_loop(const RenderOptions& o, pthread_t game_thread, void (*finish)(int));
