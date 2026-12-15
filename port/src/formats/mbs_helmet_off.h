// Experimental (element-textures fork): the Fighter without his helmet. Rebuilds player/Fighter00.mbs (and the
// character-select bank Fighter00_select.mbs) so that every
// worn helmet part (ids 1100-1135) is drawn as the bare head (the 4 pieces 1203 back hair, 1201, 1200 face,
// 1202 fringe of IDLE_A cell 190), placed with the helmet part's own texture->position transform x a per-view offset;
// visor inserts, held / dropped / flying helmets are hidden. Pure data transform, no engine code (hook: hle/helmet_off).
// Layout of the result: the input file, with its Cell records rewritten, plus a new PosSet (old records + the head
// placements) and a new Part table appended at the end; header slots 0xc0 / 0xd0 and the counts point at those.
// Every helmet part becomes exactly 4 parts (head pieces, or 4 hidden copies), so cells that morph between each other
// (renderer pairs parts by index) keep matching part runs.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace dcp::formats {

struct HelmetOffStats {
    uint32_t parts_in = 0, parts_out = 0, pos_in = 0, pos_out = 0, cells = 0;
    uint32_t worn_cells = 0, replaced = 0, hidden = 0;
};

// True when `img` is an FMBS whose stem (header 0x80) is "Fighter00.mbs" or "Fighter00_select.mbs" (the smaller
// bank of the character-select preview; same atlas layout, idle cells only, no bare-head pieces of its own).
bool mbs_is_fighter(const uint8_t* img, size_t size);
bool mbs_is_fighter_main(const uint8_t* img, size_t size);  // "Fighter00.mbs" only

// `img` = a little-endian FMBS image, unrelocated (file bytes) or relocated in place at its own address (header byte
// 0x17 bit 2; section pointers are turned back into offsets against `img`). Returns the rebuilt, unrelocated image,
// or an empty vector with the reason in `why` when the file is not the layout this was made for. The bare head and
// the calibration come from Fighter00.mbs: `img` itself, or for Fighter00_select.mbs the image in `ref` (whose
// 4 head UV records are appended to the select bank's UvSet).
std::vector<uint8_t> mbs_helmet_off(const uint8_t* img, size_t size, HelmetOffStats* st, std::string* why,
                                    const uint8_t* ref = nullptr, size_t ref_size = 0) noexcept;

// Elf00.mbs / Elf00_select.mbs: hood pieces hidden (flag 2, DrawCmd_Execute skips them). Her full hair is drawn under
// the hood, so nothing is added and the tables keep their size. Same input and result rules as mbs_helmet_off.
bool mbs_is_elf(const uint8_t* img, size_t size);
bool mbs_is_dwarf(const uint8_t* img, size_t size);      // his helmet wings hidden
bool mbs_is_amazon(const uint8_t* img, size_t size);     // her head feather hidden
bool mbs_is_sorceress(const uint8_t* img, size_t size);  // same treatment: her hat pieces hidden, her hair is complete under it
std::vector<uint8_t> mbs_hood_off(const uint8_t* img, size_t size, HelmetOffStats* st, std::string* why) noexcept;

// Wizard00.mbs / Wizard00_select.mbs: his own hood put ON in every cell with his head, hair hidden. Parts, positions and
// UVs are appended. The select bank takes the hood from Wizard00.mbs in `ref`. Same input and result rules as above.
bool mbs_is_wizard(const uint8_t* img, size_t size);
bool mbs_is_wizard_main(const uint8_t* img, size_t size);  // "Wizard00.mbs" only
std::vector<uint8_t> mbs_wizard_hood(const uint8_t* img, size_t size, HelmetOffStats* st, std::string* why,
                                     const uint8_t* ref = nullptr, size_t ref_size = 0) noexcept;

// One file from a CPK (e.g. <app0>/DRACRO.CPK, "player/Fighter00.mbs"); false on any error. No exceptions escape.
bool cpk_read_file(const std::string& cpk, const std::string& path, std::vector<uint8_t>* out) noexcept;

}  // namespace dcp::formats
