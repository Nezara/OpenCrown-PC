// Customize (colour 5) for the Fighter, see custom_colours.h. Map: notes/map/edit_character_menu.md,
// colour_variants.md, ftx.md.
//
// Texture identity (colour 5 = its own resource):
//   0x25370 PlayerBodyFtxName(cls, colour) entry   xor eax,eax ; mov ecx,edi ; cmp edi,5   -> relay A: asks body_name()
//                                                   (Fighter + 5 -> "PLAYER/FIGHTER05.FTX"), else the original body
//   0x57cda4 call 0x57bed0 (Resource_SetPath, only caller 0x57cbb0 = resource request): after it, res+0xd8 (the
//            cache key, strcasecmp) and res+0xb0 (the path 0x57bb00 loads through CRI) both hold the name; for our
//            name the "05" in +0xb0 becomes "00" in place, so the file read is FIGHTER00.FTX but the resource is new.
//   FTX resource vtables (0x8c8200, 0xbc03d0, 0xbc0c40) slot = 0x5a3470 FtxBank_Update: in state 0 (+0x5c, file
//            buffer at +0xf8 ready, records not built yet; the GPU copy is deferred from that buffer) a FIGHTER05
//            resource gets render::kCustomTag over the first 16 pixel bytes of every texture.
// Menu (CreateScreen 0x3adbf0, EditList at menu+0xf60, working hero at list+0xc48):
//   0x3ae7bf / 0x3ae7c7 state 4 colour wrap (mov cl,4 / cmp eax,4) -> relays D0 / D1: maximum 5 for class 0, else 4
//   0x3a15de lea rbx,[r15+0x7f0] (Color value text) -> relay E: colour 5 -> "Customize"
//   0x3aec6f call 0x3a1c70 (EditList::RowInput) -> row_input(): confirm on Color with 5 opens the page; on the page
//            left/right/confirm are ours (the game's cursor movement in List::Update keeps working)
//   0x3aecb8 call [rax+0x178] (List::Update, -2 = cancel) -> list_update(): cancel on the page goes back
//   0x3ad3df call 0x3a1e80 (Hero_CommitFromMenu) -> commit(): saves the working choice for the hero uid
//   0x3ad2ad / 0x3ad374 call 0x3a0bd0 in CreateScreen::Update's first frame (existing / new hero) -> session_open()
//   0x3ad3c4 call 0x3adbf0 (CreateScreen::States; 1 = commit, 0 = discard, both end the screen) -> states()
#include "custom_colours.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <cctype>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>

#include <strings.h>
#include <sys/mman.h>
#include <sys/uio.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>

#include "formats/ftx.h"
#include "hle/common.h"
#include "hle/helmet_off.h"
#include "loader/hle.h"
#include "render/element_swap.h"
#include "render/sprite_sheet.h"

namespace dcp::custom_colours {
namespace {

// eboot addresses
constexpr uint32_t kBodyName = 0x25370, kBodyNameCont = 0x25377, kPreviewCallRet = 0x39f516, kPreviewHero = 0xa8;
constexpr uint32_t kSetPathCall = 0x57cda4, kSetPath = 0x57bed0;
constexpr uint32_t kFtxUpdate = 0x5a3470;
constexpr uint32_t kFtxVtables[] = {0x8c8200, 0xbc03d0, 0xbc0c40};
constexpr uint32_t kWrapDec = 0x3ae7bf, kWrapCmp = 0x3ae7c7, kWrapDone = 0x3ae7d2;
constexpr uint32_t kValueText = 0x3a15de, kValueTextId = 0x3a15e5, kValueTextRefresh = 0x3a15ed;
constexpr uint32_t kRowInputCall = 0x3aec6f, kRowInput = 0x3a1c70;
constexpr uint32_t kListUpdateCall = 0x3aecb8;
constexpr uint32_t kCommitCall = 0x3ad3df, kCommit = 0x3a1e80;
constexpr uint32_t kOpenCallOld = 0x3ad2ad, kOpenCallNew = 0x3ad374, kStatesCall = 0x3ad3c4, kStates = 0x3adbf0;
constexpr uint32_t kGetItem = 0x481ae0, kSetMsgId = 0x6b500, kSetString = 0x58f0e0, kTextRefresh = 0x5910a0, kSetFont = 0x6b9d0;
constexpr uint32_t kRefreshRows = 0x3a0bd0, kSaveFile = 0x81810, kAppGlobal = 0xc17758, kAppCtx = 0x6d8;
// hero record / list offsets
constexpr uint32_t kListHero = 0xc48, kListCursor = 0x958, kListCtx = 0x28;
constexpr uint32_t kHeroClass = 0x27, kHeroColour = 0x28, kHeroUid = 0x1f6c, kHeroSize = 0x21d0;
constexpr uint32_t kFileHeroes = 0xa480, kFilePlayerUid = 0xaf1e4;
constexpr int kHeroCount = 74;
constexpr uint32_t kRowLabel = 0x370, kRowMessage = 0x5b0, kRowValue = 0x7f0, kRowArrows = 0xa30;
constexpr int kCustomColour = 5, kSpriteColour = 6;  // Customize, Custom Sprite
constexpr int kSeMove = 0x2a, kSeConfirm = 0x2b;
// online / per player (notes/map/customize_online.md)
constexpr uint32_t kReqMemcpyCall = 0x31344, kMemcpy = 0x63a1a0;          // in 0x31140: hero copy into the request
constexpr uint32_t kReqCopyLoad = 0x3132b, kReqCopyStore = 0x31334;      // vmovups ymm1,[r14+0x116] / [rbp-0x229a],ymm1
constexpr uint32_t kAfterAssign = 0x4376e8, kAssignCall = 0x4376e3, kAssign = 0x26820, kAfterAssignCont = 0x4376ee;
constexpr uint32_t kDedupe = 0x437614, kDedupeConflict = 0x43761e, kDedupeKeep = 0x437653;
constexpr uint32_t kRefreshCalls[] = {0x42c8fc, 0x42c93d, 0x42c97e, 0x42c9cb};  // call [rax+0x8b0], rdi = player
constexpr uint32_t kBodyVtSlots[] = {0x8d4ce8, 0x995170, 0x9a01f8, 0x9ae9a0, 0xa79e38, 0xae9888, 0xb70d58};  // -> 0x2dfc60
constexpr uint32_t kBodyVtFighter = 0x8d62f8, kBodyFn = 0x2dfc60, kBodyFnFighter = 0x108970;
constexpr uint32_t kMbsVtSlots[] = {0x8d62a8, 0x8d4c98, 0x995120, 0x9a01a8, 0x9ae950, 0xa79de8, 0xae9838, 0xb70d08};  // -> 0x285be0
constexpr uint32_t kMbsName = 0x285be0, kBindSprite = 0x29ffc0, kInfoSlot = 0x2e8670;
constexpr uint32_t kResMgr = 0x568800, kResRequest = 0x57cbb0;
constexpr uint32_t kPlayerInfo = 0x9b8, kPlayerClass = 0x2980, kPlayerAnim = 0x120, kAnimMbs = 0xc0;
constexpr uint32_t kInfoClass = 0xcb, kInfoColour = 0xcc;
constexpr uint32_t kHeroPad = 0x116, kResLoaded = 0xa0;
constexpr uint32_t kOtbFindCall = 0x58677a, kOtbFind = 0x56e520;  // in 0x586730: call Otb_FindChunk(otb header, key)
constexpr uint32_t kBlockMagic = 0x3143434f;  // "OCC1"

struct ClassInfo {
    int game_class;
    char ftx[32];           // what 0x25370 returns for colour 5 (a resource of its own)
    const char* key;        // that name without "PLAYER/": the resource key res+0xd8 ends with this
    const char* base;       // the file really read
    int colour_names;       // SystemMsg id of the class's first colour name (table 0x74d8f8)
    int colour_rows;
    const char* rows[6];
    int8_t row_el[6];       // row -> Choice.el / element_swap element
    const char* headgear;  // nullptr: no headgear row
    bool headgear_adds = false;  // the flag puts something on (Wizard's hood): the row reads On while it is set
};
ClassInfo kClasses[] = {
    {0, "PLAYER/FIGHTER05.FTX", "FIGHTER05.FTX", "FIGHTER00.FTX", 0x367, 5, {"Head", "Shoulders", "Torso", "Arms", "Legs"}, {0, 2, 1, 3, 4}, "Show helmet"},
    {2, "PLAYER/ELF05.FTX", "ELF05.FTX", "ELF00.FTX", 0x376, 5, {"Hair", "Cloak", "Tunic", "Legs", "Skin"}, {0, 1, 2, 4, 5}, "Show hood"},
    {4, "PLAYER/SORCERESS05.FTX", "SORCERESS05.FTX", "SORCERESS00.FTX", 0x37b, 6, {"Hat", "Hair", "Top", "Skirt", "Shoes", "Skin"}, {1, 0, 2, 3, 4, 5}, "Show hat"},
    {3, "PLAYER/DWARF05.FTX", "DWARF05.FTX", "DWARF00.FTX", 0x371, 6, {"Wings", "Helmet", "Beard", "Cape", "Armour", "Skin"}, {2, 1, 0, 4, 3, 5}, "Show wings"},
    {1, "PLAYER/AMAZON05.FTX", "AMAZON05.FTX", "AMAZON00.FTX", 0x36c, 6, {"Feather", "Hair", "Clothes", "Tattoo", "Boots", "Skin"}, {1, 0, 2, 4, 3, 5}, "Show feather"},
    {5, "PLAYER/WIZARD05.FTX", "WIZARD05.FTX", "WIZARD00.FTX", 0x380, 6, {"Hair", "Cape", "Robe", "Belt", "Trousers", "Boots"}, {0, 1, 2, 3, 5, 4}, "Show hood", true},
};
ClassInfo* class_info(int game_class) {
    for (auto& c : kClasses)
        if (c.game_class == game_class) return &c;
    return nullptr;
}
// One of our FTX names: "...<CLASS>05.FTX" (preview, generic tag) or "...<CLASS>05_<key hex>.FTX" (a look). `stem` =
// where "<CLASS>05" starts.
struct OurName {
    ClassInfo* info = nullptr;
    bool look = false;
    uint32_t key = 0;
    size_t stem = 0;
    bool sprite = false;  // "...<CLASS>06.FTX" (Custom Sprite)
};
OurName parse_name(const char* s, size_t n) {
    OurName r;
    if (!s || n < 5 || strncasecmp(s + n - 4, ".FTX", 4)) return r;
    size_t slash = n;
    while (slash > 0 && s[slash - 1] != '/' && s[slash - 1] != '\\') --slash;
    for (auto& c : kClasses) {
        const size_t k = std::strlen(c.key) - 4;  // "FIGHTER05"
        if (n - slash < k + 4 || strncasecmp(s + slash, c.key, k - 1)) continue;
        const char* rest = s + slash + k;
        const size_t rn = n - slash - k;
        if (s[slash + k - 1] == '6' && rn == 4) return {&c, false, 0, slash, true};
        if (s[slash + k - 1] != '5') continue;
        if (rn == 4) return {&c, false, 0, slash};
        if (rn < 6 || rest[0] != '_' || rn > 4 + 1 + 8) continue;
        uint32_t v = 0;
        bool hex = true;
        for (size_t i = 1; i < rn - 4; ++i) {
            const char ch = rest[i];
            const int d = ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1;
            if (d < 0) { hex = false; break; }
            v = v << 4 | uint32_t(d);
        }
        if (hex) return {&c, true, v, slash};
    }
    return r;
}
ClassInfo* key_class(const char* s, size_t n) { return parse_name(s, n).info; }
const char kArrows[] = "@#(33)";  // the game's left/right glyph macro (3a0bd0 builds it at 0x3a1644)

using F1 = DCP_SYSV uint64_t (*)(uint64_t);
using F2 = DCP_SYSV uint64_t (*)(uint64_t, uint64_t);
using F4 = DCP_SYSV uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t);

uint64_t g_base = 0;
PlanSink g_sink = nullptr;
bool g_sprite = false;           // Custom Sprite (colour 6) available
char g_sprite_ftx[6][32] = {};   // per game class: "PLAYER/<CLASS>06.FTX"
void (*g_sprite_prepare)(int) = nullptr;
int (*g_sprite_state)(int) = nullptr;
const char* sprite_ftx(int game_class) { return game_class >= 0 && game_class < 6 && g_sprite_ftx[game_class][0] ? g_sprite_ftx[game_class] : nullptr; }
bool g_log = false;
std::recursive_mutex g_mu;  // the game may call a hooked function while we run game code

template <class T> T rd(uint64_t a) {
    T v;
    std::memcpy(&v, reinterpret_cast<const void*>(a), sizeof v);
    return v;
}
template <class T> void wr(uint64_t a, T v) { std::memcpy(reinterpret_cast<void*>(a), &v, sizeof v); }

bool readable(uint64_t a, size_t n) {
    if (a < 0x10000) return false;
    // Every page of [a, a+n) mapped and readable: process_vm_readv on ourselves stops with a short count at the first
    // unreadable page instead of faulting (same probe as render/backend.cpp).
    constexpr uint64_t kPage = 4096;
    uint8_t sink[64];
    iovec local[64], remote[64];
    int k = 0;
    for (uint64_t x = a & ~(kPage - 1); x < a + n && k < 64; x += kPage, ++k) {
        local[k] = {&sink[k], 1};
        remote[k] = {reinterpret_cast<void*>(x < a ? a : x), 1};
    }
    ssize_t r = process_vm_readv(getpid(), local, unsigned(k), remote, unsigned(k), 0);
    if (r < 0 && (errno == ENOSYS || errno == EPERM)) return true;  // syscall filtered (some sandboxes): assume mapped
    return r == k;
}

// ---- persistence ------------------------------------------------------------------------------------------------

std::map<int32_t, uint32_t> g_saved;  // hero uid -> packed choice
bool g_loaded = false;

std::string sidecar() { return hle::config().save_root + "/custom_colours.txt"; }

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
    std::fprintf(stderr, "custom_colours: %zu saved choice(s) from %s\n", g_saved.size(), sidecar().c_str());
}

