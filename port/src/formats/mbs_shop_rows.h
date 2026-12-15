// Experimental (weapon-transmog fork): a 6-row frame for Morgan's shop menu, built from stage/Menu_<lang>.mbs itself.
// The shop menu frame is motions SHOP_0 / SHOP_1 / SHOP_2 (open / idle / close): track 0 = the banner (cells 69 -> 70,
// 70 -> 68), tracks 1..5 = one row plate each. The Inn's INN_0..2 draw the same banner 6 rows long (cells 75 / 76) with a
// 6th plate track. Three motions are appended (copies of SHOP_0..2 with a 7th track = the Inn's 6th plate, and track 0
// on three new cells = the Inn's banner with the shop's emblem parts); the close cell fades like cell 68 (its colour sets
// mapped from cell 70 -> 68). No new vertices, UVs or colours: new part records point at existing ones.
// Layout of the result: the input, then grown copies of the Part, Cell, Frame, Track and Motion tables at the end; the
// header points at those. Every existing index stays valid. Map: notes/map/morgan_shop.md 5.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace dcp::formats {

struct ShopRows {
    int open = -1, idle = -1, close = -1;  // the new motion ids (SHOP6_0 / SHOP6_1 / SHOP6_2)
};

// Stem (header 0x80) "Menu_" + 2 letters + ".mbs".
bool mbs_is_menu(const uint8_t* img, size_t size);

// `img` = little-endian FMBS, unrelocated or relocated in place (header byte 0x17 bit 2). Returns the rebuilt,
// unrelocated image, or empty with the reason in `why` when the file does not have the expected shape.
std::vector<uint8_t> mbs_shop_six_rows(const uint8_t* img, size_t size, ShopRows* out, std::string* why) noexcept;

}  // namespace dcp::formats
