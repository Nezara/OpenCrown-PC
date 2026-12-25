// NPC allies cook in the camp, see camp_bots.h. Port of PC port/tools/dcp_run/camp_bots.cpp onto the Vita 1.09 eboot: the
// decisions are the PC's line for line, the memory access and calls are the Vita's. Addresses and offsets:
// notes/map/vita_camp_109.md; what the game does with them: notes/map/camp_cooking.md.
//
// The game's touch dispatcher 0x811c5ba0 does not run for NPC slots, so tick() plays its part for them: it picks a target
// object and calls the same touch-interface slots the dispatcher calls, with the NPC's slot as the player. The handlers
// test only "slot occupied" (0x810294e6), build the requests themselves and do their own validity checks; nothing new goes
// on the wire. Interface = obj+0x340, vt: +0xc CanTouch(if, p), +0x24 Hover(if, p, vec2*), +0x20 OnClick(if, p, vec2*);
// held object (cursor+0x2e04 = obj+0x300, its interface at held+0x40): +0x34 HeldOver / +0x38 HeldClick(if, p, target
// obj+0x300 or 0; 0 = put the thing back).
//
// What the pan does: the cook timer counts pan+0x2dbc while the stage (s8 pan+0x2dba) is 1..3 and the pan is not in
// state 0 (pointed at with an empty hand) or 5 (being served); at the food record's +0x30/+0x34/+0x38 the stage goes up
// (1, 2, 3 = ready, 4 = burnt). A stir (the flip bubble, pan state 4) at stage 1 or 2 sets the timer to that threshold, so
// it is one stage up at once; at stage 3 it does nothing. So: stir to 3, then serve.
//
// Seasonings are items 0x71..0x75: 0x71 salt, 0x72 garlic, 0x73 cooking wine, 0x74 spices, 0x75 pepper. Each camp has
// wine, salt and one of the other three (A garlic, B spices, C pepper). Only they can go into a pan that already cooks.
// Using one destroys it; a new one appears at its place (state 11) and can be taken after the record's +0x3c frames. One
// put back (held click on nothing) flies home (state 1) and is there again at once.
//
// A dish: one main food, then wine, salt, spice (each only if it is there), stir to stage 3, serve on the bot's own
// plate; the game makes the NPC eat. A human who points at / clicks what a bot holds or uses gets it; a pot he only
// touched goes back to the bot's dish in it after a moment (kPotHold), one he puts his own food in sends the bot to another.
#include "hle/camp_bots.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>

#include "guest/cpu.h"
#include "guest/hle.h"
#include "guest/memory.h"
#include "hle/common.h"
#include "hle/ctrl.h"
#include "hle/region.h"
#include "hle/thumb_asm.h"

namespace hle {
namespace {

using guest::Cpu;
using guest::Memory;

// ---- eboot, US 1.09 only (camp_bots_install) --------------------------------------------------------------------------
constexpr uint32_t kSite = 0x812c41fa, kSiteFn = 0x813e8896;  // Act mode 2: bl "state entered"(Act, 1), result unused
constexpr uint8_t kSiteCode[] = {0x01, 0x21, 0x24, 0xf1, 0x4c, 0xfb, 0xd5, 0xf8, 0xb0, 0x00};  // movs r1,#1 ; bl ; ldr.w r0,[r5,#0xb0]
constexpr uint32_t kStub = 0x81d1e000;  // after Transmogrify's page (transmog.cpp kCaveUs)
constexpr uint32_t kCtx = 0x817eeaa4, kMasks = 0x8183e684, kCampAIVt = 0x81741ae8, kCursorAIVt = 0x81749084, kEntityVt = 0x817710dc;
constexpr uint32_t kCmdInit = 0x810a0b66, kCmdFini = 0x81391792, kCmdVt = 0x81607538, kMoveVt = 0x817495ac;
constexpr uint32_t kSendRequest = 0x8128fbdc, kFoodLayout = 0x81292e94, kCamXform = 0x813caa92, kSetupScene = 0x81031bf0;
constexpr uint32_t kItems = 0x817d8bac, kItemSize = 0x1c, kItemCount = 0x294;  // +4 kind (0x15 food), +8 index
constexpr uint32_t kFoods = 0x817e3480, kFoodSize = 0x54, kFoodCount = 0x28;
constexpr uint32_t kCampName[3] = {0x815bea60, 0x815bea74, 0x815bea88};       // "round/Camp_A.brb" ...
constexpr uint32_t kIfVts[] = {0x8174353c, 0x81744024, 0x81744b00, 0x817455e0, 0x817460c8};  // bubble, dish, pan, plate, food
// ctx
constexpr uint32_t kCtxCamSet = 0x54, kCtxPs = 0x58, kCtxPm = 0x5c, kCtxAct = 0x60, kCtxOm = 0x64, kCtxWm = 0x70, kCtxView = 0x78;
constexpr uint32_t kPsSlot = 0xb490, kPsHost = 0xb491;
constexpr uint32_t kSlotSize = 0x23ac, kSlotType = 0x2258, kSlotFlags = 0x225c;  // from pm
constexpr uint32_t kOmObjs = 0x68, kOmCursors = 0xe8, kOmCamp = 0x138;
constexpr uint32_t kWmTimer = 0x3b4, kTimerLeft = 0x4b0;
constexpr uint32_t kAiState = 0x3c, kAiEntity = 0x50, kCampHover = 0x9fc, kCursorClick = 0xa44;
// objects
constexpr uint32_t kState = 0x98, kHeldPart = 0x300, kPosX = 0x304, kPosY = 0x308, kIface = 0x340, kSub = 0x628, kAi = 0x7fc;
constexpr uint32_t kKind = 0x2170, kItem = 0x21b4, kLink = 0x2db8, kStage = 0x2dba, kTimer = 0x2dbc;
constexpr uint32_t kSpiceBits = 0x3028, kToPan = 0x3028;                      // pan / food
constexpr uint32_t kButton0 = 0x302c, kButton1 = 0x3040;                      // bubble: float x0 y0 x1 y1
constexpr uint32_t kLock = 0x305c;                                            // bubble: s32, > 0 = does not open (its hover 0x812943fe)
constexpr uint32_t kCurHidden = 0x2dc4, kCurShow = 0x2dd4, kCurGrip = 0x2df0, kCurToX = 0x2df4, kCurToY = 0x2df8, kCurHeld = 0x2e04;
// interface / AI vtable slots
constexpr uint32_t kCanTouch = 0xc, kOnClick = 0x20, kHover = 0x24, kHeldOver = 0x34, kHeldClick = 0x38, kIsOwner = 0x9c, kSend = 0xa4;
constexpr uint32_t kObjMin = 0x3060;
constexpr int kRestFrames = 5999, kMaxObj = 64;

// ---- tuning: all the bots' timing is here. g_speed scales every one of these (2 = twice as fast); DCP_BOT_SPEED=<x>. ----
// On top: g_pct, the player's pace in percent (DCP_BOT_COOK_SPEED, launcher slider; 100 = this tuning), scales them and the rests.
// The reference is a skilled player in a hurry at 60 fps: a reach in 0.2..0.35 s, a click 0.1..0.15 s after it.
float g_speed = 0.75f;  // user play-test 2026-12-07: 25% slower, so a player can reach the seasonings too
int g_pct = 100;        // the player's pace (cook_speed_percent)
constexpr float kGlideBase = 6.f, kGlidePerPx = 1.f / 42.f, kGlideJitter = 3.f;  // frames for a reach of d px
constexpr float kClickLo = 5.f, kClickHi = 8.f;                                  // arrival -> click
constexpr float kNextLo = 1.f, kNextHi = 4.f;                                    // one action -> the next
constexpr float kStart = 10.f, kStagger = 14.f;                                  // first move of slot s: kStart + s * kStagger (+ as much again at random)
// Not scaled (frames of the 5999-frame camp):
constexpr int kLastDish = 900;    // no new dish with less than this left (about 640 to cook + 260 to eat)
constexpr int kLastSpice = 550;   // no more seasonings with less than this left
constexpr int kUnattended = 180;  // a human's spare pot nobody has touched for this long may be taken over (3 s)
constexpr int kPotAway = 60;      // a human has held a bot's dish this long: the bot starts another in a free pot
constexpr int kPotHold = 120;     // a pot a human clicked, or whose dish he got from a bot, is left alone this long once it can be clicked (2 s)
constexpr int kBurnSoon = 150;    // a dish that would burn this soon ...
constexpr int kBurnHold = 20;     // ... is left alone only this long

// ---- what to cook ----
// Dish value (PS4 asm 0x389ef0 / 0x38c0c0, notes/map/camp_cooking.md): score = record +4 x stage factor (0.2 / 0.6 / 1.0 ready / 0.3 burnt) x one factor per
// seasoning in it (record +0x40.. for 0x71..0x75). The two outer pots fry, the two middle ones stew;
// that picks the dish's name and its buff values (record +8 / +0x1c), not the score.
// A main is worth the score it reaches ready and with all of this camp's seasonings; equal scores: the larger sum of the
// four buff values. main_score() takes both from the game's food records. A line in kTaste replaces the score of one main
// (fried / stewed) and can limit its seasonings (bits item - 0x71; 0 = all).
struct Taste {
    uint32_t item;
    int fry, stew;
    uint32_t spices;
};
constexpr Taste kTaste[] = {
    {0, 0, 0, 0},
};
const Taste* taste(uint32_t item) {
    for (const Taste& t : kTaste)
        if (t.item && t.item == item) return &t;
    return nullptr;
}
bool stews(int pan) { return pan == 1 || pan == 2; }
int main_score(uint32_t item, int pan);  // dish score x 100 + buffs
bool wants_spice(uint32_t main, uint32_t spice) {
    const Taste* t = taste(main);
    return !t || !t->spices || (t->spices & (1u << (spice - 0x71)));
}

Memory* g_mem = nullptr;
Cpu* g_cpu = nullptr;      // the game thread, during tick()
uint32_t g_scratch = 0;    // guest block: +0 / +8 two vec2 arguments, +0x40 a command
bool g_on = false, g_log = false, g_dev_on = false;
int g_calls = 0;           // game calls this frame, and their time
uint64_t g_call_ns = 0;
using Clock = std::chrono::steady_clock;
uint64_t ns_since(Clock::time_point t0) { return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - t0).count()); }

