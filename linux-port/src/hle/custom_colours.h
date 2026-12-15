// Experimental (element-textures fork): "Customize", a 6th value of the Color row in the Edit / Create character
// screen (Fighter only). Confirm on it opens a second page in the same list (the game's own EditList, re-texted):
//   Show helmet On-Off / Head / Shoulders / Torso / Arms / Legs (each: the class's 5 colour names) / Back
// The preview on the right updates live. Colour 5 has its own texture: the body FTX name for (Fighter, 5) is
// PLAYER/FIGHTER05.FTX, a resource of its own that the port loads from FIGHTER00.FTX and tags (render/element_swap.h),
// so colour-0 Fighters are untouched; the renderer rebuilds the tagged atlas from the chosen colours.
//
// Per character choice: 5 x 3 bits (colour file 0..4 per element) + bit 15 headgear off + bits 16-18 skin (0 = colour 0,
// n = colour n-1) = one u32 (pack()/unpack(), for a
// later online sync). Stored in <save root>/custom_colours.txt keyed by the hero uid (hero+0x1f6c), written when the
// game commits the edit (End edit / Create). Applied when a Fighter with colour 5 is shown: in the menu the working
// hero's choice, elsewhere the choice of player 1's hero.
// Classes: Fighter and Elf (table in custom_colours.cpp).
// The Edit / select preview (HeroPreview) keeps one live look per class (PLAYER/<CLASS>05.FTX, generic tag, global plan +
// generation; _select banks follow the global headgear switch).
//
// Players in game (and online), each with its own look:
//  - Carry: the choice rides in the hero record padding +0x116 (16 bytes "OCC1", choice, machine nonce, check) of the
//    CREATE_PLAYER request; written into the request's own copy (0x31140, at its memcpy 0x31344), never into the save.
//    The padding travels whole (HeroRecord_Write/Read) and lands in every machine's slot record (0x26820).
//  - Learn: after the slot assign 0x4376e3 the slot record is read; a valid block starts a worker build of that look.
//    No valid block (Vita / Mobile peers, older builds, no choice) = default skin (colour 00).
//  - Keep: the same-class colour re-pick of 0x436fb0 (0x437614) never treats colour 5 as a conflict.
//  - Body name per player (vt+0xac8, 8 vtables): a colour-5 player whose look is built gets PLAYER/<CLASS>05_<key>.FTX
//    (one resource per look, read from <CLASS>00.FTX and tagged with the look key), else the colour-00 name. The name is
//    only asked by RefreshAppearance at scene setup (town entry, quest start, every room / stage change), so a look shows
//    up at the first transition after its build; nothing is reloaded mid-scene.
//  - Headgear per player (vt+0xa78, 8 vtables): headgear choice -> bank alias <bank>_hg.mbs (helmet_off.h); a player whose
//    bound bank name differs is re-bound (0x29ffc0) at the CUSTOMSET refresh calls (0x42c8fc/93d/97e/9cb) once loaded.
// A machine's own heroes are recognised by the nonce and always show the current saved choice.
// Custom Sprite (colour 6, the Color row's 7th value): body FTX PLAYER/<CLASS>06.FTX (read from <CLASS>00.FTX, body textures tagged
// for render/sprite_sheet.h) for the Edit / select preview and for this machine's own heroes in game (their request
// block carries choice 0 + the nonce); every other player with colour 6 gets the colour-00 name.
// Hooks (all byte-checked, see custom_colours.cpp): 0x25370 entry, 0x57cda4, FTX resource vtables (0x5a3470),
// 0x3ae7bf / 0x3ae7c7, 0x3a15de, 0x3aec6f, 0x3aecb8, 0x3ad3df, 0x31344, 0x4376e8, 0x437614, vt+0xac8 / vt+0xa78 slots,
// 0x42c8fc / 0x42c93d / 0x42c97e / 0x42c9cb. DCP_CUSTOMIZE=0 leaves the game untouched.
#pragma once
#include <cstdint>

namespace dcp::custom_colours {

struct Choice {
    int8_t el[6] = {0, 0, 0, 0, 0, 0};  // the class's elements: colour file 0..4; el[5] = skin
    bool helmet_off = false;
};
uint32_t pack(const Choice& c);
Choice unpack(uint32_t v);

// Receives the plan whenever the shown customisation changes (wired to render::element_swap_set_custom).
using PlanSink = void (*)(int game_class, const int8_t colours[6]);
// Per-look builds (wired to render::element_swap_plan_key / _prepare / _ready).
struct Looks {
    uint32_t (*key)(const int8_t plan[6]) = nullptr;
    void (*prepare)(int game_class, uint32_t key) = nullptr;
    bool (*ready)(int game_class, uint32_t key) = nullptr;
    // Custom Sprite, colour 6 (render::sprite_sheet_prepare / _state); both null = no colour 6.
    void (*sprite_prepare)(int game_class) = nullptr;
    int (*sprite_state)(int game_class) = nullptr;
};
void install(uint8_t* eboot_base, PlanSink sink, const Looks& looks);
// The online block (+0x116, "OCC1") is shared with weapon_transmog (choice bits 19..31, weapon_transmog_logic.h).
uint32_t machine_nonce();  // 0 until install() ran
uint32_t block_check(int cls, int32_t uid, uint32_t choice, uint32_t nonce);

}  // namespace dcp::custom_colours
