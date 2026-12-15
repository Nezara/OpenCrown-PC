#include "platform/touch_controls.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iterator>

#include "platform/overlay_text.h"

namespace platform {
namespace {

enum Glyph { G_NONE, G_TRIANGLE, G_CIRCLE, G_CROSS, G_SQUARE, G_L, G_R, G_SELECT, G_START, G_UP, G_RIGHT, G_DOWN, G_LEFT };

struct Color {
  float r, g, b, a;
};
constexpr Color kBase{1, 1, 1, 0.22f}, kHeld{1, 1, 1, 0.5f}, kRim{1, 1, 1, 0.45f};

struct Geo {
  std::vector<gpu::OverlayVertex>& out;

  void quad(const float (&px)[4][2], const float (&uv)[4][2], Color c, float inner) {
    static const int idx[6] = {0, 1, 2, 0, 2, 3};
    for (int i : idx) out.push_back({px[i][0], px[i][1], uv[i][0], uv[i][1], c.r, c.g, c.b, c.a, inner});
  }
  // Disc (inner = -1) or ring (inner = hole radius / r).
  void circle(float x, float y, float r, Color c, float inner = -1) {
    float px[4][2] = {{x - r, y - r}, {x + r, y - r}, {x + r, y + r}, {x - r, y + r}};
    float uv[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
    quad(px, uv, c, inner);
  }
  // Solid bar from (x0, y0) to (x1, y1), `t` thick.
  void bar(float x0, float y0, float x1, float y1, float t, Color c) {
    float dx = x1 - x0, dy = y1 - y0, len = std::max(1e-3f, std::sqrt(dx * dx + dy * dy));
    float nx = -dy / len * t / 2, ny = dx / len * t / 2;
    float px[4][2] = {{x0 + nx, y0 + ny}, {x1 + nx, y1 + ny}, {x1 - nx, y1 - ny}, {x0 - nx, y0 - ny}};
    float uv[4][2] = {};
    quad(px, uv, c, -1);
  }
  void tri(float x0, float y0, float x1, float y1, float x2, float y2, Color c) {
    for (auto [x, y] : {std::pair{x0, y0}, {x1, y1}, {x2, y2}}) out.push_back({x, y, 0, 0, c.r, c.g, c.b, c.a, -1});
  }
};

void glyph(Geo& g, int kind, float x, float y, float r) {
  float s = r * 0.45f, t = std::max(2.0f, r * 0.12f);
  switch (kind) {
    case G_TRIANGLE: {  // green outline
      Color c{0.35f, 0.9f, 0.6f, 0.85f};
      float ax = x, ay = y - s, bx = x + s * 0.95f, by = y + s * 0.6f, cx = x - s * 0.95f, cy = by;
      g.bar(ax, ay, bx, by, t, c), g.bar(bx, by, cx, cy, t, c), g.bar(cx, cy, ax, ay, t, c);
      break;
    }
    case G_CIRCLE: g.circle(x, y, s, {1.0f, 0.4f, 0.4f, 0.85f}, 1 - t / s); break;
    case G_CROSS: {
      Color c{0.45f, 0.65f, 1.0f, 0.85f};
      g.bar(x - s, y - s, x + s, y + s, t, c), g.bar(x - s, y + s, x + s, y - s, t, c);
      break;
    }
    case G_SQUARE: {
      Color c{1.0f, 0.55f, 0.85f, 0.85f};
      float a = s * 0.8f;
      g.bar(x - a, y - a, x + a, y - a, t, c), g.bar(x + a, y - a, x + a, y + a, t, c);
      g.bar(x + a, y + a, x - a, y + a, t, c), g.bar(x - a, y + a, x - a, y - a, t, c);
      break;
    }
    case G_L: {
      Color c{1, 1, 1, 0.8f};
      g.bar(x - s * 0.4f, y - s, x - s * 0.4f, y + s, t, c), g.bar(x - s * 0.4f, y + s, x + s * 0.6f, y + s, t, c);
      break;
    }
    case G_R: {
      Color c{1, 1, 1, 0.8f};
      float l = x - s * 0.5f, rr = x + s * 0.5f;
      g.bar(l, y - s, l, y + s, t, c), g.bar(l, y - s, rr, y - s, t, c), g.bar(rr, y - s, rr, y, t, c);
      g.bar(rr, y, l, y, t, c), g.bar(l + s * 0.3f, y, rr + s * 0.1f, y + s, t, c);
      break;
    }
    case G_SELECT: g.bar(x - s * 0.5f, y, x + s * 0.5f, y, s * 0.7f, {1, 1, 1, 0.8f}); break;
    case G_START: g.tri(x - s * 0.4f, y - s * 0.6f, x + s * 0.6f, y, x - s * 0.4f, y + s * 0.6f, {1, 1, 1, 0.8f}); break;
    default: {  // d-pad arrows
      float dx = kind == G_RIGHT ? 1 : kind == G_LEFT ? -1 : 0, dy = kind == G_DOWN ? 1 : kind == G_UP ? -1 : 0;
      float px = -dy, py = dx;  // perpendicular
      Color c{1, 1, 1, 0.8f};
      g.tri(x + dx * s * 0.6f, y + dy * s * 0.6f, x - dx * s * 0.4f + px * s * 0.6f, y - dy * s * 0.4f + py * s * 0.6f,
            x - dx * s * 0.4f - px * s * 0.6f, y - dy * s * 0.4f - py * s * 0.6f, c);
    }
  }
}


constexpr uint32_t kCombo = hle::CTRL_SELECT | hle::CTRL_START;

}  // namespace

void TouchControls::resize(float w, float h) {
  w_ = std::max(1.0f, w);
  h_ = std::max(1.0f, h);
  relayout();
}

void TouchControls::set_size(float s) {
  size_ = touch::clamp_size(s);
  relayout();
}

void TouchControls::set_positions(const touch::Pos (&p)[touch::GROUP_COUNT]) {
  std::copy(std::begin(p), std::end(p), pos_);
  relayout();
}

void TouchControls::set_scales(const float (&s)[touch::GROUP_COUNT]) {
  for (int g = 0; g < touch::GROUP_COUNT; g++) scale_[g] = touch::clamp_scale(s[g]);
  relayout();
}

void TouchControls::relayout() {
  using namespace touch;
  layout(w_, h_, size_, pos_, scale_, box_);
  u_ = unit(w_, h_, size_);
  for (int g = 0; g < GROUP_COUNT; g++) gu_[g] = u_ * scale_[g];
  // touch::STICK spelled out: inside the class a bare STICK is the finger Kind (1 = the d-pad's group), which sized
  // the stick's working radius by the d-pad's scale while its drawn box used its own.
  stick_r_ = kStickR * gu_[touch::STICK];
  const Box &d = box_[DPAD], &f = box_[FACE], &l = box_[L], &r = box_[R], &se = box_[SELECT], &st = box_[START];
  float off = kFaceOff * gu_[FACE], br = kFaceR * gu_[FACE], doff = kDpadOff * gu_[DPAD], dr = kDpadR * gu_[DPAD];
  buttons_ = {
      {f.cx, f.cy - off, br, hle::CTRL_TRIANGLE, G_TRIANGLE}, {f.cx + off, f.cy, br, hle::CTRL_CIRCLE, G_CIRCLE},
      {f.cx, f.cy + off, br, hle::CTRL_CROSS, G_CROSS},       {f.cx - off, f.cy, br, hle::CTRL_SQUARE, G_SQUARE},
      {l.cx, l.cy, kShoulderR * gu_[L], hle::CTRL_L, G_L},    {r.cx, r.cy, kShoulderR * gu_[R], hle::CTRL_R, G_R},
      {se.cx, se.cy, kSysR * gu_[SELECT], hle::CTRL_SELECT, G_SELECT},
      {st.cx, st.cy, kSysR * gu_[START], hle::CTRL_START, G_START},
      {d.cx, d.cy - doff, dr, hle::CTRL_UP, G_UP},            {d.cx + doff, d.cy, dr, hle::CTRL_RIGHT, G_RIGHT},
      {d.cx, d.cy + doff, dr, hle::CTRL_DOWN, G_DOWN},        {d.cx - doff, d.cy, dr, hle::CTRL_LEFT, G_LEFT},
  };
  // Editor buttons: middle of the window (clear of the default spots), sized by the window, not by touch_size.
  // Row 1 Reset / Done, row 2 - [size of the picked group] +.
  float u1 = unit(w_, h_, 1), bw = 22 * u1, bh = 9 * u1, y = h_ * 0.42f, y2 = y + bh + 2 * u1;
  float rs[4] = {w_ / 2 - 2 * u1 - bw, y, w_ / 2 - 2 * u1, y + bh}, ds[4] = {w_ / 2 + 2 * u1, y, w_ / 2 + 2 * u1 + bw, y + bh};
  float sm[4] = {rs[0], y2, rs[0] + bh, y2 + bh}, bg[4] = {ds[2] - bh, y2, ds[2], y2 + bh};
  std::copy(rs, rs + 4, reset_);
  std::copy(ds, ds + 4, done_);
  std::copy(sm, sm + 4, smaller_);
  std::copy(bg, bg + 4, bigger_);
}

// The control under (x, y). The d-pad and the face buttons are hit as a whole (nearest arrow / button by angle), so
// a thumb between two buttons never falls into a gap; `slack` widens every margin for a finger already on a button.
TouchControls::Hit TouchControls::hit(float x, float y, float slack) const {
  using namespace touch;
  Hit best;
  float best_d = 0;
  auto consider = [&](float cx, float cy, float radius, uint32_t bits) {
    float d = std::hypot(x - cx, y - cy) / (radius * slack);
    if (d <= 1 && (!best.on || d < best_d)) best = {true, bits, d}, best_d = d;
  };
  const Box &d = box_[DPAD], &f = box_[FACE], &l = box_[L], &r = box_[R], &se = box_[SELECT], &st = box_[START];
  static const uint32_t kArrows[4] = {hle::CTRL_UP, hle::CTRL_RIGHT, hle::CTRL_DOWN, hle::CTRL_LEFT};
  static const uint32_t kFace[4] = {hle::CTRL_TRIANGLE, hle::CTRL_CIRCLE, hle::CTRL_CROSS, hle::CTRL_SQUARE};
  const unsigned dirs = dpad_dirs(x - d.cx, y - d.cy, kDpadOff * gu_[DPAD]);
  uint32_t arrows = 0;
  for (unsigned i = 0; i < 4; i++)
    if (dirs & (1u << i)) arrows |= kArrows[i];
  consider(d.cx, d.cy, (kDpadOff + kDpadR * 1.3f) * gu_[DPAD], arrows);
  consider(f.cx, f.cy, (kFaceOff + kFaceR * 1.4f) * gu_[FACE], kFace[face_pick(x - f.cx, y - f.cy)]);
  consider(l.cx, l.cy, kShoulderR * 1.5f * gu_[L], hle::CTRL_L);
  consider(r.cx, r.cy, kShoulderR * 1.5f * gu_[R], hle::CTRL_R);
  consider(se.cx, se.cy, kSysR * 1.4f * gu_[SELECT], hle::CTRL_SELECT);
  consider(st.cx, st.cy, kSysR * 1.4f * gu_[START], hle::CTRL_START);
  return best;
}

void TouchControls::set_editing(bool on) {
  editing_ = on;
  selected_ = -1;
  fingers_.clear();
}

bool TouchControls::combo_held() const {
  uint32_t held = 0;
  for (auto& [id, f] : fingers_)
    if (f.kind == BUTTON) held |= f.bit;
  return (held & kCombo) == kCombo;
}

void TouchControls::down(int64_t finger, float x, float y) {
  Finger f;
  f.x = x, f.y = y;
  bool stick_free = std::none_of(fingers_.begin(), fingers_.end(), [](auto& p) { return p.second.kind == STICK; });
  const touch::Box& home = box_[touch::STICK];
  if (editing_) {
    if (in_rect(done_, x, y)) f.kind = EDIT_DONE;
    else if (in_rect(reset_, x, y)) f.kind = EDIT_RESET;
    else if (in_rect(smaller_, x, y)) f.kind = EDIT_SMALLER;
    else if (in_rect(bigger_, x, y)) f.kind = EDIT_BIGGER;
    else {
      // The group under the finger (with a margin for small controls); on overlap the one the finger is deepest in,
      // relative to its size, wins (nearest centre picked the d-pad over an enlarged stick drawn round it).
      float best = 0;
      for (int g = 0; g < touch::GROUP_COUNT; g++) {
        const touch::Box& b = box_[g];
        if (!b.contains(x, y, 3 * u_)) continue;
        float d = std::max(std::abs(x - b.cx) / (b.hw + 3 * u_), std::abs(y - b.cy) / (b.hh + 3 * u_));
        if (f.group < 0 || d < best) f.group = g, best = d;
      }
      f.kind = f.group < 0 ? NONE : EDIT_DRAG;
      if (f.group >= 0) f.ox = box_[f.group].cx - x, f.oy = box_[f.group].cy - y, selected_ = f.group;
    }
  } else if (!controls_) {
    f.kind = SCREEN;
  } else if (Hit h = hit(x, y, 1);
             stick_free && std::hypot(x - home.cx, y - home.cy) / stick_r_ <= (floating_ ? 1 : 1.5f) &&
             (!h.on || std::hypot(x - home.cx, y - home.cy) / stick_r_ < h.d)) {
    // On the stick's own spot (fixed: with a margin): the stick, unless the finger is deeper inside a button that
    // overlaps it (an enlarged stick drawn over the d-pad used to lose every touch near the d-pad).
    f.kind = STICK, f.sx = home.cx, f.sy = home.cy;
    if (floating_) {
      f.sx = std::clamp(x, std::min(stick_r_, w_ / 2), std::max(w_ - stick_r_, w_ / 2));
      f.sy = std::clamp(y, std::min(stick_r_, h_ / 2), std::max(h_ - stick_r_, h_ / 2));
    }
  } else if (h.on) {
    f.kind = BUTTON, f.bit = h.bits;
  } else if (floating_ && stick_free && touch::in_float_zone(x, y, w_, h_, home)) {
    // Centred where the thumb landed, kept a radius from the window edges so it can tilt every way.
    f.kind = STICK;
    f.sx = std::clamp(x, std::min(stick_r_, w_ / 2), std::max(w_ - stick_r_, w_ / 2));
    f.sy = std::clamp(y, std::min(stick_r_, h_ / 2), std::max(h_ - stick_r_, h_ / 2));
  } else {
    f.kind = SCREEN;
  }
  fingers_[finger] = f;
}

void TouchControls::move(int64_t finger, float x, float y) {
  auto it = fingers_.find(finger);
  if (it == fingers_.end()) return;
  Finger& f = it->second;
  f.x = x, f.y = y;
  if (f.kind == BUTTON) f.bit = hit(x, y, 1.25f).bits;  // slide between buttons; well off all of them = released
  if (f.kind == EDIT_DRAG) {
    touch::Box b = box_[f.group];
    b.cx = x + f.ox, b.cy = y + f.oy;
    pos_[f.group] = touch::to_pos(touch::clamp_box(b, w_, h_), w_, h_);
    relayout();
  }
}

void TouchControls::up(int64_t finger) {
  auto it = fingers_.find(finger);
  if (it == fingers_.end()) return;
  Finger f = it->second;
  fingers_.erase(it);
  if (f.kind == EDIT_DONE && in_rect(done_, f.x, f.y)) {
    editing_ = false, saved_ = true;
    fingers_.clear();
  } else if (f.kind == EDIT_RESET && in_rect(reset_, f.x, f.y)) {
    for (touch::Pos& p : pos_) p = {};
    for (float& s : scale_) s = 1;
    relayout();
  } else if ((f.kind == EDIT_SMALLER && in_rect(smaller_, f.x, f.y)) ||
             (f.kind == EDIT_BIGGER && in_rect(bigger_, f.x, f.y))) {
    if (selected_ < 0) return;
    float s = scale_[selected_] + (f.kind == EDIT_BIGGER ? touch::kScaleStep : -touch::kScaleStep);
    scale_[selected_] = touch::clamp_scale(std::round(s * 10) / 10);  // stay on the 0.1 grid
    // A moved group keeps its centre (stored again as clamped on screen); an unmoved one grows round its default spot.
    relayout();
    if (pos_[selected_].set()) pos_[selected_] = touch::to_pos(box_[selected_], w_, h_);
  }
}

void TouchControls::apply(hle::PadState& s) const {
  if (editing_) return;
  uint32_t held = 0;
  for (auto& [id, f] : fingers_) {
    if (f.kind == BUTTON) held |= f.bit;
    if (f.kind != STICK) continue;
    float ox, oy;
    touch::stick_curve((f.x - f.sx) / stick_r_, (f.y - f.sy) / stick_r_, ox, oy);
    s.lx = uint8_t(std::clamp(128 + int(std::lround(ox * 127)), 0, 255));
    s.ly = uint8_t(std::clamp(128 + int(std::lround(oy * 127)), 0, 255));
  }
  if ((held & kCombo) == kCombo) held &= ~kCombo;  // the editor shortcut, kept from the game
  s.buttons |= held;
}

std::vector<hle::TouchPoint> TouchControls::front_touches() const {
  std::vector<hle::TouchPoint> out;
  if (editing_) return out;
  float scale = std::min(w_ / 960, h_ / 544), x0 = (w_ - 960 * scale) / 2, y0 = (h_ - 544 * scale) / 2;
  for (auto& [id, f] : fingers_) {
    if (f.kind != SCREEN) continue;
    float gx = (f.x - x0) / scale, gy = (f.y - y0) / scale;
    if (gx < 0 || gx >= 960 || gy < 0 || gy >= 544) continue;
    hle::TouchPoint p;
    p.id = uint8_t(out.size());
    p.x = int16_t(gx * 2);
    p.y = int16_t(gy * 2);
    out.push_back(p);
  }
  return out;
}

std::vector<gpu::OverlayVertex> TouchControls::geometry() const {
  std::vector<gpu::OverlayVertex> v;
  Geo g{v};
  ui::Geo ug{v};
  if (editing_) ug.rect(0, 0, w_, h_, {0, 0, 0, 0.35f});  // dims the picture: the game is not taking input
  uint32_t held = 0;
  const touch::Box& home = box_[touch::STICK];
  float sx = home.cx, sy = home.cy, kx = sx, ky = sy;
  for (auto& [id, f] : fingers_) {
    if (f.kind == BUTTON) held |= f.bit;
    if (f.kind == STICK) {
      sx = f.sx, sy = f.sy;
      float dx = f.x - sx, dy = f.y - sy, len = std::hypot(dx, dy);
      float k = len > stick_r_ ? stick_r_ / len : 1;
      kx = sx + dx * k, ky = sy + dy * k;
    }
  }
  size_t controls_from = v.size();
  g.circle(sx, sy, stick_r_, kBase);
  g.circle(sx, sy, stick_r_, kRim, 0.94f);
  g.circle(kx, ky, stick_r_ * 0.45f, kx != sx || ky != sy ? kHeld : kRim);
  for (const Button& b : buttons_) {
    g.circle(b.x, b.y, b.r, held & b.bit ? kHeld : kBase);
    g.circle(b.x, b.y, b.r, kRim, 0.9f);
    glyph(g, b.glyph, b.x, b.y, b.r);
  }
  // The editor shows the controls clearly even at a low opacity setting.
  float a = editing_ ? std::max(opacity_, 0.8f) : opacity_;
  for (size_t i = controls_from; i < v.size(); i++) v[i].a *= a;
  if (!editing_) return v;

  // Editor: a frame round every group (bright while dragged / picked for - / +), the hint, Reset / Done and the size row.
  int dragged = -1;
  for (auto& [id, f] : fingers_)
    if (f.kind == EDIT_DRAG) dragged = f.group;
  const float u1 = touch::unit(w_, h_, 1), t = std::max(2.0f, 0.4f * u1);
  const ui::Color gold{1.0f, 0.82f, 0.35f, 0.9f}, gold_fill{1.0f, 0.82f, 0.35f, 0.18f};
  for (int i = 0; i < touch::GROUP_COUNT; i++) {
    const touch::Box& b = box_[i];
    float m = 1.5f * u1, x0 = b.cx - b.hw - m, y0 = b.cy - b.hh - m, x1 = b.cx + b.hw + m, y1 = b.cy + b.hh + m;
    if (i == dragged || i == selected_) ug.rect(x0, y0, x1, y1, gold_fill);
    ug.frame(x0, y0, x1, y1, i == selected_ ? t * 2 : t, i == dragged ? ui::Color{1, 0.9f, 0.5f, 1} : gold);
  }
  const int px = std::max(14, int(std::lround(3.6f * u1)));
  auto label = [&](const char* s, float cx, float cy, ui::Color c) {
    std::u32string txt = ui::ascii(s);
    ui::text(ug, txt, cx - ui::measure(txt, px) / 2, cy + ui::ascent(px) * 0.38f, px, c);
  };
  auto button = [&](const float (&r)[4], const char* s, bool down) {
    ug.rect(r[0], r[1], r[2], r[3], down ? ui::Color{0.35f, 0.3f, 0.2f, 0.95f} : ui::Color{0.12f, 0.1f, 0.08f, 0.9f});
    ug.frame(r[0], r[1], r[2], r[3], t, gold);
    label(s, (r[0] + r[2]) / 2, (r[1] + r[3]) / 2, {1, 1, 1, 1});
  };
  bool done_down = false, reset_down = false, smaller_down = false, bigger_down = false;
  for (auto& [id, f] : fingers_) {
    if (f.kind == EDIT_DONE && in_rect(done_, f.x, f.y)) done_down = true;
    if (f.kind == EDIT_RESET && in_rect(reset_, f.x, f.y)) reset_down = true;
    if (f.kind == EDIT_SMALLER && in_rect(smaller_, f.x, f.y)) smaller_down = true;
    if (f.kind == EDIT_BIGGER && in_rect(bigger_, f.x, f.y)) bigger_down = true;
  }
  const char* hint = "Drag a control to move it, - / + to resize it";
  float hint_h = 7 * u1, hy = reset_[1] - 3 * u1 - hint_h;
  float hw = ui::measure(ui::ascii(hint), px) / 2 + 3 * u1;
  ug.rect(w_ / 2 - hw, hy, w_ / 2 + hw, hy + hint_h, {0, 0, 0, 0.6f});
  label(hint, w_ / 2, hy + hint_h / 2, {1, 1, 1, 0.95f});
  button(reset_, "Reset", reset_down);
  button(done_, "Done", done_down);
  button(smaller_, "-", smaller_down);
  button(bigger_, "+", bigger_down);
  char size[48];
  if (selected_ >= 0)
    std::snprintf(size, sizeof size, "%s %d%%", touch::kGroupNames[selected_], int(std::lround(scale_[selected_] * 100)));
  else
    std::snprintf(size, sizeof size, "Tap a control");
  ug.rect(smaller_[2] + u1, smaller_[1], bigger_[0] - u1, bigger_[3], {0, 0, 0, 0.6f});
  label(size, w_ / 2, (smaller_[1] + smaller_[3]) / 2, {1, 1, 1, selected_ >= 0 ? 0.95f : 0.6f});
  return v;
}

}  // namespace platform