template <class T> T rd(uint32_t a) { return g_mem->read<T>(a); }
template <class T> void wr(uint32_t a, T v) { g_mem->write<T>(a, v); }
bool readable(uint32_t a, uint32_t n) { return a >= 0x10000 && g_mem->valid(a, n); }
uint32_t call(uint32_t fn, std::initializer_list<uint32_t> args) {
    const auto t0 = Clock::now();
    const uint32_t r = g_cpu->call(fn | 1, args);
    ++g_calls, g_call_ns += ns_since(t0);
    return r;
}
uint32_t vcall(uint32_t obj, uint32_t slot, std::initializer_list<uint32_t> args) { return call(rd<uint32_t>(rd<uint32_t>(obj) + slot), args); }
void out(const char* f, ...) {
    char m[320];
    va_list ap;
    va_start(ap, f);
    std::vsnprintf(m, sizeof m, f, ap);
    va_end(ap);
    std::fputs(m, stderr);
}

struct Vec2 { float x, y; };

// ---- this frame's view of the camp ----
struct Obj {
    uint32_t p;
    int32_t sub;
    uint16_t id, link;
    uint8_t state;
    int8_t stage;    // pans
    uint32_t item;   // foods
};
struct View {
    uint32_t scene, om, ai, pm;
    Obj o[kMaxObj];
    int n;
    const Obj* bubble[4];
    const Obj* carrier[4];
    const Obj* pan[4];
    const Obj* plate[4];
    uint32_t cursor[4];
    uint32_t held[4];  // object held by each cursor (0 none)
    uint16_t hover[4];
    bool present[4], npc[4], clicked[4];  // clicked: the human clicked this frame
    bool local[4];                        // slot type 0; a guest's hero is type 1 (remote) on the host
    bool left[4];                         // the hero of a guest who left: an NPC, but the game drops whatever it holds (the cursor watchdog)
    int humans, remain;
};
View g;

uint16_t obj_id(uint32_t o) {  // GetId 0x8105c708: s16 +0x6c of the AI's entity
    const uint32_t ai = rd<uint32_t>(o + kAi), e = rd<uint32_t>(ai + kAiEntity);
    return readable(e, 0x70) && rd<uint32_t>(e) == kEntityVt ? rd<uint16_t>(e + 0x6c) : 0xffff;
}
bool seasoning(uint32_t item) { return item >= 0x71 && item <= 0x75; }
const char* spice_name(uint32_t item) {
    static const char* const n[] = {"salt", "garlic", "wine", "spices", "pepper"};
    return seasoning(item) ? n[item - 0x71] : "food";
}


// False = not cooking, guest, or something unreadable.
bool look() {
    const uint32_t sc = rd<uint32_t>(kCtx);
    if (!readable(sc, 0x100)) return false;
    const uint32_t om = rd<uint32_t>(sc + kCtxOm), camp = rd<uint32_t>(om + kOmCamp);
    if (!om || !camp) return false;  // no camp: almost every frame ends here
    const uint32_t ps = rd<uint32_t>(sc + kCtxPs), pm = rd<uint32_t>(sc + kCtxPm);
    if (!readable(om, 0x220) || !readable(pm, 4 * kSlotSize + 0x100) || !readable(ps + kPsSlot, 2) || !readable(camp, 0x3720)) return false;
    const uint32_t ai = rd<uint32_t>(camp + kAi);
    if (!readable(ai, 0xa08) || rd<uint32_t>(ai) != kCampAIVt) return false;
    if (rd<uint8_t>(ai + kAiState) != 0xaa || rd<uint8_t>(ai + kAiState + 1) != 0) return false;
    if (rd<uint8_t>(ps + kPsSlot) != rd<uint8_t>(ps + kPsHost)) return false;

    std::memset(&g, 0, sizeof g);
    g.scene = sc, g.om = om, g.ai = ai, g.pm = pm;
    const uint32_t b = rd<uint32_t>(om + kOmObjs), e = rd<uint32_t>(om + kOmObjs + 4);
    if (e <= b || (e - b) / 0x10 > 4096 || !readable(b, e - b)) return false;
    for (uint32_t it = b; it < e && g.n < kMaxObj; it += 0x10) {
        const uint32_t p = rd<uint32_t>(it + 4);
        if (!readable(p, kObjMin) || rd<int32_t>(p + kKind) != 2) continue;
        const uint32_t vt = rd<uint32_t>(p + kIface);
        if (std::find(std::begin(kIfVts), std::end(kIfVts), vt) == std::end(kIfVts)) continue;
        Obj& o = g.o[g.n++];
        o.p = p;
        o.sub = rd<int32_t>(p + kSub);
        o.id = obj_id(p);
        o.link = rd<uint16_t>(p + kLink);
        o.state = rd<uint8_t>(p + kState);
        o.stage = rd<int8_t>(p + kStage);
        o.item = rd<uint32_t>(p + kItem) & 0x1ffffff;
        if (o.sub < 0) continue;
        if (o.sub < 4) g.bubble[o.sub] = &o;
        else if (o.sub < 8) g.carrier[o.sub - 4] = &o;
        else if (o.sub < 12) g.pan[o.sub - 8] = &o;
        else if (o.sub < 16) g.plate[o.sub - 12] = &o;
    }
    for (int i = 0; i < 4; ++i) {
        if (!g.bubble[i] || !g.carrier[i] || !g.pan[i]) return false;  // plates: only the occupied slots have one
        const uint32_t s = pm + uint32_t(i) * kSlotSize;
        g.present[i] = rd<int32_t>(s + kSlotType) != -1;
        g.local[i] = rd<int32_t>(s + kSlotType) == 0;
        g.npc[i] = g.present[i] && (rd<uint32_t>(s + kSlotFlags) & rd<uint32_t>(kMasks));
        if (g.present[i] && !g.npc[i]) ++g.humans;
        g.left[i] = g.npc[i] && (rd<uint32_t>(s + kSlotFlags) & rd<uint32_t>(kMasks + 4));
        const uint32_t c = rd<uint32_t>(om + kOmCursors + uint32_t(i) * 0x10);
        if (readable(c, 0x2e08)) {
            g.cursor[i] = c;
            const uint32_t h = rd<uint32_t>(c + kCurHeld);
            g.held[i] = h ? h - kHeldPart : 0;
        }
        g.hover[i] = rd<uint16_t>(ai + kCampHover + uint32_t(i) * 2);
        if (g.cursor[i]) {  // click latch of the cursor AI (what the dispatcher reads, 0x8129f978), or the hand closing
            const uint32_t cai = rd<uint32_t>(g.cursor[i] + kAi), at = g.cursor[i];
            static struct { bool grip, closing; float x, y; } was[4];
            auto& w = was[i];
            const bool grip = rd<uint8_t>(at + kCurGrip) != 0;
            const float x = rd<float>(at + kPosX), y = rd<float>(at + kPosY);
            // A finger closes the hand where it lies and only then moves it (the target jumps first, the hand follows):
            // that click counts once the hand is there, not at the place the last tap left it.
            w.closing = grip && (w.closing || !w.grip);
            const bool there = std::fabs(rd<float>(at + kCurToX) - x) + std::fabs(rd<float>(at + kCurToY) - y) < 24.f && std::fabs(x - w.x) + std::fabs(y - w.y) < 24.f;
            g.clicked[i] = (readable(cai, 0xa50) && rd<uint32_t>(cai) == kCursorAIVt && rd<uint8_t>(cai + kCursorClick)) || (w.closing && there);
            if (there) w.closing = false;
            w.grip = grip, w.x = x, w.y = y;
        }
    }
    const uint32_t tm = rd<uint32_t>(rd<uint32_t>(sc + kCtxWm) + kWmTimer);
    g.remain = readable(tm, kTimerLeft + 4) ? rd<int32_t>(tm + kTimerLeft) : -1;
    return true;
}

const Obj* find(uint32_t p, uint16_t id) {
    for (int i = 0; i < g.n; ++i)
        if (g.o[i].p == p && g.o[i].id == id) return &g.o[i];
    return nullptr;
}
const Obj* held_obj(int p) {
    for (int i = 0; i < g.n; ++i)
        if (g.held[p] && g.o[i].p == g.held[p]) return &g.o[i];
    return nullptr;
}
bool human(int i) { return g.present[i] && !g.npc[i]; }
// A hand left lying somewhere still "points" at what is under it as far as the game goes (P1's starts over pan 2's
// bubble). Only one that moved, clicked or was closed (button / finger down) in the last moment counts as a human at that thing.
constexpr int kIdleHand = 90;
struct HandWatch {
    float x, y;
    int still;
};
HandWatch g_watch[4];
bool awake(int i) { return g_watch[i].still < kIdleHand; }
void watch_hands() {
    for (int i = 0; i < 4; ++i) {
        if (!human(i) || !g.cursor[i]) {
            g_watch[i] = {0, 0, kIdleHand};
            continue;
        }
        const float x = rd<float>(g.cursor[i] + kPosX), y = rd<float>(g.cursor[i] + kPosY);
        HandWatch& w = g_watch[i];
        if (g.clicked[i] || rd<uint8_t>(g.cursor[i] + kCurGrip) || std::fabs(x - w.x) + std::fabs(y - w.y) > 0.5f) w = {x, y, 0};
        else if (w.still < kIdleHand) ++w.still;
    }
}
bool human_on(const Obj* o) {  // a human points at it or holds it
    for (int i = 0; i < 4; ++i)
        if (human(i) && (g.held[i] == o->p || (g.hover[i] == o->id && awake(i)))) return true;
    return false;
}
bool held_by_any(const Obj* o) {
    for (int i = 0; i < 4; ++i)
        if (g.held[i] == o->p) return true;
    return false;
}

