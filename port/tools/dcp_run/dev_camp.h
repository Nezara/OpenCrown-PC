// Dev only (DCP_DEV_CAPTURE builds; make-zip.sh refuses those): F8 in town starts a camp round (Camp_A/B/C, the cooking
// scene) without playing a dungeon first. Map: notes/map/camp_entry.md (5. Recommended trigger).
//
// The call at eboot 0x428f17 (Act::Mode2_Play's first call, 0x58dbc0) goes through a relay that runs tick(act) on the
// game thread every mode-2 Act frame. A pending F8 request fires RequestSetupScene 0x32250(gs, "round/Camp_X.brb",
// -1, 0, nullptr) (the call the game uses to start the Tutorial) when: Act mode 2, round 9 (town), no scene change
// pending, labyrinth flag Act+0xa4 clear, host or offline. Otherwise one log line names the failed guard and the
// request is dropped. DCP_DEV_CAMP=A|B|C picks the camp (default A). Log prefix "[dev-camp]"; every round change seen
// in the tick is logged (11..13 = camp, 9 = town). DCP_DEV_CAMP_AT=<vblank> (scripted runs, no keyboard): one request
// at the first mode-2 frame from that vblank on, same guards. A request not served within ~5 s is dropped as stale.
#pragma once
#include <cstdio>
#include <cstdint>

namespace dcp::dev_camp {

void install(uint8_t* eboot_base);  // reads the switches; calls install_log
void frame(uint64_t act);           // game thread, every mode-2 Act frame: passed to camp_bots::install (hle/camp_bots.h)
void request();                     // F8 (render thread): sets the request flag only

// DCP_DEV_CAMP_LOG=1 (dev_camp_log.cpp, quiet without it): "[dev-camp]" lines for the cooking minigame through
// checked vtable-slot swaps: every CampObj REQUEST/NOTIFY sent and executed (state, flags, player, cursor op, link,
// raw payload, caller of SendRequest 0x37d850), COOK_STATE_UP/SHARE, EAT_UPDATE, the camp commands (ADDSCORE,
// ADDBUFFDISP, REST_TIME_ZERO, CURSOR_ON_OFF), CampObj state changes with return addresses, the first caller of each
// touch-interface slot, cursor grip/click events, and once at cooking start a table of camp objects and player slots.
void install_log(uint8_t* eboot_base);

// Log lines of the camp code (game thread).
__attribute__((format(__MINGW_PRINTF_FORMAT, 1, 2))) void out(const char* f, ...);
void flush_out();

}  // namespace dcp::dev_camp
