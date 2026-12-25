// Own camera per machine + shared fight lock on the 1.09 eboot, see own_camera.h; addresses and the asm evidence in
// notes/map/vita_wide_camera_109.md (every site below re-read in capstone on update109.elf). The logic is
// port/src/hle/own_camera.cpp line for line; only the offsets and the hook mechanics differ.
//
// Hook mechanics: each patched site calls (BLX) an ARM stub `svc #n ; bx lr` in the zero tail after the text segment
// (0x81772880.., after hle/skip_offers.cpp's stubs), which lands in a host function below on the game's guest thread
// (guest/hle.h hle_register_hook). Guest functions are called back through Cpu::call.
//   0x8128aa02  PlayerBounds validity loop `bl 0x811c6cb4` (player getter `[mgr+0xa8+0x10*i]`, NULL for i outside
//               0..3)      -> blx S_PB: r0 = mgr, r1 = i; PlayerBounds' caller = [sp+0x4c] (push.w 9 regs 0x24 +
//               vpush 4 s-regs 0x10 + sub 0x1c); filtered only for the camera callers 0x8128b30b / 0x8128ba5b /
//               0x8128d041 (event objects call it too). Its rect loop (0x8128aae2) only reads players this loop
//               marked (byte [sp+8+i]), so one site is enough.
//   0x8128bc46  AIUpdate's player loop (one loop on 1.09; the PS4 has an unswitched pair) `bl 0x811c6cb4` -> blx S_AI.
//   0x8128e02a  OnObjectCommand entry `push {r4,lr} ; cbnz r1,..` -> b.w RX relay: push {r4,lr} ; cbz r1 -> 0 ;
//               blx S_RX (host: r2 = 1 drop, r0 / r1 kept) ; drop -> 1 ; else b.w 0x8128e032 (ldrsh r2,[r1,#0xc];
//               r2 / r3 are loaded there before any read). The "unhooked" entry (local apply) = the same without S_RX.
//   SendDiffs NetObj::Send sites (vt+0xa8; Send 0x8105c52a reads only r0 = camera, r1 = command; r0 unused after):
//               0x81289fb2 / 0x8128a08e / 0x8128a14a `ldr.w r2,[r2,#0xa8] ; blx r2` -> bl SEND_A ; nop (types 1-3),
//               0x8128a1ae `adds r1,r7,#0 ; blx r2` -> bl SEND_5, 0x8128a210 `adds r1,r6,#0 ; blx r2` -> bl SEND_6.
//               Relay: the replaced instruction, push {r4-r6,lr}, Send, blx S_LOCAL (host: r0 = apply locally?), then
//               the unhooked OnObjectCommand on the same command (a stack object the caller destroys right after).
//   0x812f335e  ScrollCheck state 0 `bl 0x812f2d62` (in view)        -> blx S_INVIEW: r0 = group
//   0x812f32ac  state 1 `bl 0x812f3002` (live enemy count)            -> blx S_COUNT: r0 = group
//   0x812f32fe  lease renew `bl 0x8101616a` (SetLimitA)               -> blx S_LEASE_A: r0 = ViewCamera, r1, r7 = group
//   0x812f3306  `bl 0x81016176` (SetLimitB; a plain bl on 1.09)       -> blx S_LEASE_B: r0 = ViewCamera, r1
//   0x8128a282  camera per-frame post-update 0x8128a24a (PS4 0x371ba0; called in every camera state) `adds r0,r4,#0 ;
//               bl 0x81289be2` (PS4 `call 0x372000` at 0x371bf1) -> bl POST relay: blx S_POST (ticks), then b.w
//               0x81289be2 with r0 = camera again.
//   0x81099af0 / 0x81099b58  move commit x clamps `bl 0x81012f50` (lease active) -> blx S_CLAMP: r0 = ViewCamera, r6 = actor
// At every BL site r0-r3, ip, lr are caller-saved; the hooks set only r0 (S_RX: r2).
// Gate (every call, a dozen reads): psys+0xb4a8 & [0x8183e684] (the slot recompute 0x81393472 sets it while the net
// interface is connected) and at least two used slots in psys+0xb4b4 + 0x1c*i (0xff unused); Act+0xcc (round) not 9
// (Town00, the game's own test 0x812c8904) and not -1; at least one local player valid in the stage.
#include "hle/own_camera.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <map>
#include <mutex>
#include <vector>

#include "guest/cpu.h"
#include "guest/hle.h"
#include "guest/memory.h"
#include "hle/common.h"
#include "hle/region.h"
#include "hle/thumb_asm.h"
#include "net/rudp.h"

