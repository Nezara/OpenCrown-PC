// Assembled-pose export (PSD, one layer per piece) and import back onto the sheet pieces. notes/custom_sprite.md.
#pragma once
#include <array>
#include <memory>
#include <string>
#include <vector>

#include "custom_sprite/sheet.h"
#include "dcp_viewer/anim.h"

namespace dcp::sprite {

struct PoseVert { float x = 0, y = 0, u = 0, v = 0; };  // canvas pixels, atlas UV
struct PosePiece {
    int id = 0, slot = 0, box = -1;
    bool ref = false;  // weapon / shield: reference art, never painted (box stays -1)
    int bchild = 0, bx0 = 0, by0 = 0, bx1 = 0, by1 = 0;  // box as written in the .pose.txt
    std::array<PoseVert, 5> v;  // fan: centre, corners 1..4
};
struct Pose {
    std::string cls, motion_name;
    int colour = 0, motion = 0, w = 0, h = 0;
    double ticks = 0;
    float scale = 1, ox = 0, oy = 0;  // canvas = (world - origin) * scale
    std::vector<PosePiece> pieces;    // draw order (first = bottom)
};

// PSD layer names: "<Part> · piece <id>"; the id is found by "piece <digits>" at the end, so old "piece <id>" works too.
std::string piece_layer_name(const ClassData& cd, int id);
int piece_id_from_name(const std::string& name);  // -1 when none
// Layers never read as paint: "box ...", "ref ...", "... (ignored)".
bool ignored_layer(const std::string& name);

// The body pieces (and weapon / shield reference parts) of one emitted frame, laid out on a canvas at about 1 texel per pixel.
Pose make_pose(const ClassData& cd, int motion, double ticks, const std::vector<viewer::DrawPart>& parts);

std::string pose_txt_path(const std::string& path);  // <name>.psd / .png -> <name>.pose.txt
bool write_pose_txt(const std::string& path, const ClassData& cd, const Pose& p, std::string* err);
bool read_pose_txt(const std::string& path, Pose& p, std::string* err);

// Writes <name>.psd + <name>.pose.txt. composite (optional) gets the flattened canvas.
bool export_pose(const std::string& psd_path, const ClassData& cd, const Image& sheet, const Pose& pose, std::string* err,
                 Image* composite = nullptr);

// A .psd, or a flattened .png, with a .pose.txt beside it -> a sheet layer owning the boxes that changed.
// Throws std::runtime_error with a player-facing message.
std::shared_ptr<Layer> import_pose(const std::string& path, const ClassData& cd, const Image& sheet);

}  // namespace dcp::sprite
