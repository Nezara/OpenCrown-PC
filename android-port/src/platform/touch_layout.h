// Pure layout math of the on-screen touch controls (platform/touch_controls.h), kept free of SDL / game headers so
// tests/test_touch_layout.cpp can run it on synthetic sizes: where the control groups sit (default spots scaled by
// touch_size, or the player's saved spots from the layout editor), the floating-stick zone, the stick curve, the
// d-pad / face-button picks, and the input.ini line edit the editor saves with.
#pragma once
#include <string>
#include <vector>

namespace platform::touch {

// The groups the layout editor moves and sizes; input.ini keys touch_pos_<name> = <x>,<y> (centre as fractions of the
// window width / height; empty or missing = the default spot) and touch_scale_<name> = <factor> (the group's size on
// top of touch_size; empty or missing = 1).
enum Group { STICK, DPAD, FACE, L, R, SELECT, START, GROUP_COUNT };
extern const char* const kGroupKeys[GROUP_COUNT];   // "touch_pos_stick", ...
extern const char* const kScaleKeys[GROUP_COUNT];   // "touch_scale_stick", ...
extern const char* const kGroupNames[GROUP_COUNT];  // editor labels: "Stick", ...

struct Pos {
  float x = -1, y = -1;
  bool set() const { return x >= 0 && y >= 0; }
};
// A group in window pixels: centre and half extent (the drawn controls, without the hit margin).
struct Box {
  float cx = 0, cy = 0, hw = 0, hh = 0;
  bool contains(float x, float y, float margin = 0) const {
    return x >= cx - hw - margin && x <= cx + hw + margin && y >= cy - hh - margin && y <= cy + hh + margin;
  }
};

// Shape of each group in layout units (1 unit = 1% of the height on a 16:9-or-wider window, times touch_size).
constexpr float kStickR = 14;                 // stick radius
constexpr float kDpadOff = 6.5f, kDpadR = 4.5f;  // arrow centre offset, arrow radius
constexpr float kFaceOff = 11, kFaceR = 6.5f;    // face button offset, radius
constexpr float kShoulderR = 6.5f;               // L / R radius
constexpr float kSysOff = 9, kSysR = 4;          // Select / Start: default offset from the top centre, radius
constexpr float kScaleMin = 0.5f, kScaleMax = 2.0f, kScaleStep = 0.1f;  // per-group size (editor - / +)

float clamp_size(float s);   // touch_size kept within 0.5 .. 2
float clamp_scale(float s);  // per-group size kept within kScaleMin .. kScaleMax (NaN = 1)
// Layout unit in pixels for a w x h window at touch_size `size`.
float unit(float w, float h, float size);
// Default spot of a group at touch_size `size`; `scale` sizes the group only (its default centre stays).
Box default_box(Group g, float w, float h, float size, float scale = 1);
Box clamp_box(Box b, float w, float h);  // centre moved so the whole group is on screen
// Every group: the saved spot (fractions) if set, else the default, at its own scale; clamped on screen.
void layout(float w, float h, float size, const Pos (&pos)[GROUP_COUNT], const float (&scale)[GROUP_COUNT],
            Box (&out)[GROUP_COUNT]);
Pos to_pos(const Box& b, float w, float h);

bool parse_pos(const std::string& s, Pos& p);  // "0.11,0.74" (false: empty / malformed / outside 0..1)
std::string format_pos(const Pos& p);          // "0.110,0.740"
bool parse_scale(const std::string& s, float& v);  // "1.3" (false: empty / malformed); clamped
std::string format_scale(float v);                 // "1.30"; "" for 1 (the default)

// Floating stick: may a finger landing at (x, y) start the stick? The side of the window that holds the stick's
// home spot: 38% of the width from that edge and the 60% of the height towards the home's edge (the left 38% x
// lower 60% for the default layout), plus the home circle itself.
bool in_float_zone(float x, float y, float w, float h, const Box& stick);

// Stick deflection (dx, dy in stick radii) -> -1..1 per axis: a small radial dead zone, full tilt a little before the
// rim so the thumb need not reach the edge.
void stick_curve(float dx, float dy, float& ox, float& oy);
// D-pad: offset from its centre (pixels) and the arrow offset -> bits 1 up, 2 right, 4 down, 8 left (8-way: 30-degree
// diagonal bands press two arrows); a small centre dead spot presses none.
unsigned dpad_dirs(float dx, float dy, float off);
// Face buttons: the nearest of 0 top, 1 right, 2 bottom, 3 left by angle (no dead spot between them).
int face_pick(float dx, float dy);

// Sets `key = value` in input.ini text the way the launcher's Ini.java does: every line with that key is replaced,
// else the line is appended; comments and other keys are kept.
std::string ini_set(const std::string& text, const std::string& key, const std::string& value);

}  // namespace platform::touch
