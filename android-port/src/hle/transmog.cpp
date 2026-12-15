// Transmogrify on OpenCrown Mobile, see transmog.h. Sites: notes/map/vita_transmog_109.md (all checked at install).
#include "hle/transmog.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <random>
#include <string>

#include "guest/cpu.h"
#include "guest/hle.h"
#include "guest/memory.h"
#include "hle/customize.h"
#include "hle/io.h"
#include "hle/region.h"
#include "hle/thumb_asm.h"
#include "hle/transmog_logic.h"

namespace hle {
namespace transmog {
namespace {

using guest::Cpu;
using guest::Memory;
using namespace transmog_logic;

// ---- eboot (US 1.09; transmog_install maps them, hle/region.h) -------------------------------------------------------
uint32_t kMaster = 0x817d8bac;
uint32_t kArmsFn = 0x811ecef1, kShieldFn = 0x811ecf31, kArmsFnF = 0x810a6607, kShieldFnF = 0x810a6647;
// Player::BodyFtxName slots (customize.cpp); arms = slot - 8, shield = slot - 4
uint32_t kBodySlots[] = {0x81607c84, 0x816691b0, 0x8166c92c, 0x816748ec, 0x816d7854, 0x817066a8, 0x8172dde8};
uint32_t kBodySlotF = 0x81608780;
uint32_t kInfoOf = 0x8119a5b2, kGetWeapon = 0x8115e26a, kGetShield = 0x8115e2e4;
uint32_t kArmsName = 0x81026bb0, kShieldName = 0x81026e5e;
uint32_t kSetWeapon = 0x81020de8, kSetShield = 0x81020e2a;
uint32_t kPrevArmsR4 = 0x812a77a0, kPrevArmsSb = 0x812a78c8, kPrevShieldR4 = 0x812a7756, kPrevShieldSb = 0x812a7914;
uint32_t kIconCall = 0x8101ffae, kIconIndex = 0x8101fd30;
uint32_t kLostDesc = 0x8101f7d8;
uint32_t kLostCalls[] = {0x810cff62, 0x810f4eee, 0x810f4f06, 0x810f4f1e, 0x8119cb58};
uint32_t kInfoSlot = 0x811ee2cc, kCtxOf = 0x8119a5c8, kSaveFile = 0x81379df0;
// records
constexpr uint32_t kInfoEquip = 0x1a8, kInfoClass = 0x9f, kPreviewHero = 0x78, kCtxSys = 0x90;
constexpr uint32_t kHeroClass = 0x27, kHeroPad = 0x116, kHeroUid = 0x1f6c, kHeroSize = 0x21d0;
constexpr uint32_t kHeroSets = 0x178, kSetSize = 0x354, kHeroSet = 0x21a6;
constexpr uint32_t kFileHeroes = 0xa480, kFilePlayerUid = 0xaf1e4;
constexpr int kHeroCount = 74;
constexpr uint32_t kRecSize = 0x54, kCopySize = 0x80;
// Our code: after Customize's block (0x81d0c000..0x81d1d000), within bl range of every site.
constexpr uint32_t kCaveUs = 0x81d1d000, kCaveSize = 0x1000;
constexpr int kCopies = 32;

Memory* g_mem = nullptr;
bool g_log = false;
std::recursive_mutex g_mu;
uint32_t g_nonce = 1;
bool g_online = false;
std::atomic<bool> g_icon_raw{false};
uint32_t g_copies = 0;  // kCopies guest record copies (icon / dropped weapon calls)
std::atomic<uint32_t> g_copy_next{0};
std::atomic<uint32_t> g_ctx{0};  // the game context (from players / the shop)

template <class T> T rd(uint32_t a) { return g_mem->read<T>(a); }
bool ok(uint32_t a, uint32_t n) { return a >= 0x10000 && g_mem->valid(a, n); }
const uint8_t* bytes(uint32_t a) { return g_mem->ptr(a); }

Master master() { return {g_mem->ptr(kMaster), kMasterCount}; }
int rec_id(uint32_t rec) { return int(rd<uint32_t>(rec + kRecId) & kIdMask); }

// ---- store ------------------------------------------------------------------------------------------------------------
std::map<int32_t, std::map<Key, int>> g_store;  // hero uid -> record key -> target look
bool g_loaded = false;
std::string sidecar() { return io_host_path("savedata0:/weapon_transmog.txt", true); }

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
    std::fprintf(stderr, "transmog: %d saved look(s) from %s\n", n, sidecar().c_str());
}
void write_store() {
    const std::string path = sidecar(), tmp = path + ".tmp";
    FILE* f = std::fopen(tmp.c_str(), "w");
    if (!f) { std::fprintf(stderr, "transmog: cannot write %s\n", tmp.c_str()); return; }
    std::fprintf(f, "# OpenCrown weapon looks: \"uid <hero uid> <item key> <look index>\" (key = the item's fixed fields, hex)\n");
    for (auto& [uid, m] : g_store)
        for (auto& [k, look] : m) std::fputs(format_line(uid, k, look).c_str(), f);
    std::fclose(f);
    std::remove(path.c_str());
    std::rename(tmp.c_str(), path.c_str());
}

// ---- heroes -----------------------------------------------------------------------------------------------------------
uint32_t save_file(Cpu& cpu, uint32_t ctx) {
    if (!ok(ctx + kCtxSys, 4)) return 0;
    const uint32_t sys = rd<uint32_t>(ctx + kCtxSys);
    if (!ok(sys, 0x20eb16)) return 0;
    const uint32_t file = cpu.call(kSaveFile | 1, {sys});
    return ok(file + kFileHeroes, uint32_t(kHeroCount) * kHeroSize) && ok(file + kFilePlayerUid, 4) ? file : 0;
}
uint32_t player_hero(Cpu& cpu, uint32_t ctx) {
    const uint32_t file = save_file(cpu, ctx);
    if (!file) return 0;
    const int32_t uid = rd<int32_t>(file + kFilePlayerUid);
    if (uid == -1) return 0;
    for (int i = 0; i < kHeroCount; ++i) {
        const uint32_t h = file + kFileHeroes + uint32_t(i) * kHeroSize;
        if (rd<int32_t>(h + kHeroUid) == uid && rd<int8_t>(h + kHeroClass) != -1) return h;
    }
    return 0;
}
// The equipped weapon / shield of a save-format hero (or slot record), or 0.
uint32_t hero_item(Cpu& cpu, uint32_t hero, bool shield) {
    const uint8_t set = rd<uint8_t>(hero + kHeroSet);
    if (set > 8) return 0;
    const uint32_t rec = cpu.call((shield ? kSetShield : kSetWeapon) | 1, {hero + kHeroSets + uint32_t(set) * kSetSize});
    return ok(rec, kRecSize) ? rec : 0;
}
void note_ctx(Cpu& cpu, uint32_t actor) {
    if (g_ctx.load()) return;
    const uint32_t c = cpu.call(kCtxOf | 1, {actor});
    if (ok(c + kCtxSys, 4)) g_ctx = c;
}

// ---- dev override (DCP_TRANSMOG=<look>) -------------------------------------------------------------------------------
int g_dev_look = -1;
bool g_dev_shield = false, g_dev_have = false;
Key g_dev_key;
std::chrono::steady_clock::time_point g_dev_try{};

void resolve_dev(Cpu& cpu) {
    if (g_dev_look < 0 || g_dev_have || !g_ctx.load()) return;
    const auto now = std::chrono::steady_clock::now();
    if (now - g_dev_try < std::chrono::milliseconds(500)) return;
    g_dev_try = now;
    const uint32_t hero = player_hero(cpu, g_ctx);
    const uint32_t rec = hero ? hero_item(cpu, hero, g_dev_shield) : 0;
    if (!rec) return;
    const int id = rec_id(rec);
    if (substitute(master(), bytes(rec), g_dev_look) < 0 && master().look(id) != g_dev_look) {
        std::fprintf(stderr, "transmog: DCP_TRANSMOG=%d is not a look of item %d (kind %d); ignored\n", g_dev_look, id, master().kind(id));
        g_dev_look = -1;
        return;
    }
    g_dev_key = make_key(bytes(rec)), g_dev_have = true;
    std::fprintf(stderr, "transmog: DCP_TRANSMOG: hero uid %d %s item %d (look %d) -> look %d\n", rd<int32_t>(hero + kHeroUid),
                 g_dev_shield ? "shield" : "weapon", id, master().look(id), g_dev_look);
}

// ---- the lookup -------------------------------------------------------------------------------------------------------
int local_look(Cpu& cpu, const Key& k) {  // g_mu held
    resolve_dev(cpu);
    if (g_dev_have && k == g_dev_key) return g_dev_look;
    load_store();
    for (auto& [uid, m] : g_store)
        if (auto it = m.find(k); it != m.end()) return it->second;
    return -1;
}
int local_sub(Cpu& cpu, uint32_t rec) {
    const int look = local_look(cpu, make_key(bytes(rec)));
    return look < 0 ? -1 : substitute(master(), bytes(rec), look);
}

struct Remote {  // a peer's equipped items, learnt at the slot assign (dropped weapons have no owner)
    bool w = false, s = false;
    Key wkey, skey;
    int wsub = -1, ssub = -1;
} g_remote[4];
int remote_sub(uint32_t rec) {
    const Key k = make_key(bytes(rec));
    for (auto& r : g_remote) {
        if (r.w && r.wkey == k) return r.wsub;
        if (r.s && r.skey == k) return r.ssub;
    }
    return -1;
}

// A slot record's looks; false when there is no block or this machine sent it (its side file decides).
bool slot_looks(uint32_t slot, int* weapon, int* shield) {
    Occ o;
    if (!g_online || !ok(slot, kHeroSize) ||
        !unpack_occ(bytes(slot + kHeroPad), rd<int8_t>(slot + kHeroClass), rd<int32_t>(slot + kHeroUid), &o) || o.nonce == g_nonce)
        return false;
    bits_to_looks(o.choice, weapon, shield);
    return true;
}

std::map<uint32_t, int> g_last[2];
void log_sub(uint32_t player, bool shield, int id, int sub, const char* how) {
    int& last = g_last[shield][player];
    if (last == sub + 1 && !g_log) return;
    last = sub + 1;
    if (sub < 0) std::fprintf(stderr, "transmog: player %08x %s item %d: own look\n", player, shield ? "shield" : "weapon", id);
    else
        std::fprintf(stderr, "transmog: player %08x %s item %d (look %d) drawn as item %d (look %d, %s)\n", player,
                     shield ? "shield" : "weapon", id, master().look(id), sub, master().look(sub), how);
}

uint32_t copy_with_id(uint32_t rec, int id) {  // a guest copy of the record with the id swapped (lives for a while)
    const uint32_t at = g_copies + (g_copy_next.fetch_add(1) % kCopies) * kCopySize;
    uint8_t c[kCopySize] = {};
    std::memcpy(c, bytes(rec), kRecSize);
    set_id(c, id);
    g_mem->copy_in(at, c, kCopySize);
    return at;
}

// ---- hooks ------------------------------------------------------------------------------------------------------------
// Player arms / shield name (vtable, r0 = player): the original body (0x811ecef0) with the id swapped.
void gear_name(Cpu& cpu, bool shield) {
    const uint32_t player = cpu.reg(0);
    const uint32_t info = cpu.call(kInfoOf | 1, {player});
    const uint32_t rec = info ? cpu.call((shield ? kGetShield : kGetWeapon) | 1, {info + kInfoEquip}) : 0;
    if (!rec || !ok(rec, kRecSize) || !ok(info + kInfoClass, 1)) {
        cpu.set_reg(0, 0);
        return;
    }
    note_ctx(cpu, player);
    int sub;
    {
        std::lock_guard<std::recursive_mutex> lk(g_mu);
        sub = local_sub(cpu, rec);
        const char* how = "this machine";
        int wl, sl;
        if (sub < 0 && slot_looks(cpu.call(kInfoSlot | 1, {info}), &wl, &sl)) {
            sub = substitute(master(), bytes(rec), shield ? sl : wl);
            how = "peer's block";
        }
        log_sub(player, shield, rec_id(rec), sub, how);
    }
    const int cls = rd<int8_t>(info + kInfoClass);
    cpu.set_reg(0, cpu.call((shield ? kShieldName : kArmsName) | 1, {uint32_t(cls), uint32_t(sub >= 0 ? sub : rec_id(rec))}));
}
void hook_arms(Cpu& cpu) { gear_name(cpu, false); }
void hook_shield(Cpu& cpu) { gear_name(cpu, true); }

// HeroPreview calls of ArmsFtxName / ShieldFtxName (r0 class, r1 id); the preview is in r4 or sb.
void preview(Cpu& cpu, bool shield, int preview_reg) {
    const uint32_t cls = cpu.reg(0), id = cpu.reg(1), pv = cpu.reg(preview_reg);
    int sub = -1;
    const uint32_t hero = ok(pv + kPreviewHero, 4) ? rd<uint32_t>(pv + kPreviewHero) : 0;
    if (ok(hero, kHeroSize)) {
        const uint32_t rec = hero_item(cpu, hero, shield);
        if (rec && uint32_t(rec_id(rec)) == (id & kIdMask)) {
            std::lock_guard<std::recursive_mutex> lk(g_mu);
            sub = local_sub(cpu, rec);
            if (g_log && sub >= 0) std::fprintf(stderr, "transmog: preview %s item %u drawn as item %d\n", shield ? "shield" : "weapon", id, sub);
        }
    }
    cpu.set_reg(0, cpu.call((shield ? kShieldName : kArmsName) | 1, {cls, sub >= 0 ? uint32_t(sub) : id}));
}
void hook_prev_arms_r4(Cpu& cpu) { preview(cpu, false, 4); }
void hook_prev_arms_sb(Cpu& cpu) { preview(cpu, false, 9); }
void hook_prev_shield_r4(Cpu& cpu) { preview(cpu, true, 4); }
void hook_prev_shield_sb(Cpu& cpu) { preview(cpu, true, 9); }

// Item_SetIcon's IconIndex call (r0 = item; reads +0 and +0x40 only): the substitute's icon, the record's background.
std::map<int, int> g_icon_seen;
void hook_icon(Cpu& cpu) {
    const uint32_t item = cpu.reg(0);
    int sub = -1;
    if (ok(item, kRecSize) && !g_icon_raw) {
        std::lock_guard<std::recursive_mutex> lk(g_mu);
        sub = local_sub(cpu, item);
        if (sub >= 0 && (g_log || !g_icon_seen.count(rec_id(item)))) {
            g_icon_seen[rec_id(item)] = sub;
            std::fprintf(stderr, "transmog: icon of item %d drawn as item %d\n", rec_id(item), sub);
        }
    }
    cpu.set_reg(0, cpu.call(kIconIndex | 1, {sub >= 0 ? copy_with_id(item, sub) : item}));
}

// Item_LostDescriptor calls (r0 = record; returns a static table entry): this machine's records, then the peers'.
void hook_lost(Cpu& cpu) {
    const uint32_t rec = cpu.reg(0);
    int sub = -1;
    if (ok(rec, kRecSize)) {
        std::lock_guard<std::recursive_mutex> lk(g_mu);
        sub = local_sub(cpu, rec);
        if (sub < 0) sub = remote_sub(rec);
    }
    const uint32_t d = cpu.call(kLostDesc | 1, {sub >= 0 ? copy_with_id(rec, sub) : rec});
    if (sub >= 0 && g_log) {
        const uint32_t ftx = ok(d + 4, 4) ? rd<uint32_t>(d + 4) : 0;
        std::fprintf(stderr, "transmog: dropped item %d drawn as item %d (%s)\n", rec_id(rec), sub, ok(ftx, 1) ? g_mem->cstr(ftx).c_str() : "?");
    }
    cpu.set_reg(0, d);
}

// Customize's inject point (create-player request, after its own block): our bits into the block at pad.
void extra_inject(Cpu& cpu, uint32_t hero, uint32_t pad) {
    if (!ok(hero, kHeroSize) || !ok(pad, 16)) return;
    std::lock_guard<std::recursive_mutex> lk(g_mu);
    int look[2] = {-1, -1};
    for (bool shield : {false, true}) {
        const uint32_t rec = hero_item(cpu, hero, shield);
        if (rec && local_sub(cpu, rec) >= 0) look[shield] = local_look(cpu, make_key(bytes(rec)));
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
    g_mem->copy_in(pad, out, 16);
    if (bits || g_log)
        std::fprintf(stderr, "transmog: create-player request for hero uid %d (class %d) carries weapon look %d shield look %d%s\n", uid, cls,
                     look[0], look[1], customize ? " (in Customize's block)" : "");
}

// Customize's learn point (after PlayerSlot_Assign): a peer's equipped items + substitutes.
void extra_learn(Cpu& cpu, uint32_t slot, int idx) {
    if (idx < 0 || idx > 3) return;
    std::lock_guard<std::recursive_mutex> lk(g_mu);
    Remote& r = g_remote[idx];
    r = Remote{};
    int look[2];
    if (!slot_looks(slot, &look[0], &look[1])) return;
    for (bool shield : {false, true}) {
        const uint32_t rec = hero_item(cpu, slot, shield);
        const int sub = rec ? substitute(master(), bytes(rec), look[shield]) : -1;
        if (sub < 0) continue;
        (shield ? r.s : r.w) = true;
        (shield ? r.skey : r.wkey) = make_key(bytes(rec));
        (shield ? r.ssub : r.wsub) = sub;
    }
    if (r.w || r.s || g_log)
        std::fprintf(stderr, "transmog: slot %d hero uid %d: peer's weapon -> item %d, shield -> item %d\n", idx, rd<int32_t>(slot + kHeroUid),
                     r.wsub, r.ssub);
}

bool same_bl(const Memory& mem, uint32_t site, uint32_t target) {  // `bl target` at site (Thumb-2)
    uint8_t w[4];
    return thumb::enc32(site, target, true, w) && region::code_same(mem, site, w, 4);
}

}  // namespace

// ---- shared API -------------------------------------------------------------------------------------------------------
std::vector<LookOption> looks_for_class(int game_class, bool shield) {
    std::vector<LookOption> r;
    if (!g_mem) return r;
    for (auto& o : looks_for_kind(master(), class_kind(game_class, shield))) r.push_back({o.look, o.item_id, o.icon});
    return r;
}
int own_look(uint32_t rec) {
    if (!g_mem || !ok(rec, kRecSize)) return -1;
    const int id = rec_id(rec);
    return transmog_kind(master().kind(id)) ? master().look(id) : -1;
}
int class_slot(uint32_t rec, int game_class) {
    if (!g_mem || !ok(rec, kRecSize)) return -1;
    const int kind = master().kind(rec_id(rec));
    if (kind < 0) return -1;
    return kind == class_kind(game_class, false) ? 0 : kind == class_kind(game_class, true) ? 1 : -1;
}
int get_look(int32_t uid, uint32_t rec) {
    if (!g_mem || !ok(rec, kRecSize)) return -1;
    std::lock_guard<std::recursive_mutex> lk(g_mu);
    load_store();
    auto u = g_store.find(uid);
    if (u == g_store.end()) return -1;
    auto it = u->second.find(make_key(bytes(rec)));
    return it == u->second.end() ? -1 : it->second;
}
bool set_look(int32_t uid, uint32_t rec, int look) {
    if (!g_mem || !ok(rec, kRecSize) || uid == -1) return false;
    const int id = rec_id(rec), kind = master().kind(id);
    if (!transmog_kind(kind)) return false;
    std::lock_guard<std::recursive_mutex> lk(g_mu);
    load_store();
    const Key k = make_key(bytes(rec));
    if (look < 0 || look == master().look(id)) {
        auto u = g_store.find(uid);
        if (u != g_store.end() && u->second.erase(k)) {
            if (u->second.empty()) g_store.erase(u);
            write_store();
        }
        std::fprintf(stderr, "transmog: hero uid %d item %d: own look restored\n", uid, id);
        return true;
    }
    if (representative(master(), kind, look) < 0) return false;
    g_store[uid][k] = look;
    write_store();
    std::fprintf(stderr, "transmog: hero uid %d item %d (look %d) -> look %d, saved to %s\n", uid, id, master().look(id), look, sidecar().c_str());
    return true;
}
int32_t hero_uid(uint32_t hero) { return ok(hero, kHeroSize) ? rd<int32_t>(hero + kHeroUid) : -1; }
uint32_t save_hero(Cpu& cpu, uint32_t ctx) {
    if (ok(ctx + kCtxSys, 4)) g_ctx = ctx;
    std::lock_guard<std::recursive_mutex> lk(g_mu);
    return player_hero(cpu, ctx);
}
void icon_raw(bool on) { g_icon_raw = on; }
std::string fmt_hex(uint32_t v) {
    char b[16];
    std::snprintf(b, sizeof b, "%08x", v);
    return b;
}

}  // namespace transmog

void transmog_install(guest::Memory& mem) {
    using namespace transmog;
    const char* env = std::getenv("DCP_TRANSMOG");
    if (env && std::strcmp(env, "0") == 0) {
        std::fprintf(stderr, "transmog: off (DCP_TRANSMOG=0)\n");
        return;
    }
    if (!region::remap({&kMaster, &kArmsFn, &kShieldFn, &kArmsFnF, &kShieldFnF, &kBodySlots[0], &kBodySlots[1], &kBodySlots[2],
                        &kBodySlots[3], &kBodySlots[4], &kBodySlots[5], &kBodySlots[6], &kBodySlotF, &kInfoOf, &kGetWeapon,
                        &kGetShield, &kArmsName, &kShieldName, &kSetWeapon, &kSetShield, &kPrevArmsR4, &kPrevArmsSb,
                        &kPrevShieldR4, &kPrevShieldSb, &kIconCall, &kIconIndex, &kLostDesc, &kLostCalls[0], &kLostCalls[1],
                        &kLostCalls[2], &kLostCalls[3], &kLostCalls[4], &kInfoSlot, &kCtxOf, &kSaveFile},
                       "transmog") ||
        !shop_remap()) {
        std::fprintf(stderr, "transmog: off on the %s eboot (sites not mapped for it)\n", region::name());
        return;
    }
    g_mem = &mem;
    if (env && *env) {
        g_dev_look = std::atoi(env);
        g_dev_shield = g_dev_look >= 12 && g_dev_look <= 19;  // Fighter shield looks
    }
    const char* lg = std::getenv("DCP_TRANSMOG_LOG");
    g_log = lg && *lg && *lg != '0';

    // Sites (bytes as in the US 1.09 eboot).
    bool good = true;
    for (uint32_t s : kBodySlots) good = good && mem.read<uint32_t>(s - 8) == kArmsFn && mem.read<uint32_t>(s - 4) == kShieldFn;
    good = good && mem.read<uint32_t>(kBodySlotF - 8) == kArmsFnF && mem.read<uint32_t>(kBodySlotF - 4) == kShieldFnF;
    good = good && same_bl(mem, kPrevArmsR4, kArmsName) && same_bl(mem, kPrevArmsSb, kArmsName) &&
           same_bl(mem, kPrevShieldR4, kShieldName) && same_bl(mem, kPrevShieldSb, kShieldName) && same_bl(mem, kIconCall, kIconIndex);
    for (uint32_t s : kLostCalls) good = good && same_bl(mem, s, kLostDesc);
    good = good && mem.valid(kMaster, uint32_t(kMasterCount) * kMasterStride);
    if (good) {  // master table: a Fighter shield look and a Fighter sword look exist
        const Master m = master();
        good = good && m.base && representative(m, kShieldKind, 12) >= 0 && representative(m, 6, 4) >= 0;
    }
    if (!good) {
        std::fprintf(stderr, "transmog: unexpected bytes at a hook site; not installed\n");
        return;
    }
    const bool shop = shop_prepare(mem);
    const uint32_t cave = region::us() ? kCaveUs : region::image_end() + 0x11000;
    if (mem.mapped(cave) || !mem.map(cave, kCaveSize)) {
        std::fprintf(stderr, "transmog: no room for our code at 0x%08x; not installed\n", cave);
        return;
    }
    g_copies = mem.alloc(kCopies * kCopySize, "transmog record copies");
    if (!g_copies) {
        std::fprintf(stderr, "transmog: no guest memory; not installed\n");
        return;
    }

    struct Stub {
        const char* name;
        guest::HookFn fn;
        uint32_t at = 0;
    };
    Stub stubs[] = {{"transmog arms", hook_arms}, {"transmog shield", hook_shield},
                    {"transmog preview arms r4", hook_prev_arms_r4}, {"transmog preview arms sb", hook_prev_arms_sb},
                    {"transmog preview shield r4", hook_prev_shield_r4}, {"transmog preview shield sb", hook_prev_shield_sb},
                    {"transmog icon", hook_icon}, {"transmog dropped", hook_lost},
                    {"transmog shop rows", hook_shop_build}, {"transmog shop frame", hook_shop_motion},
                    {"transmog list label", hook_shop_apply}, {"transmog shop input", hook_shop_input},
                    {"transmog shop help", hook_shop_help}, {"transmog help text", hook_shop_help_msg}};
    enum { S_ARMS, S_SHIELD, S_PA4, S_PA9, S_PS4, S_PS9, S_ICON, S_LOST, S_BUILD, S_MOTION, S_APPLY, S_INPUT, S_HELP, S_MSG, S_N };
    for (int i = 0; i < S_N; ++i) stubs[i].at = cave + 8 * uint32_t(i);

    // Shop input relay: r0 = shop_input(list, shop); -3 = busy (no help refresh); flags = cmp (r0 + 2), #6 for the bhi.
    thumb::Thumb t{cave + 8 * S_N};
    const uint32_t relay = t.here();
    t.h(0xb510);  // push {r4, lr}
    t.h(0x4631);  // mov r1, r6
    t.blx(stubs[S_INPUT].at);
    t.h(0x1c81);  // adds r1, r0, #2
    t.h(0x2201);  // movs r2, #1
    t.h(0x1cc3);  // adds r3, r0, #3
    t.h(0xd100);  // bne +2
    t.h(0x2200);  // movs r2, #0
    t.h(0x2906);  // cmp r1, #6
    t.h(0xbd10);  // pop {r4, pc}
    if (!t.finish() || t.here() > cave + kCaveSize) {
        std::fprintf(stderr, "transmog: relay assembly failed; not installed\n");
        return;
    }
    struct Patch {
        uint32_t at;
        uint8_t w[4];
    };
    std::vector<Patch> patches;
    bool enc = true;
    auto blx_to = [&](uint32_t at, uint32_t stub) {
        Patch p{at, {}};
        enc = enc && thumb::enc_blx(at, stub, p.w);
        patches.push_back(p);
    };
    blx_to(kPrevArmsR4, stubs[S_PA4].at);
    blx_to(kPrevArmsSb, stubs[S_PA9].at);
    blx_to(kPrevShieldR4, stubs[S_PS4].at);
    blx_to(kPrevShieldSb, stubs[S_PS9].at);
    blx_to(kIconCall, stubs[S_ICON].at);
    for (uint32_t s : kLostCalls) blx_to(s, stubs[S_LOST].at);
    if (!enc) {
        std::fprintf(stderr, "transmog: a site is out of branch range; not installed\n");
        return;
    }
    for (Stub& s : stubs) guest::hle_write_hook_stub(mem, s.at, guest::hle_register_hook(s.name, s.fn));
    mem.copy_in(t.base, t.b.data(), uint32_t(t.b.size()));
    for (const Patch& p : patches) mem.copy_in(p.at, p.w, 4);
    for (uint32_t s : kBodySlots) mem.write<uint32_t>(s - 8, stubs[S_ARMS].at), mem.write<uint32_t>(s - 4, stubs[S_SHIELD].at);
    mem.write<uint32_t>(kBodySlotF - 8, stubs[S_ARMS].at);
    mem.write<uint32_t>(kBodySlotF - 4, stubs[S_SHIELD].at);
    if (shop)
        shop_patch(mem, {stubs[S_BUILD].at, stubs[S_MOTION].at, stubs[S_APPLY].at, stubs[S_INPUT].at, stubs[S_HELP].at, stubs[S_MSG].at},
                   relay);

    // Online + the 6-row frame ride on Customize (its block and MBS done point).
    g_online = customize_installed();
    if (g_online) {
        g_nonce = customize_nonce();
        CustomizeExtras e;
        e.inject = extra_inject;
        e.learn = extra_learn;
        e.mbs_done = shop ? shop_mbs_done : nullptr;
        customize_set_extras(e);
    }
    std::fprintf(stderr, "transmog: installed (sprite, preview, icon, dropped%s%s); looks in savedata0:/weapon_transmog.txt%s\n",
                 shop ? ", shop row" : ", shop row NOT (unexpected bytes)",
                 g_online ? ", online" : "; online + 6-row frame NOT (needs Customize)",
                 g_dev_look >= 0 ? " (DCP_TRANSMOG dev override on)" : "");
}

}  // namespace hle
