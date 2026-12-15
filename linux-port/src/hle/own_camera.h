// Per-machine camera in online adventures, milestone 2 "own view" (notes/map/wide_camera.md 11).
// On by default; DCP_OWN_CAMERA=0 (launcher option) turns it off for rooms we host. Guests follow
// the host, and a peer without the feature (older build, Android) keeps the whole room on the shared camera.
// While the gate holds (online party with a remote peer, Act round != Town00, at least one local player in the
// stage) each machine's camera frames only its own local players (couch players on the same machine all count):
//   - the camera's player loops (PlayerBounds 0x374be0 when called from camera code, AIUpdate 0x3721a0) get NULL for
//     players that are not local (the game's own test 0x271a0 on the GameServer player record);
//   - the camera is command-driven and host-owned: SendDiffs (0x371ca0) only sends commands, and what the command queue
//     hands to OnObjectCommand (0x371a30) is the host's stream on every machine. So each SendDiffs command (types
//     1, 2, 3, 5, 6) is applied to the local camera right after it is sent (it is still sent, so a peer without the
//     feature keeps the host's view), and queued commands of those types are dropped. Type 4 (mode word) stays shared.
// Outside the gate every hook runs the original instructions with the original result.
// Dev sub-switches (A/B tests): DCP_OWN_CAMERA_FILTER=0 / _RX=0 (keep queued commands) / _LOCAL=0 (no local apply)
// leave that part out (RX on with LOCAL off freezes the camera); DCP_OWN_CAMERA_LOG=N prints one OWNCAM line every N
// vblanks (gate inputs, per-player local test, counters); DCP_OWN_CAMERA_RXLOG=N dumps the first N online commands.
#pragma once
#include <cstdint>

namespace dcp::own_camera {

void install(uint8_t* eboot_base);  // each hook is skipped (and logged) if its expected bytes are not there

}  // namespace dcp::own_camera
