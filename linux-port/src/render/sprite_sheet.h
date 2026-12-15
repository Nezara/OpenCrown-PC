// Experimental: "Custom Sprite" (colour 6, hle/custom_colours.h). The colour-6 body FTX is a resource of its own read
// from <CLASS>00.FTX; its body textures carry sprite_sheet_tag(class, child). At upload such a texture gets the class's
// sheet (<root>/CustomSprite/<Class>/sheet.png + sheet.txt, notes/custom_sprite.md), encoded to BC7 on a worker and
// cached in sheet.cache. No usable sheet = the colour-00 atlas. Body only: child 0, Dwarf also child 1.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

namespace dcp::render {

inline constexpr uint8_t kSpriteTagHead[12] = {'O', 'C', 's', 'p', 'r', 'i', 't', 'e', 0x96, 0x69, 0x5a, 0xa5};
inline constexpr uint8_t kSpriteTagEnd[2] = {0x7e, 0x81};
inline void sprite_sheet_tag(uint8_t out[16], int game_class, int child) {
    for (int i = 0; i < 12; ++i) out[i] = kSpriteTagHead[i];
    out[12] = uint8_t(game_class), out[13] = uint8_t(child), out[14] = kSpriteTagEnd[0], out[15] = kSpriteTagEnd[1];
}
inline bool sprite_body_child(int game_class, int child) { return child == 0 || (game_class == 3 && child == 1); }

// app0 = the dump folder (DRACRO.CPK), root = the OpenCrown folder (CustomSprite/ lives there).
void sprite_sheet_init(const std::string& app0, const std::string& root);
// Any thread: only posts a (re)check of the class's sheet to the worker.
void sprite_sheet_prepare(int game_class);
// 1 = sheet in use, -1 = none / not usable, 0 = not known yet.
int sprite_sheet_state(int game_class);
// Render thread, linear texture before upload. True for a tagged Custom Sprite texture (content follows
// sprite_sheet_generation()). Never waits on a build.
bool sprite_sheet_apply(uint8_t* data, size_t size, int width, int height, bool bc7);
uint64_t sprite_sheet_generation();

}  // namespace dcp::render
