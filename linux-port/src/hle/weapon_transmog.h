// Experimental (weapon-transmog fork): an owned weapon (or Fighter shield) takes another look of the same weapon kind.
// Map: notes/map/weapon_looks.md. The item record is never written: stats, name, price, the save and the online item
// stay the game's. Choices: <save root>/weapon_transmog.txt, "uid <hero uid> <record key hex> <look index>".
//
// One lookup, "record -> substitute item id" (a master-table id of the same kind with the target look + icon), feeds:
//  - sprite: Player::ArmsFtxName / ShieldFtxName (vt+0xab8 / +0xac0, 8 vtables), HeroPreview calls 0x39f49d / 0x39f4f2;
//  - icon: Item_SetIcon 0x221e0 (every item list / detail / shop screen);
//  - dropped weapon: Item_LostDescriptor 0x215c0 (drop actors, RefreshAppearance preload).
// Icon / drop run the original on a stack copy with the id bits replaced.
// Records are matched by logic::make_key (serialized fields only). Online: the target looks of the hero's equipped
// weapon / shield ride in the free bits 19..31 of Customize's "OCC1" choice word at hero padding +0x116 (the only free
// padding: +0x126.. holds a name), written into the create-player request (chained onto 0x31344 after Customize);
// peers read it from the slot record (sprite) and remember it per slot at the slot assign 0x4376e3 (dropped weapon).
// Old builds / Vita peers show the real weapon.
// The sprite is only asked at scene setup (RefreshAppearance), so a change shows from the next scene; icons at once.
// DCP_TRANSMOG=<look index> (dev): player 1's equipped weapon (a shield look index: the shield) gets that look, not saved.
// DCP_TRANSMOG=0 disables the feature (look 0 is no weapon look). DCP_TRANSMOG_LOG=1 logs every substitution.
#pragma once
#include <cstdint>
#include <vector>

namespace dcp::weapon_transmog {

void install(uint8_t* eboot_base);  // after custom_colours::install (chains its 0x31344 relay, shares its block)

struct LookOption {
    int look;     // master +0x10
    int item_id;  // representative item id: draw its icon with the game's own icon code
    int icon;     // master +0x14
};
// Looks a class can pick (shield: Fighter only), by look index; includes the default look.
std::vector<LookOption> looks_for_class(int game_class, bool shield);
// The record's own look (master +0x10), -1 if not a weapon / shield.
int own_look(const void* record);

// Player 1's hero uid in the loaded save, -1 if none.
int32_t current_hero_uid();
// Target look of a record for a hero, -1 = none (shows its own look).
int get_look(int32_t uid, const void* record);
// Sets (persists) the target look; the record's own look or -1 clears. False: not a weapon / shield, or the look is
// not one of its kind's looks.
bool set_look(int32_t uid, const void* record, int look);
bool clear_look(int32_t uid, const void* record);
// Same for current_hero_uid().
int get_look(const void* record);
bool set_look(const void* record, int look);
bool clear_look(const void* record);
// No live refresh: RefreshAppearance mid-scene would drop and re-request the arms handle while the resource manager is
// busy (it only runs at STEP_SETUP_CUSTOMSET). Always false; the sprite follows at the next scene setup.
bool refresh_now();

// For the shop menu (weapon_transmog_shop.cpp, Morgan's "Weapon Look" row).
uint64_t save_hero();      // player 1's save hero (0x21d0 B), 0 if none
uint64_t save_item_box();  // the save's item box (500 records of 0x54 B), 0 if none
// 0 = a weapon of the class, 1 = its shield (Fighter), -1 = neither.
int class_slot(const void* record, int game_class);
void icon_raw(bool on);  // main thread: Item_SetIcon calls show the record's own item (no look swap) while on
void install_shop(uint8_t* eboot_base);

}  // namespace dcp::weapon_transmog
