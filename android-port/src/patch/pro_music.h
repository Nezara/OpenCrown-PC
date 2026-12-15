// Pro music patcher: builds, from the user's own dumps, a copy of the Vita 1.09 DRACRO_PATCH.CPK that also holds
// Dragon's Crown Pro's snd/bgm.acb + snd/bgm.awb (from Pro's DRACRO.CPK). With `orchestral`, the ACB's cue N
// (N < 200) plays what cue 200 + N plays: the set Pro's own BGM player (FUN_00068840 in the PS4 eboot) switches to
// with its soundtrack option. The game side (hle/pro_audio.h, --pro-music) mounts the result and gives the music a
// voice pool that streams HCA.
#pragma once
#include <atomic>
#include <cstdint>
#include <string>

namespace patch {

struct Progress {
  std::atomic<uint64_t> done{0}, total{0};
};

// Writes <out_dir>/DRACRO_PATCH.CPK (through a temporary file, renamed when complete). Returns "" or an error text.
std::string build_pro_music(const std::string& vita_patch_cpk, const std::string& pro_cpk, const std::string& out_dir,
                            bool orchestral, Progress* progress = nullptr);

}  // namespace patch
