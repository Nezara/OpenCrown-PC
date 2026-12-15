// Custom Sprite folder contract: <OpenCrown root>/CustomSprite/<Class>/sheet.png + sheet.txt (notes/custom_sprite.md).
#pragma once
#include <string>
#include <vector>

namespace dcp::formats::custom_sprite {

const char* class_folder(int game_class);   // 0 Fighter, 1 Amazon, 2 Elf, 3 Dwarf, 4 Sorceress, 5 Wizard; nullptr otherwise
struct Page { int child = 0, y = 0, w = 0, h = 0; };
struct Manifest { int version = 1; std::string cls; int base_colour = 0; std::vector<Page> pages; };
bool read_manifest(const std::string& path, Manifest& m, std::string* err = nullptr);
bool write_manifest(const std::string& path, const Manifest& m, std::string* err = nullptr);

}  // namespace dcp::formats::custom_sprite
