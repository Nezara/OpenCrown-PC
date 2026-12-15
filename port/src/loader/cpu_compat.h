// Older x64 CPUs: the PS4's Jaguar has MOVBE, BMI1 and LZCNT, which Intel before Haswell and AMD before Excavator lack
// (in part). The game and libc.prx use them (listed in cpu_compat_sites.inc); on such
// a CPU every use is patched at load time into a jump to an equivalent sequence. Without the patch MOVBE / ANDN /
// BEXTR / BLSI fault (bug report 33: equipment menu, movbe at eboot+0x491ec3) and LZCNT / TZCNT run as BSR / BSF and
// return wrong values. AVX has no fallback (the eboot has ~137k AVX instructions).
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

namespace dcp::loader::cpu_compat {

struct Cpu {
    std::string brand;
    bool avx = false;  // CPU and OS (XCR0 xmm + ymm state)
    bool movbe = false, bmi1 = false, lzcnt = false;
};
Cpu detect();

enum Module : uint8_t { kEboot = 0, kLibc = 1 };
enum Kind : uint8_t { kMovbeLoad = 1, kMovbeStore, kAndn, kBextr, kBlsi, kLzcnt, kTzcnt };
constexpr uint8_t kNoReg = 0xff, kMem = 0xfe;

// One instruction. size = operand bytes (2/4/8); len = its length; steal = bytes overwritten by the jump (>= 5, the
// following plain instructions are replayed after it; 0 = inside the previous site's steal, emulated by its
// trampoline). Operands: dst; a = movbe store source / andn first source / bextr control; rm = the other source, a
// register or kMem (base / index 0..15 or kNoReg, scale, disp). crc = CRC-32 of the `steal` bytes.
struct Site {
    uint8_t module, kind, size, len, steal, dst, a, rm, base, index, scale;
    int32_t disp;
    uint32_t rva, crc;
};
const Site* sites(size_t* count);

// Code equivalent to the site's own instruction (registers, memory and the flags it defines) at `out`, run in place
// of it: no stolen bytes, no jump back. Returns its length (at most kMaxEmit).
constexpr size_t kMaxEmit = 128;
size_t emit(const Site& s, uint8_t* out);

uint32_t crc32(const uint8_t* p, size_t n);

// Patches the module's sites whose feature `cpu` lacks; DCP_CPU_COMPAT=all patches every site (testing on a new CPU),
// =0 none. After relocation and the other code patches, before game code runs; logs one line. Returns sites patched.
size_t install(uint8_t* base, Module m, const Cpu& cpu);

}  // namespace dcp::loader::cpu_compat
