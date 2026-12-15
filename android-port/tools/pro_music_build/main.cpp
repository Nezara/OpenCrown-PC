// pro_music_build: the launcher's Pro music patcher (patch/pro_music.h) on the dev PC.
//   pro_music_build <vita 1.09 DRACRO_PATCH.CPK> <Pro DRACRO.CPK> <out dir> [--original]
#include <cstdio>
#include <cstring>

#include "patch/pro_music.h"

int main(int argc, char** argv) {
  if (argc < 4) {
    std::fprintf(stderr, "usage: pro_music_build <vita DRACRO_PATCH.CPK> <Pro DRACRO.CPK> <out dir> [--original]\n");
    return 2;
  }
  bool orchestral = !(argc > 4 && !std::strcmp(argv[4], "--original"));
  patch::Progress p;
  std::string err = patch::build_pro_music(argv[1], argv[2], argv[3], orchestral, &p);
  if (!err.empty()) {
    std::fprintf(stderr, "pro_music_build: %s\n", err.c_str());
    return 1;
  }
  std::printf("wrote %s/DRACRO_PATCH.CPK (%llu bytes, %s)\n", argv[3], (unsigned long long)p.done.load(),
              orchestral ? "orchestral" : "original");
  return 0;
}