void write_saved() {
    std::string tmp = sidecar() + ".tmp";
    FILE* f = std::fopen(tmp.c_str(), "w");
    if (!f) { std::fprintf(stderr, "custom_colours: cannot write %s\n", tmp.c_str()); return; }
    std::fprintf(f, "# OpenCrown Customize (colour 5): one line per character, \"uid <hero uid> <choice>\".\n"
                    "# choice = element 0 | element 1<<3 | element 2<<6 | element 3<<9 | element 4<<12 (colour 0..4 each) | headgear off<<15 | skin<<16 (0 = colour 0, n = colour n-1)\n");
    for (auto& [uid, v] : g_saved) std::fprintf(f, "uid %ld %04x\n", long(uid), unsigned(v));
    std::fclose(f);
    std::rename(tmp.c_str(), sidecar().c_str());  // atomic replace on POSIX
}

Choice saved_choice(int32_t uid) {
    load_saved();
    auto it = g_saved.find(uid);
    return it == g_saved.end() ? Choice{} : unpack(it->second);
}

// ---- what is shown ----------------------------------------------------------------------------------------------

struct Menu {
    uint64_t list = 0, last = 0;
    bool open = false;    // between CreateScreen's first frame and its commit / discard
    bool custom = false;  // our page is up
    int32_t uid = -1;
    Choice work;          // the working hero's choice (committed with the hero)
} g_menu;
uint64_t g_ctx = 0;       // app/context seen in the menu (list+0x28)
constexpr int kClassCount = sizeof kClasses / sizeof kClasses[0];
int g_helmet[kClassCount] = {-1, -1, -1, -1, -1, -1};  // per kClasses entry: what we last asked helmet_off for (-1 = nothing yet)
bool g_helmet_env = false;   // Fighter: DCP_HELMET_OFF
int8_t g_plan[kClassCount][6] = {{-1, -1, -1, -1, -1, -1}, {-1, -1, -1, -1, -1, -1}, {-1, -1, -1, -1, -1, -1}, {-1, -1, -1, -1, -1, -1}, {-1, -1, -1, -1, -1, -1}, {-1, -1, -1, -1, -1, -1}};

bool menu_alive() { return g_menu.open; }

ClassInfo* custom_class(uint64_t hero) {
    return rd<uint8_t>(hero + kHeroColour) == kCustomColour ? class_info(rd<int8_t>(hero + kHeroClass)) : nullptr;
}

// Player 1's hero in the loaded save file, or 0.
uint64_t player_hero() {
    uint64_t ctx = g_ctx;  // the menu's list+0x28; the same object is app+0x6d8 (app = [0xc17758], seen at run time)
    if (!ctx && readable(g_base + kAppGlobal, 8)) {
        uint64_t app = rd<uint64_t>(g_base + kAppGlobal);
        if (readable(app + kAppCtx, 8)) ctx = rd<uint64_t>(app + kAppCtx);
    }
    if (!readable(ctx + 0xe8, 8)) return 0;
    uint64_t sys = rd<uint64_t>(ctx + 0xe8);
    if (!readable(sys + 0x20eb15, 1)) return 0;
    uint64_t file = reinterpret_cast<F1>(g_base + kSaveFile)(sys);
    if (!readable(file + kFilePlayerUid, 4) || !readable(file + kFileHeroes, size_t(kHeroCount) * kHeroSize)) return 0;
    int32_t uid = rd<int32_t>(file + kFilePlayerUid);
    if (uid == -1) return 0;
    for (int i = 0; i < kHeroCount; ++i) {
        uint64_t h = file + kFileHeroes + uint64_t(i) * kHeroSize;
        if (rd<int32_t>(h + kHeroUid) == uid && rd<int8_t>(h + kHeroClass) != -1) return h;
    }
    return 0;
}

// Shows `c` on class `who` (nullptr: no customised character in view), every other class goes back to its normal headgear.
void push(const ClassInfo* who, const Choice* c) {
    for (int k = 0; k < kClassCount; ++k) {
        const ClassInfo& info = kClasses[k];
        const bool me = who == &info && c;
        int8_t plan[6] = {};
        if (me)
            for (int r = 0; r < info.colour_rows; ++r) plan[info.row_el[r]] = c->el[info.row_el[r]];
        if (me && std::memcmp(g_plan[k], plan, 6) != 0) {
            std::memcpy(g_plan[k], plan, 6);
            if (g_sink) g_sink(info.game_class, g_plan[k]);
            if (g_log)
                std::fprintf(stderr, "custom_colours: class %d shown plan %d,%d,%d,%d,%d,%d %s %s\n", info.game_class, plan[0],
                             plan[1], plan[2], plan[3], plan[4], plan[5], info.headgear ? info.headgear : "headgear", c->helmet_off ? "off" : "on");
        }
        int want = me ? (info.headgear && c->helmet_off) : (k == 0 && g_helmet_env);
        if (want != g_helmet[k]) {
            g_helmet[k] = want;
            helmet_off::set_enabled(info.game_class, want != 0);
        }
    }
}

void prepare_look(const ClassInfo& info, const Choice& c);  // per player / online section

// Decides the shown customisation: the working hero while the menu runs, else player 1's hero.
void refresh() {
    if (menu_alive()) {
        ClassInfo* who = custom_class(g_menu.list + kListHero);
        push(who, who ? &g_menu.work : nullptr);
        return;
    }
    uint64_t hero = player_hero();
    if (!hero) return;  // no save loaded yet: keep what we have
    if (g_sprite && rd<uint8_t>(hero + kHeroColour) == kSpriteColour) g_sprite_prepare(rd<int8_t>(hero + kHeroClass));
    ClassInfo* who = custom_class(hero);
    if (!who) return push(nullptr, nullptr);
    Choice c = saved_choice(rd<int32_t>(hero + kHeroUid));
    push(who, &c);
    prepare_look(*who, c);  // player 1's look, built long before the first scene setup asks for it
}

// ---- hooks: texture identity --------------------------------------------------------------------------------------