namespace hle {
namespace {

using guest::Cpu;
using guest::Memory;
using thumb::enc32;
using thumb::enc_blx;
using thumb::Thumb;

// 1.09 globals and functions (Thumb functions carry bit 0 for Cpu::call).
// US 1.09 addresses; own_camera_install maps them to the loaded eboot (hle/region.h).
uint32_t kGameSys = 0x817eeaa4;   // [kGameSys] = the game sys object (PS4 [0xc1dc40])
uint32_t kNetMask = 0x8183e684;   // [kNetMask] = this machine's net mask (PS4 [0xc15b20])
uint32_t kIsHost = 0x810283c1, kCount = 0x812f3003, kInView = 0x812f2d63;
uint32_t kSetLimitA = 0x8101616b, kSetLimitB = 0x81016177;
uint32_t kLeaseOn = 0x81012f51;   // ViewCamera lease active (PS4 0x11450)
uint32_t kBaseXFn = 0x81476e39;   // ScrollCheck vt+0x14c: (int)[this+0x188]
// Game sys fields (PS4 +0x78 / +0x80 / +0x88 / +0x90 / +0xc0).
constexpr uint32_t kSysNet = 0x58, kSysServer = 0x5c, kSysAct = 0x60, kSysPlayers = 0x64, kSysView = 0x7c;

Memory* g_mem = nullptr;
thread_local Cpu* t_cpu = nullptr;  // the guest core of the hook running on this host thread (for Cpu::call)
bool g_filter = true, g_rx = true, g_local = true;
uint64_t g_log_n = 0, g_log_next = 0;
long g_rx_muted[7] = {}, g_filtered = 0, g_local_applied = 0, g_self_applied = 0, g_rx_other = 0, g_post_calls = 0;

template <class T> T rd(uint32_t a) { return g_mem->read<T>(a); }  // 0 for unmapped memory
uint32_t gcall(uint32_t fn, std::initializer_list<uint32_t> args) { return t_cpu ? t_cpu->call(fn, args) : 0; }

uint32_t gs() { return rd<uint32_t>(kGameSys); }

bool online(uint32_t g) {
  uint32_t ps = rd<uint32_t>(g + kSysNet);
  if (!ps || !(rd<uint32_t>(ps + 0xb4a8) & rd<uint32_t>(kNetMask))) return false;
  int used = 0;
  for (int i = 0; i < 4; ++i) used += rd<int32_t>(ps + 0xb4b4 + 0x1c * i) != 0xff;
  return used >= 2;
}

int32_t round_of(uint32_t g) {
  uint32_t act = rd<uint32_t>(g + kSysAct);
  return act ? rd<int32_t>(act + 0xcc) : -1;
}

uint32_t player(uint32_t g, int i) {  // 0x811c6cb4
  uint32_t mgr = rd<uint32_t>(g + kSysPlayers);
  return mgr && i >= 0 && i < 4 ? rd<uint32_t>(mgr + 0xa8 + 0x10 * uint32_t(i)) : 0;
}

uint32_t record(uint32_t g, int i) {  // GameServer player record (0x8119b48c)
  uint32_t srv = rd<uint32_t>(g + kSysServer);
  return srv ? srv + 0x7c + 0x23ac * uint32_t(i) : 0;
}

// 0x810294fc: kind +0x21dc == 0 (not -1) and none of this machine's mask bits in +0x21e0.
bool local(uint32_t g, int i) {
  uint32_t rec = record(g, i);
  return rec && rd<int32_t>(rec + 0x21dc) == 0 && !(rd<uint32_t>(rec + 0x21e0) & rd<uint32_t>(kNetMask));
}

// Valid for the camera like PlayerBounds counts it (exists, state test 0x8119b3ba, in the current stage).
bool in_stage(uint32_t g, uint32_t p) {
  uint32_t act = rd<uint32_t>(g + kSysAct);
  uint8_t st = p ? rd<uint8_t>(p + 0x98) : 0;
  return p && act && (st < 0x80 || st > 0x82) && rd<int32_t>(p + 0x654) == rd<int32_t>(act + 0xb4);
}

bool g_room_on = false;  // game thread: the room agreed on separate cameras (room_tick, below)

bool gate(uint32_t g) {
  if (!g || !g_room_on || !online(g)) return false;
  int32_t r = round_of(g);
  if (r < 0 || r == 9 || r >= 0xff) return false;
  for (int i = 0; i < 4; ++i)
    if (local(g, i) && in_stage(g, player(g, i))) return true;
  return false;
}

void log_line(uint32_t g) {
  uint64_t v = vblank_count();
  if (!g_log_n || v < g_log_next) return;
  g_log_next = v - v % g_log_n + g_log_n;
  uint32_t ps = rd<uint32_t>(g + kSysNet), act = rd<uint32_t>(g + kSysAct);
  char b[1024];
  int n = std::snprintf(b, sizeof b, "OWNCAM v%llu gate %d online %d round %d stage %d flags 0x%x |",
                        (unsigned long long)v, gate(g), online(g), round_of(g), act ? rd<int32_t>(act + 0xb4) : -1,
                        ps ? rd<uint32_t>(ps + 0xb4a8) : 0);
  for (int i = 0; i < 4 && n < int(sizeof b) - 120; ++i) {
    uint32_t p = player(g, i), rec = record(g, i);
    if (!p) continue;
    n += std::snprintf(b + n, sizeof b - n, " P%d local %d valid %d x %.1f rec %d/0x%x idx %d", i + 1, local(g, i),
                       in_stage(g, p), rd<float>(p + 0x304), rec ? rd<int32_t>(rec + 0x21dc) : -9,
                       rec ? rd<uint32_t>(rec + 0x21e0) : 0, rec ? rd<int32_t>(rec + 0x21d8) : -9);
  }
  std::snprintf(b + n, sizeof b - n, " | filtered %ld rx-muted %ld/%ld/%ld/%ld/%ld/%ld type4 %ld sends in-send %ld local %ld post %ld\n",
                g_filtered, g_rx_muted[1], g_rx_muted[2], g_rx_muted[3], g_rx_muted[4], g_rx_muted[5], g_rx_muted[6],
                g_rx_other, g_self_applied, g_local_applied, g_post_calls);
  std::fputs(b, stderr);
}

// Hooks are expected on one guest thread (camera AIUpdate and the section-group update; unverified on 1.09, map 7):
// a second host thread running them is logged once.
std::atomic<int> g_hook_threads{0};
void enter(Cpu& c) {
  t_cpu = &c;
  static thread_local bool seen = false;
  if (seen) return;
  seen = true;
  if (g_hook_threads.fetch_add(1) == 1)
    std::fprintf(stderr, "own_camera: hooks also run on a second guest thread (the lock state is not locked)\n");
}

void lock_tick(uint32_t g);  // shared fight lock, below
void room_tick(uint32_t g);  // room agreement, below

uint32_t kCamCallers[] = {0x8128b30b, 0x8128ba5b, 0x8128d041};  // PlayerBounds' camera return addresses

// Instead of the player getter at the two camera sites. caller = PlayerBounds' return address, or 0 (AIUpdate).
uint32_t cam_player(uint32_t mgr, int32_t i, uint32_t caller) {
  uint32_t p = i < 0 || i > 3 ? 0 : rd<uint32_t>(mgr + 0xa8 + 0x10 * uint32_t(i));
  uint32_t g = gs();
  if (g && i == 0) {
    room_tick(g);
    log_line(g);
    if (gate(g)) lock_tick(g);
  }
  if (!p || !g_filter) return p;
  if (caller && caller != kCamCallers[0] && caller != kCamCallers[1] && caller != kCamCallers[2]) return p;  // events
  if (!gate(g) || local(g, i)) return p;
  ++g_filtered;
  return 0;
}

void hook_player_pb(Cpu& c) {
  enter(c);
  c.set_reg(0, cam_player(c.reg(0), int32_t(c.reg(1)), rd<uint32_t>(c.reg(13) + 0x4c)));
}
void hook_player_ai(Cpu& c) {
  enter(c);
  c.set_reg(0, cam_player(c.reg(0), int32_t(c.reg(1)), 0));
}
// Camera post-update (relay before 0x81289be2). cam_player's loops do not run while the camera is in its event
// state (the Ancient Dragon intro, ~9 s): the room word and the lock messages stopped, so the guest fell back to the
// shared camera when the intro ended. Normal states are unchanged: the ticks run once per vblank.
void hook_post(Cpu& c) {
  enter(c);
  ++g_post_calls;
  if (uint32_t g = gs()) {
    room_tick(g);
    if (gate(g)) lock_tick(g);
  }
}

// Camera commands (PC own_camera.cpp, notes/map/wide_camera.md 11): host-owned, built by SendDiffs on every machine,
// applied only from the command queue. While the gate holds, each SendDiffs command is applied locally right after
// its send and queued commands 1, 2, 3, 5, 6 are dropped; type 4 (mode word +0x9dc) is left alone.
int g_rxlog = 0;

// OnObjectCommand with a command (r1 != 0): r2 = 1 drops it (returns 1, handled).
void hook_rx(Cpu& c) {
  enter(c);
  uint32_t cmd = c.reg(1);
  int32_t type = rd<int16_t>(cmd + 0xc);
  c.set_reg(2, 0);
  if (type < 1 || type > 6) return;  // 0 generic, > 6 other objects' commands: the game's own path
  uint32_t type_minus_1 = uint32_t(type - 1);
  uint32_t g = gs();
  if (g_rxlog > 0 && g && online(g)) {  // DCP_OWN_CAMERA_RXLOG=N: first N online camera sub-commands + header
    --g_rxlog;
    uint32_t ps = rd<uint32_t>(g + kSysNet);
    char b[240];
    int n = std::snprintf(b, sizeof b, "OWNCAM-RX v%llu type %u gate %d my slot %d in-send %d hdr",
                          (unsigned long long)vblank_count(), type_minus_1 + 1, gate(g),
                          ps ? rd<uint8_t>(ps + 0xb490) : -1, 0);
    for (int i = 0; i < 0x14; ++i) n += std::snprintf(b + n, sizeof b - n, "%s%02x", i % 4 ? "" : " ", rd<uint8_t>(cmd + 4 + i));
    std::snprintf(b + n, sizeof b - n, " b4 %.1f %.1f %.1f\n", rd<float>(cmd + 0xb4), rd<float>(cmd + 0xb8), rd<float>(cmd + 0xbc));
    std::fputs(b, stderr);
  }
  if (!g_rx || type_minus_1 == 3 || !gate(g)) { g_rx_other += type_minus_1 == 3; return; }
  ++g_rx_muted[type_minus_1 + 1];
  c.set_reg(2, 1);
}

// After a SendDiffs send (relay): r0 = 1 applies the same command to the local camera (unhooked OnObjectCommand).
void hook_local(Cpu& c) {
  enter(c);
  bool apply = g_local && gate(gs());
  g_local_applied += apply;
  c.set_reg(0, apply);
}

// Shared fight lock (PC own_camera.cpp / notes/map/wide_camera.md 12). Stage section groups (DcBSGItem_ScrollCheck,
// id at +0x16c, outer state +0x3c: 0 waiting, 1 running, 2 done) start in 0x812f330e when 0x812f2d62 says their x
// range is in the LOCAL view, and a running group with +0x25c renews the arena lease (0x812f3184 -> SetLimitA / B).
// Enemies spawn only on the host. While the gate holds:
//   - host: a waiting group also starts when a guest's view (side datagram, below) overlaps it, by the same test;
//   - guest: a group starts only when the host lists it as running, and is ended (vt+0x48(2)) when the host stops
//     listing it; its enemy count (0x812f3002) reads INT_MAX meanwhile so it never ends on its own;
//   - the lease is one-sided: the forward edge (towards the unexplored side, forward_dir) stays, the back edge is
//     lifted;
//   - enemies left alive hold the party: while a group the host started still has live enemies, every machine gets a
//     lease at that group's forward edge (our own SetLimit calls, renewed every tick) and the host wakes no group
//     reaching past it. A group whose count has not changed for kStaleMs (kStaleDoneMs once the game ended it) stops
//     holding.
// A guest that never hears a host with the feature keeps the game's own behaviour.
// Side datagrams ("OCW1" + type, byte-identical to the PC): 1 guest -> all: round, stage, view L/R/A/B (ints, as
// 0x812f2d62 reads them); 2 host -> all: round, stage, count, {id, dir (+1 forward = right, -1 = left)}, hold left,
// hold right; 3 room hello (room_tick).
constexpr uint32_t kMagic = 0x3157434f;  // "OCW1"
constexpr int kMaxRunning = 16;
constexpr int32_t kNoLimit = 10000000;   // the ViewCamera's "no lease" value (lease tick 0x810151e4)
// Done groups: 60 s left a wall long after the fight for leftovers nobody could reach (1.0.8 report, host log: two
// holds of 60 / 75 s); kills reset the timer, so a party still fighting keeps the hold.
constexpr uint64_t kStaleMs = 120000, kStaleDoneMs = 10000;

struct Rect {
  int32_t l = 0, r = 0, a = 0, b = 0;  // +0x7c, +0x84, +0x90, +0x98
  int32_t centre() const { return int32_t((int64_t(l) + r) / 2); }
};
// Where a view is heading: its centre now against about a second ago (a view walks into a section from behind).
struct Heading {
  int32_t prev = 0;
  uint64_t prev_ms = 0;
  int32_t move = 0;  // centre now - centre then
  void update(int32_t c, uint64_t t) {
    if (!prev_ms) prev = c, prev_ms = t;
    move = c - prev;
    if (t - prev_ms >= 1000) prev = c, prev_ms = t;
  }
};
struct Running {
  int32_t id;
  int8_t dir;
};
struct Group {  // a group this machine started under the lock rules
  uint32_t obj;
  int32_t id;
  int8_t dir;
  int32_t lo = 0, hi = 0;   // host: its x range
  bool done = false;        // host: no longer running (state 2), kept while enemies live
  int32_t alive = -1;       // host: last live enemy count
  uint64_t change_ms = 0;   // host: when that count last changed
};

std::mutex g_lock_mu;  // side datagrams arrive on a carrier thread
// Room agreement (room_tick): our own wish as host, and what we heard (carrier thread writes, under g_lock_mu).
bool g_want = true;
std::map<int32_t, uint64_t> g_hello_at;  // ctx -> last type-3 datagram
uint64_t g_host_word_at = 0;
bool g_host_word_on = false;
uint64_t g_room_next_v = 0;
uint64_t g_room_bad_ms = 0;  // host: since when a linked peer has gone unheard while the room was on
int g_room_linked = 0;          // host: linked peers at the last room tick (a change: every peer says hello again)
bool g_room_strict = true;      // host: not every peer heard since that change
int32_t g_room_round = -1;      // guest: our round at the host's last word
struct Peer {
  int32_t round, stage;
  Rect view;
  uint64_t at_ms;
  Heading heading;
};
Heading g_my_heading;  // game thread
std::map<int32_t, Peer> g_peer_views;  // host: per Rudp context
int32_t g_host_round = -1, g_host_stage = -1;
std::vector<Running> g_host_running;  // guest: the host's last list
int32_t g_hold_l = -kNoLimit, g_hold_r = kNoLimit;  // host: computed; guest: the host's (live enemies hold the party)
uint64_t g_host_at_ms = 0;
// Game thread only:
uint32_t g_sys = 0;  // vt+0x60 of a group (ViewCamera at +0x7c, GameServer at +0x5c)
int32_t g_key_round = -1, g_key_stage = -1;
std::vector<Group> g_groups;
int8_t g_lease_dir = 0;  // dir of the group renewing its lease (SetLimitA -> SetLimitB, same frame)
uint64_t g_lock_next_v = 0, g_lock_ticked_v = ~0ull;
bool g_lock_log = true;
uint64_t g_host_v = ~0ull;  // is_host() cache: one IsHost call per vblank
bool g_host_cached = false;

bool adventure_round(int32_t r) { return r >= 0 && r != 9 && r < 0xff; }
uint64_t now_ms() {
  return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now().time_since_epoch()).count());
}
int32_t stage_of(uint32_t g) {
  uint32_t act = rd<uint32_t>(g + kSysAct);
  return act ? rd<int32_t>(act + 0xb4) : -1;
}
bool is_host() {
  if (!g_sys) return false;
  uint64_t v = vblank_count();
  if (v != g_host_v) g_host_v = v, g_host_cached = gcall(kIsHost, {rd<uint32_t>(g_sys + kSysServer)}) & 1;
  return g_host_cached;
}
Rect view_rect(uint32_t vc) {
  return {int32_t(rd<float>(vc + 0x7c)), int32_t(rd<float>(vc + 0x84)), int32_t(rd<float>(vc + 0x90)),
          int32_t(rd<float>(vc + 0x98))};
}
int32_t base_x(uint32_t grp) {  // vt+0x14c; read directly when it is the ScrollCheck's own (int)[+0x188]
  uint32_t fn = rd<uint32_t>(rd<uint32_t>(grp) + 0x14c);
  return fn == kBaseXFn ? int32_t(rd<float>(grp + 0x188)) : int32_t(gcall(fn, {grp}));
}
void group_range(uint32_t grp, int32_t& lo, int32_t& hi) {
  int32_t x = base_x(grp);
  lo = rd<int32_t>(grp + 0x254) + x;
  hi = rd<int32_t>(grp + 0x258) + x;
}
// 0x812f2d62's overlap test after its sentinel check (0x812f2e20..0x812f2e5a), for any rect.
bool overlaps(uint32_t grp, const Rect& v) {
  if (v.l >= v.r) return false;  // initial sentinel (+1e5 / -1e5): the game's test says no (0x812f2d62)
  int32_t lo, hi;
  group_range(grp, lo, hi);
  if (lo > v.a && lo <= v.l) return true;
  if (hi < v.b && hi >= v.r) return true;
  if (lo <= v.l && hi >= v.r) return true;
  if (lo >= v.l && hi <= v.r) return true;
  return rd<uint8_t>(grp + 0x270) != 0;
}
// Explored part of the current stage (host): the widest any player's view has reached since the stage started.
int32_t g_seen_l = 0, g_seen_r = 0;
bool g_seen = false;
void see(const Rect& v) {
  if (v.l <= -99999 || v.r >= 99999 || v.l >= v.r) return;  // the ViewCamera's initial sentinel (+/-100000)
  if (!g_seen) g_seen_l = v.l, g_seen_r = v.r, g_seen = true;
  g_seen_l = v.l < g_seen_l ? v.l : g_seen_l, g_seen_r = v.r > g_seen_r ? v.r : g_seen_r;
}
// Forward = towards the unexplored side (the side of the lease with less explored ground beyond it); too close to
// call: the way the starting view is heading, then the lease edge farther from its centre.
int8_t forward_dir(uint32_t grp, const Rect& v, int32_t move) {
  int32_t lo, hi;
  group_range(grp, lo, hi);
  if (g_seen) {
    int64_t behind_lo = int64_t(lo) - g_seen_l, beyond_hi = int64_t(g_seen_r) - hi;
    if (behind_lo - beyond_hi > 200) return 1;
    if (beyond_hi - behind_lo > 200) return -1;
  }
  if (move > 40) return 1;
  if (move < -40) return -1;
  int32_t c = v.centre();
  return hi - c >= c - lo ? 1 : -1;
}
// Groups are kept for the stage they started in (pointers are not read after a stage change). A guest also drops the
// host's list: the next one names the new stage.
uint64_t g_stage_since_ms = 0;
void rekey(uint32_t g) {
  int32_t r = round_of(g), s = stage_of(g);
  if (r == g_key_round && s == g_key_stage) return;
  g_key_round = r, g_key_stage = s, g_groups.clear(), g_lease_dir = 0, g_seen = false, g_stage_since_ms = now_ms();
  bool host = is_host();
  std::lock_guard<std::mutex> lk(g_lock_mu);
  if (!host) g_host_at_ms = 0, g_host_running.clear();
  g_hold_l = -kNoLimit, g_hold_r = kNoLimit;
}
const Group* find_group(int32_t id) {
  for (const Group& x : g_groups)
    if (x.id == id) return &x;
  return nullptr;
}
bool host_known(uint32_t g) {  // the host has listed this stage at least once
  std::lock_guard<std::mutex> lk(g_lock_mu);
  return g_host_at_ms && g_host_round == round_of(g) && g_host_stage == stage_of(g);
}
// The host's list for this stage stands while it is fresh, and also while the host is silent altogether (a hitch,
// a loss burst: side datagrams are not resent); a host that went on talking 3 s past its last list runs no lock.
bool host_heard(uint32_t g) {
  std::lock_guard<std::mutex> lk(g_lock_mu);
  if (!g_host_at_ms || g_host_round != round_of(g) || g_host_stage != stage_of(g)) return false;
  const uint64_t t = now_ms();
  return t - g_host_at_ms < 3000 || g_host_word_at < g_host_at_ms + 3000;
}
bool host_runs(int32_t id, int8_t* dir = nullptr) {
  std::lock_guard<std::mutex> lk(g_lock_mu);
  for (const Running& r : g_host_running)
    if (r.id == id) return dir && (*dir = r.dir), true;
  return false;
}