// ---- the game's touch interface ----
// CanTouch, remembered for the rest of the frame (or until something is clicked): it runs guest code.
// A bubble's is worked out here: the game's own (0x812942bc) collects all the camp's objects twice for it.
bool bubble_can_touch(const Obj* a, int p) {
    const uint32_t wm = rd<uint32_t>(g.scene + kCtxWm), pan = g.pan[a->sub]->p;
    if (rd<uint32_t>(wm + 0x134) || !g.cursor[p] || rd<uint32_t>(g.cursor[p] + kCurHeld)) return false;
    const uint8_t st = rd<uint8_t>(pan + kState);
    if (rd<int8_t>(pan + kStage) <= 0 || st == 4 || st == 5 || st == 6) return false;
    for (int i = 0; i < g.n; ++i)  // a seasoning is falling in
        if (g.o[i].sub >= 16 && seasoning(g.o[i].item) && rd<uint8_t>(g.o[i].p + kState) == 2 && rd<uint16_t>(g.o[i].p + kToPan) == g.pan[a->sub]->id) return false;
    return true;
}
uint8_t g_can[kMaxObj][4];
bool can_touch(const Obj* o, int p) {
    if (o->sub < 4) return bubble_can_touch(o, p);
    uint8_t& c = g_can[o - g.o][p];
    if (!c) c = (vcall(o->p + kIface, kCanTouch, {o->p + kIface, uint32_t(p)}) & 0xff) ? 2 : 1;
    return c == 2;
}
void forget_touch() { std::memset(g_can, 0, sizeof g_can); }
void touch(const Obj* o, int p, uint32_t slot, Vec2 at) {
    wr(g_scratch, at.x), wr(g_scratch + 4, at.y);
    vcall(o->p + kIface, slot, {o->p + kIface, uint32_t(p), g_scratch});
}
void hover(const Obj* o, int p, Vec2 at) { touch(o, p, kHover, at); }
void click(const Obj* o, int p, Vec2 at) { touch(o, p, kOnClick, at), forget_touch(); }
void held_call(int p, uint32_t slot, const Obj* target) {
    const Obj* h = held_obj(p);
    if (!h) return;
    vcall(h->p + kIface, slot, {h->p + kIface, uint32_t(p), target ? target->p + kHeldPart : 0});
    if (slot == kHeldClick) forget_touch();
}

// ---- places, in cursor space (camera 0x28: 1280 x 720, centre 0,0, y down) ----
Vec2 from_world(Vec2 w) {
    const uint32_t vi = rd<uint32_t>(g.scene + kCtxView);
    if (!readable(vi, 0x334)) return w;
    const int32_t set = rd<int32_t>(g.scene + kCtxCamSet);
    const auto cam = [&](int32_t c) { return uint32_t(c < 0x2b ? c + set * 0x2b : c); };  // 0x8107351c
    wr(g_scratch, w.x), wr(g_scratch + 4, w.y), wr(g_scratch + 8, 0.f), wr(g_scratch + 12, 0.f);
    call(kCamXform, {g_scratch + 8, cam(0x28), cam(rd<int32_t>(vi + 0x330)), g_scratch});
    const Vec2 o{rd<float>(g_scratch + 8), rd<float>(g_scratch + 12)};
    return std::isfinite(o.x) && std::isfinite(o.y) ? o : w;
}
Vec2 food_place(const Obj* o) {  // middle of its hit rect
    Vec2 w{rd<float>(o->p + kPosX), rd<float>(o->p + kPosY)};
    const uint32_t r = call(kFoodLayout, {o->p});
    if (readable(r, 0x3c)) {
        w.x += 0.5f * float(rd<int32_t>(r + 0x28) + rd<int32_t>(r + 0x30));
        w.y += 0.5f * float(rd<int32_t>(r + 0x2c) + rd<int32_t>(r + 0x34));
    }
    return from_world(w);
}
// World points inside the hit rects (int x0 y0 x1 y1 at 0x815be36c for the pans, 0x815be3ac for the plates).
constexpr Vec2 kPan[4] = {{-234, -106}, {-63, -153}, {101, -130}, {275, -90}};
constexpr Vec2 kPlate[4] = {{-342, 246}, {-111, 232}, {126, 248}, {355, 242}};
Vec2 bubble_place(const Obj* a, int which) {  // middle of button 0 (flip) / 1 (serve): the bubble's OnClick 0x81294570
    const uint32_t r = a->p + (which ? kButton1 : kButton0);
    return {0.5f * (rd<float>(r) + rd<float>(r + 8)), 0.5f * (rd<float>(r + 4) + rd<float>(r + 12))};
}

// ---- bots ----
enum class Job : uint8_t { Rest, Take, Drop, Flip, Serve, Plate, Release, Over };
const char* const kJobName[] = {"rest", "take", "drop", "stir", "serve", "plate", "release", "over"};

constexpr int kTrail = 30;
struct Bot {
    bool active;
    Job job;
    int phase;           // per job
    int t, until;        // ticks in this phase; pause length
    int job_t;           // ticks in this job
    int pan;             // claimed pan 0..3, -1 none
    bool cooking;        // the claimed pan got our food
    int dishes, fails;
    uint32_t used, skipped;  // seasonings already in / reported as not there (bit item - 0x71)
    uint32_t main_item;  // the dish's main food
    int began, busy;     // tick the dish was started; frames spent on finished dishes
    int wants;           // ticks this bot has been waiting for a pot
    int stuck;           // frames the pan has been pointed at without its bubble opening
    int near_h[4];       // frames each human has been at the thing in the hand
    Vec2 trail[kTrail];  // where the hand was; a guest sees it that much later
    uint32_t food;       // target or held food
    uint16_t food_id;
    uint32_t food_item;
    // hand
    Vec2 pos, from, to;
    int mt, mdur;
    float bend;
    bool grip;
    int grip_t, idle_t, since_send;
    Vec2 sent;
    uint32_t rng;
};
Bot g_bot[4];
int g_ticks = 0, g_missing = 0;
bool g_running = false;

// ---- pots ----
// by: the slot whose main food is in the pot (or flying in), kNobody = empty, kUnknown = someone's we did not see.
// hold: frames the bots leave it alone, a human clicked it. home: the pot kept free for a human who is not cooking: the one
// he cooked in last, at first the leftmost (second human: the next one).
constexpr int kNobody = -1, kUnknown = 9;
struct Pot {
    int by, hold;
    bool said;
    int away;     // how long a human has had a bot's dish from it in the hand
    int idle;     // frames since a human last moved or clicked on it, or its owner carried something
    int touched;  // tick of the last human click on it / food put in / dish held
};
uint32_t g_spices = 0;  // the seasonings this camp has (bit item - 0x71)
Pot g_pot[4];
int g_home[4];
struct Give {  // a food a bot let go of for human h
    uint32_t food;
    uint16_t id;
    bool clicked;
    int until;
};
Give g_give[4];

int frames(float n) { return cook_frames(n, g_speed, g_pct); }  // a timed step at the tuned pace x the player's
int waits(int n) { return cook_frames(float(n), 1.f, g_pct); }   // a rest that is not part of the tuning, at the player's pace

int rnd(Bot& b, int lo, int hi) {
    b.rng ^= b.rng << 13, b.rng ^= b.rng >> 17, b.rng ^= b.rng << 5;
    return lo + int(b.rng % uint32_t(hi - lo + 1));
}
void say(int s, const char* f, ...) {
    char m[220];
    va_list ap;
    va_start(ap, f);
    std::vsnprintf(m, sizeof m, f, ap);
    va_end(ap);
    const bool key = (m[0] >= 'A' && m[0] <= 'Z') || std::strstr(m, "on the plate");  // FAILED, YIELDS, ...; the rest: DCP_BOT_LOG=1
    if (g_log || key) out("[camp-bot] p%d t%d left %d: %s\n", s, g_ticks, g.remain, m);
}

// Hand: the bot's own eased path feeds the cursor's target; the game's smoothing does the rest.
void move_to(Bot& b, Vec2 to) {
    const float dx = to.x - b.pos.x, dy = to.y - b.pos.y, d = std::sqrt(dx * dx + dy * dy);
    b.from = b.pos, b.to = to, b.mt = 0;
    b.mdur = d < 2 ? 1 : frames(kGlideBase + d * kGlidePerPx + kGlideJitter * 0.01f * float(rnd(b, 0, 100)));
    b.bend = d * 0.0012f * float(rnd(b, -60, 60));
}
bool moving(const Bot& b) { return b.mt < b.mdur; }
void send_move(int s, Bot& b) {  // CMD_CURSOR_MOVE, as 0x812a15a8..0x812a176c
    const uint32_t cai = rd<uint32_t>(g.cursor[s] + kAi), c = g_scratch + 0x40;
    if (!readable(cai, 0xa50) || rd<uint32_t>(cai) != kCursorAIVt) return;
    call(kCmdInit, {c, 0});
    wr<uint32_t>(c, kMoveVt);
    wr<float>(c + 0x118, b.pos.x), wr<float>(c + 0x11c, b.pos.y);
    wr<uint32_t>(c + 0x120, b.grip ? 0x01000001u : 0x01000000u);  // +0x120 grip, +0x123 moved (= visible)
    wr<uint64_t>(c + 0x124, 0), wr<uint32_t>(c + 0x12c, 0);
    vcall(cai, kSend, {cai, c, 1, 1});
    wr<uint32_t>(c, kCmdVt);
    call(kCmdFini, {c});
    b.sent = b.pos, b.since_send = 0;
}
void hand(int s, Bot& b, bool want) {
    if (moving(b)) {
        ++b.mt;
        const float u = float(b.mt) / float(b.mdur), k = u * u * (3 - 2 * u), a = 4 * k * (1 - k) * b.bend;
        const float dx = b.to.x - b.from.x, dy = b.to.y - b.from.y, d = std::sqrt(dx * dx + dy * dy) + 1.f;
        b.pos = {b.from.x + dx * k - dy / d * a, b.from.y + dy * k + dx / d * a};
        if (b.mt >= b.mdur) b.pos = b.to;
    }
    if (b.grip && --b.grip_t <= 0) b.grip = false, b.since_send = 99;
    b.idle_t = want || moving(b) ? 0 : b.idle_t + 1;
    if (b.idle_t > 50) return;  // nothing to do: the cursor fades out by itself
    const uint32_t c = g.cursor[s];
    wr<uint8_t>(c + kCurHidden, 0);  // Cursor::Show 0x8129fa8a
    if (rd<int32_t>(c + kCurShow) < 2) wr<int32_t>(c + kCurShow, 2);
    wr<float>(c + kCurToX, b.pos.x), wr<float>(c + kCurToY, b.pos.y);
    wr<float>(c + kPosX, b.pos.x), wr<float>(c + kPosY, b.pos.y);  // the engine's own smoothing is capped at 20 px a frame
    ++b.since_send;
    const bool off = std::fabs(b.sent.x - b.pos.x) + std::fabs(b.sent.y - b.pos.y) > 0.5f;
    if ((off && b.since_send >= 3) || b.since_send >= 20) send_move(s, b);
}
void pinch(Bot& b) { b.grip = true, b.grip_t = 8, b.since_send = 99; }
Vec2 real_pos(int s) { return {rd<float>(g.cursor[s] + kPosX), rd<float>(g.cursor[s] + kPosY)}; }