// 0x25370 is called by HeroPreview (0x39f511: town / character select / Edit preview, r14 = the preview) and by
// Player::BodyFtxName (0x108970, in game). For the preview the shown hero is known: outside the Edit menu its own
// saved choice is shown (the select list hover); otherwise refresh() decides.
DCP_SYSV const char* body_name(int32_t cls, int32_t colour, uint64_t ret, uint64_t r14) {
    ClassInfo* info = class_info(cls);
    if (!info) return nullptr;
    std::lock_guard<std::recursive_mutex> lk(g_mu);
    uint64_t hero = ret == g_base + kPreviewCallRet && readable(r14 + kPreviewHero, 8) ? rd<uint64_t>(r14 + kPreviewHero) : 0;
    if (g_log)
        std::fprintf(stderr, "custom_colours: body name class %d colour %d from %llx, hero %p uid %d, menu %d\n", cls, colour,
                     (unsigned long long)(ret - g_base), reinterpret_cast<void*>(hero),
                     hero ? rd<int32_t>(hero + kHeroUid) : -1, int(menu_alive()));
    if (hero && !menu_alive() && readable(hero, kHeroSize)) {
        ClassInfo* who = custom_class(hero);
        if (!who) push(nullptr, nullptr);
        else {
            Choice c = saved_choice(rd<int32_t>(hero + kHeroUid));
            push(who, &c);
            prepare_look(*who, c);
        }
    } else {
        refresh();
    }
    if (colour == kSpriteColour && g_sprite) {  // the preview only (own heroes); any other caller: colour 00
        if (ret != g_base + kPreviewCallRet) return nullptr;
        g_sprite_prepare(cls);
        return sprite_ftx(cls);
    }
    return colour == kCustomColour ? info->ftx : nullptr;
}

std::pair<char*, size_t> std_string(uint64_t at) {  // the game's std::string: data (SSO < 0x10) / size +0x10 / cap +0x18
    uint64_t cap = rd<uint64_t>(at + 0x18), size = rd<uint64_t>(at + 0x10);
    char* p = cap >= 0x10 ? reinterpret_cast<char*>(rd<uint64_t>(at)) : reinterpret_cast<char*>(at);
    return {p, size};
}

// Shortens the game's std::string at `at` in place to its first `keep` bytes + `tail` (heap strings only: names this
// long never fit the 15-byte SSO buffer; capacity is unchanged).
bool shorten(uint64_t at, size_t keep, const char* tail) {
    auto [p, n] = std_string(at);
    const size_t tn = std::strlen(tail);
    if (!p || rd<uint64_t>(at + 0x18) < 0x10 || keep + tn > n) return false;
    std::memmove(p + keep, tail, tn);
    p[keep + tn] = 0;
    wr<uint64_t>(at + 0x10, keep + tn);
    return true;
}

// The file is read: res+0xb0 gets the resource's own name (res+0xd8) back. HeroPreview binds the body FTX to the sprite
// by this path (0x39f7f7..0x39f93d), so left at the colour-00 file the sprite would draw the colour-00 resource.
// (The key is the bare file name, e.g. "FIGHTER05_0b002.FTX"; the path keeps its directory.)
size_t after_slash(const char* s, size_t n) {
    while (n > 0 && s[n - 1] != '/' && s[n - 1] != '\\') --n;
    return n;
}
void restore_path(uint64_t res) {
    auto [k, kn] = std_string(res + 0xd8);
    auto [p, pn] = std_string(res + 0xb0);
    if (!k || !p) return;
    const size_t ks = after_slash(k, kn), ps = after_slash(p, pn), len = ps + (kn - ks);
    if (rd<uint64_t>(res + 0xb0 + 0x18) < 0x10 || len > rd<uint64_t>(res + 0xb0 + 0x18)) return;
    std::memmove(p + ps, k + ks, kn - ks);
    p[len] = 0;
    wr<uint64_t>(res + 0xb0 + 0x10, len);
}

DCP_SYSV void on_set_path(uint64_t res, uint64_t path) {
    reinterpret_cast<F2>(g_base + kSetPath)(res, path);
    auto [file, n] = std_string(res + 0xb0);
    if (!file) return;
    const size_t t = std::strlen(helmet_off::kAliasTag);
    if (n > t + 4 && strncasecmp(file + n - 4, ".mbs", 4) == 0 && strncasecmp(file + n - 4 - t, helmet_off::kAliasTag, t) == 0) {
        shorten(res + 0xb0, n - 4 - t, file[n - 3] == 'm' ? ".mbs" : ".MBS");  // headgear alias: the plain bank file
        auto [f2, n2] = std_string(res + 0xb0);
        if (g_log) std::fprintf(stderr, "custom_colours: resource %p bank alias reads \"%.*s\"\n", reinterpret_cast<void*>(res), int(n2), f2);
        return;
    }
    OurName nm = parse_name(file, n);
    if (!nm.info) return;
    if (nm.look) {
        shorten(res + 0xb0, nm.stem, nm.info->base);  // "...FIGHTER05_<key>.FTX" -> "...FIGHTER00.FTX"
    } else {
        char* digits = file + n - 6;  // "...FIGHTER05.FTX" / "...ELF05.FTX": the "05" (Custom Sprite: "06")
        if (digits[0] == '0' && digits[1] == (nm.sprite ? '6' : '5')) digits[1] = '0';
    }
    auto [key, kn] = std_string(res + 0xd8);
    auto [f2, n2] = std_string(res + 0xb0);
    std::fprintf(stderr, "custom_colours: resource %p \"%.*s\" reads \"%.*s\"\n", reinterpret_cast<void*>(res), int(kn),
                 key ? key : "", int(n2), f2);
}

// kCustomTag over the first 16 pixel bytes of every texture of an FTEX file (notes/map/ftx.md 3; the same textures
// formats::parse_ftx yields, which element_swap tags the same way). No exceptions here (-fno-exceptions); returns the
// count, -1 if the layout is not as expected.
int tag_ftx(uint8_t* b, size_t size, const uint8_t* tag, int sprite_cls = -1) {
    auto u32 = [&](size_t o) { uint32_t v; std::memcpy(&v, b + o, 4); return v; };
    if (size < 0x20 || std::memcmp(b, "FTEX", 4)) return -1;
    const uint32_t count = uint32_t(b[0xc] | b[0xd] << 8);
    size_t child = u32(8);
    int tagged = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (child + 0x10 > size || std::memcmp(b + child, "FTX0", 4)) return -1;
        const size_t payload = u32(child + 4), hdr = u32(child + 8), gnf = child + hdr;
        if (gnf + 0x10 > size || std::memcmp(b + gnf, "GNF ", 4)) return -1;
        const size_t contents = u32(gnf + 4), ntex = b[gnf + 8 + 1];
        for (size_t k = 0; k < ntex; ++k) {
            const size_t tsh = gnf + 8 + 8 + 32 * k;  // T# table at contents+8
            if (tsh + 32 > size) return -1;
            const size_t px = gnf + 8 + contents + u32(tsh), n = u32(tsh + 28);
            if (n < 16 || px + 16 > size) continue;
            uint8_t st[16];
            if (sprite_cls >= 0) {  // Custom Sprite: body textures only, each with its class and child
                if (k != 0 || !render::sprite_body_child(sprite_cls, int(i))) continue;
                render::sprite_sheet_tag(st, sprite_cls, int(i));
            }
            const uint8_t* t = sprite_cls >= 0 ? st : tag;
            if (std::memcmp(b + px, t, 16)) std::memcpy(b + px, t, 16);
            ++tagged;
        }
        child += hdr + payload;
    }
    return tagged;
}

DCP_SYSV uint64_t ftx_update(uint64_t res) {
    if (rd<uint8_t>(res + 0x5c) == 0) {
        uint64_t buf = rd<uint64_t>(res + 0xf8);
        uint32_t size = rd<uint32_t>(res + 0x100);
        auto [key, kn] = std_string(res + 0xd8);
        if (OurName nm = key ? parse_name(key, kn) : OurName{}; buf && size > 0x100 && nm.info) {
            uint8_t tag[16];
            if (nm.look) render::element_swap_look_tag(tag, nm.key);
            else std::memcpy(tag, render::kCustomTag, 16);
            int tagged = tag_ftx(reinterpret_cast<uint8_t*>(buf), size, tag, nm.sprite ? nm.info->game_class : -1);
            std::fprintf(stderr, "custom_colours: %.*s (resource %p, %u bytes): %d texture(s) tagged%s\n", int(kn), key,
                         reinterpret_cast<void*>(res), size, tagged, nm.look ? " with its look key" : nm.sprite ? " for Custom Sprite" : "");
            restore_path(res);
        }
    }
    const bool ours = rd<uint8_t>(res + 0x5c) == 0 && [&] { auto [k, n] = std_string(res + 0xd8); return k && key_class(k, n); }();
    uint64_t r = reinterpret_cast<F1>(g_base + kFtxUpdate)(res);
    if (ours && g_log) {  // records: vector at +0x160..+0x168, 0x58 each (+0x08 GPU, +0x10 source, +0x48 allocation)
        for (uint64_t p = rd<uint64_t>(res + 0x160), e = rd<uint64_t>(res + 0x168); p && p < e; p += 0x58)
            std::fprintf(stderr, "custom_colours: record gpu %llx src %llx alloc %llx flags %02x\n",
                         (unsigned long long)rd<uint64_t>(p + 8), (unsigned long long)rd<uint64_t>(p + 0x10),
                         (unsigned long long)rd<uint64_t>(p + 0x48), rd<uint8_t>(p + 0x20));
    }
    return r;
}

// ---- per player / online ------------------------------------------------------------------------------------------

Looks g_looks;
uint32_t g_nonce = 0;           // this machine's heroes (16-byte block: magic, choice, nonce, check)
uint64_t g_orig_body = 0;       // the original 0x25370 entry (relay A's tail): (cls, colour) -> name
std::set<std::string> g_names;  // interned look / alias names (RefreshAppearance keeps the pointer; never freed)
std::map<std::string, uint64_t> g_held;  // bank names we requested ourselves (one reference each, kept)
std::map<uint64_t, std::string> g_last_body, g_last_bank;  // player -> last name handed out (log on change)

