// Pro audio test (branch android-pro-audio). DCP_CRI_LOG=1: CRI's error / warning notifier (0x8145f402 in the
// 1.09 eboot) calls the game's printf import instead of its registered callback, so every CRI message reaches our
// log. Site 0x8145f47c: `movw r0,#0x74e8; movt r0,#0x8186; ldr r1,[r0]; cbz r1` (callback global 0x818674e8)
// becomes `movw r1,#0x674c; movt r1,#0x8150; nop; nop` (SceLibc printf stub); the following `blx lr` passes
// (msg, 0, 0, 0).
#include "hle/pro_audio.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <thread>

#include "guest/memory.h"
#include "hle/region.h"

namespace hle {
namespace {

constexpr uint32_t kNotifyCb = 0x8145f47c;
constexpr uint8_t kNotifyCbBytes[] = {0x47, 0xf2, 0xe8, 0x40, 0xc8, 0xf2, 0x86, 0x10, 0x01, 0x68, 0x29, 0xb1};
constexpr uint8_t kToPrintf[] = {0x46, 0xf2, 0x4c, 0x71, 0xc8, 0xf2, 0x50, 0x11, 0x00, 0xbf, 0x00, 0xbf};

bool on(const char* env) {
  const char* v = std::getenv(env);
  return v && std::strcmp(v, "1") == 0;
}

// DCP_POOL_DUMP=1: 20 s after start, log CRI's voice-pool list (head 0x81866fe4: node {pool, next}; pool +0x10 id,
// +0x14 format mask, +0x18 caps: bits 0..19 max rate, 20..23 renderer, 24..29 max channels, 30 streaming;
// +0x0c / +0x0e voice counts), read by the lookup at 0x8143aab4.
void pool_dump(guest::Memory* mem) {
  std::this_thread::sleep_for(std::chrono::seconds(20));
  uint32_t node = mem->read<uint32_t>(region::at(0x81866fe4));
  for (int n = 0; node && n < 32; n++) {
    uint32_t pool = mem->read<uint32_t>(node);
    uint32_t caps = mem->read<uint32_t>(pool + 0x18);
    std::fprintf(stderr, "[pro_audio] pool %08x id %08x formats %08x rate %u ch %u renderer %u streaming %u voices %d/%d\n",
                 pool, mem->read<uint32_t>(pool + 0x10), mem->read<uint32_t>(pool + 0x14), caps & 0xfffff,
                 (caps >> 24) & 0x3f, (caps >> 20) & 0xf, (caps >> 30) & 1, int16_t(mem->read<uint16_t>(pool + 0xe)),
                 int16_t(mem->read<uint16_t>(pool + 0xc)));
    node = mem->read<uint32_t>(node + 4);
  }
}

}  // namespace

// DCP_PRO_AUDIO=1: the streaming voice pools 0x5678 (music, 2 voices stereo) and 0x9abc (narration, 1 voice mono),
// made by the sound init (0x813df2b6..0x813df2fc) with the ATRAC9 allocator f81424b40, are made with the standard
// (HCA) allocator f814254f2 instead, so Pro's streamed HCA music / narration find a pool with a streamer. The
// standard config has a 7th word (decode latency, [sp+0xb4], left at 0x1234 by the first pool): the rewritten
// block stores max rate from r8 (96000, the other pools' rate) instead of loading 48000 and zeroes [sp+0xb4].
// The Vita's own ATRAC9 music / narration then have no pool: only with Pro's files swapped in.
uint32_t kPoolBlock = 0x813df2b6, kPoolCall2 = 0x813df2f8, kSePoolVoices = 0x813df22c;  // US 1.09, mapped on install
constexpr uint8_t kPoolBlockBytes[] = {0x4b, 0xf6, 0x80, 0x30, 0xcd, 0xe9, 0x29, 0x20, 0x01, 0x21, 0xcd,
                                       0xe9, 0x2b, 0x11, 0x45, 0xf2, 0x78, 0x63, 0xcd, 0xe9, 0x27, 0x32,
                                       0x27, 0xa8, 0x00, 0x21, 0x00, 0x22, 0x45, 0xf0, 0x35, 0xfc};
constexpr uint8_t kPoolBlockNew[] = {0xcd, 0xe9, 0x29, 0x28, 0x01, 0x21, 0xcd, 0xe9, 0x2b, 0x11, 0x45,
                                     0xf2, 0x78, 0x63, 0xcd, 0xe9, 0x27, 0x32, 0x27, 0xa8, 0x00, 0x21,
                                     0x00, 0x22, 0x2d, 0x91, 0x00, 0xbf, 0x46, 0xf0, 0x0e, 0xf9};
constexpr uint8_t kPoolCall2Bytes[] = {0x45, 0xf0, 0x22, 0xfc};  // bl f81424b40
constexpr uint8_t kPoolCall2New[] = {0x46, 0xf0, 0xfb, 0xf8};    // bl f814254f2

void install_pools(guest::Memory& mem) {
  if (!region::remap({&kPoolBlock, &kPoolCall2, &kSePoolVoices}, "pro_audio pools")) return;
  if (!region::code_same(mem, kPoolBlock, kPoolBlockBytes, sizeof kPoolBlockBytes) ||
      !region::code_same(mem, kPoolCall2, kPoolCall2Bytes, 4)) {
    std::fprintf(stderr, "[pro_audio] unexpected bytes at the voice pool setup; DCP_PRO_AUDIO not installed\n");
    return;
  }
  // Every HCA voice needs one of the game's 32 PCM system voices (max_sys_voice_pcm of CriAtomExConfig_VITA;
  // "E201201191: Can not allocate system voice" otherwise): the sound-effect pool 0x1234 (`movs r5, #0x1f` at
  // 0x813df22c, 31 voices) gives 3 to the two streaming pools.
  if (mem.read<uint16_t>(kSePoolVoices) != 0x251f) {
    std::fprintf(stderr, "[pro_audio] unexpected bytes at the SE pool size; DCP_PRO_AUDIO not installed\n");
    return;
  }
  mem.write<uint16_t>(kSePoolVoices, 0x251c);  // movs r5, #0x1c
  mem.copy_in(kPoolBlock, kPoolBlockNew, sizeof kPoolBlockNew);
  // Narration (0x9abc) stays ATRAC9 (the Vita's own banks) unless DCP_PRO_NARRATION=1; its config inherits rate
  // 96000 and a zero 7th word from the block above, both fine for the ATRAC9 allocator (6-word config, the 0x1234
  // ATRAC9 pool already uses 96000).
  if (on("DCP_PRO_NARRATION")) mem.copy_in(kPoolCall2, kPoolCall2New, sizeof kPoolCall2New);
  std::fprintf(stderr, "[pro_audio] streaming pool 0x5678 (music)%s -> HCA\n",
               on("DCP_PRO_NARRATION") ? " and 0x9abc (narration)" : "");
}

void pro_audio_install(guest::Memory& mem) {
  if (on("DCP_PRO_AUDIO")) install_pools(mem);
  if (on("DCP_POOL_DUMP")) std::thread(pool_dump, &mem).detach();
  if (!on("DCP_CRI_LOG")) return;
  if (!region::us()) {  // kToPrintf holds the US printf stub's address
    std::fprintf(stderr, "[pro_audio] DCP_CRI_LOG: US eboot only; not installed\n");
    return;
  }
  if (!mem.valid(kNotifyCb, sizeof kNotifyCbBytes) ||
      std::memcmp(mem.ptr(kNotifyCb), kNotifyCbBytes, sizeof kNotifyCbBytes) != 0) {
    std::fprintf(stderr, "[pro_audio] unexpected bytes at the CRI notifier; DCP_CRI_LOG not installed\n");
    return;
  }
  mem.copy_in(kNotifyCb, kToPrintf, sizeof kToPrintf);
  std::fprintf(stderr, "[pro_audio] CRI messages -> printf\n");
}

}  // namespace hle
