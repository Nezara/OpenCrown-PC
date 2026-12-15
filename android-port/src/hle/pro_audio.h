// Pro audio test hooks (branch android-pro-audio); see pro_audio.cpp.
#pragma once

namespace guest {
class Memory;
}

namespace hle {

// Before any guest code runs.
void pro_audio_install(guest::Memory& mem);

}  // namespace hle
