// Body-part export (all pieces of one body part side by side, PSD + .parts.txt), the full sheet as a PSD, loading any
// supported file as a layer, the per-colour project file and the whole-sheet recolour. notes/custom_sprite.md.
#pragma once
#include <memory>
#include <string>
#include <vector>

#include "custom_sprite/sheet.h"

namespace dcp::sprite {

// ---- body-part export ----
struct PartsCell {
    int id = 0, box = -1, x = 0, y = 0;                  // canvas position of the box's top-left
    int bchild = 0, bx0 = 0, by0 = 0, bx1 = 0, by1 = 0;  // box as written in the .parts.txt
};
struct PartsLayout {
    std::string cls, part_name;
    int colour = 0, part = -1, w = 0, h = 0;
    std::vector<PartsCell> cells;
};

std::vector<int> part_boxes(const ClassData& cd, int part);  // part -1 = Other
PartsLayout make_parts_layout(const ClassData& cd, int part);
std::string parts_txt_path(const std::string& path);  // <name>.psd / .png -> <name>.parts.txt
bool write_parts_txt(const std::string& path, const PartsLayout& p, std::string* err);
bool read_parts_txt(const std::string& path, PartsLayout& p, std::string* err);
bool export_parts(const std::string& psd_path, const ClassData& cd, const Image& sheet, const PartsLayout& p, std::string* err,
                  Image* composite = nullptr);
// A .psd or flattened .png with its .parts.txt -> a layer owning the boxes that changed. Throws runtime_error.
std::shared_ptr<Layer> import_parts(const std::string& path, const ClassData& cd, const Image& sheet);

// ---- full sheet as PSD: sheet, boxes (ignored), piece numbers (ignored), Paint here ----
bool export_sheet_psd(const std::string& psd_path, const ClassData& cd, const Image& sheet, std::string* err);
// Composites the visible non-ignored layers; owns the boxes that differ from `base`. Throws runtime_error.
std::shared_ptr<Layer> import_sheet_psd(const std::string& path, const ClassData& cd, const Image& base);

// ---- any layer file ----
// Picks the importer by extension and sidecar (.pose.txt, .parts.txt, .layer.txt). `base` = the sheet under it.
std::shared_ptr<Layer> load_any(const std::string& path, const ClassData& cd, const Image& base);
std::vector<std::string> watch_paths(const std::string& path);  // the file and every sidecar it may have

// ---- project: ordered layer files + visibility, per class and colour ----
struct ProjectEntry { std::string path; bool visible = true; };
std::string project_path(const std::string& work_dir, int colour);
bool write_project(const std::string& path, const ClassData& cd, const std::vector<ProjectEntry>& e, std::string* err);
bool read_project(const std::string& path, const ClassData& cd, std::vector<ProjectEntry>& e);

// ---- recolour ----
struct Recolour {
    int target = -2;  // -2 all, -1 Other, else body part
    float hue = 0;    // degrees
    float sat = 0, bright = 0, contrast = 0;  // -100..100 (%)
    float tint[3] = {1, 1, 1};
    float tint_strength = 0;  // 0..1
    bool identity() const { return hue == 0 && sat == 0 && bright == 0 && contrast == 0 && tint_strength == 0; }
};
bool recolour_target(const ClassData& cd, int box, int target);
// The sheet with the target boxes recoloured (alpha untouched); owns = target boxes whose pixels changed.
Image recolour(const ClassData& cd, const Image& sheet, const Recolour& r, std::vector<uint8_t>* owns);

}  // namespace dcp::sprite
