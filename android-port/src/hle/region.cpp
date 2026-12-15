// See region.h.
#include "hle/region.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <vector>

#include "guest/image.h"
#include "guest/memory.h"

namespace hle::region {
namespace {

struct Pair {
  uint32_t us, asia;
};
constexpr Pair kAsia[] = {
#include "hle/region_asia109.inc"
};

constexpr uint32_t kTextUs = 0x772664, kTextAsia = 0x797874;

Eboot g_eboot = Eboot::Unknown;
uint32_t g_image_end = 0x81d0c000;

}  // namespace

void detect(const guest::Image& img) {
  g_eboot = Eboot::Unknown;
  uint32_t end = 0;
  for (const guest::Segment& s : img.segments) end = std::max(end, s.vaddr + s.memsz);
  if (end) g_image_end = (end + 0xfff) & ~0xfffu;
  if (!img.segments.empty() && img.segments[0].vaddr == 0x81000000) {
    if (img.segments[0].memsz == kTextUs) g_eboot = Eboot::Us109;
    else if (img.segments[0].memsz == kTextAsia) g_eboot = Eboot::Asia109;
  }
  std::fprintf(stderr, "[region] eboot: %s (image end 0x%08x)\n", name(), g_image_end);
}

Eboot eboot() { return g_eboot; }

const char* name() {
  switch (g_eboot) {
    case Eboot::Us109: return "US 1.09 (PCSE00019)";
    case Eboot::Asia109: return "Asia 1.09 (PCSH00050)";
    default: return "unknown (treated as US 1.09)";
  }
}

uint32_t at(uint32_t us109) {
  if (g_eboot != Eboot::Asia109) return us109;
  const uint32_t a = us109 & ~1u;
  auto it = std::lower_bound(std::begin(kAsia), std::end(kAsia), a, [](const Pair& p, uint32_t v) { return p.us < v; });
  if (it == std::end(kAsia) || it->us != a) return 0;
  return it->asia | (us109 & 1u);
}

bool remap(std::initializer_list<uint32_t*> addrs, const char* who) {
  std::vector<uint32_t> out;
  out.reserve(addrs.size());
  for (uint32_t* p : addrs) {
    const uint32_t v = at(*p);
    if (!v) {
      std::fprintf(stderr, "[region] %s: 0x%08x is not in the %s table; not installed\n", who, *p, name());
      return false;
    }
    out.push_back(v);
  }
  size_t i = 0;
  for (uint32_t* p : addrs) *p = out[i++];
  return true;
}

bool code_same(const guest::Memory& mem, uint32_t at, const uint8_t* expect, uint32_t n) {
  if (!mem.valid(at, n)) return false;
  const uint8_t* got = mem.ptr(at);
  if (g_eboot != Eboot::Asia109) return std::memcmp(got, expect, n) == 0;
  uint32_t i = 0;
  while (i + 2 <= n) {
    const uint16_t e = uint16_t(expect[i] | expect[i + 1] << 8), g = uint16_t(got[i] | got[i + 1] << 8);
    const bool wide = (e >> 11) >= 0x1d;
    if (wide && i + 4 <= n) {
      const uint16_t e2 = uint16_t(expect[i + 2] | expect[i + 3] << 8), g2 = uint16_t(got[i + 2] | got[i + 3] << 8);
      const uint16_t op = e & 0xfbf0;
      if (op == 0xf240 || op == 0xf2c0) {  // MOVW / MOVT: opcode and Rd only
        if ((e & 0xfbf0) != (g & 0xfbf0) || (e2 & 0x0f00) != (g2 & 0x0f00) || (g2 & 0x8000)) return false;
      } else if (e != g || e2 != g2) {
        return false;
      }
      i += 4;
    } else {
      if (e != g) return false;
      i += 2;
    }
  }
  return i == n || got[i] == expect[i];
}

Range skip_offers_cave() {
  if (g_eboot == Eboot::Asia109) return {0x81797880, 0x81797a00};  // text ends 0x81797874
  return {0x81772700, 0x81772880};
}

Range own_camera_cave() {
  if (g_eboot == Eboot::Asia109) return {0x81797a00, 0x81798000};
  return {0x81772880, 0x81773000};
}

uint32_t image_end() { return g_image_end; }

int32_t system_lang(int32_t us_value) {
  if (g_eboot != Eboot::Asia109) return us_value;
  const char* v = std::getenv("DCP_LANG");
  if (v && std::strcmp(v, "ko") == 0) return 9;  // SCE_SYSTEM_PARAM_LANG_KOREAN
  return 10;                                     // SCE_SYSTEM_PARAM_LANG_CHINESE_T
}

int32_t enter_button(int32_t us_value) {
  if (g_eboot != Eboot::Asia109) return us_value;
  const char* v = std::getenv("DCP_CONFIRM");
  return v && std::strcmp(v, "circle") == 0 ? 0 : 1;  // 0 Circle, 1 Cross
}

}  // namespace hle::region