const char* intern(const std::string& s) { return g_names.insert(s).first->c_str(); }

uint32_t check_of(int cls, int32_t uid, uint32_t choice, uint32_t nonce) {
    uint32_t h = 2166136261u;
    for (uint32_t v : {kBlockMagic, uint32_t(cls & 0xff), uint32_t(uid), choice, nonce})
        for (int i = 0; i < 4; ++i) h = (h ^ (v >> (8 * i) & 0xff)) * 16777619u;
    return h;
}

// The class's texture plan for a choice (as push() builds it).
void plan_of(const ClassInfo& info, const Choice& c, int8_t plan[6]) {
    for (int e = 0; e < 6; ++e) plan[e] = 0;
    for (int r = 0; r < info.colour_rows; ++r) plan[info.row_el[r]] = c.el[info.row_el[r]];
}
uint32_t look_key(const ClassInfo& info, const Choice& c) {
    int8_t plan[6];
    plan_of(info, c, plan);
    return g_looks.key ? g_looks.key(plan) : 0;
}
void prepare_look(const ClassInfo& info, const Choice& c) {
    const uint32_t key = look_key(info, c);
    if (key && g_looks.prepare) g_looks.prepare(info.game_class, key);
}

// What a hero record / slot record carries. g_mu held.
struct Carried {
    bool valid = false, mine = false;
    int cls = -1, colour = -1;
    int32_t uid = -1;
    uint32_t choice = 0;
};
Carried read_block(uint64_t rec) {
    Carried c;
    if (!readable(rec, kHeroSize)) return c;
    c.cls = rd<int8_t>(rec + kHeroClass), c.colour = rd<uint8_t>(rec + kHeroColour), c.uid = rd<int32_t>(rec + kHeroUid);
    uint32_t w[4];
    std::memcpy(w, reinterpret_cast<const void*>(rec + kHeroPad), 16);
    if (w[0] != kBlockMagic || w[3] != check_of(c.cls, c.uid, w[1], w[2])) return c;
    c.valid = true, c.choice = w[1], c.mine = w[2] == g_nonce;
    if (c.mine) {  // our own hero: the current saved choice (it may have been edited since the record was sent)
        load_saved();
        auto it = g_saved.find(c.uid);
        if (it != g_saved.end()) c.choice = it->second;
    }
    return c;
}

// The slot record of a player object, or 0.
uint64_t player_slot(uint64_t player) {
    if (!readable(player + kPlayerInfo, 8)) return 0;
    uint64_t info = rd<uint64_t>(player + kPlayerInfo);
    if (!readable(info, 0xa78) || !readable(rd<uint64_t>(info), 0xd8)) return 0;
    uint64_t slot = reinterpret_cast<F1>(g_base + kInfoSlot)(info);
    return readable(slot, kHeroSize) ? slot : 0;
}

// H1: replaces `call memcpy` at 0x31344 inside GameServer_RequestCreatePlayer 0x31140 (the hero copy into the request on
// its own stack). After the copy, a colour-5 hero with a saved choice gets our block in the request's copy of the
// padding (rbp-0x229a = request hero +0x116); the hero itself (the save) is not written.
DCP_SYSV void inject(uint64_t dst, uint64_t src, uint64_t n, uint64_t hero, uint64_t pad) {
    std::memcpy(reinterpret_cast<void*>(dst), reinterpret_cast<const void*>(src), size_t(n));
    if (!readable(hero, kHeroSize)) return;
    std::lock_guard<std::recursive_mutex> lk(g_mu);
    const int cls = rd<int8_t>(hero + kHeroClass);
    const int32_t uid = rd<int32_t>(hero + kHeroUid);
    if (g_sprite && rd<uint8_t>(hero + kHeroColour) == kSpriteColour && class_info(cls)) {
        // Custom Sprite: a block without a choice, only so this machine knows its own hero (nothing else is sent)
        const uint32_t w[4] = {kBlockMagic, 0, g_nonce, check_of(cls, uid, 0, g_nonce)};
        std::memcpy(reinterpret_cast<void*>(pad), w, 16);
        std::fprintf(stderr, "custom_colours: create-player request for hero uid %d (class %d, colour 6) marked as this machine's\n", uid, cls);
        return;
    }
    ClassInfo* info = custom_class(hero);
    if (!info) return;
    load_saved();
    auto it = g_saved.find(uid);
    if (it == g_saved.end()) return;
    const uint32_t w[4] = {kBlockMagic, it->second, g_nonce, check_of(cls, uid, it->second, g_nonce)};
    std::memcpy(reinterpret_cast<void*>(pad), w, 16);
    prepare_look(*info, unpack(it->second));
    std::fprintf(stderr, "custom_colours: create-player request for hero uid %d (class %d, colour 5) carries choice %05x\n", uid,
                 cls, unsigned(it->second));
}

// H2: after PlayerSlot_Assign (call 0x26820 at 0x4376e3, every machine, every created player). slot = r14 (0 for an
// index > 3), idx = r13d. A valid block starts the look's build now (scene setup), so it is normally ready by CUSTOMSET.
DCP_SYSV void learn(uint64_t slot, int32_t idx) {
    if (!slot) return;
    std::lock_guard<std::recursive_mutex> lk(g_mu);
    Carried c = read_block(slot);
    ClassInfo* info = class_info(c.cls);
    if (g_log || c.valid)
        std::fprintf(stderr, "custom_colours: slot %d = hero uid %d class %d colour %d: %s%s %05x\n", idx, c.uid, c.cls, c.colour,
                     c.valid ? (c.colour == kSpriteColour ? "Custom Sprite mark" : "custom look") : "no look block", c.mine ? " (this machine's hero)" : "", unsigned(c.choice));
    if (c.valid && info && c.colour == kCustomColour) prepare_look(*info, unpack(c.choice));
}

// The look of a player object (colour 5 + valid block), or false. g_mu held.
bool player_choice(uint64_t player, ClassInfo** info, Choice* out) {
    uint64_t slot = player_slot(player);
    if (!slot) return false;
    Carried c = read_block(slot);
    if (!c.valid || c.colour != kCustomColour) return false;
    *info = class_info(c.cls);
    *out = unpack(c.choice);
    return *info != nullptr;
}

uint64_t held(const char* name);

// True when the player's main anim is bound to a headgear alias bank (key "..._hg.mbs").
bool bound_alias(uint64_t player) {
    const uint64_t cur = readable(player + kPlayerAnim + kAnimMbs, 8) ? rd<uint64_t>(player + kPlayerAnim + kAnimMbs) : 0;
    if (!cur || !readable(cur + 0xd8, 0x20)) return false;
    auto [k, kn] = std_string(cur + 0xd8);
    if (!k) return false;
    std::string s(k, kn);
    for (auto& ch : s) ch = char(std::tolower(static_cast<unsigned char>(ch)));
    const size_t dot = s.rfind('.'), t = s.rfind(helmet_off::kAliasTag);
    return dot != std::string::npos && t != std::string::npos && t + std::strlen(helmet_off::kAliasTag) == dot;
}

// H4: Player::BodyFtxName (vt+0xac8; 0x2dfc60 / Fighter 0x108970), rdi = player. Asked by RefreshAppearance at scene
// setup only. Colour 5 with a built look: that look's own resource name; otherwise the colour-00 name (default skin).
// A look with the headgear off also waits until the player is bound to the alias bank, so colours and headgear swap
// together (the look's hood is painted for the alias bank).
DCP_SYSV const char* body_for_player(uint64_t player) {
    uint64_t info_p = readable(player + kPlayerInfo, 8) ? rd<uint64_t>(player + kPlayerInfo) : 0;
    if (!readable(info_p + kInfoColour, 1)) return nullptr;
    const int cls = rd<int8_t>(info_p + kInfoClass), colour = rd<uint8_t>(info_p + kInfoColour);
    auto orig = [&](int col) { return reinterpret_cast<const char*>(reinterpret_cast<F2>(g_orig_body)(uint64_t(int64_t(cls)), uint64_t(col))); };
    if (colour == kSpriteColour && g_sprite && class_info(cls)) {  // this machine's own heroes only; others: colour 00
        std::lock_guard<std::recursive_mutex> lk(g_mu);
        const uint64_t slot = player_slot(player);
        const Carried c = slot ? read_block(slot) : Carried{};
        const bool mine = c.valid && c.mine && c.cls == cls;
        if (mine) g_sprite_prepare(cls);
        const char* name = mine ? sprite_ftx(cls) : orig(0);
        std::string& last = g_last_body[player];
        if (last != name) {
            last = name;
            std::fprintf(stderr, "custom_colours: player %p (class %d, colour 6) body %s%s\n", reinterpret_cast<void*>(player), cls, name,
                         mine ? " (Custom Sprite)" : " = default: not this machine's hero");
        }
        return name;
    }
    if (colour != kCustomColour || !class_info(cls)) return orig(colour);
    std::lock_guard<std::recursive_mutex> lk(g_mu);
    const char* name = nullptr;
    ClassInfo* info = nullptr;
    Choice c;
    uint32_t key = 0;
    const char* why = "no look block";
    if (player_choice(player, &info, &c) && info->game_class == cls) {
        key = look_key(*info, c);
        if (!key) why = "look = colour 00";
        else {
            if (g_looks.prepare) g_looks.prepare(cls, key);
            if (g_looks.ready && g_looks.ready(cls, key) && c.helmet_off && info->headgear && !bound_alias(player)) {
                why = "headgear bank not bound yet";
            } else if (g_looks.ready && g_looks.ready(cls, key)) {
                char buf[64];
                std::snprintf(buf, sizeof buf, "%.*s_%05X.FTX", int(std::strlen(info->ftx) - 4), info->ftx, unsigned(key));
                name = intern(buf);
            } else {
                why = "look not built yet";
            }
        }
    }
    const bool custom = name != nullptr;
    if (!name) name = orig(0);
    std::string& last = g_last_body[player];
    if (last != name) {
        last = name;
        std::fprintf(stderr, "custom_colours: player %p (class %d, colour 5) body %s%s%s\n", reinterpret_cast<void*>(player), cls, name,
                     custom ? "" : " = default skin: ", custom ? "" : why);
    }
    return name;
}

