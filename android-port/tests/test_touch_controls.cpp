// TouchControls on a synthetic 1280x720 window: an enlarged stick overlapping the d-pad still takes the touches on
// its own area (in the game and in the layout editor), while the d-pad keeps the touches on its arrows.
#include <cmath>
#include <cstdio>

#include "platform/touch_controls.h"

using platform::TouchControls;
namespace touch = platform::touch;

static int g_fail = 0;
#define CHECK(c)                                                    \
  do {                                                              \
    if (!(c)) std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c), ++g_fail; \
  } while (0)

static void setup(TouchControls& t, bool floating, float stick_scale) {
  t.resize(1280, 720);
  t.set_floating(floating);
  float s[touch::GROUP_COUNT] = {stick_scale, 1, 1, 1, 1, 1, 1};
  t.set_scales(s);
}

static hle::PadState press(TouchControls& t, float x, float y) {
  t.clear();
  t.down(1, x, y);
  hle::PadState s{};
  s.lx = s.ly = 128;
  t.apply(s);
  t.up(1);
  return s;
}

int main() {
  const uint32_t kArrows = hle::CTRL_UP | hle::CTRL_RIGHT | hle::CTRL_DOWN | hle::CTRL_LEFT;
  for (bool floating : {false, true}) {
    TouchControls t;
    setup(t, floating, 2);
    touch::Box st = touch::default_box(touch::STICK, 1280, 720, 1, 2), dp = touch::default_box(touch::DPAD, 1280, 720, 1);
    st = touch::clamp_box(st, 1280, 720);
    // Inside the stick and inside the d-pad's hit circle, deeper in the stick: the stick.
    float x = st.cx + (dp.cx - st.cx) * 0.6f, y = st.cy + (dp.cy - st.cy) * 0.6f;
    CHECK(std::hypot(x - st.cx, y - st.cy) < st.hw);
    CHECK(std::hypot(x - dp.cx, y - dp.cy) < (touch::kDpadOff + touch::kDpadR * 1.3f) * touch::unit(1280, 720, 1));  // overlap
    hle::PadState s = press(t, x, y);
    CHECK((s.buttons & kArrows) == 0);
    if (!floating) CHECK(s.lx != 128 || s.ly != 128);  // fixed: tilted towards the touch
    // Floating: the stick starts there (held, centred under the finger): a move tilts it.
    if (floating) {
      t.clear();
      t.down(1, x, y);
      t.move(1, x + 180, y);
      hle::PadState m{};
      m.lx = m.ly = 128;
      t.apply(m);
      CHECK(m.lx > 200 && (m.buttons & kArrows) == 0);
      t.up(1);
    }
    // Above the stick, outside the radius it would have at the d-pad's size: still the stick (fixed: tilted up).
    if (!floating) {
      hle::PadState u = press(t, st.cx, st.cy - st.hw * 0.9f);
      CHECK(u.ly < 100 && (u.buttons & kArrows) == 0);
    }
    // On the d-pad's right arrow: the d-pad.
    float off = touch::kDpadOff * touch::unit(1280, 720, 1);
    s = press(t, dp.cx + off, dp.cy);
    CHECK(s.buttons & hle::CTRL_RIGHT);
  }
  {  // Editor: a drag started on the enlarged stick (nearer the d-pad's centre than the stick's) moves the stick.
    TouchControls t;
    setup(t, true, 2);
    touch::Box st = touch::clamp_box(touch::default_box(touch::STICK, 1280, 720, 1, 2), 1280, 720),
               dp = touch::default_box(touch::DPAD, 1280, 720, 1);
    float x = st.cx + (dp.cx - st.cx) * 0.6f, y = st.cy + (dp.cy - st.cy) * 0.6f;
    CHECK(std::hypot(x - dp.cx, y - dp.cy) < std::hypot(x - st.cx, y - st.cy));
    CHECK(dp.contains(x, y, 3 * touch::unit(1280, 720, 1)));  // both groups under the finger
    t.set_editing(true);
    t.down(1, x, y);
    t.move(1, x, y - 40);
    t.up(1);
    CHECK(t.position(touch::STICK).set());
    CHECK(!t.position(touch::DPAD).set());
    // On the d-pad itself: the d-pad.
    t.down(2, dp.cx, dp.cy);
    t.move(2, dp.cx + 30, dp.cy - 30);
    t.up(2);
    CHECK(t.position(touch::DPAD).set());
  }
  std::printf(g_fail ? "test_touch_controls: %d failed\n" : "test_touch_controls: all passed\n", g_fail);
  return g_fail != 0;
}
