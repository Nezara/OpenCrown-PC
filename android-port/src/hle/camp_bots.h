// On by default, DCP_BOT_COOK=0 off: NPC allies cook for themselves in the camp minigame (port of PC port/tools/dcp_run/camp_bots.cpp onto
// the Vita 1.09 sites, notes/map/vita_camp_109.md). Host / offline only; drives only slots that are occupied and
// NPC-flagged, with the game's own touch handlers and commands. US eboot only. Off = nothing is patched.
// DCP_BOT_COOK_SPEED=25..200 (percent, launcher slider) = the player's pace.
// DCP_BOT_LOG=1 logs every step, DCP_BOT_TRACE=1 every pot change; DCP_BOT_SPEED=<x>, DCP_BOT_SEED=<n>: tests.
// Dev builds only (cmake -DDCP_DEV_CAMP=ON): DCP_DEV_CAMP_AT=<vblank>, or DCP_DEV_CAMP_TOWN=<seconds in town without touching the controls>, goes from
// the town to camp DCP_DEV_CAMP=A|B|C once.
#pragma once

namespace hle {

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
}  // namespace hle

namespace guest {
class Memory;
}  // namespace guest

namespace hle {

// Before the guest starts, after transmog_install.
void camp_bots_install(guest::Memory& mem);

}  // namespace hle
