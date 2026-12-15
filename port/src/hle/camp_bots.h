// NPC allies cook for themselves in the camp minigame. On by default; DCP_BOT_COOK=0 (launcher option) = off.
// Map: notes/map/camp_cooking.md. Host / offline only; drives only slots that are occupied and NPC-flagged.
// DCP_BOT_COOK_SPEED=25..200 (percent, launcher slider) = the player's pace.
// DCP_BOT_LOG=1 logs every step; DCP_BOT_SPEED=<x>, DCP_BOT_SEED=<n>, DCP_BOT_TRACE=1: tests.
#pragma once
#include <cstdint>

namespace dcp::camp_bots {

// Player's pace (launcher "Ally cooking speed", DCP_BOT_COOK_SPEED): percent of the approved pace, 25..200, higher =
// faster; missing or not a number = 100. Read once at install; host / offline only (a guest's bots never run).
inline int cook_speed_percent(const char* v) {
    if (!v || !*v) return 100;
    int n = 0;
    const char* p = v;
    for (; *p >= '0' && *p <= '9'; ++p) n = n < 100000 ? n * 10 + (*p - '0') : n;
    if (p == v || (*p && !(*p == '%' && !p[1]))) return 100;
    return n < 25 ? 25 : n > 200 ? 200 : n;
}
// Frames for a step of n reference frames at `speed` (the tuned pace) x pct / 100; at least 1. pct 100 = the tuned pace exactly.
inline int cook_frames(float n, float speed, int pct) {
    const int f = int(n / (speed * (float(pct) / 100.f)) + 0.5f);
    return f < 1 ? 1 : f;
}

// Byte-checks eboot 0x428f17 (Act::Mode2_Play's first call) and sends it through a relay: game thread, once per mode-2 Act
// frame. `frame` (dev builds: dev_camp.h) runs there too and installs the relay even when the bots are off.
void install(uint8_t* eboot_base, void (*frame)(uint64_t act) = nullptr);

}  // namespace dcp::camp_bots
