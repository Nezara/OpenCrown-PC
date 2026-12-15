// Customize (colour 5) on OpenCrown Mobile: per-element colours for all six classes, online-synced with PC.
// Maps: notes/map/vita_customize_menu_109.md, vita_customize_engine_109.md.
#pragma once
#include <cstdint>

namespace guest {
class Cpu;
class Memory;
}

namespace hle {

// Before any guest code runs, after the other installs. All or nothing on unexpected bytes; DCP_CUSTOMIZE=0 = off.
void customize_install(guest::Memory& mem);

// For Transmogrify (hle/transmog.cpp), which shares the online block and the MBS done point.
bool customize_installed();
uint32_t customize_nonce();  // this machine's block nonce
struct CustomizeExtras {
    void (*inject)(guest::Cpu&, uint32_t hero, uint32_t pad) = nullptr;  // every create-player request, after Customize
    void (*learn)(guest::Cpu&, uint32_t slot, int idx) = nullptr;         // after every PlayerSlot_Assign
    uint32_t (*mbs_done)(guest::Cpu&, uint32_t res) = nullptr;            // non-alias banks: a new image (relocated) or 0
};
void customize_set_extras(const CustomizeExtras& e);

}  // namespace hle
