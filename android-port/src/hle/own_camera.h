// Per-machine camera in online adventures + the shared fight lock, on the 1.09 eboot: the PC port's
// port/src/hle/own_camera.{h,cpp} (the source of truth for behaviour and the side-datagram format) ported to the Vita
// code (notes/map/vita_wide_camera_109.md; PS4 evidence in notes/map/wide_camera.md 11-12). PC and Mobile builds with
// the feature agree on it in one room (side datagrams "OCW1" over net/rudp.h, byte-identical), either one hosting.
// On by default; DCP_OWN_CAMERA=0 (launcher: "Separate cameras when I host" off) turns it off for rooms we host.
// Guests follow the host, and a peer without the feature (an older build) keeps the whole room on the shared camera.
// While the gate holds (online party with a remote peer, Act round != Town00, at least one local player in the
// stage) each machine's camera frames only its own local players:
//   - the camera's player loops (PlayerBounds 0x8128a98c when called from camera code, AIUpdate 0x8128b778) get NULL
//     for players that are not local (the game's own test 0x810294fc on the GameServer player record);
//   - each SendDiffs (0x81289ea8) camera command (types 1, 2, 3, 5, 6) is applied to the local camera right after it
//     is sent (still sent, so a peer without the feature keeps the host's view), and queued commands of those types
//     are dropped (OnObjectCommand 0x8128e02a). Type 4 (mode word) stays shared;
//   - shared fight lock: section groups start / end with the host, a one-sided lease at the forward edge, live
//     enemies hold the party (own_camera.cpp).
// Outside the gate every hook gives the original result. Same dev switches as the PC: DCP_OWN_CAMERA_FILTER=0 /
// _RX=0 / _LOCAL=0 leave that part out; DCP_OWN_CAMERA_LOG=N one OWNCAM line every N vblanks; DCP_OWN_CAMERA_RXLOG=N
// the first N online camera commands; DCP_OWN_CAMERA_LOCKLOG=0 no OWNCAM-LOCK lines; DCP_OWN_CAMERA_DUMP=1 the stub
// bytes; DCP_OWN_CAMERA_INSTALL=0 patches nothing (A/B). On Android these are read from
// `adb shell setprop debug.opencrown.env "DCP_OWN_CAMERA_LOG=60"` too.
// Every patch site is checked against its expected bytes first; any mismatch installs nothing.
#pragma once

namespace guest {
class Memory;
}

namespace hle {

// Before any guest code runs (the JIT translates the patched bytes on first use), after skip_offers_install.
void own_camera_install(guest::Memory& mem);

}  // namespace hle
