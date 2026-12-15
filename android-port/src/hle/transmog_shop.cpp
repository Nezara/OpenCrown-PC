// Transmogrify on OpenCrown Mobile: the "Transmogrify" row in Morgan's shop menu (Shop sysobj only; Lucain's tower has
// its own functions). Port of PC hle/weapon_transmog_shop.cpp; sites: notes/map/vita_transmog_109.md 3. Free, no gold.
// Rows: Buy, Sell, Appraise, Repair, Transmogrify, Exit. The game still sees Exit as row 4 (the input relay maps row
// 5 -> 4), so its jump table, cancel path and tutorial disables are unchanged; our row mirrors Exit's disabled flag.
// Pages use the shop's own list: the current bag's weapons / shields -> looks (+ Restore Original Look) -> yes/no dialog.
// Frame: SHOP6_0..2 built from the loaded stage/Menu.mbs (customize/vita_shop_rows.h) at Customize's MBS done point.
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "customize/vita_shop_rows.h"
#include "guest/cpu.h"
#include "guest/memory.h"
#include "hle/ctrl.h"
#include "hle/region.h"
#include "hle/thumb_asm.h"
#include "hle/transmog.h"
#include "hle/transmog_logic.h"

namespace hle::transmog {
namespace {

using guest::Cpu;
using guest::Memory;

// ---- eboot (US 1.09) --------------------------------------------------------------------------------------------------
uint32_t kSlotBuild = 0x81752974, kBuildRows = 0x812b59c5;     // Shop vtable (0x817520ec) +0x888
uint32_t kSlotMotion = 0x8175294c, kFrameMotion = 0x812b5949;  // +0x860: (shop, phase) -> 0x166 + phase
uint32_t kSlotApply = 0x8176c4d8, kApplyLabel = 0x8136a5fd;    // List vtable (0x8176c47c) +0x5c
uint32_t kInputSite = 0x812b602e, kListUpdate = 0x81368ade;    // MainMenu: bl List::Update ; adds r1,r0,#2 ; cmp ; mov.w r2,#1
uint32_t kHelpCall = 0x812b60e6, kSetHelp = 0x812835f6;        // MainMenu: bl SetHelpLine(shop, id, show)
uint32_t kHelpMsgCall = 0x81283650, kSetMsgId = 0x8105d2ee;    // SetHelpLine: bl SetMsgId(text, id)
uint32_t kSetString = 0x813e9c48, kTextRefresh = 0x813eb054, kSetTitle = 0x813670f8;
uint32_t kAddLabelId = 0x8136a91e, kSheet = 0x810271b2, kSetDisabled = 0x8136a6b0, kIsDisabled = 0x8136a6e6;
uint32_t kSelect = 0x81368266, kNewItem = 0x81366e36, kAlloc = 0x813c9878, kFree = 0x813c988c, kAppend = 0x81367f26;
uint32_t kCtxOf = 0x8119a5c8, kPlayerIdx = 0x81283422, kDlgOpen = 0x813799fc, kDlgGet = 0x81379a1a;
uint32_t kItemName = 0x8101edc0, kPlainName = 0x8103fc46, kAttachIcon = 0x8105ec8c;
uint32_t kRowW = 0x815be208, kRowH = 0x815be204, kReloc = 0x814d70a0;
// objects
constexpr uint32_t kList = 0x3020, kTitle = 0x306c;                                       // shop
constexpr uint32_t kItemsBeg = 0x54, kItemsEnd = 0x58, kScroll = 0x7b4, kCursor = 0x7b8;  // list
constexpr uint32_t kVtUpdate = 0xbc, kVtCount = 0x6c, kVtSetCount = 0x70, kVtAddLabel = 0x108, kVtRefresh = 0x68;
constexpr uint32_t kItemText = 0x2e0, kItemSize = 0x490, kItemW = 0x2c8, kItemH = 0x2cc, kItemScale = 0x2a0;
constexpr uint32_t kCtxWm = 0x70, kDlgText = 0x320, kDlgResult = 0x4d4;
constexpr uint32_t kHeroClass = 0x27, kHeroSets = 0x178, kSetSize = 0x354, kSetCount = 0x352, kHeroSet = 0x21a6;
constexpr int kExitRow = 5, kOurRow = 4, kSets = 9;
constexpr const char* kRowName = "Transmogrify";
constexpr uint32_t kRec = 0x54, kLookRec = 0x80;
constexpr int kMaxLooks = 64;
const char* const kIcon = "@#(36)";  // inline item icon; AttachIcon fills it

Memory* g_mem = nullptr;
template <class T> T rd(uint32_t a) { return g_mem->read<T>(a); }
template <class T> void wr(uint32_t a, T v) { g_mem->write<T>(a, v); }
bool ok(uint32_t a, uint32_t n) { return a >= 0x10000 && g_mem->valid(a, n); }
uint32_t vfn(uint32_t obj, uint32_t slot) { return rd<uint32_t>(rd<uint32_t>(obj) + slot); }

// Guest scratch: strings for calls that copy them (a ring), the item-name std::string, look record copies.
uint32_t g_ring = 0, g_ring_next = 0, g_name_str = 0, g_look_recs = 0;
constexpr uint32_t kRingSize = 0x8000;
uint32_t gstr(const std::string& s) {
    const uint32_t n = (uint32_t(s.size()) + 4) & ~3u;
    if (n > kRingSize) return 0;
    if (g_ring_next + n > kRingSize) g_ring_next = 0;
    const uint32_t at = g_ring + g_ring_next;
    g_mem->copy_in(at, s.c_str(), uint32_t(s.size()) + 1);
    g_ring_next += n;
    return at;
}

// ---- frame (MBS) ------------------------------------------------------------------------------------------------------
std::atomic<int> g_motion[3] = {-1, -1, -1};  // SHOP6_0..2 of the loaded menu bank
struct Built {
    uint64_t key;
    uint32_t img;
    customize::ShopRows rows;
};
std::vector<Built> g_built;  // never freed (the resource points at it)
std::mutex g_built_mu;

// ---- list helpers -----------------------------------------------------------------------------------------------------
int label_count(Cpu& c, uint32_t list) { return int(c.call(vfn(list, kVtCount), {list})); }
void set_count(Cpu& c, uint32_t list, int n) { c.call(vfn(list, kVtSetCount), {list, uint32_t(n)}); }
void add_label(Cpu& c, uint32_t list, const std::string& s) { c.call(vfn(list, kVtAddLabel), {list, gstr(s)}); }
void add_label_id(Cpu& c, uint32_t list, int id) { c.call(kAddLabelId | 1, {list, uint32_t(id), c.call(kSheet | 1, {})}); }
bool disabled(Cpu& c, uint32_t list, int i) { return c.call(kIsDisabled | 1, {list, uint32_t(i)}) & 1; }
void set_disabled(Cpu& c, uint32_t list, int i, bool on) { c.call(kSetDisabled | 1, {list, uint32_t(i), on ? 1u : 0u}); }
void select_row(Cpu& c, uint32_t list, int i) { c.call(kSelect | 1, {list, uint32_t(i), 0, 1}); }
void refresh(Cpu& c, uint32_t list) { c.call(vfn(list, kVtRefresh), {list}); }
int cursor(uint32_t list) { return rd<int32_t>(list + kCursor); }
int item_count(uint32_t list) { return int((rd<uint32_t>(list + kItemsEnd) - rd<uint32_t>(list + kItemsBeg)) / 4); }

void set_str(Cpu& c, uint32_t text, const std::string& s) {
    c.call(kSetMsgId | 1, {text, 0xffffffffu});
    c.call(kSetString | 1, {text, gstr(s)});
    c.call(kTextRefresh | 1, {text});
}
// AttachIcon(text, record, n, 0): the n-th inline icon of the text shows the record's item.
void attach_icon(Cpu& c, uint32_t text, uint32_t rec, int n, bool raw) {
    icon_raw(raw);
    c.call(kAttachIcon | 1, {text, rec, uint32_t(n), 0});
    icon_raw(false);
}
// ItemName(rec, std::string*): Dinkumware string, data inline at +4 while cap < 0x10, size +0x14, cap +0x18.
std::string item_name(Cpu& c, uint32_t rec) {
    const uint32_t s = g_name_str;
    uint8_t z[0x1c] = {};
    g_mem->copy_in(s, z, sizeof z);
    wr<uint32_t>(s + 0x18, 0xf);
    c.call(kItemName | 1, {rec, s});
    const uint32_t cap = rd<uint32_t>(s + 0x18), len = rd<uint32_t>(s + 0x14);
    const uint32_t data = cap >= 0x10 ? rd<uint32_t>(s + 4) : s + 4;
    std::string r = len < 0x400 && ok(data, len) ? std::string(reinterpret_cast<const char*>(g_mem->ptr(data)), len) : std::string();
    if (cap >= 0x10) c.call(kFree | 1, {data});
    return r;
}
std::string plain_name(Cpu& c, int id) {
    const uint32_t p = c.call(kPlainName | 1, {uint32_t(id)});
    return ok(p, 1) ? g_mem->cstr(p) : std::string("?");
}

// ---- menu state -------------------------------------------------------------------------------------------------------
enum Page { kTop, kWeapons, kLooks };
enum Kind { kBack, kWeapon, kLook, kRestore };
struct Row {
    Kind kind = kBack;
    std::string label;
    int index = -1;     // weapon index / look
    uint32_t icon = 0;  // record for the row's icon
    bool raw = false;   // icon of a look: no swap
};
struct Weapon {
    uint32_t rec;
    bool equipped;
};
struct Look {
    int look;
    uint32_t rec;  // guest copy of the picked weapon with the look's item id
};

uint32_t g_shop = 0;  // the Morgan shop whose rows we built
Page g_page = kTop;
std::vector<Row> g_rows;
std::vector<Weapon> g_weapons;
std::vector<Look> g_looks;
int g_weapon = -1;
bool g_top_flags[6] = {};
int g_top_cursor = kOurRow;
bool g_dialog = false;
int g_dialog_kind = 0, g_dialog_look = -1;
int g_notice_cursor = -1;
std::string g_help;
bool g_pending = false;  // g_help goes to the next SetHelpLine's text

uint32_t list_of(uint32_t shop) { return shop + kList; }
uint32_t ctx_of(Cpu& c, uint32_t shop) { return c.call(kCtxOf | 1, {shop}); }
uint32_t hero_of(Cpu& c, uint32_t shop) { return save_hero(c, ctx_of(c, shop)); }

void show_rows(Cpu& c, uint32_t list, int sel) {
    set_count(c, list, 0);
    for (auto& r : g_rows) add_label(c, list, r.label);
    wr<int32_t>(list + kScroll, 0);
    select_row(c, list, sel);
    refresh(c, list);
}

void set_title(Cpu& c, uint32_t shop, bool ours) {
    const uint32_t t = rd<uint32_t>(shop + kTitle);
    if (!ok(t, kItemText + 4)) return;
    if (ours) set_str(c, t + kItemText, kRowName);
    else c.call(kSetTitle | 1, {t, 0x3cd});
}

void build_top(Cpu& c, uint32_t shop, bool restore_flags) {
    const uint32_t list = list_of(shop);
    set_count(c, list, 0);
    for (int id = 0x3ce; id <= 0x3d1; ++id) add_label_id(c, list, id);
    add_label(c, list, kRowName);
    add_label_id(c, list, 0x3d2);
    if (restore_flags)
        for (int i = 0; i < 6; ++i) set_disabled(c, list, i, g_top_flags[i]);
}

int hero_class(uint32_t hero) { return rd<int8_t>(hero + kHeroClass); }

// Every weapon / shield in the current bag (set), equipped or not.
void list_weapons(uint32_t hero) {
    g_weapons.clear();
    const int cls = hero_class(hero);
    std::vector<transmog_logic::Key> seen;
    const int cur = rd<uint8_t>(hero + kHeroSet);
    if (cur < 0 || cur >= kSets) return;
    const uint32_t set = hero + kHeroSets + uint32_t(cur) * kSetSize;
    const int n = rd<int8_t>(set + kSetCount);
    for (int i = 0; i < n && i < 10; ++i) {
        const uint32_t rec = set + uint32_t(i) * kRec;
        if ((rd<uint32_t>(rec + 0x40) & 0x1ffffff) == 0 || class_slot(rec, cls) < 0) continue;
        const transmog_logic::Key k = transmog_logic::make_key(g_mem->ptr(rec));
        bool dup = false;
        for (auto& o : seen) dup = dup || o == k;
        if (dup) continue;
        seen.push_back(k);
        g_weapons.push_back({rec, (rd<uint8_t>(rec + 0x43) & 0x40) != 0});
    }
}

void page_weapons(Cpu& c, uint32_t shop, int sel) {
    g_page = kWeapons;
    g_rows.clear();
    const uint32_t hero = hero_of(c, shop);
    if (hero) list_weapons(hero);
    else g_weapons.clear();
    for (size_t i = 0; i < g_weapons.size(); ++i)
        g_rows.push_back({kWeapon, std::string(kIcon) + item_name(c, g_weapons[i].rec), int(i), g_weapons[i].rec, false});
    g_rows.push_back({kBack, "Back"});
    set_title(c, shop, true);
    show_rows(c, list_of(shop), sel < int(g_rows.size()) ? sel : 0);
    std::fprintf(stderr, "transmog: shop: weapon page, %zu weapon(s)\n", g_weapons.size());
}

int current_look(uint32_t hero, uint32_t rec) {
    const int l = get_look(hero_uid(hero), rec);
    return l >= 0 ? l : own_look(rec);
}

void page_looks(Cpu& c, uint32_t shop, int weapon) {
    g_page = kLooks;
    g_weapon = weapon;
    g_rows.clear();
    g_looks.clear();
    const uint32_t rec = g_weapons[size_t(weapon)].rec, hero = hero_of(c, shop);
    const int slot = hero ? class_slot(rec, hero_class(hero)) : -1;
    const int own = own_look(rec), cur = hero ? current_look(hero, rec) : own;
    if (hero && get_look(hero_uid(hero), rec) >= 0 && own >= 0) g_rows.push_back({kRestore, "Restore Original Look", own});
    int sel = -1;
    const std::vector<LookOption> opts = slot >= 0 ? looks_for_class(hero_class(hero), slot == 1) : std::vector<LookOption>{};
    for (const auto& o : opts) {
        if (int(g_looks.size()) >= kMaxLooks) break;
        // the picked weapon with only the id swapped, so the icon keeps its element background
        const uint32_t at = g_look_recs + uint32_t(g_looks.size()) * kLookRec;
        uint8_t b[kLookRec] = {};
        std::memcpy(b, g_mem->ptr(rec), kRec);
        transmog_logic::set_id(b, o.item_id);
        g_mem->copy_in(at, b, kLookRec);
        std::string label = std::string(kIcon) + plain_name(c, o.item_id);
        if (o.look == cur) label += " (current)", sel = int(g_rows.size());
        else if (o.look == own) label += " (original)";
        g_rows.push_back({kLook, label, o.look, at, true});
        g_looks.push_back({o.look, at});
    }
    g_rows.push_back({kBack, "Back"});
    show_rows(c, list_of(shop), sel >= 0 ? sel : 0);
    std::fprintf(stderr, "transmog: shop: look page for item %u (own look %d, current %d), %zu look(s)\n",
                 rd<uint32_t>(rec + 0x40) & 0x1ffffff, own, cur, g_looks.size());
}

void back_to_top(Cpu& c, uint32_t shop) {
    g_page = kTop;
    g_rows.clear();
    set_title(c, shop, false);
    build_top(c, shop, true);
    const uint32_t list = list_of(shop);
    wr<int32_t>(list + kScroll, 0);
    select_row(c, list, g_top_cursor);
    refresh(c, list);
}

void open_dialog(Cpu& c, uint32_t shop, Kind kind, int look) {
    const uint32_t ctx = ctx_of(c, shop);
    if (!ok(ctx + kCtxWm, 4)) return;
    const uint32_t wm = rd<uint32_t>(ctx + kCtxWm);
    const uint32_t dlg = c.call(kDlgOpen | 1, {wm, c.call(kPlayerIdx | 1, {shop})});
    if (!ok(dlg, 0x740)) return;
    const uint32_t rec = g_weapons[size_t(g_weapon)].rec;
    const uint32_t text = dlg + kDlgText;
    if (kind == kRestore) {
        set_str(c, text, "Restore the original look of " + std::string(kIcon) + item_name(c, rec) + "?");
        attach_icon(c, text, rec, 0, false);
    } else {
        const Look* l = nullptr;
        for (auto& x : g_looks)
            if (x.look == look) l = &x;
        if (!l) return;
        const int id = int(rd<uint32_t>(l->rec + 0x40) & 0x1ffffff);
        set_str(c, text, "Change appearance of " + std::string(kIcon) + item_name(c, rec) + " to " + kIcon + plain_name(c, id) + "?");
        attach_icon(c, text, rec, 0, false);
        attach_icon(c, text, l->rec, 1, true);
    }
    // as Ui_Shop's buy confirm (0x81350d00..0x81350d14): yes / no buttons
    const uint32_t btn = dlg + 0x44;
    c.call(vfn(btn, 0x48), {btn, 0});
    wr<int32_t>(dlg + 0x4dc, 2);
    wr<uint8_t>(dlg + 0x738, 1);
    g_dialog = true, g_dialog_kind = kind, g_dialog_look = look;
}

int poll_dialog(Cpu& c, uint32_t shop) {  // 0 pending, 1 yes, -1 no / closed
    const uint32_t ctx = ctx_of(c, shop);
    if (!ok(ctx + kCtxWm, 4)) return -1;
    const uint32_t dlg = c.call(kDlgGet | 1, {rd<uint32_t>(ctx + kCtxWm)});
    if (!ok(dlg + kDlgResult, 4)) return -1;
    const int v = rd<int32_t>(dlg + kDlgResult);
    return v == 2 ? 1 : (v == 0 || v == 3) ? -1 : 0;
}

void apply(Cpu& c, uint32_t shop) {
    const uint32_t rec = g_weapons[size_t(g_weapon)].rec;
    const int32_t uid = hero_uid(hero_of(c, shop));
    const bool done = set_look(uid, rec, g_dialog_kind == kRestore ? -1 : g_dialog_look);
    std::fprintf(stderr, "transmog: shop: %s item %u -> %s\n", done ? "applied" : "FAILED", rd<uint32_t>(rec + 0x40) & 0x1ffffff,
                 g_dialog_kind == kRestore ? "original look" : std::to_string(g_dialog_look).c_str());
    page_weapons(c, shop, g_weapon);
    if (done) g_notice_cursor = cursor(list_of(shop));
}

int32_t shop_input(Cpu& c, uint32_t list, uint32_t shop) {
    const auto update = [&] { return int32_t(c.call(kListUpdate | 1, {list})); };
    if (!shop || shop != g_shop) return update();
    if (g_dialog) {
        const int r = poll_dialog(c, shop);
        if (r == 0) return -3;
        g_dialog = false;
        if (r > 0) apply(c, shop);
        return -1;
    }
    if (g_page == kTop) {
        set_disabled(c, list, kExitRow, disabled(c, list, kOurRow));  // the game's "row 4" flag = Exit's
        const int r = update();
        if (r >= 0 || r == -2)
            std::fprintf(stderr, "transmog: shop: top row %d chosen (cursor %d, flip %llu)\n", r, cursor(list),
                         (unsigned long long)display_flip_count());
        if (r == kOurRow) {
            for (int i = 0; i < 6; ++i) g_top_flags[i] = disabled(c, list, i);
            g_top_cursor = kOurRow;
            page_weapons(c, shop, 0);
            return -1;
        }
        if (r == kExitRow) return 4;
        if (r == -2) {
            if (disabled(c, list, kExitRow)) return -1;
            select_row(c, list, kExitRow);
            return 4;
        }
        return r;
    }
    const int r = update();
    if (r == -1) return -1;
    if (r == -2 || r < 0 || r >= int(g_rows.size()) || g_rows[size_t(r)].kind == kBack) {
        g_notice_cursor = -1;
        if (g_page == kWeapons) back_to_top(c, shop);
        else page_weapons(c, shop, g_weapon);
        return -1;
    }
    const Row row = g_rows[size_t(r)];
    if (row.kind == kWeapon) {
        g_notice_cursor = -1;
        page_looks(c, shop, row.index);
    } else if (row.kind == kRestore) {
        open_dialog(c, shop, kRestore, -1);
    } else if (row.kind == kLook) {
        const uint32_t rec = g_weapons[size_t(g_weapon)].rec, hero = hero_of(c, shop);
        if (hero && row.index == current_look(hero, rec)) page_weapons(c, shop, g_weapon);  // already this look
        else if (row.index == own_look(rec)) open_dialog(c, shop, kRestore, -1);
        else open_dialog(c, shop, kLook, row.index);
    }
    return g_dialog ? -3 : -1;
}

}  // namespace

// ---- hooks ------------------------------------------------------------------------------------------------------------
// Shop vtable BuildRows (r0 = shop, once per menu open).
void hook_shop_build(Cpu& c) {
    const uint32_t shop = c.reg(0);
    c.call(kBuildRows, {shop});
    const uint32_t list = list_of(shop);
    if (label_count(c, list) != 5) {
        std::fprintf(stderr, "transmog: shop: %d rows (expected 5); no Transmogrify row\n", label_count(c, list));
        g_shop = 0;
        return;
    }
    bool flags[5];
    for (int i = 0; i < 5; ++i) flags[i] = disabled(c, list, i);
    build_top(c, shop, false);
    for (int i = 0; i < 4; ++i) set_disabled(c, list, i, flags[i]);
    set_disabled(c, list, kOurRow, flags[4]);
    set_disabled(c, list, kExitRow, flags[4]);
    if (item_count(list) < 6) {
        const uint32_t ctx = ctx_of(c, shop);
        const uint32_t p = c.call(kAlloc | 1, {kItemSize});
        const uint32_t item = p ? c.call(kNewItem | 1, {p, ctx}) : 0;
        if (ok(item, kItemSize)) {
            wr<int32_t>(item + kItemW, int32_t(rd<float>(kRowW)));
            wr<int32_t>(item + kItemH, int32_t(rd<float>(kRowH)));
            wr<uint32_t>(item + kItemScale, 0x3f59999a);
            wr<uint32_t>(item + kItemScale + 4, 0x3f59999a);
            c.call(kAppend | 1, {list, item});
        }
    }
    if (cursor(list) == kOurRow) select_row(c, list, kExitRow);
    refresh(c, list);
    g_shop = shop, g_page = kTop, g_dialog = false, g_notice_cursor = -1;
    std::fprintf(stderr, "transmog: shop: 6 rows (items %d, exit %s, frame %s)\n", item_count(list), flags[4] ? "disabled" : "enabled",
                 g_motion[0] >= 0 ? "6-row" : "5-row (no rebuilt menu bank)");
}

// Shop vtable FrameMotion (r0 shop, r1 phase 0..2 = banner open / idle / close).
void hook_shop_motion(Cpu& c) {
    const int32_t phase = int32_t(c.reg(1));
    if (phase >= 0 && phase <= 2 && g_motion[phase] >= 0) {
        c.set_reg(0, uint32_t(g_motion[phase].load()));
        return;
    }
    c.set_reg(0, c.call(kFrameMotion, {c.reg(0), c.reg(1)}));
}

// List vtable apply-label (r0 list, r1 item, r2 index; every list of the class): our pages' icons after the label.
void hook_shop_apply(Cpu& c) {
    const uint32_t list = c.reg(0), item = c.reg(1);
    const int32_t idx = int32_t(c.reg(2));
    c.set_reg(0, c.call(kApplyLabel, {list, item, uint32_t(idx)}));
    if (!g_shop || list != list_of(g_shop) || g_page == kTop || idx < 0 || idx >= int(g_rows.size())) return;
    const Row& r = g_rows[size_t(idx)];
    if (r.icon) attach_icon(c, item + kItemText, r.icon, 0, r.raw);
}

// Input relay (r0 list, r1 shop): the game's row (0..4, 4 = Exit), -1 nothing, -3 busy.
void hook_shop_input(Cpu& c) { c.set_reg(0, uint32_t(shop_input(c, c.reg(0), c.reg(1)))); }

// MainMenu's SetHelpLine call (r0 shop, r1 help id from the cursor, r2 show).
void hook_shop_help(Cpu& c) {
    const uint32_t shop = c.reg(0), show = c.reg(2);
    int32_t id = int32_t(c.reg(1));
    if (shop && shop == g_shop) {
        const int cur = cursor(list_of(shop));
        const char* s = nullptr;
        if (g_page == kTop) {
            if (cur == kOurRow) s = "Alter appearance of Weapon or Shield";
            else if (cur == kExitRow) id = 0x2f7;
        } else if (g_notice_cursor >= 0 && cur == g_notice_cursor) {
            s = "Done! The new look appears on your character once you leave the shop.";
        } else {
            g_notice_cursor = -1;
            const Kind k = cur >= 0 && cur < int(g_rows.size()) ? g_rows[size_t(cur)].kind : kBack;
            if (g_page == kWeapons)
                s = k == kWeapon ? "Choose a weapon or shield to change its look."
                    : g_weapons.empty() ? "You have nothing whose look can be changed."
                                        : "Return to the shop menu.";
            else
                s = k == kRestore ? "Give it back its own look."
                    : k == kLook  ? "Choose a new look. Only the appearance changes."
                                  : "Return to the weapon list.";
        }
        if (s) {
            g_help = s;
            g_pending = true;
            c.call(kSetHelp | 1, {shop, 0xffffffffu, show});
            g_pending = false;
            return;
        }
    }
    c.call(kSetHelp | 1, {shop, uint32_t(id), show});
}

// SetHelpLine's SetMsgId(text, id) (all town shops): our pending string, if any.
void hook_shop_help_msg(Cpu& c) {
    const uint32_t text = c.reg(0);
    c.call(kSetMsgId | 1, {text, c.reg(1)});
    if (g_pending) c.call(kSetString | 1, {text, gstr(g_help)});
}

// Customize's MBS done point: stage/Menu.mbs gets SHOP6_0..2 (a rebuilt copy; the resource points at it).
uint32_t shop_mbs_done(Cpu& c, uint32_t res) {
    if (!g_mem || !ok(res + 0xcc, 4)) return 0;
    const uint32_t img = rd<uint32_t>(res + 0xcc);
    if (!ok(img, 0xf4) || std::memcmp(g_mem->ptr(img), "FMBS", 4)) return 0;
    const uint32_t size = rd<uint32_t>(img + 4) + 0xf4;
    if (!ok(img, size) || !customize::vita_mbs_is_menu(g_mem->ptr(img), size)) return 0;
    const uint8_t* b = g_mem->ptr(img);
    uint64_t key = 1469598103934665603ull ^ size;
    for (uint32_t i = 0xe4; i < size; ++i) key = (key ^ b[i]) * 1099511628211ull;
    std::lock_guard<std::mutex> lk(g_built_mu);
    uint32_t out = 0;
    customize::ShopRows rows;
    for (auto& e : g_built)
        if (e.key == key) out = e.img, rows = e.rows;
    if (!out) {
        std::string why;
        const std::vector<uint8_t> nb = customize::vita_shop_six_rows(b, size, img, &rows, &why);
        const uint32_t at = nb.empty() ? 0 : g_mem->alloc(uint32_t(nb.size()), "transmog menu bank");
        if (at && g_mem->copy_in(at, nb.data(), uint32_t(nb.size()))) {
            c.call(kReloc | 1, {at});
            if (rd<uint8_t>(at + 0x17) & 4) out = at, g_built.push_back({key, at, rows});
            else why = "relocation did not run";
        } else if (why.empty()) {
            why = "no guest memory";
        }
        std::fprintf(stderr, "transmog: shop frame %s: %s\n", g_mem->cstr(img + 0xb4, 32).c_str(), out ? "6-row motions added" : why.c_str());
        if (out) std::fprintf(stderr, "transmog: shop frame motions %d %d %d, image %zu bytes at %08x\n", rows.open, rows.idle, rows.close, nb.size(), at);
    }
    g_motion[0] = out ? rows.open : -1, g_motion[1] = out ? rows.idle : -1, g_motion[2] = out ? rows.close : -1;
    return out;
}

bool shop_remap() {
    return region::remap({&kSlotBuild, &kBuildRows, &kSlotMotion, &kFrameMotion, &kSlotApply, &kApplyLabel, &kInputSite, &kListUpdate,
                          &kHelpCall, &kSetHelp, &kHelpMsgCall, &kSetMsgId, &kSetString, &kTextRefresh, &kSetTitle, &kAddLabelId,
                          &kSheet, &kSetDisabled, &kIsDisabled, &kSelect, &kNewItem, &kAlloc, &kFree, &kAppend, &kCtxOf,
                          &kPlayerIdx, &kDlgOpen, &kDlgGet, &kItemName, &kPlainName, &kAttachIcon, &kRowW, &kRowH, &kReloc},
                         "transmog shop");
}

uint32_t shop_input_site() { return kInputSite; }

bool shop_prepare(Memory& mem) {
    g_mem = &mem;
    auto bl_ok = [&](uint32_t site, uint32_t target) {
        uint8_t w[4];
        return thumb::enc32(site, target & ~1u, true, w) && region::code_same(mem, site, w, 4);
    };
    // after the bl: adds r1,r0,#2 ; cmp r1,#6 ; mov.w r2,#1 ; bhi
    static const uint8_t kAfter[] = {0x81, 0x1c, 0x06, 0x29, 0x4f, 0xf0, 0x01, 0x02, 0x3b, 0xd8};
    const bool good = mem.read<uint32_t>(kSlotBuild) == kBuildRows && mem.read<uint32_t>(kSlotMotion) == kFrameMotion &&
                      mem.read<uint32_t>(kSlotApply) == kApplyLabel && bl_ok(kInputSite, kListUpdate) &&
                      region::code_same(mem, kInputSite + 4, kAfter, sizeof kAfter) && bl_ok(kHelpCall, kSetHelp) &&
                      bl_ok(kHelpMsgCall, kSetMsgId) && mem.valid(kRowW, 4) && mem.valid(kRowH, 4);
    if (!good) return false;
    g_ring = mem.alloc(kRingSize, "transmog strings");
    g_name_str = mem.alloc(0x1000, "transmog name string");
    g_look_recs = mem.alloc(kMaxLooks * kLookRec, "transmog look records");
    return g_ring && g_name_str && g_look_recs;
}

void shop_patch(Memory& mem, const ShopStubs& s, uint32_t input_relay) {
    uint8_t w[4];
    bool enc = thumb::enc32(kInputSite, input_relay, true, w);
    uint8_t h[4], m[4];
    enc = enc && thumb::enc_blx(kHelpCall, s.help, h) && thumb::enc_blx(kHelpMsgCall, s.help_msg, m);
    if (!enc) {
        std::fprintf(stderr, "transmog: shop row NOT installed (relay out of range)\n");
        return;
    }
    static const uint8_t kNops[] = {0x00, 0xbf, 0x00, 0xbf, 0x00, 0xbf, 0x00, 0xbf};
    mem.copy_in(kInputSite, w, 4);
    mem.copy_in(kInputSite + 4, kNops, sizeof kNops);  // adds / cmp / mov.w r2: done by the relay (bhi stays)
    mem.copy_in(kHelpCall, h, 4);
    mem.copy_in(kHelpMsgCall, m, 4);
    mem.write<uint32_t>(kSlotBuild, s.build);  // ARM stubs (bit 0 clear)
    mem.write<uint32_t>(kSlotMotion, s.motion);
    mem.write<uint32_t>(kSlotApply, s.apply);
    std::fprintf(stderr, "transmog: shop row installed (Morgan: Transmogrify before Exit)\n");
}

}  // namespace hle::transmog