int32_t get32(const uint8_t* p) {
  int32_t v;
  std::memcpy(&v, p, 4);
  return v;
}

void on_side(int32_t ctx, const uint8_t* d, size_t n) {
  if (n < 8 || uint32_t(get32(d)) != kMagic) return;
  int32_t type = get32(d + 4);
  std::lock_guard<std::mutex> lk(g_lock_mu);
  if (type == 1 && n >= 8 + 6 * 4) {
    Peer& peer = g_peer_views[ctx];
    int32_t round = get32(d + 8), stage = get32(d + 12);
    Rect v{get32(d + 16), get32(d + 20), get32(d + 24), get32(d + 28)};
    const uint64_t t = now_ms();
    // The view test's crossing cases compare the view with the previous frame (a, b); a view sampled
    // every 6th frame almost never shows that frame, so a guest crossing a section about as wide as its view
    // started nothing and the host's own view started it later, pulling the guest back to its edge
    // (626 units in a test run). Compare with the previous sample of the same stage instead.
    bool same = peer.at_ms && t - peer.at_ms < 2000 && peer.round == round && peer.stage == stage;
    if (same && peer.view.l < peer.view.r && v.l < v.r) v.a = peer.view.l, v.b = peer.view.r;
    peer.round = round, peer.stage = stage, peer.at_ms = t, peer.view = v;
    peer.heading.update(peer.view.centre(), peer.at_ms);
  } else if (type == 3 && n >= 9) {
    g_hello_at[ctx] = now_ms();
    if (d[8] & 1) g_host_word_at = now_ms(), g_host_word_on = (d[8] & 2) != 0;
  } else if (type == 2 && n >= 8 + 12) {
    int32_t cnt = get32(d + 16);
    if (cnt < 0 || cnt > kMaxRunning || n < size_t(20 + 5 * cnt)) return;
    g_host_round = get32(d + 8), g_host_stage = get32(d + 12), g_host_at_ms = now_ms();
    g_host_running.clear();
    for (int i = 0; i < cnt; ++i) g_host_running.push_back({get32(d + 20 + 5 * i), int8_t(d[24 + 5 * i])});
    bool hold = n >= size_t(28 + 5 * cnt);
    g_hold_l = hold ? get32(d + 20 + 5 * cnt) : -kNoLimit, g_hold_r = hold ? get32(d + 24 + 5 * cnt) : kNoLimit;
  }
}

