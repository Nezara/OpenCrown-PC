// Customize look builder for the Vita colour atlases (Mobile).
// Port of the PC element_swap build: a look = colour 00's atlas (sprite child 0, the only sheet the colour files vary)
// with each element's pieces copied from the chosen colour file, then the per-pixel masks (skin, Dwarf armour, Amazon
// outfit, Wizard belt). Pieces = our part ids through the bank's piece table (vita_mbs.h). Pixel distances of the masks
// are the PC values scaled to the atlas size. No threads here: the caller runs build() on its worker.
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace customize {

constexpr int kCustomElements = 6;  // Customize colour rows per class, the last one = skin (colour file 0..4 each)

// Game class numbers: 0 Fighter, 1 Amazon, 2 Elf, 3 Dwarf, 4 Sorceress, 5 Wizard.
const char* class_name(int game_class);

// Reads one file of the app0 stack ("player/Fighter01.ftx"); empty = missing.
using FileReader = std::function<std::vector<uint8_t>(const std::string&)>;

struct ClassLook;  // per class: pieces, source atlases (loaded on first need), masks

struct BuiltLook {
    std::vector<uint8_t> swizzled;  // the game's texture bytes for sprite child 0 (same size/format as colour 00's)
    size_t pieces = 0;              // pieces copied (log)
};

class LookBuilder {
public:
    explicit LookBuilder(FileReader read);
    ~LookBuilder();
    // Loads the class bank + colour 00 (once). "" or why Customize is off for the class.
    std::string load_class(int game_class);
    // plan: colour file 0..4 per element. Needs load_class() first.
    std::string build(int game_class, const int8_t plan[kCustomElements], BuiltLook& out);
    // Drops the class's source atlases and masks (memory), keeps nothing loaded for it.
    void unload_class(int game_class);
    // Where colour 00's child-0 texture sits in Fighter00.ftx etc. (offset of the GXT data, size), after load_class.
    bool base_texture(int game_class, uint32_t& off, uint32_t& size) const;

private:
    FileReader read_;
    std::unique_ptr<ClassLook> cls_[6];
};

uint32_t plan_key(const int8_t plan[kCustomElements]);  // plan[e] << 3e, as PC element_swap_plan_key

}  // namespace customize
