// Customize (colour 5) for OpenCrown Mobile, see customize.h. Port of PC hle/custom_colours.cpp onto the Vita 1.09
// sites (notes/map/vita_customize_menu_109.md, vita_customize_engine_109.md).
//
// Texture identity: colour 5 gets a resource of its own per look, "<class 00 name stem>05_<key>.ftx" (body name relay A
// at 0x81026ed4 for the preview, Player::BodyFtxName vtable slots in game). SetPath (call 0x813d757a) points that
// resource's file path back at the class's colour-00 file. FtxRes_OnLoaded (call 0x813bcc96, before the GXT data is
// copied into its GPU allocation) overwrites sprite child 0's pixels in the file buffer with the finished look
// (customize/look.h, built on a worker, or here when not built yet). Nothing in the renderer knows about it.
// Menu: colour wrap 0..5 (two immediates), "Customize" value text, the page on the EditList (RowInput / List::Update
// calls), the session (SetHero at the screen's first frame, States, commit) and custom_colours.txt in savedata0.
// Online: the 16-byte block "OCC1" in the hero padding +0x116 of the create-player request (byte-identical with PC),
// learnt after PlayerSlot_Assign, colour 5 kept out of the colour dedupe.
// Headgear (Elf, Sorceress, Dwarf, Amazon): parts hidden in an alias bank per player, in place in the Edit preview's bank.
// Not yet: Fighter helmet-off / Wizard hood (FMBS 0x6e bank rebuild).
#include "hle/customize.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "customize/cpk.h"
#include "customize/look.h"
#include "customize/vita_atlas.h"
#include "customize/vita_mbs.h"
#include "customize/vita_helmet_off.h"
#include "guest/cpu.h"
#include "guest/hle.h"
#include "guest/memory.h"
#include "hle/io.h"
#include "hle/region.h"
#include "hle/thumb_asm.h"

