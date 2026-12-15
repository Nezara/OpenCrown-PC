// Touch controls layout math (platform/touch_layout.h) on synthetic window sizes: default spots on screen at every
// size, saved spots round-tripping through input.ini fractions, clamping, the floating-stick zone, the stick curve,
// the d-pad / face picks and the input.ini line edit (other keys and comments kept).
#include <cmath>
#include <cstdio>
#include <string>

#include "platform/touch_layout.h"

using namespace platform::touch;

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

static bool on_screen(const Box& b, float w, float h) {
  const float e = 0.01f;
  return b.cx - b.hw >= -e && b.cx + b.hw <= w + e && b.cy - b.hh >= -e && b.cy + b.hh <= h + e;
}

static bool overlap(const Box& a, const Box& b) {
  return std::abs(a.cx - b.cx) < a.hw + b.hw && std::abs(a.cy - b.cy) < a.hh + b.hh;
}

static const float kOnes[GROUP_COUNT] = {1, 1, 1, 1, 1, 1, 1};

int main() {
  const float sizes[][2] = {{1920, 1080}, {2400, 1080}, {1280, 800}, {960, 544}, {3200, 1440}};
  for (auto& s : sizes) {
    for (float size : {0.6f, 1.0f, 1.6f}) {
      Pos none[GROUP_COUNT];
      Box b[GROUP_COUNT];
      layout(s[0], s[1], size, none, kOnes, b);
      for (int g = 0; g < GROUP_COUNT; g++) CHECK(on_screen(b[g], s[0], s[1]));
      // Default spots do not overlap each other.
      for (int i = 0; i < GROUP_COUNT; i++)
        for (int j = i + 1; j < GROUP_COUNT; j++) CHECK(!overlap(b[i], b[j]));
      // The default stick home is in the floating zone; the right half is not.
      CHECK(in_float_zone(b[STICK].cx, b[STICK].cy, s[0], s[1], b[STICK]));
      CHECK(!in_float_zone(s[0] * 0.7f, s[1] * 0.8f, s[0], s[1], b[STICK]));
      CHECK(!in_float_zone(s[0] * 0.2f, s[1] * 0.1f, s[0], s[1], b[STICK]));  // upper left stays fairy pointer
      CHECK(in_float_zone(s[0] * 0.3f, s[1] * 0.5f, s[0], s[1], b[STICK]));
    }
  }
  CHECK(unit(1920, 1080, 1.6f) > unit(1920, 1080, 1.0f));
  CHECK(clamp_size(NAN) == 1.0f && clamp_size(9) == 2.0f && clamp_size(0) == 0.5f);

  // Saved spots: fractions of the window, re-applied after a resize / rotation, clamped on screen.
  {
    Pos p[GROUP_COUNT];
    p[FACE] = {0.5f, 0.5f};
    p[STICK] = {0.0f, 1.0f};  // the corner: clamped so the whole stick shows
    Box b[GROUP_COUNT];
    layout(1920, 1080, 1, p, kOnes, b);
    CHECK(std::abs(b[FACE].cx - 960) < 0.01f && std::abs(b[FACE].cy - 540) < 0.01f);
    CHECK(on_screen(b[STICK], 1920, 1080) && std::abs(b[STICK].cx - b[STICK].hw) < 0.01f);
    layout(2400, 1080, 1, p, kOnes, b);
    CHECK(std::abs(b[FACE].cx - 1200) < 0.01f);
    Pos back = to_pos(b[FACE], 2400, 1080);
    CHECK(std::abs(back.x - 0.5f) < 1e-4f && std::abs(back.y - 0.5f) < 1e-4f);
    Box huge{10, 10, 2000, 50};
    CHECK(clamp_box(huge, 1920, 1080).cx == 960);
  }

  // Per-group size: only that group grows, round its default centre (or its saved spot); clamped on screen.
  {
    Pos none[GROUP_COUNT];
    float sc[GROUP_COUNT] = {1, 1, 1, 1, 1, 1, 1};
    Box a[GROUP_COUNT], b[GROUP_COUNT];
    layout(1920, 1080, 1, none, sc, a);
    sc[FACE] = 1.5f;
    sc[START] = 0.5f;
    layout(1920, 1080, 1, none, sc, b);
    CHECK(std::abs(b[FACE].hw - a[FACE].hw * 1.5f) < 0.01f && std::abs(b[START].hw - a[START].hw * 0.5f) < 0.01f);
    CHECK(std::abs(b[START].cx - a[START].cx) < 0.01f && std::abs(b[STICK].hw - a[STICK].hw) < 0.01f);
    for (int g = 0; g < GROUP_COUNT; g++) CHECK(on_screen(b[g], 1920, 1080));
    sc[L] = 2;  // the L corner: pushed in so the whole button shows
    layout(1920, 1080, 1.6f, none, sc, b);
    CHECK(on_screen(b[L], 1920, 1080));
    // Select and Start are separate groups: one moves alone.
    Pos p[GROUP_COUNT];
    p[START] = {0.9f, 0.5f};
    layout(1920, 1080, 1, p, kOnes, b);
    CHECK(std::abs(b[START].cx - 1728) < 0.01f && std::abs(b[SELECT].cx - a[SELECT].cx) < 0.01f);
    CHECK(a[SELECT].cx < 960 && a[START].cx > 960 && !overlap(a[SELECT], a[START]));
  }
  {
    float v = 0;
    CHECK(parse_scale("1.3", v) && std::abs(v - 1.3f) < 1e-6f);
    CHECK(parse_scale("9", v) && v == kScaleMax && parse_scale("0.1", v) && v == kScaleMin);
    v = 1.2f;
    CHECK(!parse_scale("", v) && !parse_scale("x", v) && !parse_scale("nan", v) && v == 1.2f);
    CHECK(format_scale(1) == "" && format_scale(1.001f) == "" && format_scale(1.5f) == "1.50");
    CHECK(parse_scale(format_scale(0.7f), v) && std::abs(v - 0.7f) < 1e-3f);
    CHECK(clamp_scale(NAN) == 1.0f);
  }

  // input.ini values.
  {
    Pos p;
    CHECK(parse_pos("0.11,0.74", p) && std::abs(p.x - 0.11f) < 1e-6f && std::abs(p.y - 0.74f) < 1e-6f);
    CHECK(parse_pos(" 0.5 , 0.25", p));
    CHECK(!parse_pos("", p) && !parse_pos("0.5", p) && !parse_pos("1.5,0.2", p) && !parse_pos("a,b", p));
    CHECK(!parse_pos("nan,0.5", p));
    Pos q;
    CHECK(parse_pos(format_pos({0.25f, 0.75f}), q) && std::abs(q.x - 0.25f) < 1e-3f && std::abs(q.y - 0.75f) < 1e-3f);
  }

  // Stick: dead zone, full tilt before the rim, direction kept.
  {
    float x, y;
    stick_curve(0.03f, 0.03f, x, y);
    CHECK(x == 0 && y == 0);
    stick_curve(0.85f, 0, x, y);
    CHECK(std::abs(x - 1) < 1e-5f && y == 0);
    stick_curve(0, -0.4f, x, y);
    CHECK(x == 0 && y < -0.4f && y > -0.6f);
    stick_curve(3, 4, x, y);
    CHECK(std::abs(std::hypot(x, y) - 1) < 1e-4f && x > 0 && y > 0);
  }

  // D-pad: 1 up, 2 right, 4 down, 8 left; diagonals between; centre dead spot.
  CHECK(dpad_dirs(0, -10, 10) == 1 && dpad_dirs(10, 0, 10) == 2 && dpad_dirs(0, 10, 10) == 4 && dpad_dirs(-10, 0, 10) == 8);
  CHECK(dpad_dirs(10, -10, 10) == 3 && dpad_dirs(-7, 7, 10) == 12);
  CHECK(dpad_dirs(10, -3, 10) == 2);  // 17 degrees off horizontal: right only
  CHECK(dpad_dirs(1, 1, 10) == 0);
  // Face: nearest by angle, every direction picks one.
  CHECK(face_pick(0, -1) == 0 && face_pick(1, 0) == 1 && face_pick(0, 1) == 2 && face_pick(-1, 0) == 3);
  CHECK(face_pick(0, 0) >= 0 && face_pick(0.9f, -1) == 0 && face_pick(1, -0.9f) == 1);

  // input.ini edit: like the launcher's Ini.set (replace in place / append; comments, CRLF lines, other keys kept).
  {
    std::string in = "# comment = not a key\r\ntouch_opacity = 0.6\r\n  touch_pos_face = 0.1,0.1\r\nsquare = Mouse1\r\n";
    std::string out = ini_set(in, "touch_pos_face", "0.500,0.500");
    CHECK(out == "# comment = not a key\ntouch_opacity = 0.6\ntouch_pos_face = 0.500,0.500\nsquare = Mouse1\n");
    out = ini_set(out, "touch_pos_stick", "");
    CHECK(out.size() > 19 && out.compare(out.size() - 19, 19, "touch_pos_stick = \n") == 0);
    CHECK(ini_set("", "a", "1") == "a = 1\n");
    CHECK(ini_set("# a = 2\n", "a", "1") == "# a = 2\na = 1\n");
  }

  if (g_fail) std::printf("test_touch_layout: %d failure(s)\n", g_fail);
  else std::printf("test_touch_layout: all passed\n");
  return g_fail ? 1 : 0;
}