// P1: Player::MbsName (vt+0xa78 in the 8 player vtables; 0x285be0), rdi = player. Headgear choice -> the bank alias,
// but only once the look is built AND the alias is loaded: Player_BindOwnSprite 0x29ffc0 looks the bank up by this
// name, so a name handed out must already be loaded. Until then the plain bank (default skin) and the alias is
// requested (preloaded) so it is there at the next transition, where refresh_player() re-binds.
DCP_SYSV const char* bank_for_player(uint64_t player) {
    const char* base = reinterpret_cast<const char*>(reinterpret_cast<F1>(g_base + kMbsName)(player));
    uint64_t info_p = readable(player + kPlayerInfo, 8) ? rd<uint64_t>(player + kPlayerInfo) : 0;
    const int cls = readable(info_p + kInfoClass, 1) ? rd<int8_t>(info_p + kInfoClass) : -1;
    ClassInfo* cinfo = class_info(cls);
    if (!base || !cinfo || !cinfo->headgear) return base;
    std::lock_guard<std::recursive_mutex> lk(g_mu);
    ClassInfo* info = nullptr;
    Choice c;
    const char* name = base;
    if (player_choice(player, &info, &c) && info == cinfo && c.helmet_off) {
        std::string s = base;
        const size_t dot = s.rfind('.');
        if (dot != std::string::npos) {
            const char* alias = intern(s.substr(0, dot) + helmet_off::kAliasTag + s.substr(dot));
            const uint64_t res = held(alias);  // preload
            const bool loaded = readable(res + kResLoaded, 1) && (rd<uint8_t>(res + kResLoaded) & 1);
            const uint32_t key = look_key(*info, c);
            if (key && g_looks.prepare) g_looks.prepare(cls, key);
            const bool ready = !key || (g_looks.ready && g_looks.ready(cls, key));
            if (loaded && ready) name = alias;
        }
    }
    std::string& last = g_last_bank[player];
    if (last != name) {
        last = name;
        if (g_log || name != base) std::fprintf(stderr, "custom_colours: player %p bank %s\n", reinterpret_cast<void*>(player), name);
    }
    return name;
}

// Requests `name` once and keeps that reference; returns the resource. g_mu held.
uint64_t held(const char* name) {
    auto it = g_held.find(name);
    if (it != g_held.end()) return it->second;
    uint64_t mgr = rd<uint64_t>(reinterpret_cast<F1>(g_base + kResMgr)(0) + 0x48);
    uint64_t res = reinterpret_cast<F2>(g_base + kResRequest)(mgr, reinterpret_cast<uint64_t>(name));
    g_held[name] = res;
    if (g_log) std::fprintf(stderr, "custom_colours: requested bank %s (resource %p)\n", name, reinterpret_cast<void*>(res));
    return res;
}

