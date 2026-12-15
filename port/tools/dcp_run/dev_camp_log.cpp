// Dev camp logging (DCP_DEV_CAPTURE builds, DCP_DEV_CAMP_LOG=1), see dev_camp.h. Map: notes/map/camp_cooking.md.
// Every hook is a vtable-slot swap (no code bytes patched): each slot is checked to hold base + the function the asm
// says before it is replaced by a relay that saves all GPRs + xmm0..7, calls on_hook(id, regs) and tail-jumps to the
// original with the registers and stack untouched (any signature, stack arguments included). Slots (file vaddr,
// value = function, checked in the eboot):
//   CampObjAI vt 0xb0aea0 (ctor 0x38f130): +0x130 Execute 0x38f380, +0x160 Send 0xd3be0 (0x168 = 0x6a070 tail-jumps
//     through +0x160, so vt+0x168 sends are seen too, with the caller of 0x168 as return address)
//   CampAI vt 0xb02060 (ctor 0x378f50): +0x130 Execute 0x37b8e0, +0x160 Send 0xd3be0, +0x260 Update 0x37ce60
//   CursorAI vt 0xb10c08 (ctor 0x3999a0): +0x130 Execute 0x39ba00
//   CampObj class vtables (ctors 0x37ec70 / 0x3818c0 / 0x382d70 / 0x388eb0 / 0x38ca10): main vt +0x4d0 CanTouch,
//     +0x8e0 / +0x8f8 / +0x900 class hooks, +0xba8 SetState; touch interface vt (obj+0x430) +0x18 .. +0x80 (non-stub
//     slots; called by the touch dispatcher 0x2b8b00: +0x40 OnClick, +0x70 held-click, notes 11.2).
// SendRequest 0x37d850 calls vt+0x160 at 0x37d951 (return 0x37d957) with rbp = its own frame (so [rbp+8] = the
// caller of SendRequest) and r15 = the link object (r9 argument, callee-saved). The NPC auto-eat send in 0x37ce60
// returns to 0x37d792.
#include "dev_camp.h"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>

#include <windows.h>

#include "hle/hle.h"
#include "loader/hle.h"

