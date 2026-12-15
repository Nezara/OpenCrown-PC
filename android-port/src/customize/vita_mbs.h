// Customize: FMBS version 0x6e (Vita 1.09 sprite banks).
// Header 0xe4: u32 parts @0x50, u16 counts @0x5a.., 13 u32 section offsets @0x80 (0 = absent), stem name @0xb4.
// Sections: [0] Q3D 80 B, [1] Part 12 B (+0 flags, +2 blend, +3 FTX child, +0xa u16 vertex set), [2] aux 8 B,
// [3] Cell 28 B (+0x10 u32 first part, +0x16 u16 part count), [4] Transform 36 B, [5] Frame 32 B, [6] Motion 48 B,
// [7] Track 20 B, [9] vertex sets 120 B = 6 x {f32 x, f32 y, u32 rgba, f32 u, f32 v} (UV in atlas pixels).
// Vita parts carry no piece id: customize_pieces.h gives ours per distinct piece (first-appearance order).
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace customize {

constexpr uint16_t kNoPiece = 0xffff;

struct VitaMbs {
    const uint8_t* b = nullptr;
    size_t size = 0;
    uint32_t off[13] = {};
    uint32_t parts = 0, cells = 0, vsets = 0;

    static constexpr size_t kHeader = 0xe4, kPartStride = 12, kCellStride = 28, kVsetStride = 120, kVertStride = 20;
    static constexpr int kSecPart = 1, kSecCell = 3, kSecVset = 9;

    const uint8_t* part(uint32_t i) const { return b + off[kSecPart] + size_t(i) * kPartStride; }
    uint8_t part_flags(uint32_t i) const { return part(i)[0]; }
    uint8_t part_child(uint32_t i) const { return part(i)[3]; }
    uint16_t part_vset(uint32_t i) const;
    uint32_t cell_first(uint32_t c) const;
    uint16_t cell_count(uint32_t c) const;
    float vert(uint16_t vs, int v, int k) const;  // k: 0 x, 1 y, 3 u, 4 v (floats); vertex 0 = centre, 1..4 corners
    std::string stem() const;
};

// Checks the header and section bounds; "" or why not.
std::string vita_mbs_open(VitaMbs& m, const uint8_t* b, size_t size);
bool vita_mbs_is(const uint8_t* b, size_t size);  // "FMBS" version 0x6e

struct Rect { int child, x0, y0, x1, y1; bool operator<(const Rect& o) const; bool operator==(const Rect& o) const; };
Rect part_rect(const VitaMbs& m, uint32_t part);  // UV pixel rect of the fan corners; child -1 = untextured

// Our piece id for every part (kNoPiece for untextured parts), when the bank's stem has a table and the bank's pieces
// hash to it. "" or why not (another dump / region: Customize then stays off for that class).
std::string vita_mbs_piece_ids(const VitaMbs& m, std::vector<uint16_t>& ids);

}  // namespace customize