void start(int s, Bot& b, Job j, const char* why) {
    b.job = j, b.phase = 0, b.t = b.job_t = 0;
    b.until = b.stuck = 0;
    say(s, "%s (%s) pan %d", kJobName[int(j)], why, b.pan);
}
void rest(int s, Bot& b, int lo, int hi, const char* why) {
    start(s, b, Job::Rest, why);
    b.until = rnd(b, lo, hi);
}
void next(Bot& b) { ++b.phase, b.t = 0, b.until = 0; }
void settle(Bot& b) { next(b), b.until = rnd(b, frames(kClickLo), frames(kClickHi)); }  // arrived: a moment, then the click
void go_on(int s, Bot& b, const char* why) { rest(s, b, frames(kNextLo), frames(kNextHi), why); }
void fail(int s, Bot& b, const char* why) {
    ++b.fails;
    say(s, "FAILED %s phase %d: %s", kJobName[int(b.job)], b.phase, why);
    if (g.held[s]) start(s, b, Job::Release, "after a failed step");
    else rest(s, b, waits(20), waits(40), "after a failed step");
}

// CampObj REQUEST as the pan's own code sends it (0x8128fbdc(ai, state, IsOwner(ai), player, cursor op, link)).
void wake_pan(int s, const Obj* pan) {
    const uint32_t ai = rd<uint32_t>(pan->p + kAi);
    if (!readable(ai, 0x1a8)) return;
    uint32_t link = 0;
    for (int i = 0; i < g.n; ++i)
        if (g.o[i].sub >= 16 && g.o[i].id == pan->link) link = g.o[i].p;
    if (!link) return;
    const uint32_t own = vcall(ai, kIsOwner, {ai}) & 0xff;
    call(kSendRequest, {ai, 1, own, uint32_t(-1), 0, link});
    say(s, "pan %d pointed at but no bubble: asked out of state 0", pan->sub - 8);
}

// The same for a guest's hand: the handlers send nothing for a slot that is not local.
void request(const Obj* o, int state, int player, int op) {
    const uint32_t ai = rd<uint32_t>(o->p + kAi);
    if (readable(ai, 0x1a8)) call(kSendRequest, {ai, uint32_t(state), 1, uint32_t(player), uint32_t(op), 0});
    forget_touch();
}

// Food record of an item, as 0x8103fee4: the item table's kind 0x15 -> its index -> the food table. 0 = not a food.
uint32_t food_record(uint32_t item) {
    if (item >= kItemCount) return 0;
    const uint32_t it = kItems + item * kItemSize, k = rd<uint32_t>(it + 8);
    return rd<uint32_t>(it + 4) == 0x15 && k < kFoodCount ? kFoods + k * kFoodSize : 0;
}

bool claimed(int pan, int but) {
    for (int i = 0; i < 4; ++i)
        if (i != but && g_bot[i].active && g_bot[i].pan == pan) return true;
    return false;
}
bool food_coming(const Obj* pan) {  // a food on its way into this pan (state 15 / 2, food+0x3028 = pan id)
    for (int i = 0; i < g.n; ++i)
        if (g.o[i].sub >= 16 && (g.o[i].state == 15 || g.o[i].state == 2) && rd<uint16_t>(g.o[i].p + kToPan) == pan->id)
            return true;
    return false;
}
bool pan_free(int i) {
    const Obj* p = g.pan[i];
    return p->stage <= 0 && p->link == 0xffff && (p->state == 0xa4 || p->state == 0 || p->state == 1) && !food_coming(p);
}
bool pan_soon(int i) { return pan_free(i) || g.pan[i]->state == 6; }  // 6: its dish is on a plate, it empties
bool pot_busy(int i) { return g_pot[i].by != kNobody || claimed(i, -1); }
bool reserved(int pan) {  // kept free for a human who is not cooking
    bool kept[4] = {};
    for (int h = 0; h < 4; ++h) {
        if (!human(h)) continue;
        bool cooks = false;
        for (int i = 0; i < 4; ++i) cooks |= g_pot[i].by == h || (g_pot[i].away > kPotAway && g.held[h] == g.carrier[i]->p);
        if (cooks) continue;
        int i = g_home[h];
        if (i < 0 || pot_busy(i) || kept[i])
            for (i = 0; i < 4 && (pot_busy(i) || kept[i]);) ++i;
        if (i < 4) kept[i] = true;
    }
    return kept[pan];
}
bool food_free(const Obj& f, int s);
// Not reserved, not claimed, empty (or about to be). The bot that has waited longest goes first.
int pick_pan(int s) {
    for (int i = 0; i < 4; ++i)
        if (i != s && g_bot[i].active && g_bot[i].pan < 0 && g_bot[i].wants > g_bot[s].wants && g_bot[i].job == Job::Rest) return -1;
    int best = -1, worth = -1;
    for (int pass = 0; pass < 2 && best < 0; ++pass)  // one with no human hand at it; any
        for (int i = 0; i < 4; ++i) {
            if (claimed(i, s) || reserved(i) || !(pan_free(i) || (g_pot[i].by == s && pan_soon(i)))) continue;
            if (pass < 1 && (g_pot[i].hold || human_on(g.pan[i]) || human_on(g.bubble[i]))) continue;
            int v = 0;  // the best main there is now, fried or stewed; then the own pot
            for (int k = 0; k < g.n; ++k)
                if (g.o[k].sub >= 16 && !seasoning(g.o[k].item) && food_free(g.o[k], s)) v = std::max(v, main_score(g.o[k].item, i));
            v = v * 2 + (i == s);
            if (v > worth) best = i, worth = v;
        }
    return best;
}
// A pot of a human who uses more than one, which nobody has touched for kUnattended frames; not the one he touched last.
int unattended_pot(int s) {
    for (int i = 0; i < 4; ++i)
        if (i != s && g_bot[i].active && g_bot[i].pan < 0 && g_bot[i].wants > g_bot[s].wants && g_bot[i].job == Job::Rest) return -1;
    int best = -1;
    for (int h = 0; h < 4; ++h) {
        if (!human(h)) continue;
        int n = 0, keep = -1;
        for (int i = 0; i < 4; ++i) {
            if (g_pot[i].by != h && g.held[h] != g.carrier[i]->p) continue;
            ++n;
            if (keep < 0 || g_pot[i].touched > g_pot[keep].touched) keep = i;
        }
        for (int i = 0; i < 4 && n > 1; ++i) {
            const Obj* p = g.pan[i];
            if (i == keep || g_pot[i].by != h || g_pot[i].idle < kUnattended || claimed(i, s)) continue;
            if (p->stage <= 0 || p->state == 5 || p->state == 6 || held_by_any(g.carrier[i])) continue;
            if (best < 0 || p->stage > g.pan[best]->stage) best = i;
        }
    }
    return best;
}
bool taken(int s, int pan) { return g_pot[pan].by != kNobody && g_pot[pan].by != s; }
int stage_frames(const Obj* pan);
bool can_click(int i) {  // the dish in pot i can be clicked: not out, flying back or stirred, nothing falls in, the bubble is not locked
    const Obj* p = g.pan[i];
    return (p->state == 0 || p->state == 3) && !food_coming(p) && rd<int32_t>(g.bubble[i]->p + kLock) <= 0;
}
// Whose food is in which pot, and which ones a human has just clicked.
void watch_pots() {
    struct Last {
        uint32_t food;
        int at;
    };
    static Last last[4];
    if (g_ticks <= 1) std::memset(last, 0, sizeof last);
    for (int i = 0; i < 4; ++i) {
        const Obj* h = held_obj(i);
        if (h && h->sub >= 16) last[i] = {h->p, g_ticks};
        if (!human(i)) g_home[i] = -1;
        else if (g_home[i] < 0) {
            bool has[4] = {};
            for (int k = 0; k < 4; ++k)
                if (g_home[k] >= 0) has[g_home[k]] = true;
            for (g_home[i] = 0; g_home[i] < 3 && has[g_home[i]];) ++g_home[i];
        }
    }
    for (int i = 0; i < g.n; ++i)
        if (g.o[i].sub >= 16 && seasoning(g.o[i].item)) g_spices |= 1u << (g.o[i].item - 0x71);
    for (int i = 0; i < 4; ++i) {
        const Obj* p = g.pan[i];
        Pot& q = g_pot[i];
        bool away = false;
        for (int h = 0; h < 4; ++h) away |= human(h) && g.held[h] == g.carrier[i]->p;
        q.away = away ? q.away + 1 : 0;
        ++q.idle;
        if (away) q.touched = g_ticks;
        for (int h = 0; h < 4; ++h) {
            if (!human(h)) continue;
            const bool on = g.hover[h] == p->id || g.hover[h] == g.bubble[i]->id;
            if (on && g.clicked[h]) q.touched = g_ticks;
            if (away || (on && !g_watch[h].still) || (q.by == h && g.held[h] && awake(h))) q.idle = 0;  // a parked hand does not count
        }
        if (!q.hold) q.said = false;
        else if (p->stage <= 0 || can_click(i)) --q.hold;
        for (int h = 0; h < 4; ++h)
            if (human(h) && g.clicked[h] && (g.hover[h] == p->id || g.hover[h] == g.bubble[i]->id)) q.hold = kPotHold;
        if (q.hold > kBurnHold && p->stage == 3 && stage_frames(p) - rd<int32_t>(p->p + kTimer) < kBurnSoon) q.hold = kBurnHold;
        const Obj* f = nullptr;
        for (int k = 0; k < g.n; ++k) {
            const Obj& o = g.o[k];
            if (o.sub < 16 || seasoning(o.item)) continue;
            if ((p->link != 0xffff && o.id == p->link) || ((o.state == 15 || o.state == 2) && rd<uint16_t>(o.p + kToPan) == p->id)) f = &o;
        }
        if (!f && p->stage <= 0 && (p->state < 2 || p->state > 6)) {
            q.by = kNobody;
            continue;
        }
        if (q.by != kNobody || !f) continue;
        int at = -1;
        q.by = kUnknown;
        for (int k = 0; k < 4; ++k)
            if (last[k].food == f->p && last[k].at > at) q.by = k, at = last[k].at;
        if (q.by < 4 && human(q.by)) {
            g_home[q.by] = i, q.touched = g_ticks, q.idle = 0;
            out("[camp-bot] t%d: p%d cooks in pot %d (item %x)\n", g_ticks, q.by, i, f->item);
        }
    }
}
bool food_free(const Obj& f, int s) {
    if (f.sub < 16 || (f.state != 0xa4 && f.state != 9) || held_by_any(&f) || human_on(&f)) return false;
    for (const Give& v : g_give)
        if (v.food == f.p && v.id == f.id) return false;  // let go for a human a moment ago
    for (int i = 0; i < 4; ++i)
        if (i != s && g_bot[i].active && g_bot[i].job == Job::Take && g_bot[i].food == f.p) return false;
    return can_touch(&f, s);
}
int main_score(uint32_t item, int pan) {
    if (const Taste* t = taste(item)) return (stews(pan) ? t->stew : t->fry) * 100;
    const uint32_t r = food_record(item);
    if (!readable(r, 0x54)) return 0;
    float v = float(rd<int32_t>(r + 4));
    for (uint32_t k = 0; k < 5; ++k)
        if ((g_spices & (1u << k)) && wants_spice(item, 0x71 + k)) v *= rd<float>(r + 0x40 + 4 * k);
    int buffs = 0;
    for (uint32_t k = 0; k < 4; ++k) buffs += rd<int32_t>(r + (stews(pan) ? 0x1c : 8) + 4 * k) / 100;
    return int(v) * 100 + (buffs < 99 ? buffs : 99);
}
int stage_frames(const Obj* pan) {  // how long the pan's present stage lasts (food record +0x30..+0x38)
    uint32_t item = 0;
    for (int i = 0; i < g.n; ++i)
        if (g.o[i].id == pan->link && g.o[i].sub >= 16) item = g.o[i].item;
    const uint32_t r = item ? food_record(item) : 0;
    if (pan->stage < 1 || pan->stage > 3 || !readable(r, 0x3c)) return 300;
    return rd<int32_t>(r + 0x30 + 4 * (pan->stage - 1));
}
// The main food for the bot's pot: the one worth most there of those that can be taken now, at random among equals.
const Obj* pick_main(int s, Bot& b) {
    const Obj* c[kMaxObj];
    int n = 0, best = 0;
    for (int i = 0; i < g.n; ++i) {
        if (g.o[i].sub < 16 || seasoning(g.o[i].item) || !food_free(g.o[i], s)) continue;
        const int v = main_score(g.o[i].item, b.pan);
        if (n && v < best) continue;
        if (!n || v > best) n = 0, best = v;
        c[n++] = &g.o[i];
    }
    if (!n) return nullptr;
    const Obj* f = c[rnd(b, 0, n - 1)];
    char list[200] = "";
    for (int i = 0, at = 0; i < g.n && at < 180; ++i)
        if (g.o[i].sub >= 16 && !seasoning(g.o[i].item) && food_free(g.o[i], s))
            at += std::snprintf(list + at, sizeof list - at, " %x:%d", g.o[i].item, main_score(g.o[i].item, b.pan));
    say(s, "picks %x for pot %d, on the table%s", f->item, b.pan, list);
    return f;
}
// The next seasoning for the dish, in order: wine, salt, then whichever other one this camp has. One that is not there
// (in someone's hand, wanted by another bot, or not back yet) is skipped; the next decision looks at it again.
const Obj* pick_spice(int s, Bot& b) {
    for (const uint32_t item : {0x73u, 0x71u, 0x72u, 0x74u, 0x75u}) {
        const uint32_t bit = 1u << (item - 0x71);
        if ((b.used & bit) || !wants_spice(b.main_item, item)) continue;
        bool exists = false;
        const char* why = "not back on the table yet";
        for (int i = 0; i < g.n; ++i) {
            const Obj& f = g.o[i];
            if (f.sub < 16 || f.item != item) continue;
            exists = true;
            if (food_free(f, s)) return &f;
            if (held_by_any(&f) || f.state == 0) why = "in someone's hand";
            else if (f.state == 0xa4 || f.state == 9) why = "someone else is reaching for it";
        }
        if (exists && !(b.skipped & bit)) {
            b.skipped |= bit;
            say(s, "skips %s: %s", spice_name(item), why);
        }
    }
    return nullptr;
}
void aim(Bot& b, const Obj* f) { b.food = f->p, b.food_id = f->id, b.food_item = f->item; }
bool plate_empty(int s) {
    const Obj* d = g.plate[s];
    return d->link == 0xffff && d->state != 5 && d->state != 7 && d->state != 8;
}

