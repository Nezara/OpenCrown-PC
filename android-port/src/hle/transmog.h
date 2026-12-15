// Transmogrify on OpenCrown Mobile: an owned weapon (or Fighter shield) takes another look of its weapon kind. Port of
// PC hle/weapon_transmog*.cpp onto the Vita 1.09 sites (notes/map/vita_transmog_109.md). The item record is never
// written: stats, name, price, the save and the online item stay the game's. Choices: savedata0:/weapon_transmog.txt,
// "uid <hero uid> <record key hex> <look index>" (same file format as PC).
//
// One lookup, "record -> substitute item id", feeds the sprite (Player arms / shield name vtable slots, HeroPreview
// calls), the icon (IconIndex call in Item_SetIcon) and the dropped weapon (Item_LostDescriptor calls). Online: bits
// 19..31 of Customize's "OCC1" choice word (needs Customize; same bits as PC, so Mobile <-> PC show each other's looks).
// Shop: a "Transmogrify" row in Morgan's menu (transmog_shop.cpp) with a 6-row frame built from stage/Menu.mbs.
// DCP_TRANSMOG=0 = off, DCP_TRANSMOG=<look> (dev) = player 1's equipped weapon (shield look: the shield) gets that look,
// not saved. DCP_TRANSMOG_LOG=1 logs every substitution.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace guest {
class Cpu;
class Memory;
}  // namespace guest

namespace hle {

// After customize_install (shares its block and MBS done point).
void transmog_install(guest::Memory& mem);

namespace transmog {

// ---- shared between transmog.cpp and transmog_shop.cpp ----
struct LookOption {
    int look, item_id, icon;
};
std::vector<LookOption> looks_for_class(int game_class, bool shield);
int own_look(uint32_t rec);
int class_slot(uint32_t rec, int game_class);  // 0 weapon of the class, 1 its shield (Fighter), -1 neither
int get_look(int32_t uid, uint32_t rec);       // -1 = own look
bool set_look(int32_t uid, uint32_t rec, int look);  // look -1 / own look = restore
int32_t hero_uid(uint32_t hero);
uint32_t save_hero(guest::Cpu& cpu, uint32_t ctx);   // player 1's save hero, 0 if none
void icon_raw(bool on);                              // shop look icons: no swap while on
std::string fmt_hex(uint32_t v);

// transmog_shop.cpp
struct ShopStubs {
    uint32_t build, motion, apply, input, help, help_msg;
};
// Validates the shop sites and fills `names` / `fns` for stub registration; false = shop row off.
bool shop_prepare(guest::Memory& mem);
// Writes the patches once the stubs (ARM `svc ; bx lr`) and the input relay are in place.
void shop_patch(guest::Memory& mem, const ShopStubs& s, uint32_t input_relay);
uint32_t shop_input_site();  // the List::Update call in MainMenu (relay replaces it and the next 8 bytes)
void hook_shop_build(guest::Cpu& cpu);
void hook_shop_motion(guest::Cpu& cpu);
void hook_shop_apply(guest::Cpu& cpu);
void hook_shop_input(guest::Cpu& cpu);
void hook_shop_help(guest::Cpu& cpu);
void hook_shop_help_msg(guest::Cpu& cpu);
uint32_t shop_mbs_done(guest::Cpu& cpu, uint32_t res);
bool shop_remap();

}  // namespace transmog
}  // namespace hle