void current_hold(uint32_t g, int32_t& l, int32_t& r) {  // host: its own; guest: the host's, while heard
  l = -kNoLimit, r = kNoLimit;
  if (!is_host() && !host_heard(g)) return;
  std::lock_guard<std::mutex> lk(g_lock_mu);
  l = g_hold_l, r = g_hold_r;
}

// Live enemies hold the party: a lease at [l, r] on this machine (tighter than the game's own lease, if one is on).
void apply_hold(int32_t l, int32_t r) {
  if (l <= -kNoLimit && r >= kNoLimit) return;
  uint32_t vc = rd<uint32_t>(g_sys + kSysView);
  if (!vc) return;
  bool on = rd<int32_t>(vc + 0xb4) > 0;
  int32_t cl = on ? rd<int32_t>(vc + 0xac) : -kNoLimit, cr = on ? rd<int32_t>(vc + 0xb0) : kNoLimit;
  l = l > cl ? l : cl, r = r < cr ? r : cr;
  if (l >= r) return;  // two holds facing each other: leave it to the game
  gcall(kSetLimitA, {vc, uint32_t(l)});
  gcall(kSetLimitB, {vc, uint32_t(r)});
}

void lock_log(const char* what, int32_t id, int8_t dir) {
  if (g_lock_log)
    std::fprintf(stderr, "OWNCAM-LOCK v%llu %s %s group %d dir %+d\n", (unsigned long long)vblank_count(),
                 is_host() ? "host" : "guest", what, id, dir);
}

