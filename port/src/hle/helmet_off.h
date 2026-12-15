// Experimental (element-textures fork): Fighter without his helmet. The sprite banks player/Fighter00.mbs (the
// in-game Fighter, all five colours) and player/Fighter00_select.mbs (character-select preview) are swapped for
// rebuilt copies whose worn helmet parts are the bare head and whose held / dropped / flying helmets are hidden
// (formats/mbs_helmet_off.h). The select bank takes the head from Fighter00.mbs, read from <app0>/DRACRO.CPK.
// Hook: the `call Fmbs_RelocateAndSwap` (0x57a520) inside MbsRes_OnLoaded (0x572c30, the only caller); after the
// engine relocates the loaded file, a Fighter bank resource gets res+0x158 (the header pointer every MBS user reads)
// pointed at the rebuilt, relocated copy. The engine keeps owning and freeing its own buffer (res+0xf8).
// On at start with DCP_HELMET_OFF=1. set_enabled() switches it live: every Fighter bank resource loaded so far is
// re-pointed (both images have the same cells / frames / motions; the rebuilt one is cached and never freed), so no
// reload is needed.
#pragma once
#include <cstdint>

namespace dcp::helmet_off {

void install(uint8_t* eboot_base);  // skipped (and logged) when the expected bytes are not at the hook site
// game_class 0 Fighter (helmet), 2 Elf (hood), 4 Sorceress (hat), 3 Dwarf (helmet wings): those hide pieces, formats::mbs_hood_off.
// Safe from any thread.
void set_enabled(int game_class, bool on);
bool enabled(int game_class);

// Per player (custom_colours, online): a bank requested under the alias name "<bank>_hg.mbs" (e.g.
// player/Fighter00_hg.mbs; the SetPath hook reads the plain file) always gets the headgear variant; once per-player mode
// is on, the plain main banks (<Class>00.mbs) keep the game's look (except DCP_HELMET_OFF=1 for the Fighter) and
// set_enabled() only switches the other banks (the _select preview banks of the Edit / select screens).
constexpr const char* kAliasTag = "_hg";
void set_per_player(bool on);

// Other users of this load hook (weapon_transmog's shop frame): called for every relocated MBS that is not a player
// bank; a non-zero result (a relocated image that stays alive) becomes the resource's header pointer.
using LoadedHook = uint64_t (*)(const uint8_t* buf, uint64_t res);
void add_loaded_hook(LoadedHook hook);

}  // namespace dcp::helmet_off
