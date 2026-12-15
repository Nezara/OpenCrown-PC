// Customize headgear for the Vita 1.09 sprite banks (FMBS 0x6e, OpenCrown Mobile).
// Port of port/src/formats/mbs_helmet_off.cpp (PC, FMBS 0x72); same rules, constants and calibration:
// - vita_helmet_off: Fighter00.mbs / Fighter00_select.mbs. Every worn helmet part (ids 1100-1135) becomes the 4 bare-head
//   pieces (1203, 1201, 1200, 1202 of IDLE_A cell 190 of Fighter00.mbs), placed with the helmet part's own
//   texture->position transform x a per-view offset; visor inserts and held / dropped / flying helmets hidden. Every helmet
//   part becomes exactly 4 parts, so morphing cells keep matching part runs.
// - vita_wizard_hood: Wizard00.mbs / Wizard00_select.mbs. His own hood put ON in every cell with his head, hair hidden.
// Format differences handled here: a Vita part has one vertex set (position + atlas-pixel UV + colour per vertex) instead of
// Pro's PosSet / UvSet / colour row, so every new part gets a new vertex set; parts carry no id (vita_mbs_piece_ids gives
// ours; untextured parts are id 0 as on Pro); the atlas is 1024 px, so the PC constants in atlas pixels are converted.
// Result layout: the input with its Cell records rewritten; the vertex-set table grown in place when it is the last section
// (else copied + grown at the end), a new Part table appended; header offsets [1] / [9], counts 0x50 / 0x6e and the data
// size at +4 updated; unrelocated.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace customize {

struct HeadgearStats {
    uint32_t parts_in = 0, parts_out = 0, vsets_in = 0, vsets_out = 0, cells = 0;
    uint32_t worn_cells = 0, replaced = 0, hidden = 0;
};

// FMBS 0x6e bank whose stem (header 0xb4) is "Fighter00.mbs" / "Fighter00_select.mbs" (resp. Wizard00...).
bool vita_is_fighter(const uint8_t* img, size_t size);
bool vita_is_wizard(const uint8_t* img, size_t size);

// `img` = a copy of the bank: unrelocated file bytes, or relocated by the game (header byte 0x17 bit 0x04) at guest
// address `guest_base` (its 13 section pointers are turned back into offsets first). The bare head / hood come from the
// main bank: `img` itself, or for the select bank the main bank in `ref` (same rules, `ref_guest_base`). Returns the
// rebuilt, unrelocated bank, or empty with the reason in `why` when the layout is not the one this was made for.
std::vector<uint8_t> vita_helmet_off(const uint8_t* img, size_t size, std::string* why, const uint8_t* ref = nullptr,
                                     size_t ref_size = 0, uint32_t guest_base = 0, uint32_t ref_guest_base = 0,
                                     HeadgearStats* st = nullptr) noexcept;
std::vector<uint8_t> vita_wizard_hood(const uint8_t* img, size_t size, std::string* why, const uint8_t* ref = nullptr,
                                      size_t ref_size = 0, uint32_t guest_base = 0, uint32_t ref_guest_base = 0,
                                      HeadgearStats* st = nullptr) noexcept;

}  // namespace customize