// Every 6 vblanks (camera loop): send our side datagram, end guest groups the host has finished, forget finished
// host groups.
void lock_tick(uint32_t g) {
  uint64_t v = vblank_count();
  if (!g_sys || v == g_lock_ticked_v) return;
  g_lock_ticked_v = v;
  rekey(g);
  if (v < g_lock_next_v) {  // the hold every frame (the game resets its lease every frame: a 1-in-6 hold shook the camera)
    int32_t l, r;
    current_hold(g, l, r);
    apply_hold(l, r);
    return;
  }
  g_lock_next_v = v - v % 6 + 6;
  uint8_t b[28 + 5 * kMaxRunning];
  auto put = [&](int at, int32_t x) { std::memcpy(b + at, &x, 4); };
  put(0, int32_t(kMagic)), put(8, round_of(g)), put(12, stage_of(g));
  if (is_host()) {
    Rect mine = view_rect(rd<uint32_t>(g_sys + kSysView));
    g_my_heading.update(mine.centre(), now_ms());
    see(mine);
    {
      std::lock_guard<std::mutex> lk(g_lock_mu);
      for (auto& [ctx, p] : g_peer_views)
        if (now_ms() - p.at_ms < 2000 && p.round == round_of(g) && p.stage == stage_of(g)) see(p.view);
    }
    int cnt = 0;
    int32_t hold_l = -kNoLimit, hold_r = kNoLimit;
    const uint64_t t = now_ms();
    for (auto it = g_groups.begin(); it != g_groups.end();) {
      bool running = rd<uint8_t>(it->obj + 0x3c) == 1;
      int32_t alive = int32_t(gcall(kCount, {it->obj}));
      if (alive != it->alive) it->alive = alive, it->change_ms = t;
      bool holds = alive > 0 && t - it->change_ms < (running ? kStaleMs : kStaleDoneMs);
      if (!running && !it->done) it->done = true, lock_log(holds ? "done, enemies left" : "done", it->id, it->dir);
      if (!running && !holds) {
        if (alive > 0) lock_log("stopped holding (count unchanged)", it->id, it->dir);
        else lock_log("released", it->id, it->dir);
        it = g_groups.erase(it);
        continue;
      }
      if (holds && it->dir > 0) hold_r = it->hi < hold_r ? it->hi : hold_r;
      if (holds && it->dir < 0) hold_l = it->lo > hold_l ? it->lo : hold_l;
      if (running && cnt < kMaxRunning) put(20 + 5 * cnt, it->id), b[24 + 5 * cnt] = uint8_t(it->dir), ++cnt;
      ++it;
    }
    {
      std::lock_guard<std::mutex> lk(g_lock_mu);
      g_hold_l = hold_l, g_hold_r = hold_r;
    }
    put(4, 2), put(16, cnt), put(20 + 5 * cnt, hold_l), put(24 + 5 * cnt, hold_r);
    dcp::net::rudp::side_broadcast(b, size_t(28 + 5 * cnt));
    apply_hold(hold_l, hold_r);
    return;
  }
  Rect r = view_rect(rd<uint32_t>(g_sys + kSysView));
  put(4, 1), put(16, r.l), put(20, r.r), put(24, r.a), put(28, r.b);
  dcp::net::rudp::side_broadcast(b, 32);
  if (!host_heard(g)) return;
  {
    int32_t l, r;
    {
      std::lock_guard<std::mutex> lk(g_lock_mu);
      l = g_hold_l, r = g_hold_r;
    }
    apply_hold(l, r);
  }
  for (auto it = g_groups.begin(); it != g_groups.end();) {
    if (host_runs(it->id)) { ++it; continue; }
    if (rd<uint8_t>(it->obj + 0x3c) == 1) gcall(rd<uint32_t>(rd<uint32_t>(it->obj) + 0x48), {it->obj, 2});  // as 0x812f32c6
    lock_log("ended by host", it->id, it->dir);
    it = g_groups.erase(it);
  }
}

// Room agreement: separate cameras are on only when the host wants them (its DCP_OWN_CAMERA, on unless "0") and every
// peer it is linked to runs this feature, so a room with an older build keeps the shared camera on every machine.
// Each machine sends side datagram 3 {flags: 1 host, 2 on (host's decision)} about twice a second while online; the
// host decides, guests follow its last word. State is above, by g_lock_mu.
// Silence alone does not end an agreed room during an adventure: the words stop in a loss burst or a hitch while the
// game's own (resent) stream goes on, and a guest that fell back to the shared camera mid-stage had its view pulled
// towards the host's and its player dragged back by the screen wall while the host walked on.
// A guest turns off when the host says so, when it leaves the room (online() false) or when the round changes during
// the silence; the host keeps a peer it heard in the last 60 s unless the number of linked peers changes (then every
// peer must say hello again, with the 5 s grace).
void room_tick(uint32_t g) {
  if (!adventure_round(round_of(g))) g_groups.clear(), g_key_round = -1;  // left the stage: its objects are gone
  uint64_t v = vblank_count();
  if (v < g_room_next_v) return;
  g_room_next_v = v - v % 30 + 30;
  bool was = g_room_on;
  if (!online(g)) {
    g_room_on = false;
  } else {
    uint32_t srv = rd<uint32_t>(g + kSysServer);
    bool host = srv && gcall(kIsHost, {srv}) & 1;
    uint8_t b[12] = {};
    uint32_t magic = kMagic, type = 3;
    std::memcpy(b, &magic, 4), std::memcpy(b + 4, &type, 4);
    const uint64_t t = now_ms();
    if (host) {
      int linked = dcp::net::rudp::side_peers(), heard = 0, heard_long = 0;
      {
        std::lock_guard<std::mutex> lk(g_lock_mu);
        if (linked != g_room_linked) g_room_linked = linked, g_room_strict = true, g_hello_at.clear();
        for (auto& [ctx, at] : g_hello_at) heard += t - at < 3000, heard_long += t - at < 60000;
      }
      if (heard >= linked) g_room_strict = false;
      // A peer that has not said hello yet (a joiner still connecting, a lobby reconnect) turns the room off only
      // after 5 s: a joiner who left again within a second switched both players to the shared camera mid-fight.
      bool ok = g_want && linked > 0 &&
                (heard >= linked ||
                 (g_room_on && !g_room_strict && adventure_round(round_of(g)) && heard_long >= linked));
      if (ok || !g_room_on || !g_want || linked == 0) g_room_bad_ms = 0;
      else if (!g_room_bad_ms) g_room_bad_ms = t;
      g_room_on = ok || (g_room_bad_ms && t - g_room_bad_ms < 5000);
      b[8] = uint8_t(1 | (g_room_on ? 2 : 0));
    } else {
      std::lock_guard<std::mutex> lk(g_lock_mu);
      int32_t r = round_of(g);
      if (g_host_word_at && t - g_host_word_at < 3000) g_room_on = g_host_word_on, g_room_round = r;
      else g_room_on = g_room_on && r == g_room_round && adventure_round(r);
    }
    dcp::net::rudp::side_broadcast(b, sizeof b);
  }
  if (g_room_on != was)
    std::fprintf(stderr, "own_camera: separate cameras %s\n", g_room_on ? "on for this room" : "off (shared camera)");
}