// Nothing in progress: look at what the hand and the claimed pot need.
void decide(int s, Bot& b) {
    if (g.held[s]) {
        const Obj* o = held_obj(s);
        if (o && o->sub >= 4 && o->sub < 8) return start(s, b, Job::Plate, "carrying a dish");
        if (o && o->sub >= 16 && b.pan >= 0 && (seasoning(o->item) ? b.cooking && g.pan[b.pan]->stage > 0 : pan_soon(b.pan))) {
            aim(b, o);
            return start(s, b, Job::Drop, "food in hand");
        }
        return start(s, b, Job::Release, "nowhere to put it");
    }
    const auto fetch = [&](const Obj* f) {
        aim(b, f);
        start(s, b, Job::Take, spice_name(f->item));
    };
    for (int i = 0; i < 4 && !b.cooking; ++i) {  // a dish of ours left in a pot (a human had it for a moment)
        const Obj* p = g.pan[i];
        if (g_pot[i].by != s || claimed(i, s) || p->stage <= 0 || p->state == 5 || p->state == 6 || held_by_any(g.carrier[i])) continue;
        b.pan = i, b.cooking = true;
        say(s, "RESUMES its dish in pot %d, stage %d", i, p->stage);
    }
    if (b.pan >= 0 && b.cooking) {
        const Obj* p = g.pan[b.pan];
        if (p->stage > 0) {
            if (p->state == 5 || p->state == 6 || held_by_any(g.carrier[b.pan])) {  // someone has the dish out
                const int old = b.pan;
                if (g_pot[old].away <= kPotAway || g.remain < kLastDish) return;
                b.pan = -1;
                const int alt = pick_pan(s);
                b.pan = alt < 0 ? old : alt;
                if (alt < 0) return;
                b.cooking = false;
                say(s, "a human has its dish from pot %d, moves to pot %d", old, alt);
                return;
            }
            if (g_pot[b.pan].hold) return;
            const Obj* f = nullptr;
            if (p->stage >= 3) {  // ready; a missing seasoning only if it is there now and the dish will not burn over it
                if (p->stage == 3 && g.remain > kLastSpice && stage_frames(p) - rd<int32_t>(p->p + kTimer) > 240) f = pick_spice(s, b);
                if (f) return fetch(f);
                if (!food_coming(p)) start(s, b, Job::Serve, p->stage == 3 ? "ready" : "burnt");
                return;
            }
            if (g.remain > kLastSpice) f = pick_spice(s, b);
            if (f) return fetch(f);
            if (!food_coming(p) && !human_on(p) && !human_on(g.bubble[b.pan])) start(s, b, Job::Flip, "stir");
            return;
        }
        if (p->state == 2 || food_coming(p)) {  // the main food is on its way in: fetch the first seasoning
            if (g.remain > kLastSpice)
                if (const Obj* f = pick_spice(s, b)) fetch(f);
            return;
        }
        say(s, "its dish is gone from pot %d", b.pan);
        b.pan = -1, b.cooking = false;
    }
    if (g.remain < kLastDish) {
        b.pan = -1;
        return start(s, b, Job::Over, "not enough time for another dish");
    }
    if (b.pan < 0) {
        b.pan = pick_pan(s);
        if (const int i = b.pan < 0 ? unattended_pot(s) : -1; i >= 0) {
            const Obj* p = g.pan[i];
            for (int k = 0; k < g.n; ++k)
                if (g.o[k].sub >= 16 && g.o[k].id == p->link) b.main_item = g.o[k].item;
            say(s, "TAKES OVER pot %d from p%d, unattended for %d frames (item %x, stage %d)", i, g_pot[i].by, g_pot[i].idle, b.main_item, p->stage);
            b.pan = i, b.cooking = true, b.wants = 0, b.skipped = 0, b.began = g_ticks;
            b.used = rd<uint32_t>(p->p + kSpiceBits) & 0x1f;  // the pan's seasoning bits
            g_pot[i].by = s, g_pot[i].hold = 0;
            return;
        }
        if (b.pan < 0) {
            if (!b.wants++) say(s, "waits for a pot");
            return;
        }
        if (b.wants) say(s, "gets pot %d", b.pan);
    }
    b.wants = 0, b.cooking = false, b.used = b.skipped = 0;
    if (const Obj* f = pick_main(s, b)) {
        aim(b, f);
        b.began = g_ticks, b.main_item = f->item;
        return start(s, b, Job::Take, "main food");
    }
    b.pan = -1;
    rest(s, b, waits(20), waits(40), "no food on the table");
}
bool others_wait(int s) {
    for (int i = 0; i < 4; ++i)
        if (i != s && g_bot[i].active && g_bot[i].wants && g_bot[i].pan < 0) return true;
    return false;
}
// A human's food is in the bot's pot: move on to any pot that is left.
void lose_pan(int s, Bot& b) {
    const int old = b.pan;
    const bool main = !seasoning(b.food_item);
    b.pan = -1, b.cooking = false;
    if (g.held[s] && held_obj(s) && held_obj(s)->sub < 16) return;  // carrying the last dish: the pot only was next
    b.pan = pick_pan(s);
    say(s, "LOST pot %d to p%d, %s %d", old, g_pot[old].by, b.pan < 0 ? "none left for now:" : "moves to pot", b.pan);
    if (main && b.pan >= 0 && b.job == Job::Take) return;
    if (main && b.pan >= 0 && b.job == Job::Drop && b.phase < 2) {
        b.phase = 0, b.t = 0;
        return;
    }
    if (g.held[s]) start(s, b, Job::Release, "lost the pot");
    else if (b.job != Job::Rest) go_on(s, b, "lost the pot");
}

