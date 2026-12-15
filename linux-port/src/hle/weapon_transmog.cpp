// Weapon transmog, see weapon_transmog.h. Map: notes/map/weapon_looks.md (all sites byte-checked at install).
#include "weapon_transmog.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <map>
#include <mutex>
#include <string>

#include <sys/mman.h>
#include <sys/uio.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>

#include "hle/common.h"
#include "hle/custom_colours.h"
#include "hle/weapon_transmog_logic.h"
#include "loader/hle.h"

namespace dcp::weapon_transmog {
namespace {
using namespace logic;

// eboot addresses
constexpr uint32_t kMasterTable = 0xbdbc90;
constexpr uint32_t kArmsFn = 0x2dfba0, kShieldFn = 0x2dfc00, kArmsFnF = 0x1088b0, kShieldFnF = 0x108910;
// vt+0xac8 slots (custom_colours.cpp): arms = slot - 0x10 (vt+0xab8), shield = slot - 8 (vt+0xac0)
constexpr uint32_t kBodyVtSlots[] = {0x8d4ce8, 0x995170, 0x9a01f8, 0x9ae9a0, 0xa79e38, 0xae9888, 0xb70d58};
constexpr uint32_t kBodyVtFighter = 0x8d62f8;
constexpr uint32_t kArmsName = 0x251f0, kShieldName = 0x25330;
constexpr uint32_t kGetWeapon = 0x2259c0, kGetShield = 0x225af0, kSetWeapon = 0x22f90, kSetShield = 0x22ff0;
constexpr uint32_t kPrevArmsCall = 0x39f49d, kPrevShieldCall = 0x39f4f2;
constexpr uint32_t kSetIcon = 0x221e0, kLostDesc = 0x215c0;
constexpr uint32_t kReqMemcpyCall = 0x31344, kReqHero = 0x23b0;  // request hero = rbp-0x23b0 in 0x31140
constexpr uint32_t kAssignCall = 0x4376e3, kAssign = 0x26820, kInfoSlot = 0x2e8670;
constexpr uint32_t kSaveFile = 0x81810, kAppGlobal = 0xc17758, kAppCtx = 0x6d8;
// records
constexpr uint32_t kPlayerInfo = 0x9b8, kInfoClass = 0xcb, kInfoEquip = 0x1e8;
constexpr uint32_t kHeroClass = 0x27, kHeroUid = 0x1f6c, kHeroSize = 0x21d0, kHeroSets = 0x178, kSetSize = 0x354, kHeroSet = 0x21a6;
constexpr uint32_t kBlockOff = 0x116;  // shared with Customize (weapon_transmog_logic.h)
constexpr uint32_t kFileHeroes = 0xa480, kFilePlayerUid = 0xaf1e4, kFileItemBox = 0x70;
constexpr int kItemBoxCount = 500;
constexpr int kHeroCount = 74;
constexpr size_t kRecSize = 0x54;

using F1 = DCP_SYSV uint64_t (*)(uint64_t);
using F2 = DCP_SYSV uint64_t (*)(uint64_t, uint64_t);
using F3 = DCP_SYSV uint64_t (*)(uint64_t, uint64_t, uint64_t);

uint64_t g_base = 0;
bool g_log = false;
std::recursive_mutex g_mu;
uint32_t g_nonce = 1;  // Customize's machine nonce when it runs (same block)
uint64_t g_icon_orig = 0, g_lost_orig = 0, g_req_prev = 0;  // trampolines / chained call target
bool g_icon_raw = false;  // icon_raw(): the shop's look icons draw their own item

template <class T> T rd(uint64_t a) {
    T v;
    std::memcpy(&v, reinterpret_cast<const void*>(a), sizeof v);
    return v;
}
const uint8_t* bytes(uint64_t a) { return reinterpret_cast<const uint8_t*>(a); }

bool readable(uint64_t a, size_t n) {
    if (a < 0x10000) return false;
    // every page of [a, a+n) mapped: process_vm_readv on ourselves stops short at the first unreadable page
    constexpr uint64_t kPage = 4096;
    uint8_t sink[64];
    iovec local[64], remote[64];
    int k = 0;
    for (uint64_t x = a & ~(kPage - 1); x < a + n && k < 64; x += kPage, ++k) {
        local[k] = {&sink[k], 1};
        remote[k] = {reinterpret_cast<void*>(x < a ? a : x), 1};
    }
    ssize_t r = process_vm_readv(getpid(), local, unsigned(k), remote, unsigned(k), 0);
    if (r < 0 && (errno == ENOSYS || errno == EPERM)) return true;  // syscall filtered: assume mapped
    return r == k;
}

Master master() { return {reinterpret_cast<const uint8_t*>(g_base + kMasterTable), kMasterCount}; }
int rec_id(uint64_t rec) { return int(rd<uint32_t>(rec + kRecId) & kIdMask); }

// ---- store --------------------------------------------------------------------------------------------------------

std::map<int32_t, std::map<Key, int>> g_store;  // hero uid -> record key -> target look
bool g_loaded = false;

std::string sidecar() { return hle::config().save_root + "/weapon_transmog.txt"; }

void load_store() {
    if (g_loaded) return;
    g_loaded = true;
    FILE* f = std::fopen(sidecar().c_str(), "r");
    if (!f) return;
    char line[256];
    int n = 0;
    while (std::fgets(line, sizeof line, f)) {
        int32_t uid;
        Key k;
        int look;
        if (parse_line(line, &uid, &k, &look)) g_store[uid][k] = look, ++n;
    }
    std::fclose(f);
    std::fprintf(stderr, "weapon_transmog: %d saved look(s) from %s\n", n, sidecar().c_str());
}

void write_store() {
    const std::string tmp = sidecar() + ".tmp";
    FILE* f = std::fopen(tmp.c_str(), "w");
    if (!f) { std::fprintf(stderr, "weapon_transmog: cannot write %s\n", tmp.c_str()); return; }
    std::fprintf(f, "# OpenCrown weapon looks: \"uid <hero uid> <item key> <look index>\" (key = the item's fixed fields, hex)\n");
    for (auto& [uid, m] : g_store)
        for (auto& [k, look] : m) std::fputs(format_line(uid, k, look).c_str(), f);
    std::fclose(f);
    std::rename(tmp.c_str(), sidecar().c_str());  // atomic replace on POSIX
}

// ---- player 1's hero (save file) ----------------------------------------------------------------------------------

uint64_t save_file() {
    if (!readable(g_base + kAppGlobal, 8)) return 0;
    const uint64_t app = rd<uint64_t>(g_base + kAppGlobal);
    if (!readable(app + kAppCtx, 8)) return 0;
    const uint64_t ctx = rd<uint64_t>(app + kAppCtx);
    if (!readable(ctx + 0xe8, 8)) return 0;
    const uint64_t sys = rd<uint64_t>(ctx + 0xe8);
    if (!readable(sys + 0x20eb15, 1)) return 0;
    return reinterpret_cast<F1>(g_base + kSaveFile)(sys);
}

uint64_t player_hero() {
    const uint64_t file = save_file();
    if (!file || !readable(file + kFilePlayerUid, 4) || !readable(file + kFileHeroes, size_t(kHeroCount) * kHeroSize)) return 0;
    const int32_t uid = rd<int32_t>(file + kFilePlayerUid);
    if (uid == -1) return 0;
    for (int i = 0; i < kHeroCount; ++i) {
        const uint64_t h = file + kFileHeroes + uint64_t(i) * kHeroSize;
        if (rd<int32_t>(h + kHeroUid) == uid && rd<int8_t>(h + kHeroClass) != -1) return h;
    }
    return 0;
}

// The equipped weapon / shield of a save-format hero (or slot record), or 0.
uint64_t hero_item(uint64_t hero, bool shield) {
    const uint8_t set = rd<uint8_t>(hero + kHeroSet);
    if (set > 8) return 0;
    return reinterpret_cast<F1>(g_base + (shield ? kSetShield : kSetWeapon))(hero + kHeroSets + uint64_t(set) * kSetSize);
}

// ---- dev override (DCP_TRANSMOG=<look>) ---------------------------------------------------------------------------

int g_dev_look = -1;
bool g_dev_shield = false, g_dev_have = false;
Key g_dev_key;
uint64_t g_dev_try = ~0ull;

void resolve_dev() {
    if (g_dev_look < 0 || g_dev_have) return;
    const uint64_t now = hle::vblank_count();
    if (g_dev_try != ~0ull && now - g_dev_try < 30) return;
    g_dev_try = now;
    const uint64_t hero = player_hero();
    const uint64_t rec = hero ? hero_item(hero, g_dev_shield) : 0;
    if (!rec) return;
    const int id = rec_id(rec);
    if (substitute(master(), bytes(rec), g_dev_look) < 0 && master().look(id) != g_dev_look) {
        std::fprintf(stderr, "weapon_transmog: DCP_TRANSMOG=%d is not a look of item %d (kind %d); ignored\n", g_dev_look, id,
                     master().kind(id));
        g_dev_look = -1;
        return;
    }
    g_dev_key = make_key(bytes(rec)), g_dev_have = true;
    std::fprintf(stderr, "weapon_transmog: DCP_TRANSMOG: hero uid %d %s item %d (look %d) -> look %d (key %s)\n", rd<int32_t>(hero + kHeroUid),
                 g_dev_shield ? "shield" : "weapon", id, master().look(id), g_dev_look, key_hex(g_dev_key).c_str());
}

// ---- the lookup ---------------------------------------------------------------------------------------------------

// Target look of one of this machine's records, -1 none. g_mu held.
int local_look(const Key& k) {
    resolve_dev();
    if (g_dev_have && k == g_dev_key) return g_dev_look;
    load_store();
    for (auto& [uid, m] : g_store)
        if (auto it = m.find(k); it != m.end()) return it->second;
    return -1;
}
int local_sub(uint64_t rec) {
    const int look = local_look(make_key(bytes(rec)));
    return look < 0 ? -1 : substitute(master(), bytes(rec), look);
}

// Remote players' equipped items, learned at the slot assign (dropped weapons have no owner pointer).
struct Remote {
    bool w = false, s = false;
    Key wkey, skey;
    int wsub = -1, ssub = -1;
} g_remote[4];

int remote_sub(uint64_t rec) {
    const Key k = make_key(bytes(rec));
    for (auto& r : g_remote) {
        if (r.w && r.wkey == k) return r.wsub;
        if (r.s && r.skey == k) return r.ssub;
    }
    return -1;
}

uint64_t player_slot(uint64_t player) {
    if (!readable(player + kPlayerInfo, 8)) return 0;
    const uint64_t info = rd<uint64_t>(player + kPlayerInfo);
    if (!readable(info, 0xa78) || !readable(rd<uint64_t>(info), 0xd8)) return 0;
    const uint64_t slot = reinterpret_cast<F1>(g_base + kInfoSlot)(info);
    return readable(slot, kHeroSize) ? slot : 0;
}

// A slot record's target looks, false when there is no block / it was sent by this machine (its side file decides).
bool slot_looks(uint64_t slot, int* weapon, int* shield) {
    Occ o;
    if (!slot || !unpack_occ(bytes(slot + kBlockOff), rd<int8_t>(slot + kHeroClass), rd<int32_t>(slot + kHeroUid), &o) || o.nonce == g_nonce)
        return false;
    bits_to_looks(o.choice, weapon, shield);
    return true;
}

std::map<uint64_t, int> g_last[2];  // player -> last substitute (log on change)
void log_sub(uint64_t player, bool shield, int id, int sub, const char* how) {
    int& last = g_last[shield][player];
    if (last == sub + 1 && !g_log) return;
    last = sub + 1;
    if (sub < 0) std::fprintf(stderr, "weapon_transmog: player %p %s item %d: own look\n", reinterpret_cast<void*>(player), shield ? "shield" : "weapon", id);
    else
        std::fprintf(stderr, "weapon_transmog: player %p %s item %d (look %d) drawn as item %d (look %d, %s)\n", reinterpret_cast<void*>(player),
                     shield ? "shield" : "weapon", id, master().look(id), sub, master().look(sub), how);
}

// ---- hooks --------------------------------------------------------------------------------------------------------

// vt+0xab8 / +0xac0 (rdi = player); same body as 0x2dfba0 / 0x2dfc00 with the id swapped.
const char* gear_name(uint64_t player, bool shield) {
    const uint64_t orig = g_base + (shield ? kShieldFn : kArmsFn);
    const uint64_t info = rd<uint64_t>(player + kPlayerInfo);
    if (!info) return reinterpret_cast<const char*>(reinterpret_cast<F1>(orig)(player));
    const uint64_t rec = reinterpret_cast<F1>(g_base + (shield ? kGetShield : kGetWeapon))(info + kInfoEquip);
    if (!rec) return nullptr;  // as the original
    int sub;
    const char* how = "this machine";
    {
        std::lock_guard<std::recursive_mutex> lk(g_mu);
        sub = local_sub(rec);
        int wl, sl;
        if (sub < 0 && slot_looks(player_slot(player), &wl, &sl)) {
            sub = substitute(master(), bytes(rec), shield ? sl : wl);
            how = "peer's block";
        }
        log_sub(player, shield, rec_id(rec), sub, how);
    }
    const int cls = rd<int8_t>(info + kInfoClass);
    return reinterpret_cast<const char*>(
        reinterpret_cast<F2>(g_base + (shield ? kShieldName : kArmsName))(uint64_t(int64_t(cls)), uint64_t(sub >= 0 ? sub : rec_id(rec))));
}
DCP_SYSV const char* arms_name(uint64_t player) { return gear_name(player, false); }
DCP_SYSV const char* shield_name(uint64_t player) { return gear_name(player, true); }

// HeroPreview 0x39f49d / 0x39f4f2: call 0x251f0 / 0x25330 (edi class, esi id); rdx = rax = the set's item record.
const char* preview(int32_t cls, uint32_t id, uint64_t rec, bool shield) {
    int sub = -1;
    if (rec) {
        std::lock_guard<std::recursive_mutex> lk(g_mu);
        sub = local_sub(rec);
        if (g_log && sub >= 0) std::fprintf(stderr, "weapon_transmog: preview %s item %u drawn as item %d\n", shield ? "shield" : "weapon", id, sub);
    }
    return reinterpret_cast<const char*>(
        reinterpret_cast<F2>(g_base + (shield ? kShieldName : kArmsName))(uint64_t(int64_t(cls)), sub >= 0 ? uint64_t(sub) : uint64_t(id)));
}
DCP_SYSV const char* preview_arms(int32_t cls, uint32_t id, uint64_t rec) { return preview(cls, id, rec, false); }
DCP_SYSV const char* preview_shield(int32_t cls, uint32_t id, uint64_t rec) { return preview(cls, id, rec, true); }

std::map<int, int> g_icon_seen;  // item id -> substitute (log once)

// Item_SetIcon 0x221e0(item, anim, noTag): reads item +0, +0x40, +0x4f only; the copy lives through the call.
DCP_SYSV uint64_t set_icon(uint64_t item, uint64_t anim, uint64_t notag) {
    int sub = -1;
    if (item && !g_icon_raw) {
        std::lock_guard<std::recursive_mutex> lk(g_mu);
        sub = local_sub(item);
        if (sub >= 0 && (g_log || !g_icon_seen.count(rec_id(item)))) {
            g_icon_seen[rec_id(item)] = sub;
            std::fprintf(stderr, "weapon_transmog: icon of item %d drawn as item %d\n", rec_id(item), sub);
        }
    }
    if (sub < 0) return reinterpret_cast<F3>(g_icon_orig)(item, anim, notag);
    alignas(16) uint8_t copy[0x80] = {};
    std::memcpy(copy, bytes(item), kRecSize);
    set_id(copy, sub);
    return reinterpret_cast<F3>(g_icon_orig)(reinterpret_cast<uint64_t>(copy), anim, notag);
}

// Item_LostDescriptor 0x215c0(record): this machine's records, then the peers' equipped ones.
DCP_SYSV uint64_t lost_desc(uint64_t rec) {
    int sub = -1;
    if (rec) {
        std::lock_guard<std::recursive_mutex> lk(g_mu);
        sub = local_sub(rec);
        if (sub < 0) sub = remote_sub(rec);
    }
    if (sub < 0) return reinterpret_cast<F1>(g_lost_orig)(rec);
    alignas(16) uint8_t copy[0x80] = {};
    std::memcpy(copy, bytes(rec), kRecSize);
    set_id(copy, sub);
    const uint64_t d = reinterpret_cast<F1>(g_lost_orig)(reinterpret_cast<uint64_t>(copy));
    if (g_log) {  // descriptor {mbs, ftx, mcb} name pointers; the FTX is the per-look part
        const uint64_t ftx = readable(d, 16) ? rd<uint64_t>(d + 8) : 0;
        std::fprintf(stderr, "weapon_transmog: dropped item %d drawn as item %d (%s)\n", rec_id(rec), sub,
                     readable(ftx, 1) ? reinterpret_cast<const char*>(ftx) : "no file");
    }
    return d;
}

// After the hero copy into the create-player request (0x31344, after Customize's relay wrote its block, if any): the
// equipped weapon / shield looks go into choice bits 19..31 of the request's block at +0x116 (a fresh block when
// Customize wrote none). The save hero itself is not written.
DCP_SYSV void inject(uint64_t hero, uint64_t pad) {
    if (!readable(hero, kHeroSize)) return;
    std::lock_guard<std::recursive_mutex> lk(g_mu);
    int look[2] = {-1, -1};
    for (bool shield : {false, true}) {
        const uint64_t rec = hero_item(hero, shield);
        if (rec && local_sub(rec) >= 0) look[shield] = local_look(make_key(bytes(rec)));
    }
    const uint32_t bits = looks_to_bits(look[0], look[1]);
    const int cls = rd<int8_t>(hero + kHeroClass);
    const int32_t uid = rd<int32_t>(hero + kHeroUid);
    Occ o;
    const bool customize = unpack_occ(bytes(pad), cls, uid, &o);
    if (!customize) {
        if (!bits) return;
        o.choice = 0, o.nonce = g_nonce;
    }
    o.choice = (o.choice & ~kOccOurBits) | bits;
    uint8_t out[16];
    pack_occ(out, cls, uid, o);
    std::memcpy(reinterpret_cast<void*>(pad), out, 16);
    if (bits || g_log)
        std::fprintf(stderr, "weapon_transmog: create-player request for hero uid %d (class %d) carries weapon look %d shield look %d%s\n", uid,
                 cls, look[0], look[1], customize ? " (in Customize's block)" : "");
}

// After PlayerSlot_Assign (every machine, every created player): remember a peer's equipped items + substitutes.
DCP_SYSV void learn(uint64_t slot, int32_t idx) {
    if (idx < 0 || idx > 3) return;
    std::lock_guard<std::recursive_mutex> lk(g_mu);
    Remote& r = g_remote[idx];
    r = Remote{};
    int look[2];
    if (!readable(slot, kHeroSize) || !slot_looks(slot, &look[0], &look[1])) return;
    for (bool shield : {false, true}) {
        const uint64_t rec = hero_item(slot, shield);
        const int sub = rec ? substitute(master(), bytes(rec), look[shield]) : -1;
        if (sub < 0) continue;
        (shield ? r.s : r.w) = true;
        (shield ? r.skey : r.wkey) = make_key(bytes(rec));
        (shield ? r.ssub : r.wsub) = sub;
    }
    if (r.w || r.s || g_log)
        std::fprintf(stderr, "weapon_transmog: slot %d hero uid %d: peer's weapon -> item %d, shield -> item %d\n", idx,
                     rd<int32_t>(slot + kHeroUid), r.wsub, r.ssub);
}

// ---- install ------------------------------------------------------------------------------------------------------

void write_code(uint8_t* at, const uint8_t* b, size_t n) {  // patch sites are in the r-x text segment
    uint64_t lo = reinterpret_cast<uint64_t>(at) & ~0xfffull, hi = (reinterpret_cast<uint64_t>(at) + n + 0xfff) & ~0xfffull;
    mprotect(reinterpret_cast<void*>(lo), hi - lo, PROT_READ | PROT_WRITE | PROT_EXEC);
    std::memcpy(at, b, n);
    mprotect(reinterpret_cast<void*>(lo), hi - lo, PROT_READ | PROT_EXEC);  // x86: no instruction cache flush needed
}
uint8_t* alloc_near(uint64_t from, size_t size) {
    for (uint64_t a = (from + 0xffff) & ~0xffffull; a < from + (1ull << 30); a += 0x10000) {
        void* p = mmap(reinterpret_cast<void*>(a), size, PROT_READ | PROT_WRITE | PROT_EXEC,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        if (p == MAP_FAILED) continue;
        if (p == reinterpret_cast<void*>(a)) return static_cast<uint8_t*>(p);
        munmap(p, size);  // pre-4.17 kernel: the address was only a hint
    }
    return nullptr;
}
struct Emit {
    uint8_t* p;
    void b(std::initializer_list<uint8_t> v) { for (uint8_t x : v) *p++ = x; }
    void q(uint64_t v) { std::memcpy(p, &v, 8), p += 8; }
    void jmp_abs(uint64_t to) { b({0xff, 0x25, 0, 0, 0, 0}), q(to); }
    void mov_rax(uint64_t v) { b({0x48, 0xb8}), q(v); }
    void jmp_fn(const void* f) { mov_rax(reinterpret_cast<uint64_t>(f)), b({0xff, 0xe0}); }
    void call_fn(uint64_t f) { mov_rax(f), b({0xff, 0xd0}); }
};
bool rel32(uint8_t* out, const uint8_t* to, const uint8_t* next) {
    const int64_t r = int64_t(to - next);
    if (r != int32_t(r)) return false;
    const int32_t v = int32_t(r);
    std::memcpy(out, &v, 4);
    return true;
}
uint64_t call_target(uint8_t* base, uint32_t site) {  // `call rel32` at site, else 0
    if (base[site] != 0xe8) return 0;
    int32_t r;
    std::memcpy(&r, base + site + 1, 4);
    return reinterpret_cast<uint64_t>(base + site + 5) + int64_t(r);
}
bool slot_is(uint8_t* base, uint32_t slot, uint32_t fn) {
    return readable(reinterpret_cast<uint64_t>(base + slot), 8) && rd<uint64_t>(reinterpret_cast<uint64_t>(base + slot)) == g_base + fn;
}
void set_slot(uint8_t* base, uint32_t slot, const void* fn) {
    const uint64_t v = reinterpret_cast<uint64_t>(fn);
    // vtables are in the read-only data segment; left rw- (a writable data page never turns read-only under the game)
    const uint64_t lo = reinterpret_cast<uint64_t>(base + slot) & ~0xfffull;
    mprotect(reinterpret_cast<void*>(lo), (reinterpret_cast<uint64_t>(base + slot) + 8 + 0xfff - lo) & ~0xfffull, PROT_READ | PROT_WRITE);
    std::memcpy(base + slot, &v, 8);
}
// `jmp rel32` (+ nops) at `site` to `to`, `n` bytes.
bool patch_jmp(uint8_t* base, uint32_t site, const uint8_t* to, size_t n, uint8_t op = 0xe9) {
    uint8_t c[8] = {op, 0, 0, 0, 0, 0x90, 0x90, 0x90};
    if (!rel32(c + 1, to, base + site + 5)) return false;
    write_code(base + site, c, n);
    return true;
}

}  // namespace

std::vector<dcp::weapon_transmog::LookOption> looks_for_class(int game_class, bool shield) {
    std::vector<dcp::weapon_transmog::LookOption> r;
    if (!g_base) return r;
    for (auto& o : looks_for_kind(master(), class_kind(game_class, shield))) r.push_back({o.look, o.item_id, o.icon});
    return r;
}

int own_look(const void* record) {
    if (!g_base || !record) return -1;
    const int id = rec_id(reinterpret_cast<uint64_t>(record));
    return transmog_kind(master().kind(id)) ? master().look(id) : -1;
}

int32_t current_hero_uid() {
    if (!g_base) return -1;
    std::lock_guard<std::recursive_mutex> lk(g_mu);
    const uint64_t h = player_hero();
    return h ? rd<int32_t>(h + kHeroUid) : -1;
}

int get_look(int32_t uid, const void* record) {
    if (!g_base || !record) return -1;
    std::lock_guard<std::recursive_mutex> lk(g_mu);
    load_store();
    auto u = g_store.find(uid);
    if (u == g_store.end()) return -1;
    auto it = u->second.find(make_key(static_cast<const uint8_t*>(record)));
    return it == u->second.end() ? -1 : it->second;
}

bool set_look(int32_t uid, const void* record, int look) {
    if (!g_base || !record || uid == -1) return false;
    const uint8_t* rec = static_cast<const uint8_t*>(record);
    const int id = int(rd32(rec + kRecId) & kIdMask), kind = master().kind(id);
    if (!transmog_kind(kind)) return false;
    std::lock_guard<std::recursive_mutex> lk(g_mu);
    load_store();
    const Key k = make_key(rec);
    if (look < 0 || look == master().look(id)) {
        auto u = g_store.find(uid);
        if (u != g_store.end() && u->second.erase(k)) {
            if (u->second.empty()) g_store.erase(u);
            write_store();
        }
        std::fprintf(stderr, "weapon_transmog: hero uid %d item %d: own look restored\n", uid, id);
        return true;
    }
    if (representative(master(), kind, look) < 0) return false;
    g_store[uid][k] = look;
    write_store();
    std::fprintf(stderr, "weapon_transmog: hero uid %d item %d (look %d) -> look %d, saved to %s\n", uid, id, master().look(id), look,
                 sidecar().c_str());
    return true;
}
bool clear_look(int32_t uid, const void* record) { return set_look(uid, record, -1); }
int get_look(const void* record) { return get_look(current_hero_uid(), record); }
bool set_look(const void* record, int look) { return set_look(current_hero_uid(), record, look); }
bool clear_look(const void* record) { return set_look(current_hero_uid(), record, -1); }
bool refresh_now() { return false; }

uint64_t save_hero() {
    if (!g_base) return 0;
    std::lock_guard<std::recursive_mutex> lk(g_mu);
    return player_hero();
}
uint64_t save_item_box() {
    if (!g_base || !player_hero()) return 0;
    const uint64_t file = save_file();
    return readable(file + kFileItemBox, size_t(kItemBoxCount) * kRecSize) ? file + kFileItemBox : 0;
}
void icon_raw(bool on) { g_icon_raw = on; }
int class_slot(const void* record, int game_class) {
    if (!g_base || !record) return -1;
    const int kind = master().kind(rec_id(reinterpret_cast<uint64_t>(record)));
    if (kind < 0) return -1;
    return kind == class_kind(game_class, false) ? 0 : kind == class_kind(game_class, true) ? 1 : -1;
}

void install(uint8_t* base) {
    const char* env = std::getenv("DCP_TRANSMOG");
    if (env && std::strcmp(env, "0") == 0) {
        std::fprintf(stderr, "weapon_transmog: off (DCP_TRANSMOG=0)\n");
        return;
    }
    g_base = reinterpret_cast<uint64_t>(base);
    if (env && *env) {
        g_dev_look = std::atoi(env);
        g_dev_shield = g_dev_look >= 12 && g_dev_look <= 19;  // Fighter shield looks (weapon_looks.md 3.2)
    }
    const char* lg = std::getenv("DCP_TRANSMOG_LOG");
    g_log = lg && *lg && *lg != '0';
    {
        const uint64_t t = uint64_t(std::chrono::steady_clock::now().time_since_epoch().count());
        const uint32_t h = fnv(reinterpret_cast<const uint8_t*>(&t), sizeof t, uint32_t(getpid()) * 2654435761u);
        g_nonce = custom_colours::machine_nonce() ? custom_colours::machine_nonce() : h | 1;
    }

    uint8_t* page = alloc_near(g_base + 0x1600000, 0x1000);
    if (!page) { std::fprintf(stderr, "weapon_transmog: no relay memory near the image; not installed\n"); return; }
    Emit m{page};
    std::string done;

    // 1. sprite: vtable slots
    bool ok = slot_is(base, kBodyVtFighter - 0x10, kArmsFnF) && slot_is(base, kBodyVtFighter - 8, kShieldFnF);
    for (uint32_t s : kBodyVtSlots) ok = ok && slot_is(base, s - 0x10, kArmsFn) && slot_is(base, s - 8, kShieldFn);
    if (ok) {
        set_slot(base, kBodyVtFighter - 0x10, reinterpret_cast<const void*>(&arms_name));
        set_slot(base, kBodyVtFighter - 8, reinterpret_cast<const void*>(&shield_name));
        for (uint32_t s : kBodyVtSlots) {
            set_slot(base, s - 0x10, reinterpret_cast<const void*>(&arms_name));
            set_slot(base, s - 8, reinterpret_cast<const void*>(&shield_name));
        }
        done += " sprite";
    }

    // 2. preview: mov rdx,rax ; jmp preview_*
    uint8_t* PA = m.p;
    m.b({0x48, 0x89, 0xc2}), m.jmp_fn(reinterpret_cast<const void*>(&preview_arms));
    uint8_t* PS = m.p;
    m.b({0x48, 0x89, 0xc2}), m.jmp_fn(reinterpret_cast<const void*>(&preview_shield));
    if (call_target(base, kPrevArmsCall) == g_base + kArmsName && call_target(base, kPrevShieldCall) == g_base + kShieldName &&
        patch_jmp(base, kPrevArmsCall, PA, 5, 0xe8) && patch_jmp(base, kPrevShieldCall, PS, 5, 0xe8))
        done += " preview";

    // 3/4. detours with 6-byte prologues: trampoline = the 6 bytes + jmp back; entry = jmp relay
    static const uint8_t kIconHead[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57};  // push rbp ; mov rbp,rsp ; push r15
    static const uint8_t kLostHead[] = {0x55, 0x48, 0x89, 0xe5, 0x53, 0x50};  // push rbp ; mov rbp,rsp ; push rbx ; push rax
    auto detour = [&](uint32_t fn, const uint8_t* head, const void* hook, uint64_t* orig) {
        if (std::memcmp(base + fn, head, 6)) return false;
        *orig = reinterpret_cast<uint64_t>(m.p);
        for (int i = 0; i < 6; ++i) *m.p++ = head[i];
        m.jmp_abs(g_base + fn + 6);
        uint8_t* relay = m.p;
        m.jmp_fn(hook);
        return patch_jmp(base, fn, relay, 6);
    };
    if (detour(kSetIcon, kIconHead, reinterpret_cast<const void*>(&set_icon), &g_icon_orig)) done += " icon";
    if (detour(kLostDesc, kLostHead, reinterpret_cast<const void*>(&lost_desc), &g_lost_orig)) done += " dropped";

    // 5. online: chain onto the request's hero memcpy call (memcpy, or Customize's relay) and the slot assign.
    static const uint8_t kAssignBefore[] = {0x89, 0x04, 0x24};  // mov [rsp],eax (stack arg 7)
    g_req_prev = call_target(base, kReqMemcpyCall);
    const bool assign_ok = call_target(base, kAssignCall) == g_base + kAssign && !std::memcmp(base + kAssignCall - 3, kAssignBefore, 3);
    const bool same_check = occ_check(5, 1234, 0x12345, 0xabcdef) == custom_colours::block_check(5, 1234, 0x12345, 0xabcdef);
    if (g_req_prev && assign_ok && same_check) {
        // R: sub rsp,8 ; call prev(rdi,rsi,rdx) ; mov rdi,r14 ; lea rsi,[rbp-0x23b0+0x116] ; call inject ; add rsp,8 ; ret
        uint8_t* R = m.p;
        m.b({0x48, 0x83, 0xec, 0x08});
        m.call_fn(g_req_prev);
        m.b({0x4c, 0x89, 0xf7});
        const int32_t pad = -int32_t(kReqHero) + int32_t(kBlockOff);
        m.b({0x48, 0x8d, 0xb5}), std::memcpy(m.p, &pad, 4), m.p += 4;
        m.call_fn(reinterpret_cast<uint64_t>(&inject));
        m.b({0x48, 0x83, 0xc4, 0x08, 0xc3});
        // S: mov rax,[rsp+8] ; sub rsp,0x18 ; mov [rsp],rax ; call 0x26820 ; mov [rsp+8],rax ; mov rdi,r14 ;
        //    mov esi,r13d ; call learn ; mov rax,[rsp+8] ; add rsp,0x18 ; ret
        uint8_t* S = m.p;
        m.b({0x48, 0x8b, 0x44, 0x24, 0x08, 0x48, 0x83, 0xec, 0x18, 0x48, 0x89, 0x04, 0x24});
        m.call_fn(g_base + kAssign);
        m.b({0x48, 0x89, 0x44, 0x24, 0x08, 0x4c, 0x89, 0xf7, 0x44, 0x89, 0xee});
        m.call_fn(reinterpret_cast<uint64_t>(&learn));
        m.b({0x48, 0x8b, 0x44, 0x24, 0x08, 0x48, 0x83, 0xc4, 0x18, 0xc3});
        if (patch_jmp(base, kReqMemcpyCall, R, 5, 0xe8) && patch_jmp(base, kAssignCall, S, 5, 0xe8)) done += " online";
    }
    install_shop(base);
    std::fprintf(stderr, "weapon_transmog: installed:%s%s; looks in %s%s\n", done.c_str(),
                 done.find("online") == std::string::npos ? " (online NOT: unexpected bytes)" : "", sidecar().c_str(),
                 g_dev_look >= 0 ? " (DCP_TRANSMOG dev override on)" : "");
}

}  // namespace dcp::weapon_transmog