// Instead of `bl 0x812f2d62` at 0x812f335e (0x812f330e, waiting group, game thread).
uint32_t group_in_view(uint32_t grp) {
  uint32_t r = gcall(kInView, {grp}) & 1;
  uint32_t g = gs();
  if (!g || !gate(g)) return r;
  g_sys = gcall(rd<uint32_t>(rd<uint32_t>(grp) + 0x60), {grp});
  rekey(g);
  int32_t id = rd<int32_t>(grp + 0x16c);
  if (find_group(id)) return 1;  // started this frame already (should not be waiting again)
  if (!is_host()) {
    if (!host_heard(g)) {
      // Not listed for this stage yet (we loaded first, the host is still loading): wait for it
      // rather than start a guest-only group with the game's two-sided lease that no host list ends.
      // Then the game's rule.
      if (!host_known(g) && now_ms() - g_stage_since_ms < 10000) return 0;
      return r;  // host without a lock running: the game's own rule
    }
    int8_t dir = 0;
    if (!host_runs(id, &dir)) return 0;
    Group x{grp, id, dir};
    group_range(grp, x.lo, x.hi);  // used if this machine becomes the host
    g_groups.push_back(x);
    lock_log("start (host)", id, dir);
    return 1;
  }
  Rect by = view_rect(rd<uint32_t>(g_sys + kSysView));
  int32_t move = g_my_heading.move;
  bool remote = false;
  int32_t hold_l, hold_r;
  {
    std::lock_guard<std::mutex> lk(g_lock_mu);
    hold_l = g_hold_l, hold_r = g_hold_r;
  }
  if (!r) {
    std::vector<Peer> views;
    {
      std::lock_guard<std::mutex> lk(g_lock_mu);
      for (auto& [ctx, p] : g_peer_views)
        if (now_ms() - p.at_ms < 2000 && p.round == round_of(g) && p.stage == stage_of(g)) views.push_back(p);
    }
    for (const Peer& p : views)  // outside the lock: overlaps() may call guest code
      if (overlaps(grp, p.view)) {
        r = 1, by = p.view, move = p.heading.move, remote = true;
        break;
      }
  }
  if (!r) return 0;
  int32_t lo, hi;
  group_range(grp, lo, hi);
  if (hi > hold_r + 50 || lo < hold_l - 50) return 0;  // reaches past live enemies' hold: wait until they are gone
  see(by);
  int8_t dir = forward_dir(grp, by, move);
  Group x{grp, id, dir};
  x.lo = lo, x.hi = hi;
  g_groups.push_back(x);
  lock_log(remote ? "start (guest view)" : "start (host view)", id, dir);
  if (g_lock_log)
    std::fprintf(stderr, "OWNCAM-LOCK   range %d..%d explored %d..%d view %d..%d move %d hold %d..%d\n", lo, hi,
                 g_seen ? g_seen_l : 0, g_seen ? g_seen_r : 0, by.l, by.r, move, hold_l, hold_r);
  return 1;
}

// Instead of `bl 0x812f3002` (live enemy count) at 0x812f32ac: a guest's group never ends by count while the host
// runs it.
uint32_t group_count(uint32_t grp) {
  uint32_t g = gs();
  if (g && g_sys && gate(g) && !is_host() && host_heard(g) && host_runs(rd<int32_t>(grp + 0x16c))) return 0x7fffffff;
  return gcall(kCount, {grp});
}

void hook_in_view(Cpu& c) {
  enter(c);
  c.set_reg(0, group_in_view(c.reg(0)));
}
void hook_count(Cpu& c) {
  enter(c);
  c.set_reg(0, group_count(c.reg(0)));
}
// The lease setters in 0x812f3184 (SetLimitA at 0x812f32fe, SetLimitB at 0x812f3306; group = r7): the back edge of
// a group we started is lifted.
// A group the stage script ends (+0x25e, PC +0x34e: boss arenas) keeps the game's two-sided lease: boss code places
// things from the lease edges (Gargoyle gate cannon at limitA - 200 via 0x81131300, Ancient Dragon centre), and a
// lifted edge put them ~10M units away (reports 50-53). The hold is applied here too, so the game's per-frame lease
// reset never loosens it between lock ticks.
void hook_lease_a(Cpu& c) {
  enter(c);
  uint32_t vc = c.reg(0), v = c.reg(1), grp = c.reg(7);
  g_lease_dir = 0;
  int32_t w = int32_t(v);
  uint32_t g = gs();
  if (g && gate(g)) {
    if (const Group* x = find_group(rd<int32_t>(grp + 0x16c)); x && !rd<uint8_t>(grp + 0x25e)) g_lease_dir = x->dir;
    if (g_lease_dir > 0) w = -kNoLimit;
    int32_t hl, hr;
    current_hold(g, hl, hr);
    if (hl > w && hl < hr) w = hl;
  }
  gcall(kSetLimitA, {vc, uint32_t(w)});
}
void hook_lease_b(Cpu& c) {
  enter(c);
  uint32_t vc = c.reg(0), v = c.reg(1);
  int32_t w = g_lease_dir < 0 ? kNoLimit : int32_t(v);
  uint32_t g = gs();
  if (g && gate(g)) {
    int32_t hl, hr;
    current_hold(g, hl, hr);
    if (hr < w && hl < hr) w = hr;
  }
  gcall(kSetLimitB, {vc, uint32_t(w)});
  g_lease_dir = 0;
}

// Instead of `bl 0x81012f50` (lease active) at the two x clamps of the move commit 0x810998bc (0x81099af0,
// 0x81099b58; r0 = ViewCamera, actor = r6 = [r4+0x1a4]; PS4 0xf3ed8 / 0xf3f5e): a remote player is walled only by
// its owner (1.0.8 report: the replica stood at this machine's wall while its owner walked on).
void hook_clamp(Cpu& c) {
  enter(c);
  uint32_t vc = c.reg(0), actor = c.reg(6);
  uint32_t on = gcall(kLeaseOn, {vc}) & 1;
  uint32_t g = on ? gs() : 0;
  if (g && gate(g))
    for (int i = 0; i < 4; ++i)
      if (player(g, i) == actor) on = local(g, i);
  c.set_reg(0, on);
}

bool off(const char* env) {
  const char* v = std::getenv(env);
  return v && std::strcmp(v, "0") == 0;
}

bool same(const Memory& mem, uint32_t at, const uint8_t* bytes, uint32_t n) {
  return region::code_same(mem, at, bytes, n);
}

// Sites (bytes as in update109.elf).
uint32_t kGetter = 0x811c6cb4;
uint32_t kPbSite = 0x8128aa02, kAiSite = 0x8128bc46;  // bl 0x811c6cb4
uint32_t kRx = 0x8128e02a, kRxCont = 0x8128e032;
// push {r4,lr} ; cbnz r1,0x8128e032 ; movs r0,#0 ; b 0x8128e16c | ldrsh.w r2,[r1,#0xc] (continuation)
constexpr uint8_t kRxBytes[] = {0x10, 0xb5, 0x09, 0xb9, 0x00, 0x20, 0x9c, 0xe0, 0xb1, 0xf9, 0x0c, 0x20};
uint32_t kSendA[] = {0x81289fb2, 0x8128a08e, 0x8128a14a};  // types 1, 2, 3
constexpr uint8_t kSendABytes[] = {0xd2, 0xf8, 0xa8, 0x20, 0x90, 0x47};  // ldr.w r2,[r2,#0xa8] ; blx r2
uint32_t kSend5 = 0x8128a1aa, kSend6 = 0x8128a20c;  // ldr.w r2,[r1,#0xa8] ; adds r1,rX,#0 ; blx r2
constexpr uint8_t kSend5Bytes[] = {0xd1, 0xf8, 0xa8, 0x20, 0x39, 0x1c, 0x90, 0x47};  // rX = r7 (type 5)
constexpr uint8_t kSend6Bytes[] = {0xd1, 0xf8, 0xa8, 0x20, 0x31, 0x1c, 0x90, 0x47};  // rX = r6 (type 6)
struct BlSite {
  uint32_t site, target;
};
BlSite kInViewSite{0x812f335e, 0x812f2d62}, kCountSite{0x812f32ac, 0x812f3002},
    kLeaseASite{0x812f32fe, 0x8101616a}, kLeaseBSite{0x812f3306, 0x81016176}, kClampASite{0x81099af0, 0x81012f50},
    kClampBSite{0x81099b58, 0x81012f50};