void step(int s, Bot& b) {
    ++b.t, ++b.job_t;
    const Vec2 at = real_pos(s);
    const auto arrived = [&] { return !moving(b) && std::fabs(at.x - b.pos.x) + std::fabs(at.y - b.pos.y) < 12.f; };
    switch (b.job) {
        case Job::Rest:
            if (b.t >= b.until) {
                b.t = 0, b.until = 2;
                decide(s, b);
            }
            break;
        case Job::Take: {
            if (g.held[s] == b.food && b.phase < 3) b.phase = 3, b.t = 0, b.until = 1;
            if (b.phase == 3) {
                if (b.t >= b.until) start(s, b, Job::Drop, seasoning(b.food_item) ? spice_name(b.food_item) : "main food");
                break;
            }
            const Obj* f = find(b.food, b.food_id);
            if (f && b.phase < 2 && human_on(f)) {
                say(s, "YIELDS %s (item %x) on the table to a human", spice_name(f->item), f->item);
                return rest(s, b, waits(10), waits(20), "yield");
            }
            if (!f || (b.phase < 2 && !food_free(*f, s))) return fail(s, b, "the food is gone or taken");
            if (b.job_t > 360) return fail(s, b, "timeout");
            if (b.phase == 0) {
                if (b.t == 1) move_to(b, food_place(f));
                else if (arrived()) settle(b);
            } else if (b.phase == 1) {
                hover(f, s, at);
                if (b.t >= b.until && f->state == 9) {
                    pinch(b);
                    click(f, s, at);
                    next(b);
                }
            } else if (b.t > 120) return fail(s, b, "the food did not come to the hand");
            break;
        }
        case Job::Drop: {
            if (b.pan < 0) return fail(s, b, "no pan");
            const Obj* p = g.pan[b.pan];
            const bool spice = seasoning(b.food_item);
            if (b.job_t > (spice ? 420 : 700)) return fail(s, b, "timeout");
            if (b.phase < 2) {
                if (g.held[s] != b.food) return fail(s, b, "the food left the hand");
                if (spice ? (p->stage > 3 || (p->stage <= 0 && p->state != 2 && !food_coming(p))) : !pan_soon(b.pan)) return fail(s, b, "the pan is not free any more");
                if (g_pot[b.pan].hold == kPotHold && !g_pot[b.pan].said) g_pot[b.pan].said = true, say(s, "YIELDS pot %d to a human (click)", b.pan);
                if (g_pot[b.pan].hold && spice) return start(s, b, Job::Release, "yield");
                if (!spice && b.t > 15 && (g_pot[b.pan].hold || human_on(p) || human_on(g.bubble[b.pan]))) {  // another pot, if there is one
                    const int old = b.pan;
                    b.pan = -1;
                    const int alt = pick_pan(s);
                    b.pan = alt < 0 ? old : alt;
                    if (b.pan != old) {
                        say(s, "a human is at pot %d, moves to pot %d", old, b.pan);
                        b.phase = b.t = 0;
                        return;
                    }
                }
            }
            if (b.phase == 0) {
                if (b.t == 1) {
                    const Vec2 w = from_world(kPan[b.pan]);
                    move_to(b, {w.x + float(rnd(b, -12, 12)), w.y + float(rnd(b, -8, 8))});
                } else if (arrived()) settle(b);
            } else if (b.phase == 1) {
                if (can_touch(p, s)) hover(p, s, at), held_call(s, kHeldOver, p);
                if (b.t >= b.until && !g_pot[b.pan].hold && !human_on(p) && !human_on(g.bubble[b.pan]) && (spice || pan_free(b.pan)) &&
                    (!spice || can_touch(p, s))) {  // not while it is stirred; the game takes one even before the main food has landed
                    pinch(b);
                    held_call(s, kHeldClick, p);
                    next(b);
                }
            } else {
                if (!g.held[s] && (food_coming(p) || p->state == 2 || (p->stage > 0 && b.t > 30))) {
                    if (spice) b.used |= 1u << (b.food_item - 0x71);
                    else b.cooking = true;
                    char what[60];
                    std::snprintf(what, sizeof what, "%s (item %x) is in, stage %d", spice ? spice_name(b.food_item) : "main food", b.food_item, p->stage);
                    go_on(s, b, what);
                } else if (b.t > 360) {
                    if (!spice && !g.held[s] && p->stage > 0) b.cooking = true;
                    return fail(s, b, "the pan did not take the food");
                }
            }
            break;
        }
        case Job::Flip:
        case Job::Serve: {
            const bool serve = b.job == Job::Serve;
            const Obj* a = g.bubble[b.pan];
            const Obj* p = g.pan[b.pan];
            if (b.phase < 2 && p->stage <= 0) return go_on(s, b, "the pan is empty");
            if (b.phase < 2 && g_pot[b.pan].hold) {
                say(s, "YIELDS pot %d to a human (click)", b.pan);
                return go_on(s, b, "yield");
            }
            if (b.phase < 2 && held_by_any(g.carrier[b.pan])) return go_on(s, b, "someone took the dish");
            if (b.phase < 2 && !serve && p->stage >= 3) return start(s, b, Job::Serve, "stage 3 while flipping");
            if (b.job_t > (serve ? 1500 : 500)) return fail(s, b, "timeout");
            if (b.phase == 0) {
                if (b.t == 1) {
                    const Vec2 w = bubble_place(a, serve);
                    move_to(b, {w.x + float(rnd(b, -14, 14)), w.y + float(rnd(b, -14, 14))});
                } else if (arrived()) settle(b);
            } else if (b.phase == 1) {
                if (human_on(a) || human_on(p) || !can_touch(a, s)) break;  // a human is at it, or an animation runs
                // Pan in state 0 with no bubble: the bubble opens only from pan state 3, and pointing at it keeps the
                // pan in 0. Look away for a moment; if another hand lies there, ask the pan out of state 0.
                if (p->state == 0 && a->state != 0xc && a->state != 0xe) ++b.stuck;
                else if (p->state != 0) b.stuck = 0;
                if (b.stuck > 20) {
                    if (b.stuck == 90) wake_pan(s, p);
                    if (b.stuck > 180) b.stuck = 0;
                    break;
                }
                hover(a, s, at);
                if (serve && !plate_empty(s)) break;  // pointing at the bubble stops the clock: wait for the plate
                if (b.t >= b.until && a->state == 0xc && p->state == 0) {
                    pinch(b);
                    click(a, s, at);
                    next(b);
                }
            } else if (b.phase == 2) {
                if (can_touch(a, s)) hover(a, s, at);
                if (serve ? g.held[s] == g.carrier[b.pan]->p : p->state == 4) next(b);
                else if (b.t > 360) return fail(s, b, "no answer to the click");
            } else if (b.t >= b.until) {
                if (serve) {
                    b.cooking = false;
                    if (others_wait(s)) b.pan = -1;
                    start(s, b, Job::Plate, "dish");
                } else {
                    char what[40];
                    std::snprintf(what, sizeof what, "stirred, stage %d", p->stage);
                    go_on(s, b, what);
                }
            }
            break;
        }
        case Job::Plate: {
            const Obj* d = g.plate[s];
            if (b.job_t > 1500) return fail(s, b, "timeout");
            if (b.phase < 2 && !g.held[s]) return fail(s, b, "the dish left the hand");
            if (b.phase == 0) {
                if (b.t == 1) move_to(b, from_world(kPlate[s]));
                else if (arrived()) settle(b);
            } else if (b.phase == 1) {
                if (!plate_empty(s) || !can_touch(d, s)) break;  // someone served us meanwhile
                hover(d, s, at);
                held_call(s, kHeldOver, d);
                if (b.t >= b.until && !human_on(d)) {
                    pinch(b);
                    click(d, s, at);
                    next(b);
                }
            } else if (!g.held[s]) {
                ++b.dishes;
                b.busy += g_ticks - b.began;
                say(s, "dish %d on the plate, %d frames", b.dishes, g_ticks - b.began);
                go_on(s, b, "dish done");
            } else if (b.t > 120) return fail(s, b, "the plate did not take it");
            break;
        }
        case Job::Release:
            if (!g.held[s]) return rest(s, b, waits(5), waits(15), "hand empty");
            if (b.t % 60 == 10) held_call(s, kHeldClick, nullptr);
            if (b.job_t > 600) {
                say(s, "cannot release what is held; trying again later");
                rest(s, b, 300, 400, "stuck hand");
            }
            break;
        case Job::Over: break;
    }
}

