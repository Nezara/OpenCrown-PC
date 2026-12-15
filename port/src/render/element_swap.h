// Experimental (element-textures fork): per-element player colours. A class's colour variants are whole atlases with
// one shared layout, so an element (legs, head, ...) can take its pieces from another variant's atlas at upload time.
// Classes: Fighter (0), Elf (2), Dwarf (3), Sorceress (4).
//
// Two users:
//  - Customize (colour 5, hle/custom_colours.h): the game loads a private copy of Fighter00.ftx for colour 5 whose
//    first 16 pixel bytes of every texture are kCustomTag (written into the game's file buffer before the GPU copy).
//    A texture whose linear data starts with the tag and hashes to one of those tagged atlases is rebuilt here: the
//    tag block is restored from colour 00, then each element's pieces are copied from the chosen colour's atlas.
//    The choice is live: element_swap_set_custom() bumps a generation and the backend re-uploads such textures.
//  - DCP_ELEMENT_SWAP="legs=3,head=1" (dev): patches the real colour atlases 00..04 the same way (variant file 0..4).
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

namespace dcp::render {

constexpr int kCustomElements = 6;  // the class's Customize colour rows, the last one = skin (colour file 0..4 each)
inline constexpr uint8_t kCustomTag[16] = {'O', 'C', 'c', 'u', 's', 't', 'o', 'm', 0x5a, 0xa5, 0x3c, 0xc3, 'F', '0', '5', 0};

// Remembers <app0>/DRACRO.CPK; the class sprite and colour atlases are read on first need. With DCP_ELEMENT_SWAP set,
// also prepares the dev plan for the real colour atlases.
void element_swap_init(const std::string& app0);

// Called with a linear (detiled) texture just before upload; patches it in place when it is a known class atlas.
// Returns true for a Customize atlas (its content depends on element_swap_generation()). Never builds and never waits
// on a build: a look that is not built yet goes up as the stock colour (the edit screen: the previous preview look)
// and the generation bump after its build re-uploads it.
bool element_swap_apply(uint8_t* data, size_t size, int width, int height, bool bc7);

// Customize plan: colour file 0..4 per element (0 = the base, colour 00). Changing it bumps the generation.
// (Edit-screen preview: the generic tag, one live plan per class.) Only posts the build: the class tables and the look
// are built on the preview worker, which a player's look (look worker) never queues in front of.
void element_swap_set_custom(int game_class, const int8_t colours[kCustomElements]);
uint64_t element_swap_generation();

// Per-look atlases (players in game, online): a look = class + plan key (plan[e] << 3e, e < kCustomElements). The FTX
// of such a look carries element_swap_look_tag(key) instead of kCustomTag: same first 11 bytes, byte 11 = 0xc4, bytes
// 12..15 = key. element_swap_prepare() builds every atlas of that look on a worker thread (the expensive part); the
// upload then only copies the finished buffer. element_swap_ready() = built at least once (the body-name hook hands out
// the look's name only then, so a look appears at the next scene setup after its build).
inline constexpr uint8_t kLookTagMark = 0xc4;
inline void element_swap_look_tag(uint8_t out[16], uint32_t key) {
    for (int i = 0; i < 11; ++i) out[i] = kCustomTag[i];
    out[11] = kLookTagMark;
    for (int i = 0; i < 4; ++i) out[12 + i] = uint8_t(key >> (8 * i));
}
uint32_t element_swap_plan_key(const int8_t plan[kCustomElements]);
void element_swap_prepare(int game_class, uint32_t key);
bool element_swap_ready(int game_class, uint32_t key);

}  // namespace dcp::render