namespace hle {
namespace {

using guest::Cpu;
using guest::Memory;
using thumb::enc32;
using thumb::enc_blx;
using thumb::Thumb;

// ---- eboot (Vita 1.09) ----------------------------------------------------------------------------------------------
// US 1.09 addresses; customize_install maps them to the loaded eboot (hle/region.h).
uint32_t kBodyName = 0x81026ed4, kBodyNameHi = 0x8102709a, kBodyNameTbh = 0x81026eda;
uint32_t kPreviewRet = 0x812a7932;
constexpr uint32_t kPreviewHero = 0x78, kPreviewReload = 0x300, kMenuPreview = 0xe7f4;
uint32_t kSetPathCall = 0x813d757a, kSetPath = 0x813d6202;
uint32_t kFtxLoadedCall = 0x813bcc96, kFtxClear = 0x813ef284;
uint32_t kWrapDec = 0x812aedea, kWrapInc = 0x812aedee;
uint32_t kValueTextCall = 0x812a5d0a, kSetMsgId = 0x8105d2ee, kSetString = 0x813e9c48, kTextRefresh = 0x813eb054;
uint32_t kRowInputCall = 0x812aeb40, kRowInput = 0x812a67fe;
uint32_t kListUpdateCall = 0x812aebe0, kListUpdate = 0x81368ade;
uint32_t kCommitCall = 0x812b00bc, kCommit = 0x812a61f2;
uint32_t kOpenOld = 0x812b005a, kOpenNew = 0x812b0050, kSetHero = 0x812a5504;
uint32_t kStatesCall = 0x812b00a2, kStates = 0x812ae7f6;
uint32_t kGetItem = 0x81367b1e, kSaveFile = 0x81379df0, kArrowsLit = 0x815be630;
uint32_t kInjectSite = 0x81030ba0, kLearnSite = 0x812c27ac, kDedupeSite = 0x812c2720;
uint32_t kInfoSlot = 0x811ee2cc;
uint32_t kMbsNameFn = 0x811a12d3, kMbsDoneSite = 0x813ce5fa, kOtbCall = 0x813dfbea, kOtbFind = 0x813c68cc;
uint32_t kRelocFn = 0x814d70a0;  // Fmbs_RelocateAndSwap (byte 0x17 bit 0x04 = already relocated)
uint32_t kRefreshSite = 0x812ca25c, kBindSprite = 0x8119c8f2;
constexpr uint32_t kPlayerBank = 0x16c;
uint32_t kMbsSlots[] = {0x81608758, 0x81607c5c, 0x81669188, 0x8166c904, 0x816748c4, 0x816d782c, 0x81706680, 0x8172ddc0};
uint32_t kBodySlots[] = {0x81607c84, 0x816691b0, 0x8166c92c, 0x816748ec, 0x816d7854, 0x817066a8, 0x8172dde8};
uint32_t kBodyFn = 0x811ecf71, kBodySlotFighter = 0x81608780, kBodyFnFighter = 0x810a6687;
// menu / hero / player offsets
constexpr uint32_t kMenuList = 0xc30, kListHero = 0x9f8, kListCursor = 0x7b8, kListCtx = 0x20, kListTouch = 0x3790;
constexpr uint32_t kRowLabel = 0x2e0, kRowMessage = 0x480, kRowValue = 0x620, kRowArrows = 0x7c0;
constexpr uint32_t kHeroClass = 0x27, kHeroColour = 0x28, kHeroPad = 0x116, kHeroUid = 0x1f6c, kHeroSize = 0x21d0;
constexpr uint32_t kFileHeroes = 0xa480, kFilePlayerUid = 0xaf1e4, kCtxSys = 0x90;
constexpr int kHeroCount = 74;
constexpr uint32_t kPlayerInfo = 0x7fc, kInfoClass = 0x9f, kInfoColour = 0xa0;
constexpr uint32_t kResPath = 0x70, kResKey = 0x8c, kResBuf = 0xa8, kResBufSize = 0xac;
constexpr uint32_t kInjectHeroAt = 0x24fc, kInjectPadAt = 0x186, kLearnIdxAt = 0x98;
constexpr int kCustomColour = 5, kSeMove = 0x2a, kSeConfirm = 0x2b;
constexpr uint32_t kBlockMagic = 0x3143434f;  // "OCC1"
// Our code and strings: a page block of its own between the eboot (ends 0x81d0c000) and the runtime allocator
// (0x82000000), within bl range of every site.
// (Asian eboot: region::image_end().)
uint32_t kCave = 0x81d0c000, kStrings = 0x81d0d000;
constexpr uint32_t kCaveSize = 0x1000, kStringsSize = 0x10000;

// ---- classes (rows and labels as PC; English only) ------------------------------------------------------------------
struct ClassInfo {
    int game_class;
    int colour_names;  // SystemMsg id of the class's first colour name
    int colour_rows;
    const char* rows[6];
    int8_t row_el[6];  // row -> Choice.el / look element
};
const ClassInfo kClasses[] = {
    {0, 0x367, 5, {"Head", "Shoulders", "Torso", "Arms", "Legs"}, {0, 2, 1, 3, 4}},
    {2, 0x376, 5, {"Hair", "Cloak", "Tunic", "Legs", "Skin"}, {0, 1, 2, 4, 5}},
    {4, 0x37b, 6, {"Hat", "Hair", "Top", "Skirt", "Shoes", "Skin"}, {1, 0, 2, 3, 4, 5}},
    {3, 0x371, 6, {"Wings", "Helmet", "Beard", "Cape", "Armour", "Skin"}, {2, 1, 0, 4, 3, 5}},
    {1, 0x36c, 6, {"Feather", "Hair", "Clothes", "Tattoo", "Boots", "Skin"}, {1, 0, 2, 4, 3, 5}},
    {5, 0x380, 6, {"Hair", "Cape", "Robe", "Belt", "Trousers", "Boots"}, {0, 1, 2, 3, 5, 4}},
};
const ClassInfo* class_info(int game_class) {
    for (const auto& c : kClasses)
        if (c.game_class == game_class) return &c;
    return nullptr;
}

struct Choice {
    int8_t el[6] = {0, 0, 0, 0, 0, 0};
    bool helmet_off = false;  // headgear row (Wizard: the bit puts his hood ON)
};
uint32_t pack(const Choice& c) {  // = PC custom_colours::pack (the online block and the save file share it)
    uint32_t v = 0;
    for (int e = 0; e < 5; ++e) v |= uint32_t(c.el[e] & 7) << (3 * e);
    if (c.helmet_off) v |= 0x8000;
    return v | uint32_t(c.el[5] <= 0 ? 0 : c.el[5] + 1) << 16;
}
Choice unpack(uint32_t v) {
    Choice c;
    for (int e = 0; e < 5; ++e) {
        int x = v >> (3 * e) & 7;
        c.el[e] = int8_t(x <= 4 ? x : 0);
    }
    c.helmet_off = (v & 0x8000) != 0;
    const int skin = v >> 16 & 7;
    c.el[5] = int8_t(skin >= 1 && skin <= 5 ? skin - 1 : 0);
    return c;
}
uint32_t check_of(int cls, int32_t uid, uint32_t choice, uint32_t nonce) {  // = PC
    uint32_t h = 2166136261u;
    for (uint32_t v : {kBlockMagic, uint32_t(cls & 0xff), uint32_t(uid), choice, nonce})
        for (int i = 0; i < 4; ++i) h = (h ^ (v >> (8 * i) & 0xff)) * 16777619u;
    return h;
}
uint32_t key_of(const ClassInfo& info, const Choice& c) {
    int8_t plan[customize::kCustomElements] = {};
    for (int r = 0; r < info.colour_rows; ++r) plan[info.row_el[r]] = c.el[info.row_el[r]];
    return customize::plan_key(plan);
}

// ---- state ------------------------------------------------------------------------------------------------------------
Memory* g_mem = nullptr;
bool g_log = false;
std::recursive_mutex g_mu;  // hooks run on several guest threads and may re-enter through game code
uint32_t g_nonce = 0;
uint32_t g_orig_body = 0;   // relay A's tail: the original (cls, colour) -> name
uint32_t g_str_next = kStrings;
std::map<std::string, uint32_t> g_strs;  // interned guest strings (never freed)
struct Look { int cls; uint32_t key; };
std::map<std::string, Look> g_ours;      // lower-case file name of one of our FTX names -> its look

template <class T> T rd(uint32_t a) { return g_mem->read<T>(a); }
template <class T> void wr(uint32_t a, T v) { g_mem->write<T>(a, v); }
bool ok(uint32_t a, uint32_t n) { return a >= 0x10000 && g_mem->valid(a, n); }

uint32_t gstr(const std::string& s) {
    auto it = g_strs.find(s);
    if (it != g_strs.end()) return it->second;
    const uint32_t n = uint32_t(s.size()) + 1;
    if (g_str_next + n > kStrings + kStringsSize) return 0;
    const uint32_t at = g_str_next;
    g_mem->copy_in(at, s.c_str(), n);
    g_str_next += (n + 3) & ~3u;
    g_strs[s] = at;
    return at;
}
std::string lower(std::string s) {
    for (auto& ch : s) ch = char(std::tolower(static_cast<unsigned char>(ch)));
    return s;
}
std::string base_name(const std::string& s) {
    const size_t k = s.find_last_of("/\\:");
    return k == std::string::npos ? s : s.substr(k + 1);
}

// The game's std::string (Dinkumware): data inline at +4 while cap < 0x10, else a pointer there; size +0x14, cap +0x18.
std::string std_string(uint32_t at) {
    if (!ok(at, 0x1c)) return {};
    const uint32_t size = rd<uint32_t>(at + 0x14), cap = rd<uint32_t>(at + 0x18);
    const uint32_t data = cap >= 0x10 ? rd<uint32_t>(at + 4) : at + 4;
    if (size > 0x400 || !ok(data, size)) return {};
    return std::string(reinterpret_cast<const char*>(g_mem->ptr(data)), size);
}
bool set_std_string(uint32_t at, const std::string& s) {  // in place, within the capacity
    if (!ok(at, 0x1c)) return false;
    const uint32_t cap = rd<uint32_t>(at + 0x18);
    if (s.size() > cap) return false;
    const uint32_t data = cap >= 0x10 ? rd<uint32_t>(at + 4) : at + 4;
    if (!ok(data, uint32_t(s.size()) + 1)) return false;
    g_mem->copy_in(data, s.c_str(), uint32_t(s.size()) + 1);
    wr<uint32_t>(at + 0x14, uint32_t(s.size()));
    return true;
}

// ---- save file ----------------------------------------------------------------------------------------------------------
std::map<int32_t, uint32_t> g_saved;  // hero uid -> packed choice
bool g_loaded = false;
std::string sidecar() { return io_host_path("savedata0:/custom_colours.txt", true); }
void load_saved() {
    if (g_loaded) return;
    g_loaded = true;
    FILE* f = std::fopen(sidecar().c_str(), "r");
    if (!f) return;
    char line[128];
    while (std::fgets(line, sizeof line, f)) {
        long uid;
        unsigned v;
        if (line[0] != '#' && std::sscanf(line, "uid %ld %x", &uid, &v) == 2) g_saved[int32_t(uid)] = v;
    }
    std::fclose(f);
    std::fprintf(stderr, "customize: %zu saved choice(s) from %s\n", g_saved.size(), sidecar().c_str());
}
void write_saved() {
    const std::string path = sidecar(), tmp = path + ".tmp";
    FILE* f = std::fopen(tmp.c_str(), "w");
    if (!f) { std::fprintf(stderr, "customize: cannot write %s\n", tmp.c_str()); return; }
    std::fprintf(f, "# OpenCrown Customize (colour 5): one line per character, \"uid <hero uid> <choice>\".\n"
                    "# choice = element 0 | element 1<<3 | element 2<<6 | element 3<<9 | element 4<<12 (colour 0..4 each) | headgear off<<15 | skin<<16 (0 = colour 0, n = colour n-1)\n");
    for (auto& [uid, v] : g_saved) std::fprintf(f, "uid %ld %04x\n", long(uid), unsigned(v));
    std::fclose(f);
    std::remove(path.c_str());
    std::rename(tmp.c_str(), path.c_str());
}
Choice saved_choice(int32_t uid) {
    load_saved();
    auto it = g_saved.find(uid);
    return it == g_saved.end() ? Choice{} : unpack(it->second);
}

// ---- looks: built on a worker, cached; the FTX load hook takes a finished one or builds it there ------------------------
struct Looks {
    std::mutex mu;  // queue + cache
    std::condition_variable cv;
    std::deque<std::pair<int, uint32_t>> queue;
    std::map<std::pair<int, uint32_t>, std::shared_ptr<const std::vector<uint8_t>>> done;
    std::deque<std::pair<int, uint32_t>> order;  // LRU
    std::mutex build_mu;                         // the builder (and the archives it reads)
    std::unique_ptr<customize::LookBuilder> builder;
    std::vector<std::unique_ptr<customize::CpkArchive>> cpks;
    std::string class_why[6];
    bool class_tried[6] = {};
    std::deque<int> class_order;  // LRU of loaded class source data (build_mu)
    bool started = false;
} g_looks;
constexpr size_t kMaxLooks = 6;
// Class source data (bank + five ~1 MiB atlases + masks, 6-9 MiB) is only needed while building; finished looks stay
// in `done`. Two classes stay loaded, an older one reloads in ~20 ms when a new look of it is asked for.
constexpr size_t kMaxClasses = 2;
size_t class_cap() {
    static const size_t cap = [] {
        const char* e = std::getenv("DCP_CLASS_CACHE");  // dev: force evictions
        const int n = e ? std::atoi(e) : 0;
        return n > 0 ? size_t(n) : kMaxClasses;
    }();
    return cap;
}
void touch_class(int cls) {  // build_mu held; cls loaded
    auto& o = g_looks.class_order;
    o.erase(std::remove(o.begin(), o.end(), cls), o.end());
    o.push_back(cls);
    while (o.size() > class_cap()) {
        const int old = o.front();
        o.pop_front();
        g_looks.builder->unload_class(old);
        g_looks.class_tried[old] = false;
        std::fprintf(stderr, "customize: %s class data unloaded (cap %zu)\n", customize::class_name(old), class_cap());
    }
}

std::vector<uint8_t> read_app0(const std::string& name) {  // build_mu held
    for (auto& c : g_looks.cpks)
        if (const auto* e = c->find(name)) {
            try {
                return c->read(*e);
            } catch (const std::exception& ex) {
                std::fprintf(stderr, "customize: %s: %s\n", name.c_str(), ex.what());
                return {};
            }
        }
    return {};
}

void ensure_archives() {  // build_mu held
    if (g_looks.builder) return;
    for (const char* f : {"app0:DRACRO_PATCH_US.CPK", "app0:DRACRO_PATCH_EU.CPK", "app0:DRACRO_PATCH_JP.CPK", "app0:DRACRO_PATCH.CPK", "app0:DRACRO.CPK"}) {
        const std::string p = io_host_path(f, false);
        std::error_code ec;
        if (p.empty() || !std::filesystem::is_regular_file(p, ec)) continue;
        try {
            g_looks.cpks.push_back(std::make_unique<customize::CpkArchive>(p));
        } catch (const std::exception& ex) {
            std::fprintf(stderr, "customize: %s\n", ex.what());
        }
    }
    g_looks.builder = std::make_unique<customize::LookBuilder>(read_app0);
}

// Builds (or finds) a look. build_mu taken here; never called with g_looks.mu held.
std::shared_ptr<const std::vector<uint8_t>> build_look(int cls, uint32_t key) {
    {
        std::lock_guard<std::mutex> lk(g_looks.mu);
        auto it = g_looks.done.find({cls, key});
        if (it != g_looks.done.end()) return it->second;
    }
    std::lock_guard<std::mutex> bl(g_looks.build_mu);
    {
        std::lock_guard<std::mutex> lk(g_looks.mu);
        auto it = g_looks.done.find({cls, key});
        if (it != g_looks.done.end()) return it->second;
    }
    ensure_archives();
    if (cls < 0 || cls > 5) return nullptr;
    if (!g_looks.class_tried[cls]) {
        g_looks.class_tried[cls] = true;
        const auto t0 = std::chrono::steady_clock::now();
        g_looks.class_why[cls] = g_looks.builder->load_class(cls);
        std::fprintf(stderr, "customize: %s class data %s (%.0f ms)%s%s\n", customize::class_name(cls),
                     g_looks.class_why[cls].empty() ? "ready" : "NOT ready",
                     std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(),
                     g_looks.class_why[cls].empty() ? "" : ": ", g_looks.class_why[cls].c_str());
    }
    if (!g_looks.class_why[cls].empty()) return nullptr;
    touch_class(cls);
    int8_t plan[customize::kCustomElements];
    for (int e = 0; e < customize::kCustomElements; ++e) plan[e] = int8_t(key >> (3 * e) & 7);
    customize::BuiltLook look;
    const auto t0 = std::chrono::steady_clock::now();
    const std::string why = g_looks.builder->build(cls, plan, look);
    if (!why.empty()) {
        std::fprintf(stderr, "customize: %s look %05x not built: %s\n", customize::class_name(cls), unsigned(key), why.c_str());
        return nullptr;
    }
    auto p = std::make_shared<const std::vector<uint8_t>>(std::move(look.swizzled));
    std::fprintf(stderr, "customize: %s look %05x built in %.0f ms (%zu pieces)\n", customize::class_name(cls), unsigned(key),
                 std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), look.pieces);
    std::lock_guard<std::mutex> lk(g_looks.mu);
    g_looks.done[{cls, key}] = p;
    g_looks.order.push_back({cls, key});
    while (g_looks.order.size() > kMaxLooks) {
        g_looks.done.erase(g_looks.order.front());
        g_looks.order.pop_front();
    }
    return p;
}

void look_worker() {
    for (;;) {
        std::pair<int, uint32_t> job;
        {
            std::unique_lock<std::mutex> lk(g_looks.mu);
            g_looks.cv.wait(lk, [] { return !g_looks.queue.empty(); });
            job = g_looks.queue.front();
            g_looks.queue.pop_front();
        }
        build_look(job.first, job.second);
    }
}

// Queues a look for the worker (key 0 = colour 00 only when `zero`: the menu preview going back to it).
std::shared_ptr<const std::vector<uint8_t>> prepare(int cls, uint32_t key, bool zero = false) {
    if (!key && !zero) return nullptr;
    std::lock_guard<std::mutex> lk(g_looks.mu);
    if (auto it = g_looks.done.find({cls, key}); it != g_looks.done.end()) return it->second;
    for (auto& q : g_looks.queue)
        if (q == std::make_pair(cls, key)) return nullptr;
    g_looks.queue.push_back({cls, key});
    if (!g_looks.started) {
        g_looks.started = true;
        std::thread(look_worker).detach();
    }
    g_looks.cv.notify_one();
    return nullptr;
}

// ---- names ------------------------------------------------------------------------------------------------------------
std::string orig_name(Cpu& cpu, int cls, int colour) {
    const uint32_t p = cpu.call(g_orig_body | 1, {uint32_t(cls), uint32_t(colour)});
    return p ? g_mem->cstr(p, 128) : std::string();
}
// Guest name of a look: the class's colour-00 name with "05_<key>" for "00"; key 0 = the colour-00 name itself.
uint32_t look_name(Cpu& cpu, int cls, uint32_t key) {
    const std::string base = orig_name(cpu, cls, 0);
    if (!key || base.size() < 6) return base.empty() ? 0 : gstr(base);
    const size_t dot = base.rfind('.');
    if (dot == std::string::npos || dot < 2 || base.compare(dot - 2, 2, "00")) return gstr(base);
    char mid[16];
    std::snprintf(mid, sizeof mid, "05_%05X", unsigned(key));
    const std::string name = base.substr(0, dot - 2) + mid + base.substr(dot);
    g_ours[lower(base_name(name))] = {cls, key};
    prepare(cls, key);
    return gstr(name);
}
// The Edit menu's preview: one resource per class, "<stem>05<ext>", whose texture is rewritten in place for every look
// (the renderer's full content check picks that up); a keyed name per look would need the preview to reload.
constexpr uint32_t kPreviewKey = 0xffffffffu;
uint32_t preview_name(Cpu& cpu, int cls) {
    const std::string base = orig_name(cpu, cls, 0);
    const size_t dot = base.rfind('.');
    if (dot == std::string::npos || dot < 2 || base.compare(dot - 2, 2, "00")) return base.empty() ? 0 : gstr(base);
    const std::string name = base.substr(0, dot - 2) + "05" + base.substr(dot);
    g_ours[lower(base_name(name))] = {cls, kPreviewKey};
    return gstr(name);
}
struct Preview { uint32_t res = 0, applied = 0, tex_off = 0, size = 0; std::string key; };
std::map<int, Preview> g_preview;  // class -> its preview resource and the look now in its texture
const Look* our_look(const std::string& key) {
    auto it = g_ours.find(lower(base_name(key)));
    return it == g_ours.end() ? nullptr : &it->second;
}

// ---- menu state ---------------------------------------------------------------------------------------------------------
struct Menu {
    uint32_t list = 0;
    std::chrono::steady_clock::time_point last{};
    bool open = false, custom = false;
    int32_t uid = -1;
    Choice work;
} g_menu;
uint32_t g_ctx = 0;  // list+0x20, seen in the menu

const ClassInfo* custom_class(uint32_t hero) {
    if (!ok(hero, kHeroSize)) return nullptr;
    return rd<uint8_t>(hero + kHeroColour) == kCustomColour ? class_info(rd<int8_t>(hero + kHeroClass)) : nullptr;
}

uint32_t save_file(Cpu& cpu) {
    if (!ok(g_ctx + kCtxSys, 4)) return 0;
    const uint32_t sys = rd<uint32_t>(g_ctx + kCtxSys);
    if (!ok(sys, 0x20eb16)) return 0;
    const uint32_t file = cpu.call(kSaveFile | 1, {sys});
    return ok(file + kFileHeroes, uint32_t(kHeroCount) * kHeroSize) && ok(file + kFilePlayerUid, 4) ? file : 0;
}
uint32_t player_hero(Cpu& cpu) {
    const uint32_t file = save_file(cpu);
    if (!file) return 0;
    const int32_t uid = rd<int32_t>(file + kFilePlayerUid);
    if (uid == -1) return 0;
    for (int i = 0; i < kHeroCount; ++i) {
        const uint32_t h = file + kFileHeroes + uint32_t(i) * kHeroSize;
        if (rd<int32_t>(h + kHeroUid) == uid && rd<int8_t>(h + kHeroClass) != -1) return h;
    }
    return 0;
}

// ---- hooks: texture identity ----------------------------------------------------------------------------------------------
// Relay A: r0 cls, r1 colour, r2 = the caller's return, r3 = its sb (the HeroPreview when r2 = kPreviewRet). r0 = our
// name, 0 = the original function.
void hook_body_name(Cpu& cpu) {
    const int cls = int(cpu.reg(0)), colour = int(cpu.reg(1));
    const uint32_t ret = cpu.reg(2) & ~1u, sb = cpu.reg(3);
    cpu.set_reg(0, 0);
    if (colour != kCustomColour) return;
    const ClassInfo* info = class_info(cls);
    if (!info) return;
    std::lock_guard<std::recursive_mutex> lk(g_mu);
    Choice c;
    const uint32_t hero = ret == kPreviewRet && ok(sb + kPreviewHero, 4) ? rd<uint32_t>(sb + kPreviewHero) : 0;
    if (g_menu.open) c = g_menu.work;
    else if (hero && ok(hero, kHeroSize)) c = saved_choice(rd<int32_t>(hero + kHeroUid));
    else if (uint32_t h = player_hero(cpu)) c = saved_choice(rd<int32_t>(h + kHeroUid));
    const uint32_t key = key_of(*info, c);
    const uint32_t name = g_menu.open && ret == kPreviewRet ? (prepare(cls, key), preview_name(cpu, cls)) : look_name(cpu, cls, key);
    if (g_log) std::fprintf(stderr, "customize: body name class %d colour 5 (from %08x) -> %s\n", cls, ret, g_mem->cstr(name).c_str());
    cpu.set_reg(0, name);
}

std::map<std::string, int> g_alias;  // lower-case basename of a headgear alias bank -> class
std::string plain_bank(const std::string& s);
void sync_headgear_preview(Cpu& cpu, uint32_t list);
void unhide_previews();
const char* headgear_label(int cls);
bool headgear_adds(int cls) { return cls == 5; }  // the Wizard's bit puts his hood on

// Our resources' own paths, put back once loaded: sprites request their textures again by path (0x813d3366).
std::map<uint32_t, std::string> g_paths;
void restore_path(uint32_t res) {
    auto it = g_paths.find(res);
    if (it == g_paths.end()) return;
    if (!set_std_string(res + kResPath, it->second)) std::fprintf(stderr, "customize: resource %08x path NOT restored\n", res);
    g_paths.erase(it);
}

// SetPath call: our resource reads the class's colour-00 file.
void hook_set_path(Cpu& cpu) {
    const uint32_t res = cpu.reg(0), name = cpu.reg(1);
    cpu.call(kSetPath | 1, {res, name});
    std::lock_guard<std::recursive_mutex> lk(g_mu);
    const std::string key = std_string(res + kResKey);
    if (!key.empty() && g_alias.count(lower(base_name(key)))) {  // headgear alias bank: the plain bank file
        const std::string path = std_string(res + kResPath), plain = plain_bank(path);
        if (plain.empty()) return;
        g_paths[res] = path;
        const bool done = set_std_string(res + kResPath, plain);
        if (g_log || !done) std::fprintf(stderr, "customize: resource %08x \"%s\" reads %s%s\n", res, key.c_str(), plain.c_str(), done ? "" : " (path NOT rewritten)");
        return;
    }
    const Look* lk2 = key.empty() ? nullptr : our_look(key);
    if (!lk2) return;
    const std::string base = orig_name(cpu, lk2->cls, 0);
    g_paths[res] = std_string(res + kResPath);
    const bool done = !base.empty() && set_std_string(res + kResPath, base);
    std::fprintf(stderr, "customize: resource %08x \"%s\" reads %s%s\n", res, key.c_str(), base.c_str(), done ? "" : " (path NOT rewritten)");
}

// FtxRes_OnLoaded, before the GXT data goes to the GPU allocation: our resource's sprite child 0 = the look.
void hook_ftx_loaded(Cpu& cpu) {
    const uint32_t res = cpu.reg(0);
    cpu.call(kFtxClear | 1, {res});
    const std::string key = std_string(res + kResKey);
    Look look{};
    {
        std::lock_guard<std::recursive_mutex> lk(g_mu);
        const Look* l = key.empty() ? nullptr : our_look(key);
        if (!l) return;
        look = *l;
        restore_path(res);
    }
    const uint32_t buf = rd<uint32_t>(res + kResBuf), size = rd<uint32_t>(res + kResBufSize);
    if (!ok(buf, size) || size < 0x100) return;
    std::vector<customize::GxtTexture> tex;
    const std::string why = customize::gxt_textures(g_mem->ptr(buf), size, tex);
    const auto t0 = std::chrono::steady_clock::now();
    const bool preview = look.key == kPreviewKey;
    if (preview) {  // the menu's work look now; sync_preview keeps it current
        std::lock_guard<std::recursive_mutex> lk(g_mu);
        const ClassInfo* info = class_info(look.cls);
        look.key = info ? key_of(*info, g_menu.work) : 0;
    }
    auto data = why.empty() ? build_look(look.cls, look.key) : nullptr;
    if (!data || tex[0].data_size != data->size()) {
        std::fprintf(stderr, "customize: %s: look not applied (%s)\n", key.c_str(), !why.empty() ? why.c_str() : !data ? "not built" : "size differs");
        return;
    }
    g_mem->copy_in(buf + tex[0].data_off, data->data(), uint32_t(data->size()));
    if (preview) {
        // OnLoaded copies gxt+[gxt+0xc] .. +[gxt+0x10] to [entry 0 + 8]: texture 0 sits at its offset past that start.
        const uint8_t* b = g_mem->ptr(buf);
        uint32_t g = 0;
        while (g + 0x20 <= size && std::memcmp(b + g, "GXT", 4)) g += 4;
        const uint32_t start = g + rd<uint32_t>(buf + g + 0xc);
        std::lock_guard<std::recursive_mutex> lk(g_mu);
        Preview& pv = g_preview[look.cls];
        pv.res = res, pv.applied = look.key, pv.key = key, pv.size = uint32_t(data->size());
        pv.tex_off = tex[0].data_off >= start ? tex[0].data_off - start : 0xffffffffu;
    }
    std::fprintf(stderr, "customize: %s: look %05x applied (%.0f ms)\n", key.c_str(), unsigned(look.key),
                 std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
}

// ---- hooks: menu ----------------------------------------------------------------------------------------------------------
void set_str(Cpu& cpu, uint32_t text, uint32_t s) {
    cpu.call(kSetMsgId | 1, {text, 0xffffffffu});
    cpu.call(kSetString | 1, {text, s});
    cpu.call(kTextRefresh | 1, {text});
}
void set_str(Cpu& cpu, uint32_t text, const char* s) { set_str(cpu, text, gstr(s)); }
void set_id(Cpu& cpu, uint32_t text, int id) {
    cpu.call(kSetMsgId | 1, {text, uint32_t(id)});
    cpu.call(kTextRefresh | 1, {text});
}
uint32_t row(Cpu& cpu, uint32_t list, int i) { return cpu.call(kGetItem | 1, {list, uint32_t(i)}); }
void se(Cpu& cpu, uint32_t list, int id) { cpu.call(rd<uint32_t>(rd<uint32_t>(list) + 0x58), {list, uint32_t(id)}); }
void set_row_count(Cpu& cpu, uint32_t list, int n) { cpu.call(rd<uint32_t>(rd<uint32_t>(list) + 0x70), {list, uint32_t(n)}); }

// The menu preview's texture follows the work look: written in place into the GPU copy once the worker has built it.
void sync_preview() {
    if (!g_menu.open) return;
    const ClassInfo* info = custom_class(g_menu.list + kListHero);
    if (!info) return;
    auto it = g_preview.find(info->game_class);
    if (it == g_preview.end() || !it->second.res) return;
    Preview& pv = it->second;
    const uint32_t key = key_of(*info, g_menu.work);
    if (key == pv.applied) return;
    const uint32_t res = pv.res;
    if (!ok(res, 0xd8) || rd<int32_t>(res + 0x64) <= 0 || std_string(res + kResKey) != pv.key) { pv.res = 0; return; }
    auto data = prepare(info->game_class, key, true);
    if (!data) return;  // the worker is on it
    const uint32_t vec = rd<uint32_t>(res + 0xd0), vend = rd<uint32_t>(res + 0xd4);
    if (!ok(vec, 0x58) || vend < vec + 0x58 || pv.tex_off == 0xffffffffu || data->size() != pv.size) { pv.res = 0; return; }
    const uint32_t dst = rd<uint32_t>(vec + 8) + pv.tex_off;
    if (!ok(dst, pv.size)) { pv.res = 0; return; }
    g_mem->copy_in(dst, data->data(), pv.size);
    pv.applied = key;
    if (g_log) std::fprintf(stderr, "customize: preview look %05x written to %08x\n", unsigned(key), dst);
}

void hook_value_text(Cpu& cpu) {  // the Color row's value: r0 text, r1 id, r4 colour
    if ((cpu.reg(4) & 0xff) == uint32_t(kCustomColour)) {
        std::lock_guard<std::recursive_mutex> lk(g_mu);
        cpu.call(kSetMsgId | 1, {cpu.reg(0), 0xffffffffu});
        cpu.call(kSetString | 1, {cpu.reg(0), gstr("Customize")});
        return;
    }
    cpu.call(kSetMsgId | 1, {cpu.reg(0), cpu.reg(1)});
}

// Page rows: the headgear toggle (classes that have one), the colour rows, Back.
int first_row(const ClassInfo& info) { return headgear_label(info.game_class) ? 1 : 0; }
void text_value(Cpu& cpu, uint32_t list, int r) {
    const uint32_t it = row(cpu, list, r);
    const ClassInfo* info = custom_class(list + kListHero);
    if (!it || !info) return;
    const int first = first_row(*info);
    if (r < first) { set_str(cpu, it + kRowValue, g_menu.work.helmet_off != headgear_adds(info->game_class) ? "Off" : "On"); return; }
    if (r - first >= info->colour_rows) return;
    set_id(cpu, it + kRowValue, info->colour_names + g_menu.work.el[info->row_el[r - first]]);
}

void enter_page(Cpu& cpu, uint32_t list) {
    const ClassInfo* info = custom_class(list + kListHero);
    if (!info) return;
    g_menu.custom = true;
    const int first = first_row(*info), back = first + info->colour_rows;
    for (int r = 0; r < 8; ++r) {
        const uint32_t it = row(cpu, list, r);
        if (!it) continue;
        if (r >= 3 && r <= 6) set_str(cpu, it + kRowMessage, "");
        set_str(cpu, it + kRowLabel, r < first ? headgear_label(info->game_class) : r < back ? info->rows[r - first] : "");
        if (r >= back) set_str(cpu, it + kRowValue, r == back ? "Back" : "");
        if (r < back) set_str(cpu, it + kRowArrows, kArrowsLit);
        else set_str(cpu, it + kRowArrows, "");
        if (r < back) text_value(cpu, list, r);
    }
    set_row_count(cpu, list, back + 1);
    wr<int32_t>(list + kListCursor, 0);
    std::fprintf(stderr, "customize: page opened (hero uid %d)\n", g_menu.uid);
}

void leave_page(Cpu& cpu, uint32_t list) {
    g_menu.custom = false;
    cpu.call(kSetHero | 1, {list, list + kListHero});  // the game's own texts for every row
    for (int r : {0, 3, 4, 5, 6, 7})
        if (uint32_t it = row(cpu, list, r)) {
            if (r >= 3 && r <= 6) set_str(cpu, it + kRowValue, "");
            set_str(cpu, it + kRowArrows, "");
        }
    wr<int32_t>(list + kListCursor, 1);
    std::fprintf(stderr, "customize: page closed\n");
}

// One page step: d = -1 / +1 on row `cur`, or confirm. Returns whether the choice changed.
bool page_input(Cpu& cpu, uint32_t list, int cur, int d, bool confirm) {
    const ClassInfo* info = custom_class(list + kListHero);
    if (!info) return false;
    const int first = first_row(*info), back = first + info->colour_rows;
    if (cur >= 0 && cur < first && (d || confirm)) {
        g_menu.work.helmet_off = !g_menu.work.helmet_off;
        text_value(cpu, list, cur);
        se(cpu, list, kSeMove);
        return true;
    }
    if (cur >= first && cur < back && (d || confirm)) {
        int8_t& v = g_menu.work.el[info->row_el[cur - first]];
        v = int8_t((v + (d ? d : 1) + 5) % 5);
        text_value(cpu, list, cur);
        se(cpu, list, kSeMove);
        return true;
    }
    if (confirm && cur == back) {
        se(cpu, list, kSeConfirm);
        leave_page(cpu, list);
    }
    return false;
}

void hook_row_input(Cpu& cpu) {  // r0 list, r1 left, r2 right, r3 confirm
    const uint32_t list = cpu.reg(0), left = cpu.reg(1) & 0xff, right = cpu.reg(2) & 0xff, confirm = cpu.reg(3) & 0xff;
    std::lock_guard<std::recursive_mutex> lk(g_mu);
    const auto now = std::chrono::steady_clock::now();
    if (!g_menu.open || list != g_menu.list) {
        cpu.set_reg(0, cpu.call(kRowInput | 1, {list, left, right, confirm}));
        return;
    }
    if (g_menu.custom && now - g_menu.last > std::chrono::milliseconds(150)) leave_page(cpu, list);  // another state ran
    g_menu.last = now;
    int32_t r = -1;
    bool changed = false;
    if (!g_menu.custom) {
        r = int32_t(cpu.call(kRowInput | 1, {list, left, right, confirm}));
        // Confirm (button or touch) on the Color row with Customize opens the page.
        if (rd<int32_t>(list + kListCursor) == 1 && custom_class(list + kListHero) && confirm) {
            se(cpu, list, kSeConfirm);
            enter_page(cpu, list);
            r = -1;
        }
    } else {
        const int cur = rd<int32_t>(list + kListCursor);
        const int d = right ? 1 : left ? -1 : 0;
        changed = page_input(cpu, list, cur, d, confirm != 0);
        // Touch: the hit flags of the game's layout (+1/+2 row 1 left/right, +3/+4 row 2, +0 and +5..+9 = rows 0, 3..7).
        if (ok(list + kListTouch, 11)) {
            uint8_t t[11];
            std::memcpy(t, g_mem->ptr(list + kListTouch), 11);
            std::memset(g_mem->ptr(list + kListTouch), 0, 11);
            if (g_menu.custom) {
                if (t[1] || t[2]) changed |= page_input(cpu, list, 1, t[2] ? 1 : -1, false);
                if (t[3] || t[4]) changed |= page_input(cpu, list, 2, t[4] ? 1 : -1, false);
                if (t[0]) changed |= page_input(cpu, list, 0, 0, true);
                for (int k = 5; k <= 9 && g_menu.custom; ++k)
                    if (t[k]) changed |= page_input(cpu, list, k - 2, 0, true);
            }
        }
    }
    if (changed) {
        const ClassInfo* info = custom_class(list + kListHero);
        if (info) prepare(info->game_class, key_of(*info, g_menu.work), true);
    }
    cpu.set_reg(0, uint32_t(r));
}

void hook_list_update(Cpu& cpu) {  // r0 list; -2 = cancel
    const uint32_t list = cpu.reg(0);
    int32_t r = int32_t(cpu.call(kListUpdate | 1, {list}));
    {
        std::lock_guard<std::recursive_mutex> lk(g_mu);
        if (g_menu.list == list) sync_preview(), sync_headgear_preview(cpu, list);
    }
    if (r == -2) {
        std::lock_guard<std::recursive_mutex> lk(g_mu);
        if (g_menu.custom && g_menu.list == list) {
            leave_page(cpu, list);
            r = -1;
        }
    }
    cpu.set_reg(0, uint32_t(r));
}

void hook_open(Cpu& cpu) {  // SetHero at the screen's first frame: r0 list, r1 hero
    const uint32_t list = cpu.reg(0), hero = cpu.reg(1);
    cpu.call(kSetHero | 1, {list, hero});
    std::lock_guard<std::recursive_mutex> lk(g_mu);
    if (g_menu.open && g_menu.custom && g_menu.list != list) leave_page(cpu, g_menu.list);
    g_menu = Menu{};
    g_menu.list = list;
    g_menu.open = true;
    g_menu.last = std::chrono::steady_clock::now();
    g_menu.uid = rd<int32_t>(list + kListHero + kHeroUid);
    g_menu.work = g_menu.uid != -1 ? saved_choice(g_menu.uid) : Choice{};
    g_ctx = rd<uint32_t>(list + kListCtx);
    for (auto& [c, pv] : g_preview) pv.applied = 0xfffffffeu;  // unknown: rewrite once
    if (const ClassInfo* info = custom_class(list + kListHero)) prepare(info->game_class, key_of(*info, g_menu.work));
    if (g_log) std::fprintf(stderr, "customize: screen opened, hero uid %d\n", g_menu.uid);
}

void hook_states(Cpu& cpu) {  // r0 menu, r1 arg; 1 = commit, 0 = discard
    const uint32_t menu = cpu.reg(0);
    const int32_t r = int32_t(cpu.call(kStates | 1, {menu, cpu.reg(1)}));
    if (r == 0 || r == 1) {
        std::lock_guard<std::recursive_mutex> lk(g_mu);
        if (g_menu.list == menu + kMenuList && g_menu.open) {
            g_menu.open = g_menu.custom = false;
            unhide_previews();
            if (g_log) std::fprintf(stderr, "customize: screen closed (%s)\n", r ? "commit" : "discard");
        }
    }
    cpu.set_reg(0, uint32_t(r));
}

void hook_commit(Cpu& cpu) {  // r0 list, r1 slot
    const uint32_t list = cpu.reg(0), slot = cpu.reg(1);
    cpu.call(kCommit | 1, {list, slot});
    std::lock_guard<std::recursive_mutex> lk(g_mu);
    if (list != g_menu.list) return;
    const uint32_t hero = list + kListHero;
    int32_t uid = rd<int32_t>(hero + kHeroUid);
    if (uid == -1 || uid == 0) {  // a new hero: commit wrote it to heroes[slot]
        const uint32_t file = save_file(cpu);
        if (file && slot < uint32_t(kHeroCount)) uid = rd<int32_t>(file + kFileHeroes + slot * kHeroSize + kHeroUid);
    }
    if (uid == -1) return;
    load_saved();
    const ClassInfo* info = custom_class(hero);
    if (!info && !g_saved.count(uid)) return;
    g_saved[uid] = pack(g_menu.work);
    write_saved();
    if (info) prepare(info->game_class, key_of(*info, g_menu.work));
    std::fprintf(stderr, "customize: hero uid %d saved: %05x (colour %u)\n", uid, unsigned(pack(g_menu.work)), rd<uint8_t>(hero + kHeroColour));
}

// ---- hooks: per player / online --------------------------------------------------------------------------------------------
struct Carried {
    bool valid = false, mine = false;
    int cls = -1, colour = -1;
    int32_t uid = -1;
    uint32_t choice = 0;
};
Carried read_block(uint32_t rec) {
    Carried c;
    if (!ok(rec, kHeroSize)) return c;
    c.cls = rd<int8_t>(rec + kHeroClass), c.colour = rd<uint8_t>(rec + kHeroColour), c.uid = rd<int32_t>(rec + kHeroUid);
    uint32_t w[4];
    std::memcpy(w, g_mem->ptr(rec + kHeroPad), 16);
    if (w[0] != kBlockMagic || w[3] != check_of(c.cls, c.uid, w[1], w[2])) return c;
    c.valid = true, c.choice = w[1], c.mine = w[2] == g_nonce;
    if (c.mine) {  // our own hero: the current saved choice
        load_saved();
        auto it = g_saved.find(c.uid);
        if (it != g_saved.end()) c.choice = it->second;
    }
    return c;
}

CustomizeExtras g_extras;
bool g_installed = false;

void inject(uint32_t hero, uint32_t pad) {
    const ClassInfo* info = custom_class(hero);
    if (!info) return;
    const int cls = rd<int8_t>(hero + kHeroClass);
    const int32_t uid = rd<int32_t>(hero + kHeroUid);
    load_saved();
    auto it = g_saved.find(uid);
    if (it == g_saved.end()) return;
    const uint32_t w[4] = {kBlockMagic, it->second, g_nonce, check_of(cls, uid, it->second, g_nonce)};
    g_mem->copy_in(pad, w, 16);
    prepare(cls, key_of(*info, unpack(it->second)));
    std::fprintf(stderr, "customize: create-player request for hero uid %d (class %d, colour 5) carries choice %05x\n", uid, cls,
                 unsigned(it->second));
}

// Inject relay (after the request's last padding byte store): sp + 20 = the builder's sp.
void hook_inject(Cpu& cpu) {
    const uint32_t sp = cpu.reg(13) + 20;
    const uint32_t hero = rd<uint32_t>(sp + kInjectHeroAt), pad = sp + kInjectPadAt;
    if (!ok(hero, kHeroSize) || !ok(pad, 16)) return;
    {
        std::lock_guard<std::recursive_mutex> lk(g_mu);
        inject(hero, pad);
    }
    if (g_extras.inject) g_extras.inject(cpu, hero, pad);
}

// Learn relay (after PlayerSlot_Assign): r4 = slot (0 for an index > 3), [sp + 20 + 0x98] = index.
void learn(uint32_t slot, int32_t idx);
void hook_learn(Cpu& cpu) {
    const uint32_t slot = cpu.reg(4);
    const int32_t idx = rd<int32_t>(cpu.reg(13) + 20 + kLearnIdxAt);
    if (!slot) return;
    {
        std::lock_guard<std::recursive_mutex> lk(g_mu);
        learn(slot, idx);
    }
    if (g_extras.learn) g_extras.learn(cpu, slot, idx);
}
void learn(uint32_t slot, int32_t idx) {
    const Carried c = read_block(slot);
    if (g_log || c.valid)
        std::fprintf(stderr, "customize: slot %d = hero uid %d class %d colour %d: %s%s %05x\n", idx, c.uid, c.cls, c.colour,
                     c.valid ? "custom look" : "no look block", c.mine ? " (this machine's hero)" : "", unsigned(c.choice));
    if (const ClassInfo* info = class_info(c.cls); c.valid && info && c.colour == kCustomColour) prepare(c.cls, key_of(*info, unpack(c.choice)));
}

// Player::BodyFtxName (vt+0x560), r0 = player: colour 5 with a valid block = that look's name, else colour 00.
// ---- headgear ---------------------------------------------------------------------------------------------------------------
// Elf hood, Sorceress hat, Dwarf wings, Amazon feather: those parts get flag bit 1 (the draw skips them; PC Pro +5 bit 1).
// Players with the headgear off get the alias bank "<class>00_HG.MBS" (Player::MbsName slots), read from the plain file
// (SetPath) and hidden once loaded (MBS done point). The Edit menu preview draws the class's _select bank: hidden in place
// while the menu shows the choice, put back when the screen closes. Sound tables are looked up under the plain name.
// Fighter helmet / Wizard hood: the bank is rebuilt (customize/vita_helmet_off), see rebuilt_bank below.
const std::vector<uint16_t>* headgear_ids(int cls) {
    static const std::vector<uint16_t> elf = {1500, 1501, 1504, 1538, 1539, 1540, 1541, 1543, 1551, 1552, 1553, 1562, 1563, 1564, 1568,
                                              1571, 1578, 1580, 1581, 1590, 1591, 1595, 1597, 1598, 1614, 1616, 1617, 1626, 1627, 1630,
                                              1631, 1632, 1633, 1635, 1636, 1637, 1643, 1644, 1673, 1674, 1680, 1681, 1683, 1684, 1710,
                                              1711, 1713, 1714, 1715, 1722, 1723, 1724, 1726, 1730, 1731, 1733, 1734, 1735};
    // 78, 79 = back-jump / run-attack trail pictures with the hat painted in
    static const std::vector<uint16_t> sorceress = {66, 70, 71, 72, 73, 74, 75, 76, 77, 78, 79, 80, 81, 82, 83, 84, 85, 86, 87,
                                                    88, 89, 90, 91, 92, 93, 94, 95, 96, 97, 98, 99, 1610, 1611, 1612, 1613, 1614, 1615, 1616};
    static const std::vector<uint16_t> dwarf = {1, 3, 10, 13, 14, 17, 24, 37, 41, 44, 51, 53, 71, 73};
    static const std::vector<uint16_t> amazon = {360, 361, 362, 363, 365, 366, 367, 368, 370, 371, 372, 373};
    switch (cls) {
        case 2: return &elf;
        case 4: return &sorceress;
        case 3: return &dwarf;
        case 1: return &amazon;
        default: return nullptr;
    }
}
const char* headgear_label(int cls) {
    switch (cls) {
        case 2: return "Show hood";
        case 4: return "Show hat";
        case 3: return "Show wings";
        case 1: return "Show feather";
        case 0: return "Show helmet";
        case 5: return "Show hood";
        default: return nullptr;
    }
}
constexpr const char* kAliasTag = "_HG";
constexpr uint32_t kPartHidden = 2;

// Part indices of the class bank (select = the Edit preview's bank) that carry headgear. Empty = not known.
const std::vector<uint32_t>& headgear_parts(int cls, bool select) {
    static std::map<std::pair<int, bool>, std::vector<uint32_t>> cache;
    static std::mutex mu;
    std::lock_guard<std::mutex> lk(mu);
    auto it = cache.find({cls, select});
    if (it != cache.end()) return it->second;
    std::vector<uint32_t>& out = cache[{cls, select}];
    const auto* ids = headgear_ids(cls);
    if (!ids || cls < 0 || cls > 5) return out;
    std::vector<uint8_t> file;
    {
        std::lock_guard<std::mutex> bl(g_looks.build_mu);
        ensure_archives();
        file = read_app0(std::string("player/") + customize::class_name(cls) + (select ? "00_select.mbs" : "00.mbs"));
    }
    customize::VitaMbs m;
    std::vector<uint16_t> pid;
    std::string why = file.empty() ? "bank not found" : customize::vita_mbs_open(m, file.data(), file.size());
    if (why.empty()) why = customize::vita_mbs_piece_ids(m, pid);
    if (!why.empty()) {
        std::fprintf(stderr, "customize: %s headgear (%s bank) unknown: %s\n", customize::class_name(cls), select ? "select" : "main", why.c_str());
        return out;
    }
    const std::set<uint16_t> want(ids->begin(), ids->end());
    for (uint32_t i = 0; i < m.parts && i < pid.size(); ++i)
        if (want.count(pid[i])) out.push_back(i);
    std::fprintf(stderr, "customize: %s headgear: %zu of %u parts (%s bank)\n", customize::class_name(cls), out.size(), m.parts, select ? "select" : "main");
    return out;
}

// Sets / clears the hidden bit of the class's headgear parts in a loaded (relocated) bank. False when it is not that bank.
bool set_headgear_hidden(uint32_t res, int cls, bool select, bool hidden) {
    const uint32_t hdr = ok(res + 0xcc, 4) ? rd<uint32_t>(res + 0xcc) : 0;
    if (!ok(hdr, 0xe4) || std::memcmp(g_mem->ptr(hdr), "FMBS", 4) || rd<uint16_t>(hdr + 0x14) != 0x6e) return false;
    const std::vector<uint32_t>& parts = headgear_parts(cls, select);
    if (parts.empty()) return false;
    const uint32_t n = rd<uint32_t>(hdr + 0x50), off = rd<uint32_t>(hdr + 0x80 + 4 * customize::VitaMbs::kSecPart);
    const uint32_t tab = (rd<uint8_t>(hdr + 0x17) & 4) ? off : hdr + off;
    if (n <= parts.back() || !ok(tab, n * uint32_t(customize::VitaMbs::kPartStride))) return false;
    for (uint32_t i : parts) {
        const uint32_t a = tab + i * uint32_t(customize::VitaMbs::kPartStride);
        const uint8_t f = rd<uint8_t>(a);
        wr<uint8_t>(a, uint8_t(hidden ? f | kPartHidden : f & ~kPartHidden));
    }
    return true;
}

// "PLAYER/SORCERESS00_HG.MBS" -> "PLAYER/SORCERESS00.MBS"; "" when not an alias.
std::string plain_bank(const std::string& s) {
    const size_t dot = s.rfind('.'), t = dot == std::string::npos ? std::string::npos : dot - 3;
    if (dot == std::string::npos || dot < 3 || lower(s.substr(t, 3)) != "_hg" || lower(s.substr(dot)) != ".mbs") return "";
    return s.substr(0, t) + s.substr(dot);
}

// Player::MbsName (8 player vtables): the alias for a colour-5 player with the headgear off.
void hook_bank_name(Cpu& cpu) {
    const uint32_t player = cpu.reg(0);
    const uint32_t base = cpu.call(kMbsNameFn, {player});
    cpu.set_reg(0, base);
    const uint32_t info_p = ok(player + kPlayerInfo, 4) ? rd<uint32_t>(player + kPlayerInfo) : 0;
    if (!base || !ok(info_p + kInfoColour, 1)) return;
    const int cls = rd<int8_t>(info_p + kInfoClass);
    if (rd<uint8_t>(info_p + kInfoColour) != kCustomColour || !headgear_label(cls)) return;
    std::lock_guard<std::recursive_mutex> lk(g_mu);
    const uint32_t slot = cpu.call(kInfoSlot | 1, {info_p});
    if (!ok(slot, kHeroSize)) return;
    const Carried c = read_block(slot);
    if (!c.valid || c.colour != kCustomColour || c.cls != cls || !unpack(c.choice).helmet_off) return;
    const std::string s = g_mem->cstr(base);
    const size_t dot = s.rfind('.');
    if (dot == std::string::npos) return;
    const std::string alias = s.substr(0, dot) + kAliasTag + s.substr(dot);
    g_alias[lower(base_name(alias))] = cls;
    const uint32_t name = gstr(alias);
    if (!name) return;
    static std::map<uint32_t, uint32_t> last;
    if (last[player] != name) last[player] = name, std::fprintf(stderr, "customize: player %08x bank %s\n", player, alias.c_str());
    cpu.set_reg(0, name);
}

// MBS done point (0x813ce5fa, replaces `ldr.w r0,[r5,#0xd0]`): r5 = res. An alias bank: path back, headgear hidden.
// Fighter helmet / Wizard hood: a rebuilt copy of the class bank (customize/vita_helmet_off: the Fighter's helmet parts
// drawn as his bare head, the Wizard's hood put on), relocated in guest memory by the game's own Fmbs_RelocateAndSwap.
// One per (class, select bank), never freed; resources point their header (res+0xcc) at it, the game keeps its buffer.
bool headgear_rebuild(int cls) { return cls == 0 || cls == 5; }
std::map<std::pair<int, bool>, uint32_t> g_rebuilt;
uint32_t rebuilt_bank(Cpu& cpu, int cls, bool select) {
    auto it = g_rebuilt.find({cls, select});
    if (it != g_rebuilt.end()) return it->second;
    uint32_t& slot = g_rebuilt[{cls, select}];
    const std::string main = std::string("player/") + customize::class_name(cls) + "00.mbs";
    std::vector<uint8_t> file, ref;
    {
        std::lock_guard<std::mutex> bl(g_looks.build_mu);
        ensure_archives();
        file = read_app0(select ? std::string("player/") + customize::class_name(cls) + "00_select.mbs" : main);
        if (select) ref = read_app0(main);
    }
    std::string why = file.empty() ? "bank not found" : "";
    std::vector<uint8_t> out;
    if (why.empty())
        out = cls == 0 ? customize::vita_helmet_off(file.data(), file.size(), &why, ref.data(), ref.size())
                       : customize::vita_wizard_hood(file.data(), file.size(), &why, ref.data(), ref.size());
    const uint32_t at = out.empty() ? 0 : g_mem->alloc(uint32_t(out.size()), "headgear bank");
    if (at && g_mem->copy_in(at, out.data(), uint32_t(out.size()))) {
        cpu.call(kRelocFn | 1, {at});
        if (rd<uint8_t>(at + 0x17) & 4) slot = at;
        else why = "relocation did not run";
    } else if (why.empty()) {
        why = "no guest memory";
    }
    std::fprintf(stderr, "customize: %s %s bank rebuilt: %s (%zu bytes at %08x)\n", customize::class_name(cls), select ? "select" : "main",
                 slot ? "ok" : why.c_str(), out.size(), slot);
    return slot;
}

void mbs_done(Cpu& cpu, uint32_t res, bool* other);
void hook_mbs_done(Cpu& cpu) {
    const uint32_t res = cpu.reg(5);
    cpu.set_reg(0, rd<uint32_t>(res + 0xd0));
    bool other = false;
    {
        std::lock_guard<std::recursive_mutex> lk(g_mu);
        mbs_done(cpu, res, &other);
    }
    if (other && g_extras.mbs_done)
        if (const uint32_t img = g_extras.mbs_done(cpu, res)) wr<uint32_t>(res + 0xcc, img);
}
void mbs_done(Cpu& cpu, uint32_t res, bool* other) {
    const std::string key = std_string(res + kResKey);
    auto it = key.empty() ? g_alias.end() : g_alias.find(lower(base_name(key)));
    if (it == g_alias.end()) {
        *other = true;
        return;
    }
    restore_path(res);
    if (headgear_rebuild(it->second)) {
        const uint32_t img = rebuilt_bank(cpu, it->second, false);
        if (img) wr<uint32_t>(res + 0xcc, img);
        std::fprintf(stderr, "customize: bank %s: %s\n", key.c_str(), img ? "rebuilt bank in place" : "NOT rebuilt (kept the game's)");
        return;
    }
    const bool done = set_headgear_hidden(res, it->second, false, true);
    std::fprintf(stderr, "customize: bank %s: headgear %s\n", key.c_str(), done ? "hidden" : "NOT hidden (unknown bank)");
}

// Otb chunk lookup (call 0x813dfbea): r0 OTB image, r1 bank key. An alias bank has the plain bank's sound timeline.
void hook_otb_find(Cpu& cpu) {
    uint32_t key = cpu.reg(1);
    if (ok(key, 1)) {
        const std::string plain = plain_bank(g_mem->cstr(key));
        if (!plain.empty()) {
            std::lock_guard<std::recursive_mutex> lk(g_mu);
            if (const uint32_t p = gstr(plain)) key = p;
        }
    }
    cpu.set_reg(0, cpu.call(kOtbFind | 1, {cpu.reg(0), key}));
}

// CUSTOMSET refresh (0x812ca25c, replaces `ldr.w r1,[r1,#0x458] ; blx r1`): r0 = player. Re-binds a player whose bank is the
// other one of plain / alias than MbsName now names, then the game's RefreshAppearance.
void hook_refresh(Cpu& cpu) {
    const uint32_t player = cpu.reg(0);
    const uint32_t vt = ok(player, 4) ? rd<uint32_t>(player) : 0;
    if (!ok(vt + 0x538, 4) || !ok(vt + 0x458, 4)) return;
    const uint32_t want = cpu.call(rd<uint32_t>(vt + 0x538), {player});
    const uint32_t cur = ok(player + kPlayerBank, 4) ? rd<uint32_t>(player + kPlayerBank) : 0;
    if (want && ok(cur, 0xa0)) {
        std::lock_guard<std::recursive_mutex> lk(g_mu);
        const std::string k = lower(base_name(std_string(cur + kResKey))), w = lower(base_name(g_mem->cstr(want)));
        auto plain = [](const std::string& s) { const std::string p = plain_bank(s); return p.empty() ? s : p; };
        if (!k.empty() && k != w && plain(k) == plain(w)) {
            std::fprintf(stderr, "customize: player %08x bank %s -> %s: re-bound\n", player, k.c_str(), w.c_str());
            cpu.call(kBindSprite | 1, {player});
        }
    }
    cpu.set_reg(0, cpu.call(rd<uint32_t>(vt + 0x458), {player}));
}

// The Edit preview's select bank follows the menu's headgear choice; put back when the screen closes.
std::map<uint32_t, int> g_sel_hidden;  // select bank resource -> class, while its headgear is hidden
std::map<uint32_t, uint32_t> g_sel_swapped;  // select bank resource -> its own header, while it shows a rebuilt bank
void sync_headgear_preview(Cpu& cpu, uint32_t list) {
    const uint32_t menu = list - kMenuList;
    const uint32_t pv = ok(menu + kMenuPreview, 4) ? rd<uint32_t>(menu + kMenuPreview) : 0;
    const uint32_t res = ok(pv + 0x2d0, 4) ? rd<uint32_t>(pv + 0x2d0) : 0;
    if (!ok(res, 0xd4) || !(rd<uint8_t>(res + 0x6c) & 1)) return;
    const int cls = rd<int8_t>(list + kListHero + kHeroClass);
    const bool want = g_menu.open && custom_class(list + kListHero) && headgear_label(cls) && g_menu.work.helmet_off;
    if (headgear_rebuild(cls)) {
        auto it = g_sel_swapped.find(res);
        if (want == (it != g_sel_swapped.end())) return;
        if (want) {
            if (const uint32_t img = rebuilt_bank(cpu, cls, true)) g_sel_swapped[res] = rd<uint32_t>(res + 0xcc), wr<uint32_t>(res + 0xcc, img);
        } else {
            wr<uint32_t>(res + 0xcc, it->second);
            g_sel_swapped.erase(it);
        }
        return;
    }
    auto it = g_sel_hidden.find(res);
    if (want == (it != g_sel_hidden.end())) return;
    if (want) {
        if (set_headgear_hidden(res, cls, true, true)) g_sel_hidden[res] = cls;
    } else {
        set_headgear_hidden(res, it->second, true, false);
        g_sel_hidden.erase(it);
    }
}
void unhide_previews() {
    for (auto& [res, cls] : g_sel_hidden)
        if (ok(res, 0xd4) && rd<int32_t>(res + 0x64) > 0) set_headgear_hidden(res, cls, true, false);
    g_sel_hidden.clear();
    for (auto& [res, own] : g_sel_swapped)
        if (ok(res, 0xd4) && rd<int32_t>(res + 0x64) > 0) wr<uint32_t>(res + 0xcc, own);
    g_sel_swapped.clear();
}

void hook_body_for_player(Cpu& cpu) {
    const uint32_t player = cpu.reg(0);
    const uint32_t info_p = ok(player + kPlayerInfo, 4) ? rd<uint32_t>(player + kPlayerInfo) : 0;
    if (!ok(info_p + kInfoColour, 1)) { cpu.set_reg(0, 0); return; }
    const int cls = rd<int8_t>(info_p + kInfoClass), colour = rd<uint8_t>(info_p + kInfoColour);
    if (colour != kCustomColour || !class_info(cls)) {
        cpu.set_reg(0, cpu.call(g_orig_body | 1, {uint32_t(cls), uint32_t(colour)}));
        return;
    }
    std::lock_guard<std::recursive_mutex> lk(g_mu);
    uint32_t key = 0;
    const char* why = "no look block";
    const uint32_t slot = cpu.call(kInfoSlot | 1, {info_p});
    if (ok(slot, kHeroSize)) {
        const Carried c = read_block(slot);
        if (c.valid && c.colour == kCustomColour && c.cls == cls) key = key_of(*class_info(cls), unpack(c.choice)), why = "look = colour 00";
    }
    const uint32_t name = look_name(cpu, cls, key);
    static std::map<uint32_t, uint32_t> last;
    if (last[player] != name) {
        last[player] = name;
        std::fprintf(stderr, "customize: player %08x (class %d, colour 5) body %s%s%s\n", player, cls, g_mem->cstr(name).c_str(),
                     key ? "" : " = default skin: ", key ? "" : why);
    }
    cpu.set_reg(0, name);
}

// ---- install ---------------------------------------------------------------------------------------------------------------
bool same(const Memory& mem, uint32_t at, std::initializer_list<uint8_t> bytes) {
    return region::code_same(mem, at, bytes.begin(), uint32_t(bytes.size()));
}
bool bl_at(const Memory& mem, uint32_t site, uint32_t target) {
    uint8_t w[4];
    if (!enc32(site, target, true, w)) return false;
    for (int i = 0; i < 4; ++i)
        if (mem.read<uint8_t>(site + uint32_t(i)) != w[i]) return false;
    return true;
}

}  // namespace

bool customize_installed() { return g_installed; }
uint32_t customize_nonce() { return g_nonce; }
void customize_set_extras(const CustomizeExtras& e) { g_extras = e; }

void customize_install(Memory& mem) {
    if (const char* e = std::getenv("DCP_CUSTOMIZE"); e && std::strcmp(e, "0") == 0) {
        std::fprintf(stderr, "customize: off (DCP_CUSTOMIZE=0)\n");
        return;
    }
    g_mem = &mem;
    const char* lg = std::getenv("DCP_CUSTOMIZE_LOG");
    g_log = lg && *lg && *lg != '0';
    {
        std::random_device rd;
        const uint64_t t = uint64_t(std::chrono::steady_clock::now().time_since_epoch().count());
        g_nonce = check_of(0, int32_t(rd()), uint32_t(t), uint32_t(t >> 32) ^ rd());
        if (!g_nonce) g_nonce = 1;
    }
    uint32_t reloc_call = 0x8150048c;
    if (!region::remap({&kBodyName, &kBodyNameHi, &kBodyNameTbh, &kPreviewRet, &kSetPathCall, &kSetPath, &kFtxLoadedCall,
                        &kFtxClear, &kWrapDec, &kWrapInc, &kValueTextCall, &kSetMsgId, &kSetString, &kTextRefresh,
                        &kRowInputCall, &kRowInput, &kListUpdateCall, &kListUpdate, &kCommitCall, &kCommit, &kOpenOld,
                        &kOpenNew, &kSetHero, &kStatesCall, &kStates, &kGetItem, &kSaveFile, &kArrowsLit, &kInjectSite,
                        &kLearnSite, &kDedupeSite, &kInfoSlot, &kMbsNameFn, &kMbsDoneSite, &kOtbCall, &kOtbFind, &kRelocFn,
                        &kRefreshSite, &kBindSprite, &kMbsSlots[0], &kMbsSlots[1], &kMbsSlots[2], &kMbsSlots[3],
                        &kMbsSlots[4], &kMbsSlots[5], &kMbsSlots[6], &kMbsSlots[7], &kBodySlots[0], &kBodySlots[1],
                        &kBodySlots[2], &kBodySlots[3], &kBodySlots[4], &kBodySlots[5], &kBodySlots[6], &kBodyFn,
                        &kBodySlotFighter, &kBodyFnFighter, &reloc_call},
                       "customize"))
        return;
    if (!region::us()) kCave = region::image_end(), kStrings = kCave + kCaveSize;
    g_str_next = kStrings;
    bool good = same(mem, kBodyName, {0x05, 0x28, 0x00, 0xf2, 0xe0, 0x80}) && bl_at(mem, kSetPathCall, kSetPath) &&
                bl_at(mem, kFtxLoadedCall, kFtxClear) && same(mem, kWrapDec, {0x04, 0x24}) && same(mem, kWrapInc, {0x04, 0x2c}) &&
                bl_at(mem, kValueTextCall, kSetMsgId) && bl_at(mem, kRowInputCall, kRowInput) &&
                bl_at(mem, kListUpdateCall, kListUpdate) && bl_at(mem, kCommitCall, kCommit) && bl_at(mem, kOpenOld, kSetHero) &&
                bl_at(mem, kOpenNew, kSetHero) && bl_at(mem, kStatesCall, kStates) &&
                same(mem, kInjectSite, {0x8d, 0xf8, 0xa5, 0x71}) && same(mem, kLearnSite, {0x20, 0x1c, 0x51, 0x46}) &&
                same(mem, kDedupeSite, {0x91, 0xf8, 0x48, 0x10}) && same(mem, kMbsDoneSite, {0xd5, 0xf8, 0xd0, 0x00}) &&
                bl_at(mem, kOtbCall, kOtbFind) && bl_at(mem, reloc_call, kRelocFn) && same(mem, kRefreshSite, {0xd1, 0xf8, 0x58, 0x14, 0x88, 0x47});
    for (uint32_t s : kMbsSlots) good = good && mem.read<uint32_t>(s) == kMbsNameFn;
    for (uint32_t s : kBodySlots) good = good && mem.read<uint32_t>(s) == kBodyFn;
    good = good && mem.read<uint32_t>(kBodySlotFighter) == kBodyFnFighter;
    if (!good) {
        std::fprintf(stderr, "customize: unexpected bytes at a hook site; not installed\n");
        return;
    }
    if (mem.mapped(kCave) || mem.mapped(kStrings) || !mem.map(kCave, kCaveSize + kStringsSize)) {
        std::fprintf(stderr, "customize: no room for our code at 0x%08x; not installed\n", kCave);
        return;
    }

    struct Stub {
        const char* name;
        guest::HookFn fn;
        uint32_t at = 0;
    };
    Stub stubs[] = {{"customize body name", hook_body_name}, {"customize SetPath", hook_set_path},
                    {"customize FTX loaded", hook_ftx_loaded}, {"customize value text", hook_value_text},
                    {"customize RowInput", hook_row_input}, {"customize List::Update", hook_list_update},
                    {"customize screen open", hook_open}, {"customize States", hook_states},
                    {"customize commit", hook_commit}, {"customize inject", hook_inject},
                    {"customize learn", hook_learn}, {"customize player body", hook_body_for_player},
                    {"customize player bank", hook_bank_name}, {"customize MBS done", hook_mbs_done},
                    {"customize OTB find", hook_otb_find}, {"customize refresh", hook_refresh}};
    enum { S_BODY, S_PATH, S_FTX, S_VALUE, S_ROW, S_LIST, S_OPEN, S_STATES, S_COMMIT, S_INJECT, S_LEARN, S_PLAYER, S_BANK, S_MBS, S_OTB, S_REFRESH, S_N };
    for (int i = 0; i < S_N; ++i) stubs[i].at = kCave + 8 * uint32_t(i);

    Thumb t{kCave + 8 * S_N};
    // A: body name relay (replaces `cmp r0,#5 ; bhi.w` at the entry; tbh is pc-relative, so the tail runs in place).
    const size_t relay_a = t.label(), a_orig = t.label(), a_entry = t.label();
    t.bind(relay_a);
    t.h(0xb513);  // push {r0, r1, r4, lr}
    t.h(0x4672);  // mov r2, lr
    t.h(0x464b);  // mov r3, sb
    t.blx(stubs[S_BODY].at);
    t.branch(Thumb::kCbz, a_orig, 0);
    t.h(0xb002);  // add sp, #8
    t.h(0xbd10);  // pop {r4, pc}
    t.bind(a_orig);
    t.h(0xe8bd), t.h(0x4013);  // pop.w {r0, r1, r4, lr}
    t.bind(a_entry);           // the original entry (callers that skip our name)
    t.h(0x2805);               // cmp r0, #5
    t.h(0xd901);               // bls +4
    t.far(kBodyNameHi, false);
    t.far(kBodyNameTbh, false);
    // M: inject (after the request's last padding store; lr dead, flags dead).
    const size_t relay_m = t.label();
    t.bind(relay_m);
    t.h(0xf88d), t.h(0x71a5);  // strb.w r7, [sp, #0x1a5]
    t.h(0xb50f);               // push {r0-r3, lr}
    t.blx(stubs[S_INJECT].at);
    t.h(0xbd0f);               // pop {r0-r3, pc}
    // N: learn (replaces `adds r0,r4,#0 ; mov r1,sl` after PlayerSlot_Assign).
    const size_t relay_n = t.label();
    t.bind(relay_n);
    t.h(0xb50f);               // push {r0-r3, lr}
    t.blx(stubs[S_LEARN].at);
    t.h(0xe8bd), t.h(0x400f);  // pop.w {r0-r3, lr}
    t.h(0x1c20);               // adds r0, r4, #0
    t.h(0x4651);               // mov r1, sl
    t.h(0x4770);               // bx lr
    // O: dedupe (colour >= 5 never counts as taken; replaces `ldrb.w r1,[r1,#0x48]`).
    const size_t relay_o = t.label();
    t.bind(relay_o);
    t.h(0x2805);               // cmp r0, #5
    t.h(0xd202);               // bhs +8
    t.h(0xf891), t.h(0x1048);  // ldrb.w r1, [r1, #0x48]
    t.h(0x4770);               // bx lr
    t.h(0x2100);               // movs r1, #0
    t.h(0x4770);               // bx lr
    if (!t.finish() || t.here() > kCave + kCaveSize) {
        std::fprintf(stderr, "customize: relay assembly failed; not installed\n");
        return;
    }
    g_orig_body = t.addr(a_entry);

    struct Patch {
        uint32_t at;
        uint8_t w[6];
        uint32_t n;
    };
    std::vector<Patch> patches;
    bool enc = true;
    auto blx_to = [&](uint32_t at, uint32_t stub) {
        Patch p{at, {}, 4};
        enc = enc && enc_blx(at, stub, p.w);
        patches.push_back(p);
    };
    auto b_to = [&](uint32_t at, uint32_t to, bool link, bool nop) {
        Patch p{at, {}, nop ? 6u : 4u};
        enc = enc && enc32(at, to, link, p.w);
        p.w[4] = 0x00, p.w[5] = 0xbf;
        patches.push_back(p);
    };
    b_to(kBodyName, t.addr(relay_a), false, true);
    blx_to(kSetPathCall, stubs[S_PATH].at);
    blx_to(kFtxLoadedCall, stubs[S_FTX].at);
    blx_to(kValueTextCall, stubs[S_VALUE].at);
    blx_to(kRowInputCall, stubs[S_ROW].at);
    blx_to(kListUpdateCall, stubs[S_LIST].at);
    blx_to(kOpenOld, stubs[S_OPEN].at);
    blx_to(kOpenNew, stubs[S_OPEN].at);
    blx_to(kStatesCall, stubs[S_STATES].at);
    blx_to(kCommitCall, stubs[S_COMMIT].at);
    b_to(kInjectSite, t.addr(relay_m), true, false);
    b_to(kLearnSite, t.addr(relay_n), true, false);
    b_to(kDedupeSite, t.addr(relay_o), true, false);
    blx_to(kMbsDoneSite, stubs[S_MBS].at);
    blx_to(kOtbCall, stubs[S_OTB].at);
    {
        Patch p{kRefreshSite, {}, 6};  // blx stub ; nop
        enc = enc && enc_blx(kRefreshSite, stubs[S_REFRESH].at, p.w);
        p.w[4] = 0x00, p.w[5] = 0xbf;
        patches.push_back(p);
    }
    if (!enc) {
        std::fprintf(stderr, "customize: a site is out of branch range; not installed\n");
        return;
    }
    for (Stub& s : stubs) guest::hle_write_hook_stub(mem, s.at, guest::hle_register_hook(s.name, s.fn));
    mem.copy_in(t.base, t.b.data(), uint32_t(t.b.size()));
    for (const Patch& p : patches) mem.copy_in(p.at, p.w, p.n);
    const uint8_t five = 0x05;
    mem.copy_in(kWrapDec, &five, 1);  // movs r4,#5 / cmp r4,#5: colours 0..5 for every class
    mem.copy_in(kWrapInc, &five, 1);
    for (uint32_t s : kBodySlots) mem.write<uint32_t>(s, stubs[S_PLAYER].at);  // ARM stub (bit 0 clear)
    for (uint32_t s : kMbsSlots) mem.write<uint32_t>(s, stubs[S_BANK].at);
    mem.write<uint32_t>(kBodySlotFighter, stubs[S_PLAYER].at);
    g_installed = true;
    std::fprintf(stderr, "customize: installed (colour 5 = Customize for all six classes; choices in "
                 "savedata0:/custom_colours.txt; machine nonce %08x)\n", unsigned(g_nonce));
}

}  // namespace hle
