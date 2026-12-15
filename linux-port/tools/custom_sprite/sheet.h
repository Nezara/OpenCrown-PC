// Custom Sprite data model (no GL): class body pages, boxes, layers, merge, install. notes/custom_sprite.md.
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

#include "formats/custom_sprite.h"
#include "formats/mbs.h"
#include "formats/png_io.h"

namespace dcp::sprite {

using formats::Image;

struct Box {
    int child = 0, x0 = 0, y0 = 0, x1 = 0, y1 = 0;  // atlas pixel rect, exclusive
    std::vector<int> ids;                           // part ids sharing this rect
};

struct PageData {
    int child = 0, y = 0, w = 0, h = 0;
    std::vector<uint8_t> bc7;  // linear BC7 (until decoded)
};

struct ClassData {
    int game_class = 0, colour = 0;
    std::string name;
    std::vector<uint8_t> mbs_bytes;
    formats::Mbs mbs;
    std::vector<int> body_slots;  // part texture slots that are body pages (slot == FTX child)
    std::vector<PageData> pages;
    std::vector<PageData> ref_pages;  // weapon / shield atlases (reference only, never edited)
    std::vector<Image> ref_img;       // decoded ref_pages (same order; filled after decoding)
    int sheet_w = 0, sheet_h = 0;
    std::vector<Box> boxes;
    std::map<int, int> box_of_id;
    std::vector<int> box_part;  // per box: body_parts.h part index, -1 = Other
    Image original;  // stacked RGBA sheet of the base colour (filled after decoding)

    bool body_slot(int slot) const;
    bool ref_slot(int slot) const;  // weapon / shield texture slot with a loaded atlas
    const PageData* page(int child) const;
    int ref_index(int child) const;  // index into ref_pages / ref_img, -1 none
    // Sheet coordinates of a box.
    int sx0(const Box& b) const { return b.x0; }
    int sy0(const Box& b) const { return page(b.child)->y + b.y0; }
    std::vector<int> pose_boxes(int motion) const;  // boxes drawn by any frame of the motion
    std::vector<int> playable_motions() const;      // motions with tracks that draw at least one body piece
    formats::custom_sprite::Manifest manifest() const;
};

// Reads <Class>00.mbs + <Class>0N.ftx from the CPK; pages hold linear BC7. Throws on failure.
std::unique_ptr<ClassData> load_class(const std::string& cpk_path, int game_class, int colour);

// Where a pose import ignored paint (outside the pieces): canvas mask of that pose frame, red where it was.
struct OutsidePaint {
    int motion = -1;
    double ticks = 0;
    float scale = 1, ox = 0, oy = 0;  // canvas = (world - origin) * scale
    Image mask;
    size_t count = 0;
};

struct Layer {
    std::string name, path;            // path of the .png / .psd
    Image img;
    std::vector<uint8_t> owns;         // per box
    std::unordered_set<uint32_t> keep; // pixel indices on guide rings still exactly #FF00FF (keep what is underneath)
    bool visible = true;
    std::vector<std::string> warnings;
    OutsidePaint outside;
    int owned_count() const;
};

// Image of the given boxes copied from `src`, transparent elsewhere, plus guide dots when asked.
Image make_layer_image(const ClassData& cd, const Image& src, const std::vector<uint8_t>& owns, bool guides);
bool write_layer(const std::string& png_path, const ClassData& cd, const Image& img, const std::vector<uint8_t>& owns,
                 std::string* err);
std::string layer_txt_path(const std::string& png_path);
// Loads a layer PNG (+ .layer.txt when present). Without a .layer.txt it owns the boxes it paints that no other painted
// box overlaps there, and (with `base`, the sheet it goes on) only where its paint differs from `base`.
// Throws std::runtime_error with a player-facing message.
std::shared_ptr<Layer> load_layer(const std::string& png_path, const ClassData& cd, const Image* base = nullptr);

// Original + visible layers (bottom to top), topmost owner wins per box.
Image merge(const ClassData& cd, const std::vector<std::shared_ptr<const Layer>>& layers);

// Writes <root>/CustomSprite/<Class>/sheet.png + sheet.txt.
bool install(const std::string& root, const ClassData& cd, const Image& merged, std::string* err);

std::string class_dir(const std::string& root, const ClassData& cd);  // <root>/CustomSprite/<Class>
bool make_dirs(const std::string& path);
bool file_exists(const std::string& path);

}  // namespace dcp::sprite