// Camera post-update: adds r0,r4,#0 ; bl 0x81289be2 ; adds r0,r4,#0 ; bl 0x81289da0 ; adds r0,r4,#0 (from 0x8128a280;
// both targets are in the same block of code, so the bytes are the same wherever the block sits).
uint32_t kPostSite = 0x8128a282, kPostFn = 0x81289be2;
constexpr uint8_t kPostBytes[] = {0x20, 0x1c, 0xff, 0xf7, 0xae, 0xfc, 0x20, 0x1c, 0xff, 0xf7, 0x8a, 0xfd, 0x20, 0x1c};
// 0x81289be2: push {r4-r7,lr} ; sub sp,#0x34 ; movw/movt r7 ; ldr r1,[r7] ; str r1,[sp,#0x2c] ; adds r4,r0,#0 ;
// ldr r1,[r4] ; ldr r1,[r1,#0x60] ; blx r1 ; ldr.w r5,[r4,#0x1a4]
constexpr uint8_t kPostFnBytes[] = {0xf0, 0xb5, 0x8d, 0xb0, 0x48, 0xf6, 0xec, 0x07, 0xc8, 0xf2, 0x50, 0x17, 0x39, 0x68,
                                    0x0b, 0x91, 0x04, 0x1c, 0x21, 0x68, 0x09, 0x6e, 0x88, 0x47, 0xd4, 0xf8, 0xa4, 0x51};
uint32_t kCave = 0x81772880, kCaveEnd = 0x81773000;  // region::own_camera_cave() on install  // after skip_offers' 0x81772700..0x81772880

bool bl_at(const Memory& mem, uint32_t site, uint32_t target) {
  uint8_t w[4];
  return enc32(site, target, true, w) && same(mem, site, w, 4);
}

}  // namespace

