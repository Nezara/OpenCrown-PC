// On-screen touch controls (Android without a gamepad; `--touch-controls` on desktop, mouse = one finger).
// Platform-neutral: the caller feeds finger events in window pixels, reads back the pad bits / stick and the
// front-panel touches (every finger that does not land on a control is a Vita front-touch point, i.e. the fairy
// pointer), and hands the overlay geometry to the renderer.
// Made for playing the whole game on touch: the d-pad and the face buttons are hit as a whole (the nearest arrow /
// button by angle, no gaps for a rolling thumb), a finger that started on a button keeps a wider margin while it
// slides, and the stick has a small dead zone and reaches full tilt before its rim. The stick floats by default: it
// centres where the thumb lands in its side's zone (touch::in_float_zone) and returns home on release.
// Layout editor (set_editing): the groups (stick, d-pad, face buttons, L, R, Select, Start) are dragged to new spots
// over the running game, the last one touched is resized with - / +, Done / Reset buttons; the game sees no input from
// the controls meanwhile.
#pragma once
#include <cstdint>
#include <map>
#include <vector>

#include "gpu/overlay.h"
#include "hle/ctrl.h"
#include "hle/touch.h"
#include "platform/touch_layout.h"

namespace platform {

class TouchControls {
 public:
  void resize(float w, float h);  // window size in pixels; lays the controls out again
  void set_size(float s);         // input.ini touch_size (scale of every control, 1 = default)
  void set_floating(bool on) { floating_ = on; }  // input.ini touch_stick = floating | fixed
  // Saved group spots (input.ini touch_pos_*); unset = default spot.
  void set_positions(const touch::Pos (&p)[touch::GROUP_COUNT]);
  const touch::Pos& position(int g) const { return pos_[g]; }
  // Saved group sizes (input.ini touch_scale_*), on top of touch_size; 1 = default.
  void set_scales(const float (&s)[touch::GROUP_COUNT]);
  float scale(int g) const { return scale_[g]; }
  void down(int64_t finger, float x, float y);
  void move(int64_t finger, float x, float y);
  void up(int64_t finger);
  void clear() { fingers_.clear(); }
  // The finger is on the game picture (not on a control).
  bool on_picture(int64_t finger) const {
    auto it = fingers_.find(finger);
    return it != fingers_.end() && it->second.kind == SCREEN;
  }
  // false: the controls are hidden; new fingers are all front-panel touches.
  void set_controls(bool on) { controls_ = on; }
  void set_opacity(float o) { opacity_ = o < 0 ? 0 : o > 1 ? 1 : o; }  // scales every alpha (input.ini touch_opacity)

  // Layout editor. Done ends it with take_saved() true once (position() then holds the layout to save).
  void set_editing(bool on);
  bool editing() const { return editing_; }
  bool take_saved() {
    bool s = saved_;
    saved_ = false;
    return s;
  }
  // Select and Start both held on the controls (the editor shortcut); the game sees neither meanwhile.
  bool combo_held() const;

  // Adds the held buttons to s.buttons; sets lx / ly while the stick is held. Nothing while editing.
  void apply(hle::PadState& s) const;
  // Fingers on the game picture, in front-panel units (letterboxed 960x544 picture -> 1920x1088).
  std::vector<hle::TouchPoint> front_touches() const;
  std::vector<gpu::OverlayVertex> geometry() const;

 private:
  enum Kind { NONE, STICK, BUTTON, SCREEN, EDIT_DRAG, EDIT_DONE, EDIT_RESET, EDIT_SMALLER, EDIT_BIGGER };
  struct Button {
    float x, y, r;
    uint32_t bit;
    int glyph;
  };
  struct Finger {
    Kind kind = NONE;
    float x = 0, y = 0;
    uint32_t bit = 0;    // BUTTON: the button(s) under the finger (fingers slide between buttons)
    float sx = 0, sy = 0;  // STICK: the stick's centre for this touch (home, or where a floating stick landed)
    int group = -1;      // EDIT_DRAG: the group being moved
    float ox = 0, oy = 0;  // EDIT_DRAG: group centre - finger
  };
  struct Hit {
    bool on = false;
    uint32_t bits = 0;
    float d = 0;  // distance from the control's centre in its hit radii (0 centre .. 1 edge)
  };
  Hit hit(float x, float y, float slack) const;
  void relayout();
  bool in_rect(const float (&r)[4], float x, float y) const { return x >= r[0] && x <= r[2] && y >= r[1] && y <= r[3]; }

  float w_ = 1, h_ = 1, opacity_ = 1, size_ = 1, u_ = 1;
  bool controls_ = true, floating_ = true, editing_ = false, saved_ = false;
  touch::Pos pos_[touch::GROUP_COUNT];
  float scale_[touch::GROUP_COUNT] = {1, 1, 1, 1, 1, 1, 1};
  float gu_[touch::GROUP_COUNT] = {};  // layout unit of each group (u_ times its scale)
  touch::Box box_[touch::GROUP_COUNT];
  float stick_r_ = 1;
  int selected_ = -1;  // editor: the group the - / + buttons resize (the last one touched)
  float done_[4] = {}, reset_[4] = {}, smaller_[4] = {}, bigger_[4] = {};  // editor buttons: x0, y0, x1, y1
  std::vector<Button> buttons_;
  std::map<int64_t, Finger> fingers_;
};

}  // namespace platform
