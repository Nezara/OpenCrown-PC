#include "platform/touch_layout.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace platform::touch {

const char* const kGroupKeys[GROUP_COUNT] = {"touch_pos_stick", "touch_pos_dpad",   "touch_pos_face", "touch_pos_l",
                                             "touch_pos_r",     "touch_pos_select", "touch_pos_start"};
const char* const kScaleKeys[GROUP_COUNT] = {"touch_scale_stick", "touch_scale_dpad",   "touch_scale_face",
                                             "touch_scale_l",     "touch_scale_r",      "touch_scale_select",
                                             "touch_scale_start"};
const char* const kGroupNames[GROUP_COUNT] = {"Stick", "D-pad", "Buttons", "L", "R", "Select", "Start"};

float clamp_size(float s) { return std::isfinite(s) ? std::clamp(s, 0.5f, 2.0f) : 1.0f; }

float clamp_scale(float s) { return std::isfinite(s) ? std::clamp(s, kScaleMin, kScaleMax) : 1.0f; }

float unit(float w, float h, float size) { return std::min(h / 100, w / 178) * clamp_size(size); }

Box default_box(Group g, float w, float h, float size, float scale) {
  const float u = unit(w, h, size), k = u * clamp_scale(scale);
  switch (g) {
    case STICK: return {20 * u, h - 26 * u, kStickR * k, kStickR * k};
    case DPAD: return {48 * u, h - 12 * u, (kDpadOff + kDpadR) * k, (kDpadOff + kDpadR) * k};
    case FACE: return {w - 21 * u, h - 27 * u, (kFaceOff + kFaceR) * k, (kFaceOff + kFaceR) * k};
    case L: return {9 * u, 9 * u, kShoulderR * k, kShoulderR * k};
    case R: return {w - 9 * u, 9 * u, kShoulderR * k, kShoulderR * k};
    case SELECT: return {w / 2 - kSysOff * u, 6 * u, kSysR * k, kSysR * k};
    default: return {w / 2 + kSysOff * u, 6 * u, kSysR * k, kSysR * k};
  }
}

Box clamp_box(Box b, float w, float h) {
  b.cx = b.hw * 2 >= w ? w / 2 : std::clamp(b.cx, b.hw, w - b.hw);
  b.cy = b.hh * 2 >= h ? h / 2 : std::clamp(b.cy, b.hh, h - b.hh);
  return b;
}

void layout(float w, float h, float size, const Pos (&pos)[GROUP_COUNT], const float (&scale)[GROUP_COUNT],
            Box (&out)[GROUP_COUNT]) {
  for (int g = 0; g < GROUP_COUNT; g++) {
    Box b = default_box(Group(g), w, h, size, scale[g]);
    if (pos[g].set()) b.cx = pos[g].x * w, b.cy = pos[g].y * h;
    out[g] = clamp_box(b, w, h);
  }
}

Pos to_pos(const Box& b, float w, float h) {
  Pos p;
  p.x = std::clamp(b.cx / std::max(1.0f, w), 0.0f, 1.0f);
  p.y = std::clamp(b.cy / std::max(1.0f, h), 0.0f, 1.0f);
  return p;
}

bool parse_pos(const std::string& s, Pos& p) {
  size_t comma = s.find(',');
  if (comma == std::string::npos) return false;
  const char* a = s.c_str();
  char* end = nullptr;
  float x = std::strtof(a, &end);
  if (end == a) return false;
  const char* b = a + comma + 1;
  float y = std::strtof(b, &end);
  if (end == b) return false;
  if (!(x >= 0 && x <= 1 && y >= 0 && y <= 1)) return false;  // also rejects NaN
  p.x = x, p.y = y;
  return true;
}

std::string format_pos(const Pos& p) {
  char buf[48];
  std::snprintf(buf, sizeof buf, "%.3f,%.3f", p.x, p.y);
  return buf;
}

bool parse_scale(const std::string& s, float& v) {
  const char* a = s.c_str();
  char* end = nullptr;
  float x = std::strtof(a, &end);
  if (end == a || !std::isfinite(x)) return false;
  v = clamp_scale(x);
  return true;
}

std::string format_scale(float v) {
  v = clamp_scale(v);
  if (std::abs(v - 1) < 0.005f) return {};
  char buf[16];
  std::snprintf(buf, sizeof buf, "%.2f", v);
  return buf;
}

bool in_float_zone(float x, float y, float w, float h, const Box& stick) {
  if (std::hypot(x - stick.cx, y - stick.cy) <= stick.hw * 1.5f) return true;
  bool side = stick.cx < w / 2 ? x <= w * 0.38f : x >= w * 0.62f;
  bool band = stick.cy >= h / 2 ? y >= h * 0.4f : y <= h * 0.6f;
  return side && band;
}

void stick_curve(float dx, float dy, float& ox, float& oy) {
  constexpr float kDead = 0.06f, kFull = 0.8f;
  float len = std::hypot(dx, dy);
  if (len <= kDead) {
    ox = oy = 0;
    return;
  }
  float k = std::min(1.0f, (len - kDead) / (kFull - kDead)) / len;
  ox = std::clamp(dx * k, -1.0f, 1.0f), oy = std::clamp(dy * k, -1.0f, 1.0f);
}

unsigned dpad_dirs(float dx, float dy, float off) {
  float len = std::hypot(dx, dy);
  if (len < off * 0.3f) return 0;
  // |dx| > len * sin(30): within 60 degrees of the horizontal axis; the two overlap in 30-60 degrees = diagonals.
  unsigned d = 0;
  if (std::abs(dx) > len * 0.5f) d |= dx > 0 ? 2 : 8;
  if (std::abs(dy) > len * 0.5f) d |= dy > 0 ? 4 : 1;
  return d;
}

int face_pick(float dx, float dy) {
  if (std::abs(dx) > std::abs(dy)) return dx > 0 ? 1 : 3;
  return dy > 0 ? 2 : 0;
}

std::string ini_set(const std::string& text, const std::string& key, const std::string& value) {
  std::vector<std::string> lines;
  for (size_t at = 0; at <= text.size();) {
    size_t nl = text.find('\n', at);
    std::string l = text.substr(at, nl == std::string::npos ? std::string::npos : nl - at);
    if (!l.empty() && l.back() == '\r') l.pop_back();
    lines.push_back(l);
    if (nl == std::string::npos) break;
    at = nl + 1;
  }
  if (!lines.empty() && lines.back().empty()) lines.pop_back();
  auto key_of = [](const std::string& l) -> std::string {
    size_t b = l.find_first_not_of(" \t");
    if (b == std::string::npos || l[b] == '#') return {};
    size_t eq = l.find('=');
    if (eq == std::string::npos) return {};
    std::string k = l.substr(b, eq - b);
    k.erase(k.find_last_not_of(" \t") + 1);
    return k;
  };
  bool done = false;
  for (std::string& l : lines)
    if (key_of(l) == key) l = key + " = " + value, done = true;
  if (!done) lines.push_back(key + " = " + value);
  std::string out;
  for (const std::string& l : lines) out += l + '\n';
  return out;
}

}  // namespace platform::touch
