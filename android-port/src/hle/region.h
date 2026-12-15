// Which 1.09 eboot is loaded: the US one (PCSE00019, every address in hle/ is written for it) or the Asian one
// (PCSH00050, same game code compiled with a different layout). The hooks keep their US addresses and look up the
// loaded eboot's with region::at() at install time; an address the Asian table lacks turns that hook off.
#pragma once
#include <cstdint>
#include <initializer_list>

namespace guest {
class Memory;
struct Image;
}  // namespace guest

namespace hle::region {

enum class Eboot { Unknown, Us109, Asia109 };

// From the code segment's size (US 0x772664, Asia 0x797874). Call once after load_image, before any *_install.
void detect(const guest::Image& img);
Eboot eboot();
const char* name();
inline bool us() { return eboot() != Eboot::Asia109; }  // US 1.09, or an unknown eboot treated as before

// US 1.09 address -> the loaded eboot's (Thumb bit kept). 0 = not found in this eboot.
uint32_t at(uint32_t us109);
// Rewrites each address in place; false (logged with `who`) when any is missing, then nothing is changed.
bool remap(std::initializer_list<uint32_t*> addrs, const char* who);

// Compares game code with bytes read from the US eboot. On another eboot the MOVW / MOVT immediates (data
// addresses) are not compared, the same masking the region scan used; everything else must match.
bool code_same(const guest::Memory& mem, uint32_t at, const uint8_t* expect, uint32_t n);

// Free room for our stubs in the zero tail of the text segment's last page.
struct Range {
  uint32_t lo, hi;
};
Range skip_offers_cave();  // US 0x81772700..0x81772880
Range own_camera_cave();   // US 0x81772880..0x81773000
uint32_t image_end();      // first page after the whole eboot (US 0x81d0c000)

// Asian eboot only: the system language the game is told (Traditional Chinese, or Korean with DCP_LANG=ko) and
// the enter button (Circle with DCP_CONFIRM=circle), since its text and button layout follow the system settings.
int32_t system_lang(int32_t us_value);
int32_t enter_button(int32_t us_value);

}  // namespace hle::region