// P3: replaces `call [rax+0x8b0]` (RefreshAppearance) at the four CUSTOMSET refresh calls, rdi = player. A player whose
// main anim holds another bank than bank_for_player() names is re-bound first (Player_BindOwnSprite 0x29ffc0, as the
// game's frog restore does at 0xcf935 before its refresh), once that bank is loaded; not loaded yet = next transition.
// A look still building at scene setup (straight from loading a save, the class tables are cold: ~0.5 s on a fast
// PC) would keep the default skin until the next transition, so this refresh waits for it (bounded).
void wait_for_look(uint64_t player) {
    int cls = -1;
    uint32_t key = 0;
    {
        std::lock_guard<std::recursive_mutex> lk(g_mu);
        ClassInfo* info = nullptr;
        Choice c;
        if (!g_looks.prepare || !g_looks.ready || !player_choice(player, &info, &c)) return;
        key = look_key(*info, c);
        if (!key) return;
        cls = info->game_class;
        g_looks.prepare(cls, key);
    }
    const auto t0 = std::chrono::steady_clock::now();
    auto ms = [&] { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count(); };
    while (!g_looks.ready(cls, key)) {
        if (ms() > 4000) {
            std::fprintf(stderr, "custom_colours: player %p look %05x still building after 4 s, default skin until the next transition\n",
                         reinterpret_cast<void*>(player), unsigned(key));
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    if (const long long w = ms())
        std::fprintf(stderr, "custom_colours: player %p waited %lld ms for look %05x\n", reinterpret_cast<void*>(player), w, unsigned(key));
}

DCP_SYSV uint64_t refresh_player(uint64_t player) {
    wait_for_look(player);
    {
        std::lock_guard<std::recursive_mutex> lk(g_mu);
        const uint64_t anim = player + kPlayerAnim;
        const uint64_t cur = readable(anim + kAnimMbs, 8) ? rd<uint64_t>(anim + kAnimMbs) : 0;
        const char* want = readable(rd<uint64_t>(player), 0xa80) ? reinterpret_cast<const char*>(
                               reinterpret_cast<F1>(rd<uint64_t>(rd<uint64_t>(player) + 0xa78))(player)) : nullptr;
        // Only a change between a class bank and its alias (a frog's FROG00.MBS etc. is left alone).
        auto plain = [](const char* s, size_t n) {
            std::string r(s + after_slash(s, n), s + n);
            for (auto& ch : r) ch = char(std::tolower(static_cast<unsigned char>(ch)));
            const size_t t = r.rfind(helmet_off::kAliasTag);
            if (t != std::string::npos && t + std::strlen(helmet_off::kAliasTag) == r.rfind('.')) r.erase(t, std::strlen(helmet_off::kAliasTag));
            return r;
        };
        if (cur && readable(cur + 0xd8, 0x20) && want) {
            auto [k, kn] = std_string(cur + 0xd8);
            const size_t ks = after_slash(k, kn);
            const size_t wn = std::strlen(want), ws = after_slash(want, wn);
            if (k && (kn - ks != wn - ws || strncasecmp(k + ks, want + ws, wn - ws)) && plain(k, kn) == plain(want, wn)) {
                uint64_t res = held(want);
                const bool loaded = readable(res + kResLoaded, 1) && (rd<uint8_t>(res + kResLoaded) & 1);
                std::fprintf(stderr, "custom_colours: player %p bank %.*s -> %s: %s\n", reinterpret_cast<void*>(player), int(kn), k, want,
                             loaded ? "re-bound" : "not loaded yet, next transition");
                if (loaded) reinterpret_cast<F1>(g_base + kBindSprite)(player);
            }
        }
    }
    return reinterpret_cast<F1>(rd<uint64_t>(rd<uint64_t>(player) + 0x8b0))(player);
}

// P4: replaces `call 0x56e520` at 0x58677a. 0x52a30 / 0x53170 look a sprite's sound timeline up by the bound bank's
// resource name (OTHER/DRACRO.OTB chunk "FIGHTER00.MBS" -> emitter anim+0x250 +0x28, played by 0x586d60). An alias
// bank has no chunk, so a player with the headgear alias lost every motion sound (grunts, voices, swings): read the
// alias as its plain bank (same file, same motions).
DCP_SYSV uint64_t otb_find(uint64_t otb, const char* key) {
    char buf[128];
    const size_t t = std::strlen(helmet_off::kAliasTag), n = key ? std::strlen(key) : 0;
    if (n > t + 4 && n < sizeof buf && strncasecmp(key + n - 4, ".mbs", 4) == 0 && strncasecmp(key + n - 4 - t, helmet_off::kAliasTag, t) == 0) {
        std::memcpy(buf, key, n - 4 - t);
        std::memcpy(buf + n - 4 - t, key + n - 4, 5);  // ".mbs" + NUL
        if (g_log) std::fprintf(stderr, "custom_colours: sound table of %s read as %s\n", key, buf);
        key = buf;
    }
    return reinterpret_cast<F2>(g_base + kOtbFind)(otb, reinterpret_cast<uint64_t>(key));
}

// ---- hooks: menu --------------------------------------------------------------------------------------------------

void set_str(uint64_t text, const char* s) {
    reinterpret_cast<F2>(g_base + kSetMsgId)(text, uint64_t(int64_t(-1)));
    reinterpret_cast<F2>(g_base + kSetString)(text, reinterpret_cast<uint64_t>(s));
    reinterpret_cast<F1>(g_base + kTextRefresh)(text);
}
void set_id(uint64_t text, int id) {
    reinterpret_cast<F2>(g_base + kSetMsgId)(text, uint64_t(int64_t(id)));
    reinterpret_cast<F1>(g_base + kTextRefresh)(text);
}
uint64_t row(uint64_t list, int i) { return reinterpret_cast<F2>(g_base + kGetItem)(list, uint64_t(i)); }
void se(uint64_t list, int id) {
    uint64_t vt = rd<uint64_t>(list);
    reinterpret_cast<F2>(rd<uint64_t>(vt + 0xb0))(list, uint64_t(id));
}

DCP_SYSV void custom_text(uint64_t text, uint64_t hero) {
    if (rd<uint8_t>(hero + kHeroColour) != kSpriteColour) return set_str(text, "Customize");
    set_str(text, g_sprite_state(rd<int8_t>(hero + kHeroClass)) < 0 ? "Custom Sprite (none)" : "Custom Sprite");
}

// Page rows, same order for every class: the headgear toggle, headgear colour, hair, clothes top to bottom, skin, Back. The list shows only those; 0x3a0bd0 sets 8 again.
void set_row_count(uint64_t list, int n) {
    reinterpret_cast<F2>(rd<uint64_t>(rd<uint64_t>(list) + 0xe0))(list, uint64_t(n));
}

void text_value(uint64_t list, int r) {
    uint64_t it = row(list, r);
    ClassInfo* info = custom_class(list + kListHero);
    if (!it || !info) return;
    const int first = info->headgear ? 1 : 0;
    if (r < first) set_str(it + kRowValue, bool(g_menu.work.helmet_off) != info->headgear_adds ? "Off" : "On");
    else if (r < first + info->colour_rows) set_id(it + kRowValue, info->colour_names + g_menu.work.el[info->row_el[r - first]]);
}

// Row 0's value is the name: 0x3a0bd0 gives it font 3 (0x6b9d0, text+0x200) and its own style (0x3a0f8b..0x3a0fe8).
// On the page it takes row 1's look; the 0x3a0bd0 call in leave_page puts the name style back.
void plain_row0_value(uint64_t list) {
    uint64_t r0 = row(list, 0), r1 = row(list, 1);
    if (!r0 || !r1) return;
    uint64_t to = r0 + kRowValue, from = r1 + kRowValue;
    for (uint32_t o : {0xf4u, 0xf8u, 0x130u, 0x134u, 0x138u, 0x13cu}) wr<uint32_t>(to + o, rd<uint32_t>(from + o));
    reinterpret_cast<F2>(g_base + kSetFont)(to, rd<uint32_t>(from + 0x200));
}

void enter_page(uint64_t list) {
    ClassInfo* info = custom_class(list + kListHero);
    if (!info) return;
    g_menu.custom = true;
    plain_row0_value(list);
    const int n = info->colour_rows;
    const int first = info->headgear ? 1 : 0, back = first + n;
    for (int r = 0; r < 8; ++r) {
        uint64_t it = row(list, r);
        if (!it) continue;
        if (r >= 3 && r <= 6) set_str(it + kRowMessage, "");
        set_str(it + kRowLabel, r < first ? info->headgear : r < back ? info->rows[r - first] : "");
        if (r >= back) set_str(it + kRowValue, r == back ? "Back" : "");
        set_str(it + kRowArrows, r < back ? kArrows : "");
        if (r < back) text_value(list, r);
    }
    set_row_count(list, back + 1);
    wr<int32_t>(list + kListCursor, 0);
    std::fprintf(stderr, "custom_colours: Customize page opened (hero uid %d)\n", g_menu.uid);
}

void leave_page(uint64_t list) {
    g_menu.custom = false;
    reinterpret_cast<F2>(g_base + kRefreshRows)(list, list + kListHero);  // the game's own texts for every row
    for (int r : {0, 3, 4, 5, 6, 7})
        if (uint64_t it = row(list, r)) {
            if (r >= 3 && r <= 6) set_str(it + kRowValue, "");
            set_str(it + kRowArrows, "");
        }
    wr<int32_t>(list + kListCursor, 1);
    std::fprintf(stderr, "custom_colours: Customize page closed\n");
}

DCP_SYSV int32_t row_input(uint64_t list, uint32_t left, uint32_t right, uint32_t confirm) {
    std::lock_guard<std::recursive_mutex> lk(g_mu);
    const uint64_t now = hle::vblank_count(), hero = list + kListHero;
    if (!g_menu.open || list != g_menu.list)  // a second player's screen: the game's own row input only
        return int32_t(reinterpret_cast<F4>(g_base + kRowInput)(list, left & 0xff, right & 0xff, confirm & 0xff));
    if (g_menu.custom && now - g_menu.last > 3) leave_page(list);  // another state ran (test play ...): the page is gone
    g_menu.last = now;
    int32_t r = -1;
    if (!g_menu.custom) {
        r = int32_t(reinterpret_cast<F4>(g_base + kRowInput)(list, left & 0xff, right & 0xff, confirm & 0xff));
        if ((confirm & 0xff) && rd<int32_t>(list + kListCursor) == 1 && custom_class(hero)) {
            se(list, kSeConfirm);
            enter_page(list);
            r = -1;
        }
    } else {
        const int cur = rd<int32_t>(list + kListCursor);
        const int d = (right & 0xff) ? 1 : (left & 0xff) ? -1 : 0;
        ClassInfo* info = custom_class(hero);
        const int n = info ? info->colour_rows : 0;
        const int first = info && info->headgear ? 1 : 0, back = first + n;
        if (d && cur >= first && cur < back) {
            int8_t& v = g_menu.work.el[info->row_el[cur - first]];
            v = int8_t((v + d + 5) % 5);
            text_value(list, cur);
            se(list, kSeMove);
        } else if (d && info && cur >= 0 && cur < first) {
            g_menu.work.helmet_off = !g_menu.work.helmet_off;
            text_value(list, cur);
            se(list, kSeMove);
        } else if ((confirm & 0xff) && info && cur == back) {
            se(list, kSeConfirm);
            leave_page(list);
        }
    }
    refresh();
    return r;
}

DCP_SYSV int32_t list_update(uint64_t list) {
    uint64_t fn = rd<uint64_t>(rd<uint64_t>(list) + 0x178);
    int32_t r = int32_t(reinterpret_cast<F1>(fn)(list));
    if (r == -2) {
        std::lock_guard<std::recursive_mutex> lk(g_mu);
        if (g_menu.custom && g_menu.list == list) {
            leave_page(list);
            return -1;
        }
    }
    return r;
}

// The screen's first frame: 0x3a0bd0 copies the hero into the list, then the session's choice is that hero's saved one.
DCP_SYSV void session_open(uint64_t list, uint64_t hero) {
    reinterpret_cast<F2>(g_base + kRefreshRows)(list, hero);
    std::lock_guard<std::recursive_mutex> lk(g_mu);
    if (g_menu.open && g_menu.custom && g_menu.list != list) leave_page(g_menu.list);
    g_menu = Menu{};
    g_menu.list = list;
    g_menu.open = true;
    g_menu.last = hle::vblank_count();
    g_menu.uid = rd<int32_t>(list + kListHero + kHeroUid);
    g_menu.work = g_menu.uid != -1 ? saved_choice(g_menu.uid) : Choice{};
    g_ctx = rd<uint64_t>(list + kListCtx);
    if (g_sprite) g_sprite_prepare(rd<int8_t>(list + kListHero + kHeroClass));  // "Custom Sprite (none)" known early
    if (g_log) std::fprintf(stderr, "custom_colours: screen opened, hero uid %d\n", g_menu.uid);
    refresh();
}

// After the screen: show what the hero now has (the list preview does not reload for an unchanged colour).
void show_after_close(uint64_t list) {
    uint64_t hero = list + kListHero;
    ClassInfo* who = custom_class(hero);
    if (!who) return push(nullptr, nullptr);
    Choice c = saved_choice(rd<int32_t>(hero + kHeroUid));
    push(who, &c);
}

DCP_SYSV int32_t states(uint64_t menu, uint64_t arg) {
    int32_t r = int32_t(reinterpret_cast<F2>(g_base + kStates)(menu, arg));
    if (r == 0 || r == 1) {
        std::lock_guard<std::recursive_mutex> lk(g_mu);
        uint64_t list = menu + 0xf60;
        if (g_menu.list == list && g_menu.open) {
            g_menu.open = g_menu.custom = false;
            if (g_log) std::fprintf(stderr, "custom_colours: screen closed (%s)\n", r ? "commit" : "discard");
            if (r == 0) show_after_close(list);  // commit does this after saving
        }
    }
    return r;
}

DCP_SYSV void commit(uint64_t list, uint64_t slot) {
    reinterpret_cast<F2>(g_base + kCommit)(list, slot);
    std::lock_guard<std::recursive_mutex> lk(g_mu);
    if (list != g_menu.list) return;
    uint64_t hero = list + kListHero;
    int32_t uid = rd<int32_t>(hero + kHeroUid);
    if (uid == -1 || uid == 0) {  // a new hero: commit wrote it to heroes[slot]
        uint64_t ctx = rd<uint64_t>(list + kListCtx);
        uint64_t file = reinterpret_cast<F1>(g_base + kSaveFile)(rd<uint64_t>(ctx + 0xe8));
        if (uint32_t(slot) < uint32_t(kHeroCount)) uid = rd<int32_t>(file + kFileHeroes + uint64_t(uint32_t(slot)) * kHeroSize + kHeroUid);
    }
    if (uid == -1) return;
    load_saved();
    if (!custom_class(hero) && !g_saved.count(uid)) return show_after_close(list);
    g_saved[uid] = pack(g_menu.work);
    write_saved();
    if (ClassInfo* who = custom_class(hero)) prepare_look(*who, g_menu.work);  // shown in game from the next scene setup
    std::fprintf(stderr, "custom_colours: hero uid %d saved: %05x (colour %u) -> %s\n", uid, pack(g_menu.work),
                 rd<uint8_t>(hero + kHeroColour), sidecar().c_str());
    show_after_close(list);
}

// ---- install ------------------------------------------------------------------------------------------------------

void write_code(uint8_t* at, const uint8_t* bytes, size_t n) {  // patch sites are in the r-x text segment
    uint64_t lo = reinterpret_cast<uint64_t>(at) & ~0xfffull, hi = (reinterpret_cast<uint64_t>(at) + n + 0xfff) & ~0xfffull;
    mprotect(reinterpret_cast<void*>(lo), hi - lo, PROT_READ | PROT_WRITE | PROT_EXEC);
    std::memcpy(at, bytes, n);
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

void write_data(void* at, const void* bytes, size_t n) {  // vtable slots: the page may be r-- or rw- (loader/elf.cpp);
    // left rw- afterwards, so a writable data page never turns read-only under the game
    uint64_t lo = reinterpret_cast<uint64_t>(at) & ~0xfffull, hi = (reinterpret_cast<uint64_t>(at) + n + 0xfff) & ~0xfffull;
    mprotect(reinterpret_cast<void*>(lo), hi - lo, PROT_READ | PROT_WRITE);
    std::memcpy(at, bytes, n);
}

struct Emit {
    uint8_t* p;
    void b(std::initializer_list<uint8_t> v) { for (uint8_t x : v) *p++ = x; }
    void q(uint64_t v) { std::memcpy(p, &v, 8), p += 8; }
    void jmp_abs(uint64_t to) { b({0xff, 0x25, 0, 0, 0, 0}), q(to); }  // jmp [rip+0]
    void mov_rax(uint64_t v) { b({0x48, 0xb8}), q(v); }
    void class_max() {  // ecx = (byte [r13+0x1bcf] is a Customize class) ? 5 (6 with Custom Sprite) : 4   (working hero class, menu+0x1ba8+0x27)
        b({0xb9, 0x04, 0, 0, 0});
        for (int k = 0; k < kClassCount; ++k) {  // cmp class; je five, the last one jne done
            const bool last = k == kClassCount - 1;
            b({0x41, 0x80, 0xbd, 0xcf, 0x1b, 0x00, 0x00, uint8_t(kClasses[k].game_class), uint8_t(last ? 0x75 : 0x74),
               uint8_t(last ? 0x05 : (kClassCount - 1 - k) * 10)});
        }
        b({0xb9, uint8_t(g_sprite ? kSpriteColour : kCustomColour), 0, 0, 0});                       // five: ; done:
    }
};

bool rel32(uint8_t* out, const uint8_t* to, const uint8_t* next) {
    int64_t r = int64_t(to - next);
    if (r != int32_t(r)) return false;
    int32_t v = int32_t(r);
    std::memcpy(out, &v, 4);
    return true;
}

bool call_to(uint8_t* base, uint32_t site, uint32_t target) {  // site holds `call target`
    uint8_t want[5] = {0xe8};
    rel32(want + 1, base + target, base + site + 5);
    return std::memcmp(base + site, want, 5) == 0;
}

bool slot_is(uint8_t* base, uint32_t slot, uint32_t fn) {  // a vtable slot (relocated at load) holds image+fn
    return readable(reinterpret_cast<uint64_t>(base + slot), 8) && rd<uint64_t>(reinterpret_cast<uint64_t>(base + slot)) == g_base + fn;
}
void set_slot(uint8_t* base, uint32_t slot, uint64_t fn) {  // vtables are in the read-only data segment
    write_data(base + slot, &fn, 8);
}

// Per player / online (H1 0x31344, H2 0x4376e8, H3 0x437614, H4 vt+0xac8, P1 vt+0xa78, P3 CUSTOMSET refresh calls).
// Relays at page+0x300.. (relay page of install()). Skipped as a whole when any site differs.
void install_players(uint8_t* base, uint8_t* page) {
    static const uint8_t kLoad[] = {0xc4, 0xc1, 0x7c, 0x10, 0x8e, 0x16, 0x01, 0x00, 0x00};  // vmovups ymm1,[r14+0x116]
    static const uint8_t kStore[] = {0xc5, 0xfc, 0x11, 0x8d, 0x66, 0xdd, 0xff, 0xff};      // vmovups [rbp-0x229a],ymm1
    static const uint8_t kAfter[] = {0x48, 0x8d, 0x5d, 0x80, 0x31, 0xd2};                  // lea rbx,[rbp-0x80] ; xor edx,edx
    static const uint8_t kDedupeBytes[] = {0x80, 0xbc, 0x05, 0x70, 0xff, 0xff, 0xff, 0x00, 0x74, 0x35};  // cmp [rbp+rax-0x90],0 ; je
    static const uint8_t kRefreshBytes[] = {0xff, 0x90, 0xb0, 0x08, 0x00, 0x00};           // call [rax+0x8b0]
    bool ok = !std::memcmp(base + kReqCopyLoad, kLoad, sizeof kLoad) && !std::memcmp(base + kReqCopyStore, kStore, sizeof kStore) &&
              call_to(base, kReqMemcpyCall, kMemcpy) && call_to(base, kAssignCall, kAssign) &&
              !std::memcmp(base + kAfterAssign, kAfter, sizeof kAfter) && !std::memcmp(base + kDedupe, kDedupeBytes, sizeof kDedupeBytes);
    for (uint32_t c : kRefreshCalls) {
        const uint8_t* mv = base + c - 3;  // mov rdi,r14 / mov rdi,rbx
        ok = ok && !std::memcmp(base + c, kRefreshBytes, 6) &&
             ((mv[0] == 0x4c && mv[1] == 0x89 && mv[2] == 0xf7) || (mv[0] == 0x48 && mv[1] == 0x89 && mv[2] == 0xdf));
    }
    for (uint32_t s : kBodyVtSlots) ok = ok && slot_is(base, s, kBodyFn);
    ok = ok && slot_is(base, kBodyVtFighter, kBodyFnFighter);
    for (uint32_t s : kMbsVtSlots) ok = ok && slot_is(base, s, kMbsName);
    ok = ok && call_to(base, kOtbFindCall, kOtbFind);
    if (!ok || !g_looks.key || !g_looks.prepare || !g_looks.ready) {
        std::fprintf(stderr, "custom_colours: per-player / online hooks NOT installed (unexpected bytes); colour 5 shows as before\n");
        return;
    }
    uint8_t *K = page + 0x300, *L = page + 0x340, *M = page + 0x3a0, *N = page + 0x400, *P = page + 0x440;
    Emit m{K};
    // K (H1): mov rcx,r14 (hero) ; lea r8,[rbp-0x229a] (request hero +0x116) ; jmp inject(dst, src, n, hero, pad)
    m.b({0x4c, 0x89, 0xf1, 0x4c, 0x8d, 0x85, 0x66, 0xdd, 0xff, 0xff});
    m.mov_rax(reinterpret_cast<uint64_t>(&inject)), m.b({0xff, 0xe0});
    // L (H2, jumped to from 0x4376e8, rsp 16-aligned): mov rdi,r14 ; mov esi,r13d ; call learn ; the two moved
    // instructions ; jmp 0x4376ee
    m.p = L;
    m.b({0x4c, 0x89, 0xf7, 0x44, 0x89, 0xee});
    m.mov_rax(reinterpret_cast<uint64_t>(&learn)), m.b({0xff, 0xd0});
    m.b({0x48, 0x8d, 0x5d, 0x80, 0x31, 0xd2}), m.jmp_abs(g_base + kAfterAssignCont);
    // M (H3, rax = the new player's colour): cmp rax,5 ; jae keep ; cmp byte [rbp+rax-0x90],0 ; je keep ;
    // jmp 0x43761e (pick a free colour) ; keep: jmp 0x437653 (al = its own colour)
    m.p = M;
    m.b({0x48, 0x83, 0xf8, 0x05, 0x73, 0x18, 0x80, 0xbc, 0x05, 0x70, 0xff, 0xff, 0xff, 0x00, 0x74, 0x0e});
    m.jmp_abs(g_base + kDedupeConflict), m.jmp_abs(g_base + kDedupeKeep);
    // N (P3, rdi = player): jmp refresh_player
    m.p = N, m.mov_rax(reinterpret_cast<uint64_t>(&refresh_player)), m.b({0xff, 0xe0});
    // P (P4, call from 0x58677a): jmp otb_find
    m.p = P, m.mov_rax(reinterpret_cast<uint64_t>(&otb_find)), m.b({0xff, 0xe0});
    uint8_t cK[5] = {0xe8}, jL[6] = {0xe9, 0, 0, 0, 0, 0x90}, jM[10] = {0xe9, 0, 0, 0, 0, 0x90, 0x90, 0x90, 0x90, 0x90}, cN[4][6], cP[5] = {0xe8};
    bool rel = rel32(cK + 1, K, base + kReqMemcpyCall + 5) && rel32(jL + 1, L, base + kAfterAssign + 5) &&
               rel32(jM + 1, M, base + kDedupe + 5);
    for (int i = 0; i < 4; ++i) {
        cN[i][0] = 0xe8, cN[i][5] = 0x90;
        rel = rel && rel32(cN[i] + 1, N, base + kRefreshCalls[i] + 5);
    }
    rel = rel && rel32(cP + 1, P, base + kOtbFindCall + 5);
    if (!rel) { std::fprintf(stderr, "custom_colours: per-player relay out of rel32 range; not installed\n"); return; }
    write_code(base + kReqMemcpyCall, cK, sizeof cK);
    write_code(base + kAfterAssign, jL, sizeof jL);
    write_code(base + kDedupe, jM, sizeof jM);
    for (int i = 0; i < 4; ++i) write_code(base + kRefreshCalls[i], cN[i], 6);
    write_code(base + kOtbFindCall, cP, sizeof cP);
    for (uint32_t s : kBodyVtSlots) set_slot(base, s, reinterpret_cast<uint64_t>(&body_for_player));
    set_slot(base, kBodyVtFighter, reinterpret_cast<uint64_t>(&body_for_player));
    for (uint32_t s : kMbsVtSlots) set_slot(base, s, reinterpret_cast<uint64_t>(&bank_for_player));
    helmet_off::set_per_player(true);
    std::fprintf(stderr, "custom_colours: per-player looks installed (online block in the create-player request, machine nonce %08x)\n",
                 unsigned(g_nonce));
}

}  // namespace

uint32_t pack(const Choice& c) {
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

uint32_t machine_nonce() { return g_nonce; }
uint32_t block_check(int cls, int32_t uid, uint32_t choice, uint32_t nonce) { return check_of(cls, uid, choice, nonce); }

void install(uint8_t* base, PlanSink sink, const Looks& looks) {
    if (const char* e = std::getenv("DCP_CUSTOMIZE"); e && std::strcmp(e, "0") == 0) {
        std::fprintf(stderr, "custom_colours: off (DCP_CUSTOMIZE=0)\n");
        return;
    }
    g_base = reinterpret_cast<uint64_t>(base), g_sink = sink, g_looks = looks;
    g_sprite_prepare = looks.sprite_prepare, g_sprite_state = looks.sprite_state;
    g_sprite = g_sprite_prepare && g_sprite_state;
    for (const auto& c : kClasses) {  // "PLAYER/FIGHTER05.FTX" -> "PLAYER/FIGHTER06.FTX"
        char* d = g_sprite_ftx[c.game_class];
        std::snprintf(d, sizeof g_sprite_ftx[0], "%s", c.ftx);
        if (const size_t n = std::strlen(d); n > 6) d[n - 5] = '6';
    }
    {
        uint64_t t = uint64_t(std::chrono::steady_clock::now().time_since_epoch().count());
        uint64_t w = uint64_t(std::chrono::system_clock::now().time_since_epoch().count());
        g_nonce = check_of(0, int32_t(getpid()), uint32_t(t), uint32_t(t >> 32) ^ uint32_t(w));
        if (!g_nonce) g_nonce = 1;
    }
    const char* lg = std::getenv("DCP_CUSTOMIZE_LOG");
    g_log = lg && *lg && *lg != '0';
    g_helmet_env = helmet_off::enabled(0);

    static const uint8_t kBodyBytes[] = {0x31, 0xc0, 0x89, 0xf9, 0x83, 0xff, 0x05};
    static const uint8_t kWrapDecBytes[] = {0xb1, 0x04, 0x84, 0xc0, 0x74, 0x0d, 0xff, 0xc8};
    static const uint8_t kWrapCmpBytes[] = {0x83, 0xf8, 0x04, 0x7f, 0x04, 0x88, 0xc1, 0xeb, 0x02, 0x31, 0xc9};
    static const uint8_t kValueBytes[] = {0x49, 0x8d, 0x9f, 0xf0, 0x07, 0x00, 0x00, 0x48, 0x89, 0xdf};
    static const uint8_t kListUpdBytes[] = {0xff, 0x90, 0x78, 0x01, 0x00, 0x00};
    if (std::memcmp(base + kBodyName, kBodyBytes, sizeof kBodyBytes) || !call_to(base, kSetPathCall, kSetPath) ||
        std::memcmp(base + kWrapDec, kWrapDecBytes, sizeof kWrapDecBytes) ||
        std::memcmp(base + kWrapCmp, kWrapCmpBytes, sizeof kWrapCmpBytes) ||
        std::memcmp(base + kValueText, kValueBytes, sizeof kValueBytes) || !call_to(base, kRowInputCall, kRowInput) ||
        std::memcmp(base + kListUpdateCall, kListUpdBytes, sizeof kListUpdBytes) || !call_to(base, kCommitCall, kCommit) ||
        !call_to(base, kOpenCallOld, kRefreshRows) || !call_to(base, kOpenCallNew, kRefreshRows) || !call_to(base, kStatesCall, kStates)) {
        std::fprintf(stderr, "custom_colours: unexpected bytes at a hook site; not installed\n");
        return;
    }
    uint8_t* page = alloc_near(g_base + 0x1500000, 0x1000);
    if (!page) { std::fprintf(stderr, "custom_colours: no relay memory near the image; not installed\n"); return; }
    uint8_t *A = page, *B = page + 0x80, *D0 = page + 0xa0, *D1 = page + 0x100, *E = page + 0x180, *F = page + 0x200,
            *G = page + 0x220, *H = page + 0x240, *I = page + 0x260, *J = page + 0x280;
    Emit m{A};
    // A: body name. push rdi ; push rsi ; sub rsp,8 ; call body_name ; restore ; rax ? ret : original entry
    // (rdx = the return address, rcx = r14: for the HeroPreview call at 0x39f511 r14 is the preview, +0xa8 its hero)
    m.b({0x57, 0x56, 0x48, 0x8b, 0x54, 0x24, 0x10, 0x4c, 0x89, 0xf1, 0x48, 0x83, 0xec, 0x08});
    m.mov_rax(reinterpret_cast<uint64_t>(&body_name)), m.b({0xff, 0xd0});
    m.b({0x48, 0x83, 0xc4, 0x08, 0x5e, 0x5f, 0x48, 0x85, 0xc0, 0x74, 0x01, 0xc3});
    g_orig_body = reinterpret_cast<uint64_t>(m.p);  // the original entry, for callers that skip body_name()
    m.b({0x31, 0xc0, 0x89, 0xf9, 0x83, 0xff, 0x05}), m.jmp_abs(g_base + kBodyNameCont);
    m.p = B, m.mov_rax(reinterpret_cast<uint64_t>(&on_set_path)), m.b({0xff, 0xe0});
    // D0 (decrement, al = old colour): 0 -> max; else dec eax and D1
    m.p = D0;
    m.b({0x84, 0xc0, 0x75, 0x00});
    uint8_t* jne = m.p - 1;
    m.class_max(), m.jmp_abs(g_base + kWrapDone);
    *jne = uint8_t(m.p - (jne + 1));
    m.b({0xff, 0xc8, 0xeb, 0x00});  // dec eax ; jmp D1
    uint8_t* jd1 = m.p - 1;
    *jd1 = uint8_t(D1 - (jd1 + 1));
    // D1 (eax = candidate): > max -> 0, else cl = al
    m.p = D1;
    m.class_max();
    m.b({0x39, 0xc8, 0x7f, 0x10, 0x88, 0xc1}), m.jmp_abs(g_base + kWrapDone);  // cmp eax,ecx ; jg zero ; mov cl,al
    m.b({0x31, 0xc9}), m.jmp_abs(g_base + kWrapDone);                          // zero: xor ecx,ecx
    // E: Color value text; colour 5 -> "Customize"
    m.p = E;
    m.b({0x49, 0x8d, 0x9f, 0xf0, 0x07, 0x00, 0x00});        // lea rbx,[r15+0x7f0]
    m.b({0x48, 0x8b, 0x85, 0x98, 0xfc, 0xff, 0xff});        // mov rax,[rbp-0x368] (hero)
    m.b({0x80, 0x78, kHeroColour, kCustomColour, 0x74, uint8_t(g_sprite ? 0x14 : 0x0e)});  // cmp byte [rax+0x28],5 ; je custom
    if (g_sprite) m.b({0x80, 0x78, kHeroColour, kSpriteColour, 0x74, 0x0e});           // cmp byte [rax+0x28],6 ; je custom
    m.jmp_abs(g_base + kValueTextId);
    // custom: custom_text(text = rbx, hero = rax)
    m.b({0x48, 0x89, 0xdf, 0x48, 0x89, 0xc6}), m.mov_rax(reinterpret_cast<uint64_t>(&custom_text)), m.b({0xff, 0xd0});
    m.jmp_abs(g_base + kValueTextRefresh);
    m.p = F, m.mov_rax(reinterpret_cast<uint64_t>(&row_input)), m.b({0xff, 0xe0});
    m.p = G, m.mov_rax(reinterpret_cast<uint64_t>(&list_update)), m.b({0xff, 0xe0});
    m.p = H, m.mov_rax(reinterpret_cast<uint64_t>(&commit)), m.b({0xff, 0xe0});
    m.p = I, m.mov_rax(reinterpret_cast<uint64_t>(&session_open)), m.b({0xff, 0xe0});
    m.p = J, m.mov_rax(reinterpret_cast<uint64_t>(&states)), m.b({0xff, 0xe0});
    if (const char* d = std::getenv("DCP_CUSTOMIZE_DUMP"); d && *d && *d != '0') {
        std::fprintf(stderr, "custom_colours: relays ");
        for (int i = 0; i < 0x260; ++i) std::fprintf(stderr, "%02x%s", page[i], (i & 0x1f) == 0x1f ? " | " : "");
        std::fprintf(stderr, "\n");
    }

    uint8_t jA[7] = {0xe9, 0, 0, 0, 0, 0x66, 0x90}, cB[5] = {0xe8}, jD0[5] = {0xe9}, jD1[5] = {0xe9},
            jE[7] = {0xe9, 0, 0, 0, 0, 0x66, 0x90}, cF[5] = {0xe8}, cG[6] = {0xe8, 0, 0, 0, 0, 0x90}, cH[5] = {0xe8},
            cOld[5] = {0xe8}, cNew[5] = {0xe8}, cSt[5] = {0xe8};
    if (!rel32(jA + 1, A, base + kBodyName + 5) || !rel32(cB + 1, B, base + kSetPathCall + 5) ||
        !rel32(jD0 + 1, D0, base + kWrapDec + 5) || !rel32(jD1 + 1, D1, base + kWrapCmp + 5) ||
        !rel32(jE + 1, E, base + kValueText + 5) || !rel32(cF + 1, F, base + kRowInputCall + 5) ||
        !rel32(cG + 1, G, base + kListUpdateCall + 5) || !rel32(cH + 1, H, base + kCommitCall + 5) ||
        !rel32(cOld + 1, I, base + kOpenCallOld + 5) || !rel32(cNew + 1, I, base + kOpenCallNew + 5) ||
        !rel32(cSt + 1, J, base + kStatesCall + 5)) {
        std::fprintf(stderr, "custom_colours: relay out of rel32 range; not installed\n");
        return;
    }
    // FTX resource vtables: every slot holding FtxBank_Update
    int slots = 0;
    for (uint32_t vt : kFtxVtables)
        for (uint32_t off = 0; off < 0x200; off += 8) {
            uint64_t* s = reinterpret_cast<uint64_t*>(base + vt + off);
            if (!readable(reinterpret_cast<uint64_t>(s), 8) || *s != g_base + kFtxUpdate) continue;
            uint64_t fn = reinterpret_cast<uint64_t>(&ftx_update);
            write_data(s, &fn, 8);
            ++slots;
        }
    if (!slots) { std::fprintf(stderr, "custom_colours: FTX resource vtables not found; not installed\n"); return; }
    write_code(base + kBodyName, jA, sizeof jA);
    write_code(base + kSetPathCall, cB, sizeof cB);
    write_code(base + kWrapDec, jD0, sizeof jD0);
    write_code(base + kWrapCmp, jD1, sizeof jD1);
    write_code(base + kValueText, jE, sizeof jE);
    write_code(base + kRowInputCall, cF, sizeof cF);
    write_code(base + kListUpdateCall, cG, sizeof cG);
    write_code(base + kCommitCall, cH, sizeof cH);
    write_code(base + kOpenCallOld, cOld, sizeof cOld);
    write_code(base + kOpenCallNew, cNew, sizeof cNew);
    write_code(base + kStatesCall, cSt, sizeof cSt);
    std::fprintf(stderr, "custom_colours: installed (colour 5 = Customize for all six classes%s; %d FTX vtable slot(s); choices in %s)\n",
                 g_sprite ? ", colour 6 = Custom Sprite" : "", slots, sidecar().c_str());
    install_players(base, page);
}

}  // namespace dcp::custom_colours
