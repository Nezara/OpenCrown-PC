// A small Thumb-2 assembler for the eboot patches (hle/skip_offers.cpp, hle/own_camera.cpp): BL / B.W / BLX to a
// fixed address, 16-bit opcodes as given, labels for short branches, a literal pool at the end.
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace hle::thumb {

// Thumb-2 BL / B.W (T4) from `at` to `to`, both Thumb; false when out of the +-16 MiB range.
inline bool enc32(uint32_t at, uint32_t to, bool link, uint8_t out[4]) {
  int64_t off = int64_t(to) - int64_t(at) - 4;
  if (off < -(int64_t(1) << 24) || off >= (int64_t(1) << 24) || (off & 1)) return false;
  uint32_t u = uint32_t(off);
  uint32_t s = (u >> 24) & 1, i1 = (u >> 23) & 1, i2 = (u >> 22) & 1;
  uint32_t j1 = ~(i1 ^ s) & 1, j2 = ~(i2 ^ s) & 1;
  uint16_t h1 = uint16_t(0xf000 | s << 10 | ((u >> 12) & 0x3ff));
  uint16_t h2 = uint16_t((link ? 0xd000 : 0x9000) | j1 << 13 | j2 << 11 | ((u >> 1) & 0x7ff));
  out[0] = uint8_t(h1), out[1] = uint8_t(h1 >> 8), out[2] = uint8_t(h2), out[3] = uint8_t(h2 >> 8);
  return true;
}

// Thumb BLX (T2) from `at` (Thumb) to an ARM function at `to` (4-aligned): offset from Align(at + 4, 4).
inline bool enc_blx(uint32_t at, uint32_t to, uint8_t out[4]) {
  int64_t off = int64_t(to) - int64_t((at + 4) & ~3u);
  if (off < -(int64_t(1) << 24) || off >= (int64_t(1) << 24) || (off & 3)) return false;
  uint32_t u = uint32_t(off);
  uint32_t s = (u >> 24) & 1, i1 = (u >> 23) & 1, i2 = (u >> 22) & 1;
  uint32_t j1 = ~(i1 ^ s) & 1, j2 = ~(i2 ^ s) & 1;
  uint16_t h1 = uint16_t(0xf000 | s << 10 | ((u >> 12) & 0x3ff));
  uint16_t h2 = uint16_t(0xc000 | j1 << 13 | j2 << 11 | ((u >> 1) & 0x7fe));  // H (bit 0) = 0
  out[0] = uint8_t(h1), out[1] = uint8_t(h1 >> 8), out[2] = uint8_t(h2), out[3] = uint8_t(h2 >> 8);
  return true;
}

struct Thumb {
  enum Kind { kBne, kB, kCbz, kCbnz, kLdrLit, kBl };
  struct Fix {
    size_t pos;
    Kind kind;
    size_t target;
    uint16_t reg;
  };
  explicit Thumb(uint32_t at) : base(at) {}
  uint32_t base;  // 4-aligned
  std::vector<uint8_t> b;
  std::vector<Fix> fixes;
  std::vector<long> labels;
  std::vector<uint32_t> lits;
  bool ok = true;

  uint32_t here() const { return base + uint32_t(b.size()); }
  void h(uint16_t v) { b.push_back(uint8_t(v)), b.push_back(uint8_t(v >> 8)); }
  void bytes(const uint8_t* p, size_t n) { b.insert(b.end(), p, p + n); }
  size_t label() { return labels.push_back(-1), labels.size() - 1; }
  void bind(size_t l) { labels[l] = long(b.size()); }
  uint32_t addr(size_t l) const { return base + uint32_t(labels[l]); }  // after bind
  void branch(Kind k, size_t l, uint16_t rn = 0) { fixes.push_back({b.size(), k, l, rn}), h(0); }
  void bl(size_t l) { fixes.push_back({b.size(), kBl, l, 0}), h(0), h(0); }  // bl to a label of this block
  void ldr_lit(uint16_t rt, uint32_t v) { lits.push_back(v), fixes.push_back({b.size(), kLdrLit, lits.size() - 1, rt}), h(0); }
  void far(uint32_t to, bool link) {
    uint8_t w[4];
    ok = ok && enc32(here(), to, link, w);
    bytes(w, 4);
  }
  void blx(uint32_t arm_fn) {  // to an ARM function (an `svc ; bx lr` hook stub)
    uint8_t w[4];
    ok = ok && enc_blx(here(), arm_fn, w);
    bytes(w, 4);
  }
  bool finish() {
    if (b.size() & 2) h(0xbf00);  // nop: the pool is word aligned
    size_t pool = b.size();
    for (uint32_t v : lits) h(uint16_t(v)), h(uint16_t(v >> 16));
    for (const Fix& f : fixes) {
      uint32_t at = base + uint32_t(f.pos);
      uint32_t v;
      if (f.kind == kLdrLit) {  // ldr rt, [pc, #imm8*4]: from Align(at + 4, 4)
        long d = long(base + pool + 4 * f.target) - long((at + 4) & ~3u);
        if (d < 0 || d > 1020) return false;
        v = 0x4800u | f.reg << 8 | uint32_t(d / 4);
      } else {
        if (labels[f.target] < 0) return false;
        if (f.kind == kBl) {
          if (!enc32(at, base + uint32_t(labels[f.target]), true, &b[f.pos])) return false;
          continue;
        }
        long d = long(base + labels[f.target]) - long(at + 4);
        if (f.kind == kBne) {
          if (d < -256 || d > 254) return false;
          v = 0xd100u | (uint32_t(d >> 1) & 0xff);
        } else if (f.kind == kB) {
          if (d < -2048 || d > 2046) return false;
          v = 0xe000u | (uint32_t(d >> 1) & 0x7ff);
        } else {  // cbz / cbnz: forward 0..126
          if (d < 0 || d > 126) return false;
          v = 0xb100u | (f.kind == kCbnz ? 0x800u : 0) | uint32_t((d >> 6) & 1) << 9 | uint32_t((d >> 1) & 0x1f) << 3 | f.reg;
        }
      }
      b[f.pos] = uint8_t(v), b[f.pos + 1] = uint8_t(v >> 8);
    }
    return ok;
  }
};

}  // namespace hle::thumb