void own_camera_install(Memory& mem) {
  if (off("DCP_OWN_CAMERA_INSTALL")) {  // dev A/B: game code untouched
    std::fprintf(stderr, "own_camera: not installed (DCP_OWN_CAMERA_INSTALL=0)\n");
    return;
  }
  g_mem = &mem;
  g_want = !off("DCP_OWN_CAMERA");  // what we ask for when hosting; as a guest the host decides
  g_filter = !off("DCP_OWN_CAMERA_FILTER"), g_rx = !off("DCP_OWN_CAMERA_RX"), g_local = !off("DCP_OWN_CAMERA_LOCAL");
  if (const char* n = std::getenv("DCP_OWN_CAMERA_LOG")) g_log_n = std::strtoull(n, nullptr, 10);
  if (const char* n = std::getenv("DCP_OWN_CAMERA_RXLOG")) g_rxlog = std::atoi(n);
  uint32_t local_fn = 0x810294fc;
  const uint32_t send6_us = kSend6;
  if (!region::remap({&kGameSys, &kNetMask, &kIsHost, &kCount, &kInView, &kSetLimitA, &kSetLimitB, &kLeaseOn,
                      &kBaseXFn, &kCamCallers[0], &kCamCallers[1], &kCamCallers[2], &kGetter, &kPbSite, &kAiSite,
                      &kRx, &kRxCont, &kSendA[0], &kSendA[1], &kSendA[2], &kSend5, &kSend6, &kInViewSite.site,
                      &kInViewSite.target, &kCountSite.site, &kCountSite.target, &kLeaseASite.site,
                      &kLeaseASite.target, &kLeaseBSite.site, &kLeaseBSite.target, &kClampASite.site,
                      &kClampASite.target, &kClampBSite.site, &kClampBSite.target, &local_fn},
                     "own_camera"))
    return;
  // The post-update site is not in the Asian table: it follows SendDiffs in the same block, so it moves with
  // kSend6; the bytes below decide. Without it the ticks run from the player hooks only, as before.
  kPostSite += kSend6 - send6_us, kPostFn += kSend6 - send6_us;
  const bool post_ok = same(mem, kPostSite - 2, kPostBytes, sizeof kPostBytes) && bl_at(mem, kPostSite, kPostFn) &&
                       same(mem, kPostFn, kPostFnBytes, sizeof kPostFnBytes);
  if (!post_ok)
    std::fprintf(stderr, "own_camera: camera post-update site not found at 0x%08x; no ticks during camera events\n",
                 kPostSite);
  const region::Range cave = region::own_camera_cave();
  kCave = cave.lo, kCaveEnd = cave.hi;
  bool ok = bl_at(mem, kPbSite, kGetter) && bl_at(mem, kAiSite, kGetter) && same(mem, kRx, kRxBytes, sizeof kRxBytes);
  for (uint32_t a : kSendA) ok = ok && same(mem, a, kSendABytes, sizeof kSendABytes);
  ok = ok && same(mem, kSend5, kSend5Bytes, sizeof kSend5Bytes) && same(mem, kSend6, kSend6Bytes, sizeof kSend6Bytes);
  for (const BlSite& s : {kInViewSite, kCountSite, kLeaseASite, kLeaseBSite, kClampASite, kClampBSite})
    ok = ok && bl_at(mem, s.site, s.target);
  // The functions we call back or read in C++ instead of calling (bytes as read in capstone).
  const uint8_t getter[] = {0x00, 0x29, 0x01, 0xdb, 0x04, 0x29, 0x01, 0xdb, 0x00, 0x20, 0x03, 0xe0,
                            0x00, 0xeb, 0x01, 0x10, 0xd0, 0xf8, 0xa8, 0x00, 0x70, 0x47};
  const uint8_t base_x_fn[] = {0x90, 0xed, 0x62, 0x0a, 0xbd, 0xee, 0xc0, 0x0a, 0x10, 0xee, 0x10, 0x0a, 0x70, 0x47};
  const uint8_t local_test[] = {0x10, 0xf5, 0x04, 0x50, 0xd0, 0xf8, 0xdc, 0x10, 0xb1, 0xf1, 0xff, 0x3f, 0x0b, 0xd0,
                                0x51, 0xb9, 0x4e, 0xf2, 0x84, 0x61, 0xd0, 0xf8, 0xe0, 0x00};
  ok = ok && same(mem, kGetter, getter, sizeof getter) && same(mem, kBaseXFn & ~1u, base_x_fn, sizeof base_x_fn) &&
       same(mem, local_fn, local_test, sizeof local_test);
  if (!ok) {
    std::fprintf(stderr, "own_camera: unexpected bytes at a camera / fight lock site; not installed\n");
    return;
  }
  if (!mem.valid(kCave, kCaveEnd - kCave)) {
    std::fprintf(stderr, "own_camera: no stub room after the text segment; not installed\n");
    return;
  }
  for (uint32_t a = kCave; a < kCaveEnd; a++)
    if (mem.read<uint8_t>(a) != 0) {
      std::fprintf(stderr, "own_camera: stub room after the text segment is in use; not installed\n");
      return;
    }

  // ARM hook stubs (8 bytes each), then the Thumb relays.
  struct Stub {
    const char* name;
    guest::HookFn fn;
    uint32_t at = 0;
  };
  Stub stubs[] = {{"own_camera player (PlayerBounds)", hook_player_pb}, {"own_camera player (AIUpdate)", hook_player_ai},
                  {"own_camera rx", hook_rx},       {"own_camera local apply", hook_local},
                  {"own_camera in view", hook_in_view}, {"own_camera count", hook_count},
                  {"own_camera SetLimitA", hook_lease_a}, {"own_camera SetLimitB", hook_lease_b},
                  {"own_camera move clamp", hook_clamp}, {"own_camera post-update", hook_post}};
  enum { S_PB, S_AI, S_RX, S_LOCAL, S_INVIEW, S_COUNT, S_LEASE_A, S_LEASE_B, S_CLAMP, S_POST, S_N };
  for (int i = 0; i < S_N; ++i) stubs[i].at = kCave + 8 * uint32_t(i);
  const uint32_t relays = kCave + 8 * S_N;

  Thumb t{relays};
  size_t unhooked = t.label(), rx = t.label(), keep = t.label(), ret0 = t.label();
  size_t send_a = t.label(), send_5 = t.label(), send_6 = t.label(), common = t.label(), done = t.label();
  size_t post = t.label();
  t.bind(unhooked);  // OnObjectCommand without the hook (local apply)
  t.h(0xb510);  // push {r4, lr}
  t.branch(Thumb::kCbz, ret0, 1);
  t.far(kRxCont, false);  // b.w 0x8128e032
  t.bind(rx);  // the hooked entry
  t.h(0xb510);  // push {r4, lr}
  t.branch(Thumb::kCbz, ret0, 1);
  t.blx(stubs[S_RX].at);  // r2 = drop?
  t.branch(Thumb::kCbz, keep, 2);
  t.h(0x2001);  // movs r0, #1
  t.h(0xbd10);  // pop {r4, pc}
  t.bind(keep);
  t.far(kRxCont, false);
  t.bind(ret0);
  t.h(0x2000);  // movs r0, #0
  t.h(0xbd10);  // pop {r4, pc}
  t.bind(send_a);
  t.bytes(kSendABytes, 4);  // ldr.w r2, [r2, #0xa8]
  t.branch(Thumb::kB, common);
  t.bind(send_5);
  t.bytes(kSend5Bytes + 4, 2);  // adds r1, r7, #0
  t.branch(Thumb::kB, common);
  t.bind(send_6);
  t.bytes(kSend6Bytes + 4, 2);  // adds r1, r6, #0
  t.bind(common);
  t.h(0xb570);  // push {r4, r5, r6, lr}
  t.h(0x1c04);  // adds r4, r0, #0      camera
  t.h(0x1c0d);  // adds r5, r1, #0      command
  t.h(0x4790);  // blx r2               NetObj::Send
  t.h(0x1c06);  // adds r6, r0, #0
  t.blx(stubs[S_LOCAL].at);  // r0 = apply locally?
  t.branch(Thumb::kCbz, done, 0);
  t.h(0x1c20);  // adds r0, r4, #0
  t.h(0x1c29);  // adds r1, r5, #0
  t.bl(unhooked);
  t.bind(done);
  t.h(0x1c30);  // adds r0, r6, #0
  t.h(0xbd70);  // pop {r4, r5, r6, pc}
  t.bind(post);  // camera post-update: ticks, then the replaced call (returns to the site)
  if (post_ok) {
    t.h(0xb510);  // push {r4, lr}
    t.h(0x1c04);  // adds r4, r0, #0      camera
    t.blx(stubs[S_POST].at);
    t.h(0x1c20);  // adds r0, r4, #0
    t.h(0xe8bd), t.h(0x4010);  // pop.w {r4, lr}
    t.far(kPostFn, false);  // b.w 0x81289be2
  }
  if (!t.finish() || t.here() > kCaveEnd) {
    std::fprintf(stderr, "own_camera: stub assembly failed; not installed\n");
    return;
  }
  // Site patches, all encoded before anything is written.
  struct Patch {
    uint32_t at;
    uint8_t w[4];
  };
  std::vector<Patch> patches;
  bool enc_ok = true;
  auto blx_to = [&](uint32_t at, uint32_t stub) {
    Patch p{at, {}};
    enc_ok = enc_ok && enc_blx(at, stub, p.w);
    patches.push_back(p);
  };
  auto bl_to = [&](uint32_t at, uint32_t to, bool link) {
    Patch p{at, {}};
    enc_ok = enc_ok && enc32(at, to, link, p.w);
    patches.push_back(p);
  };
  blx_to(kPbSite, stubs[S_PB].at);
  blx_to(kAiSite, stubs[S_AI].at);
  bl_to(kRx, t.addr(rx), false);  // b.w
  for (uint32_t a : kSendA) bl_to(a, t.addr(send_a), true);
  bl_to(kSend5 + 4, t.addr(send_5), true);
  bl_to(kSend6 + 4, t.addr(send_6), true);
  blx_to(kInViewSite.site, stubs[S_INVIEW].at);
  blx_to(kCountSite.site, stubs[S_COUNT].at);
  blx_to(kLeaseASite.site, stubs[S_LEASE_A].at);
  blx_to(kLeaseBSite.site, stubs[S_LEASE_B].at);
  blx_to(kClampASite.site, stubs[S_CLAMP].at);
  blx_to(kClampBSite.site, stubs[S_CLAMP].at);
  if (post_ok) bl_to(kPostSite, t.addr(post), true);
  if (!enc_ok) {
    std::fprintf(stderr, "own_camera: a site is out of branch range; not installed\n");
    return;
  }
  for (Stub& s : stubs) guest::hle_write_hook_stub(mem, s.at, guest::hle_register_hook(s.name, s.fn));
  mem.copy_in(t.base, t.b.data(), uint32_t(t.b.size()));
  for (const Patch& p : patches) mem.copy_in(p.at, p.w, 4);
  const uint8_t nop[2] = {0x00, 0xbf};
  for (uint32_t a : kSendA) mem.copy_in(a + 4, nop, 2);  // the blx r2 the relay made
  if (const char* d = std::getenv("DCP_OWN_CAMERA_DUMP"); d && *d && *d != '0') {
    std::fprintf(stderr, "own_camera: stubs at 0x%08x, relays at 0x%08x: ", kCave, t.base);
    for (uint8_t x : t.b) std::fprintf(stderr, "%02x", x);
    std::fprintf(stderr, "\n");
    for (const Patch& p : patches) {
      const uint8_t* q = mem.ptr(p.at);
      std::fprintf(stderr, "own_camera: site 0x%08x: %02x%02x%02x%02x\n", p.at, q[0], q[1], q[2], q[3]);
    }
  }
  g_lock_log = !off("DCP_OWN_CAMERA_LOCKLOG");
  dcp::net::rudp::set_side_handler(&on_side);
  std::fprintf(stderr, "own_camera: installed, %s when hosting (filter %d, net camera commands dropped %d, own commands "
               "applied locally %d, shared fight lock; online adventures only)\n", g_want ? "on" : "off", g_filter, g_rx,
               g_local);
}

}  // namespace hle
