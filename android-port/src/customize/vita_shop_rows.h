// Transmogrify (Mobile): a 6-row frame for Morgan's shop menu, built from the Vita's stage/Menu.mbs (FMBS 0x6e) itself.
// Same idea as the PC's port/src/formats/mbs_shop_rows.h: SHOP_0..2 (open / idle / close) get copies SHOP6_0..2 with a
// 7th track (the Inn's 6th row plate) and track 0 on three new banner cells = the Inn's 6-row banner with the shop's
// emblem. Vita parts carry no part id: parts are matched by (flags, texture, UV rect). Colours live in the vertex sets,
// so the close cell's faded pieces get new vertex sets (colours mapped like the shop's own idle -> close cells).
// Map: notes/map/vita_transmog_109.md 4.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace customize {

struct ShopRows {
    int open = -1, idle = -1, close = -1;  // new motion ids (SHOP6_0..2)
};

// Stem (header 0xb4) "Menu.mbs" or "Menu_" + 2 letters + ".mbs".
bool vita_mbs_is_menu(const uint8_t* img, size_t size);

// `img` = the bank, unrelocated, or relocated in place at guest address `guest_base` (header byte 0x17 bit 2). Returns
// the rebuilt, unrelocated image, or empty with the reason in `why`.
std::vector<uint8_t> vita_shop_six_rows(const uint8_t* img, size_t size, uint32_t guest_base, ShopRows* out, std::string* why) noexcept;

}  // namespace customize