// ---- yielding to humans ----
// What a bot holds cannot be clicked in the game (a held food / dish refuses the touch), so a human's empty hand at the
// bot's hand counts: a click there, or staying there for a moment. The bot puts the thing back, and if the human clicked
// for it, that click is finished on the human's behalf as soon as the food is touchable again (the same hover + click
// the dispatcher would have made).
bool human_at_hand(int h, int s) {
    if (!human(h) || !g.cursor[h] || g.held[h] || !awake(h)) return false;
    const Vec2 a = real_pos(h), c = real_pos(s);
    if (std::fabs(a.x - c.x) < 62.f && std::fabs(a.y - c.y) < 62.f) return true;
    if (g.local[h] || !g.clicked[h]) return false;
    for (const Vec2& t : g_bot[s].trail)  // a guest clicked where he saw the hand
        if (std::fabs(a.x - t.x) < 62.f && std::fabs(a.y - t.y) < 62.f) return true;
    return false;
}
void yield(int s, Bot& b) {
    for (int h = 0; h < 4; ++h) {
        if (!human(h)) {
            b.near_h[h] = 0;
            continue;
        }
        if (g.held[s] && b.job != Job::Release) {
            b.near_h[h] = human_at_hand(h, s) ? b.near_h[h] + 1 : 0;
            if (b.near_h[h] && (g.clicked[h] || b.near_h[h] > 20)) {
                const Obj* o = held_obj(s);
                say(s, "YIELDS %s (item %x) in the hand to p%d (%s)", o && o->sub >= 16 ? spice_name(o->item) : "the dish",
                    o ? o->item : 0, h, g.clicked[h] ? "click" : "hand stays on it");
                if (o && o->sub >= 16) g_give[h] = {o->p, o->id, g.clicked[h], g_ticks + 120};
                if (o && o->sub >= 4 && o->sub < 8 && !claimed(o->sub - 4, s)) {  // the dish goes back to its pot; ours again later
                    b.pan = o->sub - 4, b.cooking = true;
                    g_pot[b.pan].hold = kPotHold + 1;
                }
                held_call(s, kHeldClick, nullptr);
                b.near_h[h] = 0;
                start(s, b, Job::Release, "yield");
                return;
            }
        }
    }
}
void finish_human_clicks() {
    for (int h = 0; h < 4; ++h) {
        Give& v = g_give[h];
        if (!v.food) continue;
        const Obj* f = find(v.food, v.id);
        if (!f || !human(h) || !g.cursor[h] || g.held[h] || g_ticks > v.until) {
            v.food = 0;
            continue;
        }
        if (g.clicked[h]) v.clicked = true;
        if (!v.clicked || held_by_any(f) || (f->state != 0xa4 && f->state != 9) || !can_touch(f, h)) continue;
        if (g.local[h]) hover(f, h, real_pos(h));
        else if (f->state != 9) request(f, 9, h, 0);
        if (f->state == 9) {
            if (g.local[h]) click(f, h, real_pos(h));
            else request(f, 0, h, 1);
            say(h, "gets item %x a bot let go of", f->item);
            v.food = 0;
        }
    }
}

void trace() {  // DCP_BOT_TRACE=1: every state change of the pots, bubbles and plates
    static const bool on = std::getenv("DCP_BOT_TRACE") != nullptr;
    static char last[4][100];
    for (int i = 0; on && i < 4; ++i) {
        char m[100];
        std::snprintf(m, sizeof m, "pan st %u stage %d by %d coming %d | bubble st %u | dish st %u | plate st %u %s", g.pan[i]->state, g.pan[i]->stage,
                      g_pot[i].by, food_coming(g.pan[i]), g.bubble[i]->state, g.carrier[i]->state, g.plate[i] ? g.plate[i]->state : 0,
                      !g.plate[i] ? "none" : plate_empty(i) ? "empty" : "full");
        if (!std::strcmp(m, last[i])) continue;
        std::memcpy(last[i], m, sizeof m);
        out("[camp-trace] t%d %d: %s\n", g_ticks, i, m);
    }
    if (!on) return;
    const auto place = [](const char* what, uint32_t k, Vec2 c) {  // panel units, for input scripts (hle/ctrl.h "@x,y")
        out("[camp-trace] place %s %x: @%d,%d\n", what, k, int((c.x / 1280 + 0.5f) * 1920), int((c.y / 720 + 0.5f) * 1088));
    };
    if (g_ticks == 1) {
        for (uint32_t i = 0; i < 4; ++i) place("pot", i, from_world(kPan[i])), place("plate", i, from_world(kPlate[i]));
        for (int i = 0; i < g.n; ++i)
            if (g.o[i].sub >= 16) place("item", g.o[i].item, food_place(&g.o[i]));
    }
    static uint8_t bubble[4];
    for (uint32_t i = 0; i < 4; ++i) {
        const Obj* a = g.bubble[i];
        if (a->state == 0xc && bubble[i] != 0xc) place("flip", i, bubble_place(a, 0)), place("serve", i, bubble_place(a, 1));
        bubble[i] = a->state;
    }
    static uint32_t held;
    const Obj* h = held_obj(0);
    if (g.clicked[0] || (h ? h->p : 0) != held)
        out("[camp-trace] t%d p0 at (%.0f, %.0f)%s holds sub %d item %x\n", g_ticks, double(real_pos(0).x), double(real_pos(0).y),
            g.clicked[0] ? " CLICK," : "", h ? h->sub : -1, h ? h->item : 0);
    held = h ? h->p : 0;
}

void reset(const char* why) {
    int dishes = 0, busy = 0;
    for (const Bot& b : g_bot) dishes += b.dishes, busy += b.busy;
    if (g_running) out("[camp-bot] cooking over after %d frames (%s): dishes p0 %d p1 %d p2 %d p3 %d, %d frames a dish\n",
                                g_ticks, why, g_bot[0].dishes, g_bot[1].dishes, g_bot[2].dishes, g_bot[3].dishes,
                                dishes ? busy / dishes : 0);
    g_running = false;
    g_ticks = g_missing = 0;
    std::memset(g_bot, 0, sizeof g_bot);
    std::memset(g_give, 0, sizeof g_give);
    for (auto& w : g_watch) w = {0, 0, kIdleHand};
    for (auto& p : g_pot) p = {kNobody, 0, false, 0, 0, 0};
    g_spices = 0;
    for (int& h : g_home) h = -1;
}

struct Cost {  // what the bots' frames take on the host, logged at the end of a camp
    uint64_t ns = 0, worst = 0, calls = 0, call_ns = 0;
    int frames = 0;
};
Cost g_cost;

void run() {
    if (!look()) {
        if (g_running && ++g_missing > 30) {
            if (const double n = g_cost.frames; n)
                out("[camp-bot] cost: %.1f us a frame, %.1f of it in %.1f game calls, worst frame %.1f us\n", double(g_cost.ns) / 1000 / n,
                    double(g_cost.call_ns) / 1000 / n, double(g_cost.calls) / n, double(g_cost.worst) / 1000);
            g_cost = {};
            reset("the camp left the cooking state");
        }
        return;
    }
    forget_touch();
    g_missing = 0;
    if (!g_running) {
        reset("start");
        g_running = true;
        g_cost = {};
        out("[camp-bot] cooking starts (vblank %llu): %d humans, NPC slots %d%d%d%d, %d objects, %d frames left, pace %d%%\n",
            (unsigned long long)vblank_count(), g.humans, g.npc[0], g.npc[1], g.npc[2], g.npc[3], g.n, g.remain, g_pct);
    }
    ++g_ticks;
    if (g.remain < 0) g.remain = kRestFrames - g_ticks;
    watch_hands();
    watch_pots();
    trace();
    finish_human_clicks();
    for (int s = 0; s < 4; ++s) {
        Bot& b = g_bot[s];
        const bool mine = g.npc[s] && g.local[s] && !g.left[s] && g.cursor[s] && g.plate[s];
        if (b.active && !mine) {
            say(s, "slot is no longer an NPC; let go");
            std::memset(&b, 0, sizeof b);
        }
        if (!mine) continue;
        if (!b.active) {
            std::memset(&b, 0, sizeof b);
            b.active = true;
            b.pan = -1;
            b.rng = uint32_t(vblank_count()) * 2654435761u ^
                    (uint32_t(std::chrono::steady_clock::now().time_since_epoch().count()) + 0x9e3779b9u * uint32_t(s + 1));
            if (const char* e = std::getenv("DCP_BOT_SEED"); e && *e)  // repeatable runs (tests)
                b.rng = uint32_t(std::strtoul(e, nullptr, 10)) * 2654435761u + 0x9e3779b9u * uint32_t(s + 1);
            if (!b.rng) b.rng = 1;
            b.pos = b.to = b.sent = real_pos(s);
            b.idle_t = 999;
            b.job = Job::Rest;
            b.until = frames(kStart + kStagger * float(s)) + rnd(b, 0, frames(kStart + kStagger));
            say(s, "Bot on, hand at (%.0f, %.0f), starts in %d frames", double(b.pos.x), double(b.pos.y), b.until);
        }
        if (g.remain < 90 && b.job != Job::Over && b.job != Job::Release && (b.job != Job::Plate || g.remain < 40))
            start(s, b, g.held[s] ? Job::Release : Job::Over, "time is up");
        b.trail[g_ticks % kTrail] = real_pos(s);
        yield(s, b);
        if (b.pan >= 0 && taken(s, b.pan)) lose_pan(s, b);
        step(s, b);
        hand(s, b, g.held[s] || (b.job != Job::Rest && b.job != Job::Over));
    }
}

#ifdef DCP_DEV_CAMP
// ---- dev camp trigger (tests): asks once for round/Camp_<DCP_DEV_CAMP>.brb from the town, the way the game's own Tutorial
// start does (0x812a8c6a), at vblank DCP_DEV_CAMP_AT or after DCP_DEV_CAMP_TOWN seconds in the town without any input.
// Host / offline, town round, nothing pending. Once per start of the app.
uint64_t g_dev_at = 0;
float g_dev_town = 0;
int g_dev_camp = 0;