namespace dcp::dev_camp {

// fprintf to the unbuffered stderr of a MinGW build writes byte by byte (about 1 ms a line to a file), so a line is one
// write here, and with DCP_DEV_CAMP_LOG=1 lines are collected and written twice a second.
namespace {
bool g_collect = false;
char g_buf[1 << 18];
size_t g_len = 0;
}  // namespace
void flush_out() {
    if (g_len) std::fwrite(g_buf, 1, g_len, stderr);
    g_len = 0;
}
void out(const char* f, ...) {
    char m[1600];
    va_list ap;
    va_start(ap, f);
    int n = std::vsnprintf(m, sizeof m, f, ap);
    va_end(ap);
    if (n <= 0) return;
    if (size_t(n) >= sizeof m) n = int(sizeof m) - 1;
    if (!g_collect) {
        std::fwrite(m, 1, size_t(n), stderr);
        return;
    }
    if (g_len + size_t(n) > sizeof g_buf) flush_out();
    std::memcpy(g_buf + g_len, m, size_t(n));
    g_len += size_t(n);
}

namespace {

// Saved registers (relay push order, lowest address first) + the return address of the hooked call.
enum Reg { RAX, RBX, RCX, RDX, RSI, RDI, RBP, R8, R9, R10, R11, R12, R13, R14, R15, RET };

enum Kind : uint8_t { kObjSend, kObjExec, kCampExec, kCampSend, kCampUpdate, kCursorExec, kSetState, kUniq, kEvent };

struct Hook {
    const char* name;
    uint32_t slot;    // file vaddr of the vtable slot
    uint32_t expect;  // function it must hold (file vaddr)
    Kind kind;
    int8_t cls;       // CampObj class 0..4 (A..E) or -1
    bool iface;       // rdi is obj+0x430 (touch interface)
};

constexpr uint32_t kObjAIVt = 0xb0aea0, kCampAIVt = 0xb02060, kCursorAIVt = 0xb10c08;
constexpr uint32_t kRetSendRequest = 0x37d957, kRetNpcEat = 0x37d792, kRetApply = 0x38f67f;
constexpr uint32_t kGetId = 0x6a4b0, kIdLookup = 0xa14b0, kNpcMask = 0xc15b20;

struct ClassVt { uint32_t vt, iv; uint32_t m[5]; uint32_t i[12]; };
// main vt slots 0x4d0 0x8e0 0x8f8 0x900 0xba8 ; iface slots 0x18 .. 0x80 (kIfSlot; values from the file; < 0x10000 =
// shared empty stub, not hooked)
constexpr ClassVt kClass[5] = {
    {0xb040b8, 0xb05590, {0x37e610, 0x3810d0, 0x3815a0, 0x381250, 0x287ea0},
     {0x37e6e0, 0x28c570, 0x37ec40, 0x28c120, 0x3818b0, 0x381560, 0x381590, 0x7c50, 0x7c60, 0x7c70, 0x7c80, 0x7c90}},
    {0xb056a8, 0xb06b98, {0x37e610, 0x10afc0, 0x28c6c0, 0x37e2b0, 0x287ea0},
     {0x37e6e0, 0x28c570, 0x37ec40, 0x28c120, 0x28c8f0, 0x37e430, 0x3902e0, 0x7c50, 0x7c60, 0x382c80, 0x382d20, 0x382d50}},
    {0xb06cb0, 0xb08188, {0x37e610, 0x383820, 0x383b70, 0x383940, 0x383bf0},
     {0x37e6e0, 0x28c570, 0x37ec40, 0x28c120, 0x383b80, 0x383b40, 0x383b60, 0x7c50, 0x7c60, 0x7c70, 0x7c80, 0x7c90}},
    {0xb082a0, 0xb09780, {0x37e610, 0x3895f0, 0x389a50, 0x389870, 0x287ea0},
     {0x37e6e0, 0x28c570, 0x37ec40, 0x28c120, 0x38a3a0, 0x389a20, 0x3902e0, 0x389a40, 0x7c60, 0x7c70, 0x7c80, 0x7c90}},
    {0xb09898, 0xb0ad88, {0x37e610, 0x38d150, 0x38d650, 0x38d490, 0x287ea0},
     {0x37e6e0, 0x28c570, 0x37ec40, 0x28c120, 0x38d8a0, 0x38d640, 0x3902e0, 0x7c50, 0x38d8e0, 0x38db80, 0x38e000, 0x7c90}},
};
constexpr uint32_t kMainSlot[5] = {0x4d0, 0x8e0, 0x8f8, 0x900, 0xba8};
constexpr const char* kMainName[5] = {"vt+4d0 CanTouch", "vt+8e0", "vt+8f8", "vt+900", "vt+ba8 SetState"};
// Touch dispatcher 0x2b8b00 (objmgr, per cursor): +0x18 CanTouch, +0x10, +0x28 hit test, +0x48 hover, +0x58, +0x40 on
// click; the cursor's held object (iface at held+0x48 = obj+0x430): +0x68 over target, +0x70 click with target.
constexpr uint32_t kIfSlot[12] = {0x18, 0x20, 0x28, 0x30, 0x40, 0x48, 0x50, 0x60, 0x68, 0x70, 0x78, 0x80};
constexpr const char* kIfName[12] = {"if+18 CanTouch", "if+20", "if+28 HitTest", "if+30", "if+40 OnClick", "if+48 Hover",
                                     "if+50", "if+60", "if+68 HeldOver", "if+70 HeldClick", "if+78", "if+80 Release"};
constexpr bool kIfEvent[12] = {false, false, false, false, true, false, false, false, false, true, true, true};

constexpr int kMaxHooks = 6 + 5 * 17;
Hook g_hooks[kMaxHooks];
int g_nhooks = 0;
uint64_t g_base = 0;

// ---- memory helpers ----
template <class T> T rd(uint64_t a) {
    T v;
    std::memcpy(&v, reinterpret_cast<const void*>(a), sizeof v);
    return v;
}
bool readable(uint64_t a, size_t n) {
    if (a < 0x10000 || a > 0x7fffffffffffull) return false;
    MEMORY_BASIC_INFORMATION mi;
    if (!VirtualQuery(reinterpret_cast<void*>(a), &mi, sizeof mi) || mi.State != MEM_COMMIT) return false;
    if (mi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
    return a + n <= reinterpret_cast<uint64_t>(mi.BaseAddress) + mi.RegionSize;
}
uint64_t ea(uint32_t va) { return g_base + va; }  // file vaddr -> runtime
uint32_t va(uint64_t a) { return a >= g_base && a < g_base + 0x1000000 ? uint32_t(a - g_base) : 0xffffffffu; }
uint64_t vblank() { return dcp::hle::vblank_count_public(); }

// ---- game objects (all offsets: notes/map/camp_cooking.md) ----
constexpr size_t kObjMin = 0x3bc0;  // smallest CampObj (class B)
const char* cls_name(int32_t sub) {
    if (sub < 0) return "?";
    if (sub < 4) return "A-ingr";
    if (sub < 8) return "B";
    if (sub < 12) return "C-cookware";
    if (sub < 16) return "D-plate";
    return "E-food";
}
bool is_campobj(uint64_t o) { return readable(o, kObjMin) && rd<int32_t>(o + 0x2980) == 2; }
uint64_t ai_of(uint64_t o) { return rd<uint64_t>(o + 0x9b8); }  // 0x281ae0
uint32_t obj_id(uint64_t o) {                                    // AI vt+0x1c8 = 0x6a4b0
    const uint64_t ai = ai_of(o);
    if (!readable(ai, 0x200)) return 0xffff;
    using F = DCP_SYSV uint32_t (*)(uint64_t);
    return reinterpret_cast<F>(ea(kGetId))(ai) & 0xffff;
}
// as 0x38f7db..0x38f81a: [scene+0x78] -> 0xa14b0(mgr, id) -> AI type 5 -> [AI+0x90]+0x1e0
uint64_t obj_by_id(uint64_t any, uint32_t id) {
    if ((id & 0xffff) == 0xffff || !readable(any, kObjMin)) return 0;
    const uint64_t om = rd<uint64_t>(any + 0x998), sc = readable(om, 0x300) ? rd<uint64_t>(om + 0x20) : 0;
    if (!readable(sc, 0x100)) return 0;
    using Look = DCP_SYSV uint64_t (*)(uint64_t, int32_t);
    using TypeF = DCP_SYSV int32_t (*)(uint64_t);
    const uint64_t ai = reinterpret_cast<Look>(ea(kIdLookup))(rd<uint64_t>(sc + 0x78), int16_t(id));
    if (!readable(ai, 0x200)) return 0;
    if (reinterpret_cast<TypeF>(rd<uint64_t>(rd<uint64_t>(ai) + 0xf0))(ai) != 5) return 0;
    const uint64_t x = rd<uint64_t>(ai + 0x90);
    return readable(x, 0x1e8) ? rd<uint64_t>(x + 0x1e0) : 0;
}
// "0x... sub N (class) st S link L"
const char* desc(uint64_t o, char* b, size_t n) {
    if (!o) return std::snprintf(b, n, "null"), b;
    if (!readable(o, kObjMin)) return std::snprintf(b, n, "0x%llx(unreadable)", (unsigned long long)o), b;
    const int32_t sub = rd<int32_t>(o + 0x7b8);
    int k = std::snprintf(b, n, "0x%llx id %04x sub %d %s st %u link %04x", (unsigned long long)o, obj_id(o), sub,
                          cls_name(sub), rd<uint8_t>(o + 0x103), rd<uint16_t>(o + 0x38c0));
    if (sub >= 8 && sub < 12 && k > 0 && size_t(k) < n)
        k += std::snprintf(b + k, n - k, " cook %u t %d", rd<uint8_t>(o + 0x38c2), rd<int32_t>(o + 0x38c4));
    if (sub >= 16 && k > 0 && size_t(k) < n)
        std::snprintf(b + k, n - k, " item %x fstage %u 3bb8 %x", rd<uint32_t>(o + 0x29c4) & 0x1ffffff,
                      rd<uint8_t>(o + 0x38c2), rd<uint16_t>(o + 0x3bb8));
    return b;
}
const char* hex(const uint8_t* p, size_t n, char* b) {
    for (size_t i = 0; i < n; ++i) std::sprintf(b + 3 * i, "%02x%c", p[i], (i % 4 == 3) ? '|' : ' ');
    b[n ? 3 * n - 1 : 0] = 0;
    return b;
}

// ---- camp state (game thread only) ----
uint64_t g_camp_ai = 0;  // DcAI_SysObj_Camp seen by the update hook
uint64_t g_camp_seen = 0;
uint8_t g_lv[3] = {0xff, 0xff, 0xff};
bool g_dumped = false;
uint64_t g_known[256];
int g_nknown = 0;
size_t g_list_n = ~size_t(0);
uint64_t g_cur[4];
uint8_t g_hidden[4];
uint64_t g_held[4];
float g_cx[4], g_cy[4];
uint64_t g_pos_at[4];
uint8_t g_grip[4];
int32_t g_score[4];

bool in_camp() { return g_camp_ai && vblank() - g_camp_seen < 120; }
uint64_t camp_obj() { return rd<uint64_t>(g_camp_ai + 0x1e0); }
uint64_t objmgr() {
    const uint64_t c = camp_obj();
    return readable(c, 0x1000) ? rd<uint64_t>(c + 0x998) : 0;
}
int cursor_index(uint64_t om, uint64_t cur) {
    for (int i = 0; i < 4; ++i)
        if (rd<uint64_t>(om + 0x1a0 + i * 0x20) == cur) return i;
    return -1;
}

void list_objects(uint64_t om, bool table) {
    const uint64_t b = rd<uint64_t>(om + 0xa0), e = rd<uint64_t>(om + 0xa8);
    if (!readable(b, 0x20) || e < b || (e - b) / 0x20 > 4096) return;
    uint64_t now[256];
    int n = 0;
    char d[256];
    for (uint64_t p = b; p < e && n < 256; p += 0x20) {
        const uint64_t o = rd<uint64_t>(p + 8);
        if (!is_campobj(o)) continue;
        now[n++] = o;
        bool known = false;
        for (int i = 0; i < g_nknown && !known; ++i) known = g_known[i] == o;
        if (table || !known)
            out("[dev-camp] %s %s pos (%.1f, %.1f, %.1f) ai 0x%llx\n", table ? "  obj" : "obj added:",
                         desc(o, d, sizeof d), rd<float>(o + 0x3f0), rd<float>(o + 0x3f4), rd<float>(o + 0x3f8),
                         (unsigned long long)ai_of(o));
        if (table && rd<int32_t>(o + 0x7b8) >= 0 && rd<int32_t>(o + 0x7b8) < 4)  // class A OnClick 0x3815a0 button rects
            out("[dev-camp]       A buttons: rect0 (%.0f, %.0f)-(%.0f, %.0f) rect1 (%.0f, %.0f)-(%.0f, %.0f)\n",
                         rd<float>(o + 0x3bbc), rd<float>(o + 0x3bc0), rd<float>(o + 0x3bc4), rd<float>(o + 0x3bc8),
                         rd<float>(o + 0x3bd0), rd<float>(o + 0x3bd4), rd<float>(o + 0x3bd8), rd<float>(o + 0x3bdc));
    }
    for (int i = 0; i < g_nknown && !table; ++i) {
        bool still = false;
        for (int j = 0; j < n && !still; ++j) still = now[j] == g_known[i];
        if (!still) out("[dev-camp] obj removed: 0x%llx\n", (unsigned long long)g_known[i]);
    }
    std::memcpy(g_known, now, n * sizeof now[0]);
    g_nknown = n;
}

void dump_table(uint64_t ai) {
    const uint64_t camp = camp_obj(), om = objmgr();
    if (!readable(om, 0x300)) return;
    const uint64_t scene = rd<uint64_t>(om + 0x20), pm = readable(scene, 0x100) ? rd<uint64_t>(scene + 0x80) : 0;
    out("[dev-camp] === camp table (vblank %llu): camp AI 0x%llx sysobj 0x%llx variant %d objmgr 0x%llx "
                         "PlayerMgr 0x%llx ===\n", (unsigned long long)vblank(), (unsigned long long)ai,
                 (unsigned long long)camp, readable(camp, 0x4420) ? rd<int32_t>(camp + 0x4418) : -1,
                 (unsigned long long)om, (unsigned long long)pm);
    g_nknown = 0;
    list_objects(om, true);
    out("[dev-camp]   %d camp objects; PlayerMgr+0x9099 = %d (touch dispatcher 0x2b8b00 skips vacant / "
                         "non-human slots when set)\n", g_nknown, readable(pm, 0x90a0) ? rd<uint8_t>(pm + 0x9099) : -1);
    const uint32_t npc_mask = rd<uint32_t>(ea(kNpcMask));
    for (int i = 0; i < 4; ++i) {
        const uint64_t cur = rd<uint64_t>(om + 0x1a0 + i * 0x20), chr = rd<uint64_t>(om + 0x120 + i * 0x20);
        uint32_t ctrl = 0xffffffff, type = 0xffffffff, flags = 0;
        if (readable(pm, 0x23b0 * 4 + 0xa8)) {
            ctrl = rd<uint32_t>(pm + 0x2284 + i * 0x23b0);
            type = rd<uint32_t>(pm + 0x2288 + i * 0x23b0);
            flags = rd<uint32_t>(pm + 0x228c + i * 0x23b0);
        }
        const bool cur_ok = readable(cur, 0x3950);
        const uint64_t rec = rd<uint64_t>(ai + 0xaa0 + i * 8);
        const bool rec_ok = readable(rec, 0x48);
        out("[dev-camp]   slot %d: type %d %s (+0x228c 0x%x, mask 0x%x) ctrl %u (+0x2284 0x%x) char 0x%llx | "
                             "cursor 0x%llx %s held 0x%llx | record score %d aitype %u hover %04x\n",
                     i, int32_t(type), type == 0xffffffff ? "vacant" : (flags & npc_mask) ? "NPC" : "human", flags, npc_mask,
                     ctrl & 0xff, ctrl, (unsigned long long)chr, (unsigned long long)cur,
                     !cur_ok ? "(none)" : rd<uint8_t>(cur + 0x38cc) ? "hidden" : "visible",
                     cur_ok ? (unsigned long long)rd<uint64_t>(cur + 0x3910) : 0ull, rec_ok ? rd<int32_t>(rec + 0xc) : -1,
                     rec_ok ? rd<uint16_t>(rec + 0x40) : 0, rd<uint16_t>(ai + 0xae0 + i * 2));
    }
}

void camp_update(uint64_t ai) {
    if (!readable(ai, 0x1040)) return;
    if (ai != g_camp_ai) {
        out("[dev-camp] camp AI 0x%llx active (vblank %llu)\n", (unsigned long long)ai,
                     (unsigned long long)vblank());
        g_camp_ai = ai;
        g_dumped = false, g_nknown = 0, g_list_n = ~size_t(0);
        std::memset(g_lv, 0xff, sizeof g_lv);
        std::memset(g_cur, 0, sizeof g_cur), std::memset(g_held, 0, sizeof g_held), std::memset(g_hidden, 0xff, sizeof g_hidden);
        std::memset(g_grip, 0, sizeof g_grip), std::memset(g_pos_at, 0, sizeof g_pos_at);
        for (auto& s : g_score) s = -1;
    }
    g_camp_seen = vblank();
    const uint8_t lv[3] = {rd<uint8_t>(ai + 0x5b), rd<uint8_t>(ai + 0x5c), rd<uint8_t>(ai + 0x5d)};
    if (std::memcmp(lv, g_lv, 3)) {
        out("[dev-camp] camp state lv0 0x%x lv1 %u lv2 %u (vblank %llu)\n", lv[0], lv[1], lv[2],
                     (unsigned long long)vblank());
        std::memcpy(g_lv, lv, 3);
    }
    const uint64_t om = objmgr();
    if (!readable(om, 0x300)) return;
    if (!g_dumped && lv[0] == 0xaa && lv[1] == 0) {
        g_dumped = true;
        dump_table(ai);
        g_list_n = (rd<uint64_t>(om + 0xa8) - rd<uint64_t>(om + 0xa0)) / 0x20;
    }
    if (!g_dumped) return;
    const size_t list_n = (rd<uint64_t>(om + 0xa8) - rd<uint64_t>(om + 0xa0)) / 0x20;
    if (list_n != g_list_n) g_list_n = list_n, list_objects(om, false);
    char d[256];
    for (int i = 0; i < 4; ++i) {
        const uint64_t cur = rd<uint64_t>(om + 0x1a0 + i * 0x20);
        if (cur != g_cur[i]) {
            g_cur[i] = cur;
            if (cur && !readable(cur, 0x3950)) g_cur[i] = 0;
        }
        if (!g_cur[i]) continue;
        const uint8_t hid = rd<uint8_t>(cur + 0x38cc);
        if (hid != g_hidden[i]) {
            out("[dev-camp] cursor p%d 0x%llx %s\n", i, (unsigned long long)cur, hid ? "hidden" : "visible");
            g_hidden[i] = hid;
        }
        const uint64_t held = rd<uint64_t>(cur + 0x3910);
        if (held != g_held[i]) {  // held = CampObj sub-object at obj+0x3e8
            out("[dev-camp] cursor p%d holds 0x%llx -> 0x%llx = %s\n", i, (unsigned long long)g_held[i],
                         (unsigned long long)held, held ? desc(held - 0x3e8, d, sizeof d) : "nothing");
            g_held[i] = held;
        }
        const uint64_t cai = ai_of(cur);
        if (!hid && vblank() - g_pos_at[i] >= 30 && readable(cai, 0xb20)) {
            const float x = rd<float>(cai + 0xabc), y = rd<float>(cai + 0xac0);
            if ((x - g_cx[i]) * (x - g_cx[i]) + (y - g_cy[i]) * (y - g_cy[i]) > 16.0f) {
                out("[dev-camp] cursor p%d at screen (%.0f, %.0f) obj (%.1f, %.1f) hover %04x\n", i, x, y,
                             rd<float>(cur + 0x3f0), rd<float>(cur + 0x3f4), rd<uint16_t>(ai + 0xae0 + i * 2));
                g_cx[i] = x, g_cy[i] = y, g_pos_at[i] = vblank();
            }
        }
        const uint64_t rec = rd<uint64_t>(ai + 0xaa0 + i * 8);
        if (readable(rec, 0x48) && rd<int32_t>(rec + 0xc) != g_score[i]) {
            if (g_score[i] != -1 || rd<int32_t>(rec + 0xc))
                out("[dev-camp] score p%d %d -> %d (total %d)\n", i, g_score[i], rd<int32_t>(rec + 0xc),
                             rd<int32_t>(ai + 0xaec));
            g_score[i] = rd<int32_t>(rec + 0xc);
        }
    }
}

const char* obj_cmd_name(int id) {
    switch (id) {
    case 0: return "REQUEST";
    case 1: return "NOTIFY";
    case 0xb: return "EAT_UPDATE";
    case 0xc: return "COOK_STATE_UP";
    case 0xd: return "COOK_STATE_SHARE";
    default: return "cmd?";
    }
}
const char* camp_cmd_name(int id) {
    static const char* n[] = {"?", "?", "ADDSCORE_REQUEST", "ADDSCORE_NOTIFY", "ADDBUFFDISP_REQUEST", "ADDBUFFDISP_NOTIFY",
                              "END(6)", "REST_TIME_ZERO_REQUEST", "REST_TIME_ZERO_NOTIFY", "CURSOR_ON_OFF_REQUEST",
                              "CURSOR_ON_OFF_NOTIFY"};
    return id >= 0 && id <= 10 ? n[id] : "?";
}

// REQUEST / NOTIFY payload (0x148 B): +0x2e state, +0x11c flags, +0x120 player, +0x124 link, +0x128 q, +0x130 / +0x132
// / +0x134 / +0x138, +0x139 cursor op, +0x13c / +0x140 vec2.
void log_request(const char* what, uint64_t ai, uint64_t cmd, uint64_t ret, const char* extra) {
    char d[256], dl[256], h1[200], h2[200];
    const uint64_t o = rd<uint64_t>(ai + 0x1e0);
    const uint16_t link = rd<uint16_t>(cmd + 0x124);
    const uint64_t lo = (rd<uint32_t>(cmd + 0x11c) & 4) ? obj_by_id(o, link) : 0;
    out("[dev-camp] %s obj %s | state %u flags 0x%x player %d op %d link %04x -> %s | q128 %llx u130 %x "
                         "u132 %x u134 %x u138 %x vec (%.1f, %.1f) | ret 0x%x%s\n",
                 what, desc(o, d, sizeof d), rd<uint8_t>(cmd + 0x2e), rd<uint32_t>(cmd + 0x11c), rd<int32_t>(cmd + 0x120),
                 rd<int8_t>(cmd + 0x139), link, lo ? desc(lo, dl, sizeof dl) : "-",
                 (unsigned long long)rd<uint64_t>(cmd + 0x128), rd<uint16_t>(cmd + 0x130), rd<uint16_t>(cmd + 0x132),
                 rd<uint32_t>(cmd + 0x134), rd<uint8_t>(cmd + 0x138), rd<float>(cmd + 0x13c), rd<float>(cmd + 0x140),
                 va(ret), extra ? extra : "");
    out("[dev-camp]     raw +10: %s\n[dev-camp]     raw +118: %s\n",
                 hex(reinterpret_cast<const uint8_t*>(cmd + 0x10), 0x20, h1),
                 hex(reinterpret_cast<const uint8_t*>(cmd + 0x118), 0x30, h2));
}

void on_obj_send(const uint64_t* r) {
    const uint64_t ai = r[RDI], cmd = r[RSI];
    if (!readable(cmd, 0x30) || !readable(ai, 0x200)) return;
    const int id = rd<int16_t>(cmd + 0x10);
    char extra[200] = "", d[256];
    if (id == 0 || id == 1) {
        if (!readable(cmd, 0x148)) return;
        if (r[RET] == ea(kRetSendRequest)) {  // from SendRequest 0x37d850: rbp = its frame, r15 = link object
            const uint64_t fp = r[RBP];
            const uint64_t c1 = readable(fp, 16) ? rd<uint64_t>(fp + 8) : 0;
            const uint64_t fp2 = readable(fp, 8) ? rd<uint64_t>(fp) : 0;
            const uint64_t c2 = readable(fp2, 16) ? rd<uint64_t>(fp2 + 8) : 0;
            std::snprintf(extra, sizeof extra, " = SendRequest, called from 0x%x (<- 0x%x), linkObj %s, sendArg %u", va(c1),
                          va(c2), r[R15] ? desc(r[R15], d, sizeof d) : "null", unsigned(r[RCX] & 0xff));
        } else if (r[RET] == ea(kRetNpcEat)) {
            std::snprintf(extra, sizeof extra, " = NPC auto-eat (0x37ce60), sendArg %u", unsigned(r[RCX] & 0xff));
        } else {
            std::snprintf(extra, sizeof extra, " (a %u b %u)", unsigned(r[RDX] & 0xff), unsigned(r[RCX] & 0xff));
        }
        char what[40];
        std::snprintf(what, sizeof what, "SEND %s", obj_cmd_name(id));
        log_request(what, ai, cmd, r[RET], extra);
        return;
    }
    const uint64_t o = rd<uint64_t>(ai + 0x1e0);
    out("[dev-camp] SEND %s (id %d) obj %s +28 %08x | ret 0x%x (a %u b %u)\n", obj_cmd_name(id), id,
                 desc(o, d, sizeof d), rd<uint32_t>(cmd + 0x28), va(r[RET]), unsigned(r[RDX] & 0xff), unsigned(r[RCX] & 0xff));
}

void on_obj_exec(const uint64_t* r) {
    const uint64_t ai = r[RDI], cmd = r[RSI];
    if (!readable(cmd, 0x30) || !readable(ai, 0x200)) return;
    const uint64_t o = rd<uint64_t>(ai + 0x1e0);
    const int id = rd<int16_t>(cmd + 0x10);
    char d[256];
    if (id == 0 || id == 1) {
        if (!readable(cmd, 0x148)) return;
        char extra[200] = "";
        const uint64_t om = readable(o, kObjMin) ? rd<uint64_t>(o + 0x998) : 0;
        const int p = rd<int32_t>(cmd + 0x120);
        if ((rd<uint32_t>(cmd + 0x11c) & 0x40) && p >= 0 && p < 4 && readable(om, 0x300)) {
            const uint64_t cur = rd<uint64_t>(om + 0x1a0 + p * 0x20);
            std::snprintf(extra, sizeof extra, " | cursor[%d] 0x%llx held before 0x%llx, obj+0x3e8 = 0x%llx", p,
                          (unsigned long long)cur, readable(cur, 0x3950) ? (unsigned long long)rd<uint64_t>(cur + 0x3910) : 0ull,
                          (unsigned long long)(o + 0x3e8));
        }
        char what[40];
        std::snprintf(what, sizeof what, "EXEC %s", obj_cmd_name(id));
        log_request(what, ai, cmd, r[RET], extra);
        return;
    }
    if (id == 0xc || id == 0xd) {
        const uint8_t old = readable(o, kObjMin) ? rd<uint8_t>(o + 0x38c2) : 0xff;
        const uint8_t nw = id == 0xc ? uint8_t(old + 1) : rd<uint8_t>(cmd + 0x28);
        out("[dev-camp] EXEC %s obj %s | cook stage %u -> %u\n", obj_cmd_name(id), desc(o, d, sizeof d), old,
                     id == 0xc && (rd<int32_t>(o + 0x7b8) & ~3) != 8 ? old : nw);
        return;
    }
    if (id == 0xb && readable(o, kObjMin)) {
        char df[256];
        const uint64_t food = obj_by_id(o, rd<uint16_t>(o + 0x38c0));
        out("[dev-camp] EXEC EAT_UPDATE plate %s player %d bites-left(+0x3bb8) %u | food %s\n",
                     desc(o, d, sizeof d), rd<int32_t>(o + 0x7b8) - 12, rd<uint16_t>(o + 0x3bb8),
                     food ? desc(food, df, sizeof df) : "-");
        return;
    }
    out("[dev-camp] EXEC obj cmd %d obj %s\n", id, desc(o, d, sizeof d));
}

void on_camp_cmd(const uint64_t* r, bool send) {
    const uint64_t cmd = r[RSI];
    if (!readable(cmd, 0x40)) return;
    const int id = rd<int16_t>(cmd + 0x10);
    const char* tag = send ? "SEND" : "EXEC";
    switch (id) {
    case 2: case 3:
        out("[dev-camp] %s %s player %d score %d pos (%.1f, %.1f) arg %d | ret 0x%x\n", tag,
                     camp_cmd_name(id), rd<int32_t>(cmd + 0x28), rd<int32_t>(cmd + 0x2c), rd<float>(cmd + 0x30),
                     rd<float>(cmd + 0x34), rd<int32_t>(cmd + 0x38), va(r[RET]));
        break;
    case 4: case 5:
        out("[dev-camp] %s %s player %d pos (%.1f, %.1f) +34 %d value %d +3c %d | ret 0x%x\n", tag,
                     camp_cmd_name(id), rd<int32_t>(cmd + 0x28), rd<float>(cmd + 0x2c), rd<float>(cmd + 0x30),
                     rd<int32_t>(cmd + 0x34), rd<int32_t>(cmd + 0x38), rd<int32_t>(cmd + 0x3c), va(r[RET]));
        break;
    case 9: case 0xa:
        out("[dev-camp] %s %s player %d hover %04x | ret 0x%x\n", tag, camp_cmd_name(id),
                     rd<int32_t>(cmd + 0x28), rd<uint16_t>(cmd + 0x2c), va(r[RET]));
        break;
    default: {
        char h[200];
        out("[dev-camp] %s %s (id %d) | ret 0x%x | +10: %s\n", tag, camp_cmd_name(id), id, va(r[RET]),
                     hex(reinterpret_cast<const uint8_t*>(cmd + 0x10), 0x20, h));
    }
    }
}

// CMD_CURSOR_MOVE (0): +0x11c/+0x120 pos (camera 0x28 space), +0x124 grip; CMD_CURSOR_CLICK (1): pos, +0x124 button.
void on_cursor_exec(const uint64_t* r) {
    if (!in_camp()) return;
    const uint64_t cai = r[RDI], cmd = r[RSI];
    if (!readable(cmd, 0x128) || !readable(cai, 0xb20)) return;
    const uint64_t cur = rd<uint64_t>(cai + 0x1e0), om = objmgr();
    if (!readable(cur, 0x3950) || !readable(om, 0x300)) return;
    const int p = cursor_index(om, cur), id = rd<int16_t>(cmd + 0x10);
    if (p < 0) return;
    const uint8_t b = rd<uint8_t>(cmd + 0x124);
    if (id == 0 && b == g_grip[p]) return;
    if (id == 0) g_grip[p] = b;
    char d[256];
    const uint64_t held = rd<uint64_t>(cur + 0x3910);
    out("[dev-camp] cursor p%d %s %s %u at cmd (%.1f, %.1f) screen (%.0f, %.0f) %s hover %04x held %s | ret 0x%x\n",
                 p, id == 0 ? "MOVE" : id == 1 ? "CLICK" : "cmd?", id == 1 ? "button" : "grip", b, rd<float>(cmd + 0x11c),
                 rd<float>(cmd + 0x120), rd<float>(cai + 0xabc), rd<float>(cai + 0xac0),
                 rd<uint8_t>(cur + 0x38cc) ? "HIDDEN" : "shown", rd<uint16_t>(g_camp_ai + 0xae0 + p * 2),
                 held ? desc(held - 0x3e8, d, sizeof d) : "nothing", va(r[RET]));
}

void on_set_state(const Hook& h, const uint64_t* r) {
    const uint64_t o = r[RDI];
    if (!readable(o, kObjMin)) return;
    const uint8_t old = rd<uint8_t>(o + 0x103), nw = uint8_t(r[RSI]);
    if (old == nw) return;
    const uint64_t fp = r[RBP];
    const uint64_t c2 = readable(fp, 16) ? rd<uint64_t>(fp + 8) : 0;
    char d[256];
    out("[dev-camp] state %s: %u -> %u (0x%x) | ret 0x%x <- 0x%x%s\n", desc(o, d, sizeof d), old, nw, nw,
                 va(r[RET]), va(c2), r[RET] == ea(kRetApply) ? " (ApplyRequest)" : "");
    (void)h;
}

// First call per (hook, return address): who drives the touch interface.
struct Uniq { uint16_t hook; uint32_t ret; };
Uniq g_uniq[512];
int g_nuniq = 0;
void on_uniq(int id, const Hook& h, const uint64_t* r) {
    if (!in_camp()) return;
    const uint32_t ret = va(r[RET]);
    for (int i = 0; i < g_nuniq; ++i)
        if (g_uniq[i].hook == id && g_uniq[i].ret == ret) return;
    if (g_nuniq >= 512) return;
    g_uniq[g_nuniq++] = {uint16_t(id), ret};
    const uint64_t fp = r[RBP];
    const uint64_t c2 = readable(fp, 16) ? rd<uint64_t>(fp + 8) : 0;
    char d[256];
    const uint64_t o = h.iface ? r[RDI] - 0x430 : r[RDI];
    out("[dev-camp] first call %s class %c from 0x%x <- 0x%x: obj %s rsi %llx rdx %llx rcx %llx\n", h.name,
                 'A' + h.cls, ret, va(c2), desc(o, d, sizeof d), (unsigned long long)r[RSI], (unsigned long long)r[RDX],
                 (unsigned long long)r[RCX]);
}

// Every call (click-driven slots): object, player (esi), the second object argument if any, callers.
void on_event(const Hook& h, const uint64_t* r) {
    if (!in_camp()) return;
    const uint64_t fp = r[RBP];
    const uint64_t c2 = readable(fp, 16) ? rd<uint64_t>(fp + 8) : 0;
    char d[256], d2[256] = "-";
    const uint64_t o = h.iface ? r[RDI] - 0x430 : r[RDI];
    // HeldClick / HeldOver: rdx = target touchable (iface - 0x48 = obj + 0x3e8) or 0
    const uint32_t s = h.slot - kClass[h.cls].iv;
    if ((s == 0x70 || s == 0x68) && r[RDX]) desc(r[RDX] - 0x3e8, d2, sizeof d2);
    if (s == 0x40 && readable(r[RDX], 8)) {  // OnClick(player, &pos): pos in object space (screen px * 2/3, centred)
        int k = std::snprintf(d2, sizeof d2, "click pos (%.1f, %.1f)", rd<float>(r[RDX]), rd<float>(r[RDX] + 4));
        if (h.cls == 0 && k > 0 && readable(o, 0x3be0))  // class A buttons (0x3815a0): rect0 -> sub-action 0, rect1 -> sub-action 1
            std::snprintf(d2 + k, sizeof d2 - k, " rect0 (%.0f, %.0f)-(%.0f, %.0f) rect1 (%.0f, %.0f)-(%.0f, %.0f)",
                          rd<float>(o + 0x3bbc), rd<float>(o + 0x3bc0), rd<float>(o + 0x3bc4), rd<float>(o + 0x3bc8),
                          rd<float>(o + 0x3bd0), rd<float>(o + 0x3bd4), rd<float>(o + 0x3bd8), rd<float>(o + 0x3bdc));
    }
    out("[dev-camp] %s class %c obj %s player %d | arg %s | ret 0x%x <- 0x%x\n", h.name, 'A' + h.cls,
                 desc(o, d, sizeof d), int32_t(r[RSI]), d2, va(r[RET]), va(c2));
}

__attribute__((noinline)) void on_hook(uint32_t id, const uint64_t* r) noexcept {
    if (id >= uint32_t(g_nhooks)) return;
    const Hook& h = g_hooks[id];
    switch (h.kind) {
    case kObjSend: on_obj_send(r); break;
    case kObjExec: on_obj_exec(r); break;
    case kCampExec: on_camp_cmd(r, false); break;
    case kCampSend: on_camp_cmd(r, true); break;
    case kCampUpdate: camp_update(r[RDI]); break;
    case kCursorExec: on_cursor_exec(r); break;
    case kSetState: on_set_state(h, r); break;
    case kUniq: on_uniq(int(id), h, r); break;
    case kEvent: on_event(h, r); break;
    }
}
// What the log itself costs on the game thread (hooks, formatting, writing): reported every 600 camp updates.
__attribute__((noinline)) void timed_hook(uint32_t id, const uint64_t* r) noexcept {
    static LARGE_INTEGER freq;
    static int64_t total, frame, worst;
    static int calls, updates;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER t0, t1;
    QueryPerformanceCounter(&t0);
    on_hook(id, r);
    QueryPerformanceCounter(&t1);
    frame += t1.QuadPart - t0.QuadPart, ++calls;
    if (id >= uint32_t(g_nhooks) || g_hooks[id].kind != kCampUpdate) return;
    total += frame;
    if (frame > worst) worst = frame;
    frame = 0;
    if (++updates < 600) return;
    const double ms = 1000.0 / double(freq.QuadPart);
    out("[dev-camp] log cost: %.3f ms a frame, worst %.2f ms, %d calls a frame\n", double(total) * ms / updates,
                 double(worst) * ms, calls / updates);
    total = worst = 0, calls = updates = 0;
}
DCP_SYSV void on_hook_sysv(uint32_t id, const uint64_t* r) { timed_hook(id, r); }

// ---- relays ----
struct Emit {
    uint8_t* p;
    void b(std::initializer_list<uint8_t> v) { for (uint8_t x : v) *p++ = x; }
    void d(uint32_t v) { std::memcpy(p, &v, 4), p += 4; }
    void q(uint64_t v) { std::memcpy(p, &v, 8), p += 8; }
};

// entry rsp = 8 mod 16; 15 pushes -> 0 mod 16; 0x80 for xmm0..7 keeps it.
uint8_t* emit_relay(uint8_t* at, uint32_t id, uint64_t orig) {
    Emit m{at};
    m.b({0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x41, 0x53, 0x41, 0x52, 0x41, 0x51, 0x41, 0x50});  // r15..r8
    m.b({0x55, 0x57, 0x56, 0x52, 0x51, 0x53, 0x50});                                                          // rbp rdi rsi rdx rcx rbx rax
    m.b({0x48, 0x81, 0xec}), m.d(0x80);                                                                       // sub rsp, 0x80
    for (uint8_t i = 0; i < 8; ++i) m.b({0xf3, 0x0f, 0x7f, uint8_t(0x44 | (i << 3)), 0x24, uint8_t(i * 16)});  // movdqu [rsp+16i], xmmi
    m.b({0xbf}), m.d(id);                                                                                     // mov edi, id
    m.b({0x48, 0x8d, 0xb4, 0x24}), m.d(0x80);                                                                 // lea rsi, [rsp+0x80]
    m.b({0x48, 0xb8}), m.q(reinterpret_cast<uint64_t>(&on_hook_sysv)), m.b({0xff, 0xd0});                     // call
    for (uint8_t i = 0; i < 8; ++i) m.b({0xf3, 0x0f, 0x6f, uint8_t(0x44 | (i << 3)), 0x24, uint8_t(i * 16)});  // movdqu xmmi, [rsp+16i]
    m.b({0x48, 0x81, 0xc4}), m.d(0x80);                                                                       // add rsp, 0x80
    m.b({0x58, 0x5b, 0x59, 0x5a, 0x5e, 0x5f, 0x5d});                                                          // rax rbx rcx rdx rsi rdi rbp
    m.b({0x41, 0x58, 0x41, 0x59, 0x41, 0x5a, 0x41, 0x5b, 0x41, 0x5c, 0x41, 0x5d, 0x41, 0x5e, 0x41, 0x5f});  // r8..r15
    m.b({0xff, 0x25, 0, 0, 0, 0}), m.q(orig);                                                                 // jmp [rip+0]
    return m.p;
}

void add(const char* name, uint32_t slot, uint32_t expect, Kind k, int cls = -1, bool iface = false) {
    if (g_nhooks < kMaxHooks) g_hooks[g_nhooks++] = {name, slot, expect, k, int8_t(cls), iface};
}

}  // namespace

void install_log(uint8_t* base) {
    const char* e = std::getenv("DCP_DEV_CAMP_LOG");
    if (!e || std::strcmp(e, "1") != 0) return;
    g_collect = true;
    std::atexit(flush_out);
    g_base = reinterpret_cast<uint64_t>(base);
    add("CampObjAI::Send vt+160", kObjAIVt + 0x160, 0xd3be0, kObjSend);
    add("CampObjAI::Execute vt+130", kObjAIVt + 0x130, 0x38f380, kObjExec);
    add("CampAI::Execute vt+130", kCampAIVt + 0x130, 0x37b8e0, kCampExec);
    add("CampAI::Send vt+160", kCampAIVt + 0x160, 0xd3be0, kCampSend);
    add("CampAI::Update vt+260", kCampAIVt + 0x260, 0x37ce60, kCampUpdate);
    add("CursorAI::Execute vt+130", kCursorAIVt + 0x130, 0x39ba00, kCursorExec);
    for (int c = 0; c < 5; ++c) {
        for (int s = 0; s < 5; ++s)
            add(kMainName[s], kClass[c].vt + kMainSlot[s], kClass[c].m[s], s == 4 ? kSetState : kUniq, c);
        for (int s = 0; s < 12; ++s)
            if (kClass[c].i[s] >= 0x10000)
                add(kIfName[s], kClass[c].iv + kIfSlot[s], kClass[c].i[s], kIfEvent[s] ? kEvent : kUniq, c, true);
    }
    auto* page = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x8000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    if (!page) { out("[dev-camp] log: no relay memory; not installed\n"); return; }
    uint8_t* p = page;
    int ok = 0, bad = 0;
    for (int i = 0; i < g_nhooks; ++i) {
        Hook& h = g_hooks[i];
        uint64_t* slot = reinterpret_cast<uint64_t*>(g_base + h.slot);
        if (*slot != g_base + h.expect) {
            out("[dev-camp] log: slot 0x%x (%s) holds 0x%llx, want eboot+0x%x; skipped\n", h.slot, h.name,
                         (unsigned long long)(*slot - g_base), h.expect);
            ++bad;
            continue;
        }
        uint8_t* relay = p;
        p = emit_relay(p, uint32_t(i), *slot);
        p = reinterpret_cast<uint8_t*>((reinterpret_cast<uint64_t>(p) + 15) & ~15ull);
        DWORD old;
        VirtualProtect(slot, 8, PAGE_READWRITE, &old);
        *slot = reinterpret_cast<uint64_t>(relay);
        VirtualProtect(slot, 8, old, &old);
        ++ok;
    }
    FlushInstructionCache(GetCurrentProcess(), page, 0x8000);
    out("[dev-camp] log: %d vtable slots hooked, %d skipped (relays at 0x%llx, %zu bytes)\n", ok, bad,
                 (unsigned long long)reinterpret_cast<uint64_t>(page), size_t(p - page));
}

}  // namespace dcp::dev_camp