void dev_camp(uint32_t act) {
    constexpr uint32_t kMode = 0x3c, kLab = 0x78, kFlags = 0xb0, kRound = 0xcc;
    constexpr int kTown = 9;
    static int32_t last = -100;
    const int32_t round = rd<int32_t>(act + kRound);
    if (round != last) out("[dev-camp] round %d (vblank %llu)\n", last = round, (unsigned long long)vblank_count());
    static Clock::time_point quiet, seen;  // nothing pressed since; the last frame here
    static uint64_t inputs = 0;
    const auto now = Clock::now();
    const bool gap = now - seen > std::chrono::seconds(1);
    seen = now;
    if (gap || inputs != ctrl_inputs()) quiet = now, inputs = ctrl_inputs();
    if (round != kTown) quiet = now;
    if (round != kTown || !(g_dev_town > 0 || (g_dev_at && vblank_count() >= g_dev_at))) return;
    const uint64_t late = g_dev_at ? vblank_count() - g_dev_at : 0;
    const uint32_t sc = rd<uint32_t>(kCtx), ps = rd<uint32_t>(sc + kCtxPs), gs = rd<uint32_t>(sc + kCtxPm);
    const uint32_t pending = rd<uint32_t>(act + kFlags) & ~rd<uint32_t>(kMasks + 0x4c) & rd<uint32_t>(kMasks + 0xc);  // as 0x812c41fe
    const uint32_t me = rd<uint8_t>(ps + kPsSlot);
    const bool ok = rd<uint32_t>(sc + kCtxAct) == act && rd<uint8_t>(act + kMode) == 2 && !pending && !rd<uint8_t>(act + kLab) &&
                    readable(ps + kPsSlot, 2) && me < 4 && me == rd<uint8_t>(ps + kPsHost) && readable(gs, 4 * kSlotSize) &&
                    rd<int32_t>(gs + me * kSlotSize + kSlotType) != -1;
    static int settled = 0;
    settled = ok ? settled + 1 : 0;
    if (!ok) quiet = now;
    if (late < 36000 && settled < 120) return;  // the party is not all there when the town appears
    if (g_dev_town > 0 && now - quiet < std::chrono::duration<float>(g_dev_town)) return;
    g_dev_at = 0, g_dev_town = 0;
    if (late >= 36000) return;
    out("[dev-camp] asking for Camp_%c (vblank %llu)\n", 'A' + g_dev_camp, (unsigned long long)vblank_count());
    call(kSetupScene, {gs, kCampName[g_dev_camp], uint32_t(-1), 0, 0});
}
#endif

// After a camp: every 5 s for 5 min one line with each NPC slot's actor state / position, how long it has stood still
// (and how far the first human moved meanwhile) and its cursor hidden/grip/held. Diagnostics for reports of allies that
// stop after a camp; DCP_NPC_AFTER_CAMP=0 turns it off. Player i = om+0xa8+0x10i (object id 7+i, as cursor 0xb+i at
// om+0xe8; Pro: om+0x120+0x20i, inferred from the same table layout).
struct Still {
    float x, y, hx;
    uint8_t st;
    uint64_t since;
};
Still g_still[4];
bool g_in_camp = false;
uint64_t g_after_until = 0, g_after_next = 0;

void after_camp(uint32_t act) {
    static const bool off = [] { const char* e = std::getenv("DCP_NPC_AFTER_CAMP"); return e && *e == '0'; }();
    if (off || !readable(act + 0xcc, 4)) return;
    const int32_t round = rd<int32_t>(act + 0xcc);
    const uint64_t vb = vblank_count();
    if (round >= 11 && round <= 13) {
        g_in_camp = true;
        return;
    }
    if (g_in_camp) {
        g_in_camp = false, g_after_until = vb + 18000, g_after_next = vb + 60;
        std::memset(g_still, 0, sizeof g_still);
        out("[npc-after] camp over (vblank %llu, round %d): NPC slots every 5 s for 5 min\n", (unsigned long long)vb, round);
    }
    if (vb >= g_after_until || vb < g_after_next) return;
    g_after_next = vb + 300;
    const uint32_t sc = rd<uint32_t>(kCtx);
    if (!readable(sc, 0x100)) return;
    const uint32_t pm = rd<uint32_t>(sc + kCtxPm), om = rd<uint32_t>(sc + kCtxOm);
    if (!readable(pm, 4 * kSlotSize + 0x100) || !readable(om, 0x120)) return;
    const uint32_t npc = rd<uint32_t>(kMasks);
    float hx = 0;
    for (int i = 0; i < 4; ++i) {  // the first human's x
        const uint32_t s = pm + uint32_t(i) * kSlotSize, o = rd<uint32_t>(om + 0xa8 + uint32_t(i) * 0x10);
        if (rd<int32_t>(s + kSlotType) != -1 && !(rd<uint32_t>(s + kSlotFlags) & npc) && readable(o, kPosY + 4)) {
            hx = rd<float>(o + kPosX);
            break;
        }
    }
    char line[700];
    int at = std::snprintf(line, sizeof line, "[npc-after] vb %llu r%d", (unsigned long long)vb, round);
    const auto add = [&](const char* f, auto... a) {
        if (at > 0 && at < int(sizeof line)) at += std::snprintf(line + at, sizeof line - at, f, a...);
    };
    for (int i = 0; i < 4; ++i) {
        const uint32_t s = pm + uint32_t(i) * kSlotSize, fl = rd<uint32_t>(s + kSlotFlags);
        if (rd<int32_t>(s + kSlotType) == -1 || !(fl & npc)) continue;
        const uint32_t o = rd<uint32_t>(om + 0xa8 + uint32_t(i) * 0x10);
        if (!readable(o, kPosY + 4)) {
            add(" | p%d noobj", i);
            continue;
        }
        const float x = rd<float>(o + kPosX), y = rd<float>(o + kPosY);
        const uint8_t st = rd<uint8_t>(o + kState);
        Still& w = g_still[i];
        if (!w.since || std::fabs(x - w.x) + std::fabs(y - w.y) > 3.f || st != w.st) w = {x, y, hx, st, vb};
        add(" | p%d f%x st %02x pos %.0f,%.0f still %.0fs (human %+.0f)", i, fl, st, double(x), double(y), double(vb - w.since) / 60.0,
            double(hx - w.hx));
        const uint32_t c = rd<uint32_t>(om + kOmCursors + uint32_t(i) * 0x10);
        if (readable(c, kCurHeld + 4)) add(" cur %u/%u/%d", rd<uint8_t>(c + kCurHidden), rd<uint8_t>(c + kCurGrip), rd<uint32_t>(c + kCurHeld) != 0);
    }
    std::fprintf(stderr, "%s\n", line);
}

// Start of every mode-2 Act frame, on the game thread, in place of `bl 0x813e8896(Act, 1)`: r0 = Act.
void hook_act(Cpu& cpu) {
    const uint32_t act = cpu.reg(0);
    wr<uint32_t>(act + 0x30, rd<uint32_t>(act + 0x30) & ~0x800u);  // what the call does (its result is not used)
    g_cpu = &cpu;
    if (g_on) {
        const auto t0 = Clock::now();
        g_calls = 0, g_call_ns = 0;
        run();
        if (g_running && !g_missing) {
            const uint64_t ns = ns_since(t0);
            g_cost.ns += ns, g_cost.worst = std::max(g_cost.worst, ns), g_cost.calls += uint64_t(g_calls), g_cost.call_ns += g_call_ns, ++g_cost.frames;
        }
    }
    if (g_on) after_camp(act);
#ifdef DCP_DEV_CAMP
    if (g_dev_on) dev_camp(act);
#endif
    g_cpu = nullptr;
}

}  // namespace

void camp_bots_install(guest::Memory& mem) {
    const char* e = std::getenv("DCP_BOT_COOK");
    g_on = !(e && *e == '0');
#ifdef DCP_DEV_CAMP
    if (const char* at = std::getenv("DCP_DEV_CAMP_AT"); at && *at) g_dev_at = std::strtoull(at, nullptr, 10);
    if (const char* t = std::getenv("DCP_DEV_CAMP_TOWN"); t && *t) g_dev_at = 0, g_dev_town = std::clamp(float(std::atof(t)), 3.f, 600.f);
    g_dev_on = g_dev_at != 0 || g_dev_town > 0;
    if (const char* c = std::getenv("DCP_DEV_CAMP"); c && *c >= 'A' && *c <= 'C') g_dev_camp = *c - 'A';
#endif
    if (!g_on && !g_dev_on) return;
    if (!region::us()) {
        std::fprintf(stderr, "camp bots: off on the %s eboot (sites not mapped for it)\n", region::name());
        return;
    }
    if (const char* v = std::getenv("DCP_BOT_SPEED"); v && *v) {
        const float x = float(std::atof(v));
        if (x >= 0.1f && x <= 10.f) g_speed = x;
    }
    g_pct = cook_speed_percent(std::getenv("DCP_BOT_COOK_SPEED"));
    const char* lg = std::getenv("DCP_BOT_LOG");
    g_log = lg && *lg == '1';
    g_mem = &mem;

    // The hook site and the heads of every game function called, as in the US 1.09 eboot.
    struct Head {
        uint32_t at;
        uint8_t b[4];
    };
    constexpr Head heads[] = {{kCmdInit, {0x10, 0xb5, 0x09, 0xb2}}, {kCmdFini, {0x40, 0xf2, 0x2c, 0x61}}, {kSendRequest, {0x2d, 0xe9, 0xf0, 0x4f}},
                              {kFoodLayout, {0x70, 0xb5, 0x05, 0x1c}}, {kCamXform, {0x2d, 0xe9, 0xf0, 0x48}}, {kSetupScene, {0x30, 0xb5, 0x89, 0xb0}}};
    bool good = region::code_same(mem, kSite - 2, kSiteCode, sizeof kSiteCode);
    for (const Head& h : heads) good = good && region::code_same(mem, h.at, h.b, 4);
    for (uint32_t v : kIfVts) good = good && (mem.read<uint32_t>(v + kCanTouch) & 1);
    if (!good) {
        std::fprintf(stderr, "camp bots: unexpected bytes at a site; not installed\n");
        return;
    }
    uint8_t w[4];
    g_scratch = mem.alloc(0x1000, "camp bots");
    if (!g_scratch || mem.mapped(kStub) || !mem.map(kStub, 0x1000) || !thumb::enc_blx(kSite, kStub, w)) {
        std::fprintf(stderr, "camp bots: no room for our code; not installed\n");
        return;
    }
    reset("install");
    guest::hle_write_hook_stub(mem, kStub, guest::hle_register_hook("camp bots", hook_act));
    mem.copy_in(kSite, w, 4);
    if (g_on) std::fprintf(stderr, "camp bots: NPC allies cook in the camp (host / offline), pace %d%%%s\n", g_pct, g_dev_on ? "; dev camp trigger armed" : "");
    else std::fprintf(stderr, "camp bots: off%s\n", g_dev_on ? "; dev camp trigger armed" : "");
}

}  // namespace hle
