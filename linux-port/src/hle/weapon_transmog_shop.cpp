// Weapon transmog, stage 2 (experimental): a "Transmogrify" row in Morgan's shop menu (DcSysObj_Shop only; Lucain's
// tower overrides every hooked slot). Map: notes/map/morgan_shop.md. Free, no gold. Rows: Buy, Sell, Appraise, Repair,
// Transmogrify, Exit. The game still sees Exit as row 4 (the input relay maps row 5 -> 4), so its jump table, cancel
// path and tutorial disables are unchanged; our row mirrors Exit's disabled flag.
// Pages use the shop's own list: the current bag's weapons / shields -> looks (+ Restore Original Look) -> the 0x2a yes/no dialog.
// Frame: SHOP6_0..2, built from the loaded Menu_<lang>.mbs (formats/mbs_shop_rows.h) via helmet_off's load hook.
#include <atomic>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <sys/mman.h>

#include "formats/mbs_shop_rows.h"
#include "hle/helmet_off.h"
#include "hle/kernel/pure.h"
#include "hle/weapon_transmog.h"
#include "hle/weapon_transmog_logic.h"
#include "loader/hle.h"

namespace dcp::weapon_transmog {
namespace {

// eboot addresses (all byte-checked at install)
constexpr uint32_t kShopVt = 0xb24cb0, kSlotBuild = 0x1118, kSlotMotion = 0x10c8;
constexpr uint32_t kBuildRows = 0x3bae90, kFrameMotion = 0x3bbc00;
constexpr uint32_t kListVt = 0xbad618, kSlotApply = 0xb8, kApplyLabel = 0x484e50;
constexpr uint32_t kInputSite = 0x3bb3c1, kInputTable = 0x3bb3d8, kInputBusy = 0x3bb446, kInputNone = 0x3bb449;
constexpr uint32_t kHelpCall = 0x3bb469, kSetHelp = 0x3664d0, kHelpMsgCall = 0x36654f;
constexpr uint32_t kSetMsgId = 0x6b500, kSetString = 0x58f0e0, kTextRefresh = 0x5910a0, kSetTitle = 0x481260;
constexpr uint32_t kAddLabelId = 0x4853c0, kSheet = 0x25740, kSetDisabled = 0x485560, kIsDisabled = 0x485620;
constexpr uint32_t kSelect = 0x482080, kNewItem = 0x480e20, kAlloc = 0x56f340, kFree = 0x56f360, kAppend = 0x481f50;
constexpr uint32_t kCtx = 0x281620, kPlayerIdx = 0x365e30, kDlgOpen = 0x4b0aa0, kDlgGet = 0x4b0ae0;
constexpr uint32_t kItemName = 0x209d0, kPlainName = 0x46e20, kAttachIcon = 0x6d1f0;
constexpr uint32_t kRowW = 0x74b688, kRowH = 0x74b684, kReloc = 0x57a520;
// objects
constexpr uint32_t kList = 0x3ba0, kTitle = 0x3bf8;                                       // shop
constexpr uint32_t kItemsBeg = 0x68, kItemsEnd = 0x70, kScroll = 0x954, kCursor = 0x958;  // list
constexpr uint32_t kVtUpdate = 0x178, kVtCount = 0xd8, kVtSetCount = 0xe0, kVtAddLabel = 0x210, kVtRefresh = 0xd0;
constexpr uint32_t kItemText = 0x370, kCtxWm = 0xa8, kDlgText = 0x3e0, kDlgResult = 0x634;
constexpr uint32_t kHeroClass = 0x27, kHeroSets = 0x178, kSetSize = 0x354, kSetCount = 0x352, kHeroSet = 0x21a6;
constexpr int kExitRow = 5, kOurRow = 4, kSets = 9;
constexpr const char* kRowName = "Transmogrify";  // row + page title (user 2026-11-20)
constexpr size_t kRec = 0x54;
const char* const kIcon = "@#(36)";  // inline item icon (SystemMsg 0x332 "@#(36)%s"); 0x6d1f0 fills it

using F1 = DCP_SYSV uint64_t (*)(uint64_t);
using F2 = DCP_SYSV uint64_t (*)(uint64_t, uint64_t);
using F3 = DCP_SYSV uint64_t (*)(uint64_t, uint64_t, uint64_t);
using F4 = DCP_SYSV uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t);

uint64_t g_base = 0;
template <class T> T rd(uint64_t a) {
    T v;
    std::memcpy(&v, reinterpret_cast<const void*>(a), sizeof v);
    return v;
}
template <class T> void wr(uint64_t a, T v) { std::memcpy(reinterpret_cast<void*>(a), &v, sizeof v); }
uint64_t fn(uint32_t a) { return g_base + a; }
uint64_t vfn(uint64_t obj, uint32_t slot) { return rd<uint64_t>(rd<uint64_t>(obj) + slot); }

// ---- frame (MBS) --------------------------------------------------------------------------------------------------

std::atomic<int> g_motion[3] = {-1, -1, -1};  // SHOP6_0..2 of the loaded menu bank
struct Built {
    uint64_t key;
    uint8_t* img;
    formats::ShopRows rows;
};
std::vector<Built> g_built;  // never freed (the resource points at it)
std::mutex g_built_lock;

uint64_t on_mbs_loaded(const uint8_t* b, uint64_t) {
    const size_t n = size_t(rd<uint32_t>(reinterpret_cast<uint64_t>(b) + 4)) + 0x130;
    if (!formats::mbs_is_menu(b, n)) return 0;
    uint64_t key = 1469598103934665603ull ^ n;
    for (size_t i = 0x120; i < n; ++i) key = (key ^ b[i]) * 1099511628211ull;
    g_built_lock.lock();
    uint64_t out = 0;
    formats::ShopRows rows;
    for (auto& e : g_built)
        if (e.key == key) out = reinterpret_cast<uint64_t>(e.img), rows = e.rows;
    if (!out) {
        std::string why;
        std::vector<uint8_t> img = formats::mbs_shop_six_rows(b, n, &rows, &why);
        void* lo = img.empty() ? nullptr : hle::alloc_low(img.size(), 0x10000);
        if (lo) {
            std::memcpy(lo, img.data(), img.size());
            reinterpret_cast<F1>(fn(kReloc))(reinterpret_cast<uint64_t>(lo));
            if (static_cast<uint8_t*>(lo)[0x17] & 4) {
                out = reinterpret_cast<uint64_t>(lo);
                g_built.push_back({key, static_cast<uint8_t*>(lo), rows});
            } else why = "relocation failed";
        } else if (why.empty()) why = "no low memory";
        std::fprintf(stderr, "weapon_transmog: shop frame %.32s: %s\n", reinterpret_cast<const char*>(b + 0x80),
                     out ? "6-row motions added" : why.c_str());
        if (out) std::fprintf(stderr, "weapon_transmog: shop frame motions %d %d %d, image %zu bytes\n", rows.open, rows.idle, rows.close, img.size());
    }
    g_built_lock.unlock();
    g_motion[0] = out ? rows.open : -1, g_motion[1] = out ? rows.idle : -1, g_motion[2] = out ? rows.close : -1;
    return out;
}

// ---- list helpers -------------------------------------------------------------------------------------------------

int label_count(uint64_t list) { return int(reinterpret_cast<F1>(vfn(list, kVtCount))(list)); }
void set_count(uint64_t list, int n) { reinterpret_cast<F2>(vfn(list, kVtSetCount))(list, uint64_t(n)); }
void add_label(uint64_t list, const char* s) { reinterpret_cast<F2>(vfn(list, kVtAddLabel))(list, reinterpret_cast<uint64_t>(s)); }
void add_label_id(uint64_t list, int id) { reinterpret_cast<F3>(fn(kAddLabelId))(list, uint64_t(id), reinterpret_cast<F1>(fn(kSheet))(0)); }
bool disabled(uint64_t list, int i) { return reinterpret_cast<F2>(fn(kIsDisabled))(list, uint64_t(i)) & 1; }
void set_disabled(uint64_t list, int i, bool on) { reinterpret_cast<F3>(fn(kSetDisabled))(list, uint64_t(i), on); }
void select_row(uint64_t list, int i) { reinterpret_cast<F4>(fn(kSelect))(list, uint64_t(i), 0, 1); }
void refresh(uint64_t list) { reinterpret_cast<F1>(vfn(list, kVtRefresh))(list); }
int cursor(uint64_t list) { return rd<int32_t>(list + kCursor); }
int item_count(uint64_t list) { return int((rd<uint64_t>(list + kItemsEnd) - rd<uint64_t>(list + kItemsBeg)) / 8); }

void set_str(uint64_t text, const char* s) {
    reinterpret_cast<F2>(fn(kSetMsgId))(text, uint64_t(int64_t(-1)));
    reinterpret_cast<F2>(fn(kSetString))(text, reinterpret_cast<uint64_t>(s));
    reinterpret_cast<F1>(fn(kTextRefresh))(text);
}
// 0x6d1f0(text, record, n, 0): the n-th inline icon of the text shows the record's item.
void attach_icon(uint64_t text, const uint8_t* rec, int n, bool raw) {
    icon_raw(raw);
    reinterpret_cast<F4>(fn(kAttachIcon))(text, reinterpret_cast<uint64_t>(rec), uint64_t(n), 0);
    icon_raw(false);
}

// Item name (0x209d0 fills a game std::string: +8 data / SSO, +0x18 size, +0x20 capacity).
std::string item_name(uint64_t rec) {
    alignas(16) uint8_t s[0x28] = {};
    wr<uint64_t>(reinterpret_cast<uint64_t>(s) + 0x20, 0xf);
    reinterpret_cast<F2>(fn(kItemName))(rec, reinterpret_cast<uint64_t>(s));
    const uint64_t a = reinterpret_cast<uint64_t>(s);
    const uint64_t cap = rd<uint64_t>(a + 0x20), len = rd<uint64_t>(a + 0x18);
    const char* p = cap >= 0x10 ? reinterpret_cast<const char*>(rd<uint64_t>(a + 8)) : reinterpret_cast<const char*>(s + 8);
    std::string r(p, len);
    if (cap >= 0x10) reinterpret_cast<F1>(fn(kFree))(rd<uint64_t>(a + 8));
    return r;
}

// ---- menu state ---------------------------------------------------------------------------------------------------

enum Page { kTop, kWeapons, kLooks };
enum Kind { kBack, kWeapon, kLook, kRestore };
struct Row {
    Kind kind = kBack;
    std::string label;
    int index = -1;  // weapon index / look
    const uint8_t* icon = nullptr;
    bool raw = false;  // icon of a look: no swap
};
struct Weapon {
    uint64_t rec;
    bool equipped;
};
struct Look {
    int look;
    alignas(16) uint8_t rec[0x80];
};

uint64_t g_shop = 0;  // the Morgan shop whose rows we built
Page g_page = kTop;
std::vector<Row> g_rows;
std::vector<Weapon> g_weapons;
std::vector<std::unique_ptr<Look>> g_looks;
int g_weapon = -1;       // picked weapon
bool g_top_flags[6] = {};
int g_top_cursor = kOurRow;
bool g_dialog = false;
int g_dialog_kind = 0, g_dialog_look = -1;  // kRestore / kLook
int g_notice_cursor = -1;                    // help shows the "after you leave" notice while the cursor stays here
std::string g_help;
const char* g_pending = nullptr;  // custom help string for the next SetHelpLine

uint64_t list_of(uint64_t shop) { return shop + kList; }

void show_rows(uint64_t list, int sel) {
    set_count(list, 0);
    for (auto& r : g_rows) add_label(list, r.label.c_str());
    wr<int32_t>(list + kScroll, 0);
    select_row(list, sel);
    refresh(list);
}

void set_title(uint64_t shop, bool ours) {
    const uint64_t t = rd<uint64_t>(shop + kTitle);
    if (!t) return;
    if (ours) set_str(t + kItemText, kRowName);
    else reinterpret_cast<F2>(fn(kSetTitle))(t, 0x3cd);
}

void build_top(uint64_t shop, bool restore_flags) {
    const uint64_t list = list_of(shop);
    set_count(list, 0);
    for (int id = 0x3ce; id <= 0x3d1; ++id) add_label_id(list, id);
    add_label(list, kRowName);
    add_label_id(list, 0x3d2);
    if (restore_flags)
        for (int i = 0; i < 6; ++i) set_disabled(list, i, g_top_flags[i]);
}

int hero_class(uint64_t hero) { return rd<int8_t>(hero + kHeroClass); }

void list_weapons(uint64_t hero) {
    g_weapons.clear();
    const int cls = hero_class(hero);
    std::vector<logic::Key> seen;  // the same item in several sets / the box: once
    auto add = [&](uint64_t rec, bool eq) {
        if ((rd<uint32_t>(rec + 0x40) & 0x1ffffff) == 0 || class_slot(reinterpret_cast<const void*>(rec), cls) < 0) return;
        const logic::Key k = logic::make_key(reinterpret_cast<const uint8_t*>(rec));
        for (auto& o : seen)
            if (o == k) return;
        seen.push_back(k);
        g_weapons.push_back({rec, eq});
    };
    // User 2026-11-20: every weapon / shield in the current bag (set), equipped or not; no other bags, no item box.
    const int cur = rd<uint8_t>(hero + kHeroSet);
    if (cur < 0 || cur >= kSets) return;
    const uint64_t set = hero + kHeroSets + uint64_t(cur) * kSetSize;
    const int n = rd<int8_t>(set + kSetCount);
    for (int i = 0; i < n && i < 10; ++i) {
        const uint64_t rec = set + uint64_t(i) * kRec;
        add(rec, (rd<uint8_t>(rec + 0x43) & 0x40) != 0);
    }
}

void page_weapons(uint64_t shop, int sel) {
    g_page = kWeapons;
    g_rows.clear();
    const uint64_t hero = save_hero();
    if (hero) list_weapons(hero);
    else g_weapons.clear();
    for (size_t i = 0; i < g_weapons.size(); ++i) {
        Row r{kWeapon, std::string(kIcon) + item_name(g_weapons[i].rec), int(i),
              reinterpret_cast<const uint8_t*>(g_weapons[i].rec), false};
        g_rows.push_back(r);
    }
    g_rows.push_back({kBack, "Back"});
    set_title(shop, true);
    show_rows(list_of(shop), sel < int(g_rows.size()) ? sel : 0);
    std::fprintf(stderr, "weapon_transmog: shop: weapon page, %zu weapon(s)\n", g_weapons.size());
}

int current_look(uint64_t rec) {
    const int l = get_look(reinterpret_cast<const void*>(rec));
    return l >= 0 ? l : own_look(reinterpret_cast<const void*>(rec));
}

void page_looks(uint64_t shop, int weapon) {
    g_page = kLooks;
    g_weapon = weapon;
    g_rows.clear();
    g_looks.clear();
    const uint64_t rec = g_weapons[size_t(weapon)].rec, hero = save_hero();
    const int slot = hero ? class_slot(reinterpret_cast<const void*>(rec), hero_class(hero)) : -1;
    const int own = own_look(reinterpret_cast<const void*>(rec)), cur = current_look(rec);
    if (get_look(reinterpret_cast<const void*>(rec)) >= 0 && own >= 0) {
        g_rows.push_back({kRestore, std::string("Restore Original Look"), own});
    }
    int sel = -1;
    for (auto& o : (slot >= 0 ? looks_for_class(hero_class(hero), slot == 1) : std::vector<LookOption>{})) {
        auto l = std::make_unique<Look>();
        l->look = o.look;
        // the picked weapon with only the id swapped, so the icon keeps its element background (user 2026-11-20)
        std::memset(l->rec, 0, sizeof l->rec);
        std::memcpy(l->rec, reinterpret_cast<const void*>(rec), kRec);
        const uint64_t id_at = reinterpret_cast<uint64_t>(l->rec) + 0x40;
        wr<uint32_t>(id_at, (rd<uint32_t>(id_at) & ~uint32_t(0x1ffffff)) | uint32_t(o.item_id));
        const char* nm = reinterpret_cast<const char*>(reinterpret_cast<F1>(fn(kPlainName))(uint64_t(o.item_id)));
        std::string label = std::string(kIcon) + (nm ? nm : "?");
        if (o.look == cur) label += " (current)", sel = int(g_rows.size());
        else if (o.look == own) label += " (original)";
        g_rows.push_back({kLook, label, o.look, l->rec, true});
        g_looks.push_back(std::move(l));
    }
    g_rows.push_back({kBack, "Back"});
    show_rows(list_of(shop), sel >= 0 ? sel : 0);
    std::fprintf(stderr, "weapon_transmog: shop: look page for item %u (own look %d, current %d), %zu look(s)\n",
                 rd<uint32_t>(rec + 0x40) & 0x1ffffff, own, cur, g_looks.size());
}

void back_to_top(uint64_t shop) {
    g_page = kTop;
    g_rows.clear();
    set_title(shop, false);
    build_top(shop, true);
    const uint64_t list = list_of(shop);
    wr<int32_t>(list + kScroll, 0);
    select_row(list, g_top_cursor);
    refresh(list);
}

void open_dialog(uint64_t shop, Kind kind, int look) {
    const uint64_t ctx = reinterpret_cast<F1>(fn(kCtx))(shop), wm = rd<uint64_t>(ctx + kCtxWm);
    const uint64_t dlg = reinterpret_cast<F2>(fn(kDlgOpen))(wm, reinterpret_cast<F1>(fn(kPlayerIdx))(shop));
    if (!dlg) return;
    const uint8_t* rec = reinterpret_cast<const uint8_t*>(g_weapons[size_t(g_weapon)].rec);
    const uint64_t text = dlg + kDlgText;
    if (kind == kRestore) {
        const std::string s = "Restore the original look of " + std::string(kIcon) + item_name(uint64_t(rec)) + "?";
        set_str(text, s.c_str());
        attach_icon(text, rec, 0, false);
    } else {
        const Look* l = nullptr;
        for (auto& x : g_looks)
            if (x->look == look) l = x.get();
        if (!l) return;
        const char* nm = reinterpret_cast<const char*>(reinterpret_cast<F1>(fn(kPlainName))(rd<uint32_t>(uint64_t(l->rec) + 0x40) & 0x1ffffff));
        const std::string s = "Change appearance of " + std::string(kIcon) + item_name(uint64_t(rec)) + " to " + kIcon + (nm ? nm : "?") + "?";
        set_str(text, s.c_str());
        attach_icon(text, rec, 0, false);
        attach_icon(text, l->rec, 1, true);
    }
    // as Ui_Shop's buy confirm (0x52dfa3..0x52dfbe): yes / no buttons
    reinterpret_cast<F2>(vfn(dlg + 0x50, 0xa8))(dlg + 0x50, 0);
    wr<int32_t>(dlg + 0x63c, 2);
    wr<uint8_t>(dlg + 0x918, 1);
    g_dialog = true, g_dialog_kind = kind, g_dialog_look = look;
}

// 0 pending, 1 yes, -1 no / closed
int poll_dialog(uint64_t shop) {
    const uint64_t ctx = reinterpret_cast<F1>(fn(kCtx))(shop), wm = rd<uint64_t>(ctx + kCtxWm);
    const uint64_t dlg = reinterpret_cast<F1>(fn(kDlgGet))(wm);
    if (!dlg) return -1;
    const int v = rd<int32_t>(dlg + kDlgResult);
    return v == 2 ? 1 : (v == 0 || v == 3) ? -1 : 0;
}

void apply(uint64_t shop) {
    const uint64_t rec = g_weapons[size_t(g_weapon)].rec;
    const int32_t uid = current_hero_uid();
    const bool ok = g_dialog_kind == kRestore ? clear_look(uid, reinterpret_cast<const void*>(rec))
                                              : set_look(uid, reinterpret_cast<const void*>(rec), g_dialog_look);
    std::fprintf(stderr, "weapon_transmog: shop: %s item %u -> %s\n", ok ? "applied" : "FAILED", rd<uint32_t>(rec + 0x40) & 0x1ffffff,
                 g_dialog_kind == kRestore ? "original look" : std::to_string(g_dialog_look).c_str());
    page_weapons(shop, g_weapon);
    if (ok) g_notice_cursor = cursor(list_of(shop));
}

// ---- hooks --------------------------------------------------------------------------------------------------------

// Morgan's vt+0x1118 (BuildRows, once per menu open).
DCP_SYSV void build_rows(uint64_t shop) {
    reinterpret_cast<F1>(fn(kBuildRows))(shop);
    const uint64_t list = list_of(shop);
    if (label_count(list) != 5) {
        std::fprintf(stderr, "weapon_transmog: shop: %d rows (expected 5); no Weapon Look row\n", label_count(list));
        g_shop = 0;
        return;
    }
    bool flags[5];
    for (int i = 0; i < 5; ++i) flags[i] = disabled(list, i);
    build_top(shop, false);
    for (int i = 0; i < 4; ++i) set_disabled(list, i, flags[i]);
    set_disabled(list, kOurRow, flags[4]);
    set_disabled(list, kExitRow, flags[4]);
    if (item_count(list) < 6) {
        const uint64_t ctx = reinterpret_cast<F1>(fn(kCtx))(shop);
        const uint64_t p = reinterpret_cast<F1>(fn(kAlloc))(0x5c0);
        reinterpret_cast<F2>(fn(kNewItem))(p, ctx);
        float w, h;
        std::memcpy(&w, reinterpret_cast<const void*>(fn(kRowW)), 4);
        std::memcpy(&h, reinterpret_cast<const void*>(fn(kRowH)), 4);
        wr<int32_t>(p + 0x350, int32_t(w));
        wr<int32_t>(p + 0x354, int32_t(h));
        wr<uint64_t>(p + 0x320, 0x3f4000003f400000ull);
        reinterpret_cast<F2>(fn(kAppend))(list, p);
    }
    if (cursor(list) == kOurRow) select_row(list, kExitRow);
    refresh(list);
    g_shop = shop, g_page = kTop, g_dialog = false, g_notice_cursor = -1;
    std::fprintf(stderr, "weapon_transmog: shop: 6 rows (items %d, exit %s, frame %s)\n", item_count(list), flags[4] ? "disabled" : "enabled",
                 g_motion[0] >= 0 ? "6-row" : "5-row (no rebuilt menu bank)");
}

// Morgan's vt+0x10c8: phases 0..2 = banner open / idle / close.
DCP_SYSV uint64_t frame_motion(uint64_t shop, int32_t phase) {
    if (phase >= 0 && phase <= 2 && g_motion[phase] >= 0) return uint64_t(uint32_t(g_motion[phase].load()));
    return reinterpret_cast<F2>(fn(kFrameMotion))(shop, uint64_t(int64_t(phase)));
}

// Replaces `r = list->Update()` in MainMenu. Returns the game's row (0..4, 4 = Exit), -1 nothing, -3 busy.
DCP_SYSV int32_t shop_input(uint64_t list, uint64_t shop) {
    const auto update = [&] { return int32_t(reinterpret_cast<F1>(vfn(list, kVtUpdate))(list)); };
    if (shop != g_shop) return update();
    if (g_dialog) {
        const int r = poll_dialog(shop);
        if (r == 0) return -3;
        g_dialog = false;
        if (r > 0) apply(shop);
        return -1;
    }
    if (g_page == kTop) {
        set_disabled(list, kExitRow, disabled(list, kOurRow));  // the game's "row 4" flag = Exit's (tutorial / repair)
        const int r = update();
        if (r == kOurRow) {
            for (int i = 0; i < 6; ++i) g_top_flags[i] = disabled(list, i);
            g_top_cursor = kOurRow;
            page_weapons(shop, 0);
            return -1;
        }
        if (r == kExitRow) return 4;
        if (r == -2) {
            if (disabled(list, kExitRow)) return -1;
            select_row(list, kExitRow);
            return 4;
        }
        return r;
    }
    const int r = update();
    if (r == -1) return -1;
    if (r == -2 || r < 0 || r >= int(g_rows.size()) || g_rows[size_t(r)].kind == kBack) {
        g_notice_cursor = -1;
        if (g_page == kWeapons) back_to_top(shop);
        else page_weapons(shop, g_weapon);
        return -1;
    }
    const Row& row = g_rows[size_t(r)];
    if (row.kind == kWeapon) {
        g_notice_cursor = -1;
        page_looks(shop, row.index);
    } else if (row.kind == kRestore) open_dialog(shop, kRestore, -1);
    else if (row.kind == kLook) {
        const uint64_t rec = g_weapons[size_t(g_weapon)].rec;
        if (row.index == current_look(rec)) page_weapons(shop, g_weapon);  // already this look
        else if (row.index == own_look(reinterpret_cast<const void*>(rec))) open_dialog(shop, kRestore, -1);
        else open_dialog(shop, kLook, row.index);
    }
    return g_dialog ? -3 : -1;
}

// Replaces MainMenu's SetHelpLine call (help id from the game's table, indexed by the cursor).
DCP_SYSV void help_line(uint64_t shop, int32_t id, uint32_t show) {
    if (shop == g_shop) {
        const uint64_t list = list_of(shop);
        const int c = cursor(list);
        const char* s = nullptr;
        if (g_page == kTop) {
            if (c == kOurRow) s = "Alter appearance of Weapon or Shield";
            else if (c == kExitRow) id = 0x2f7;
        } else if (g_notice_cursor >= 0 && c == g_notice_cursor) {
            s = "Done! The new look appears on your character once you leave the shop.";
        } else {
            g_notice_cursor = -1;
            const Kind k = c >= 0 && c < int(g_rows.size()) ? g_rows[size_t(c)].kind : kBack;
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
            g_pending = g_help.c_str();
            reinterpret_cast<F3>(fn(kSetHelp))(shop, uint64_t(int64_t(-1)), show);
            g_pending = nullptr;
            return;
        }
    }
    reinterpret_cast<F3>(fn(kSetHelp))(shop, uint64_t(int64_t(id)), show);
}

// Replaces SetHelpLine's 0x6b500(text, id) (all town shops): our pending string, if any.
DCP_SYSV void help_msg(uint64_t text, int32_t id) {
    reinterpret_cast<F2>(fn(kSetMsgId))(text, uint64_t(int64_t(id)));
    if (g_pending) reinterpret_cast<F2>(fn(kSetString))(text, reinterpret_cast<uint64_t>(g_pending));
}

// List vt+0xb8 (shared by every list of this class): after the label, our pages' icons.
DCP_SYSV void apply_label(uint64_t list, uint64_t item, int32_t idx) {
    reinterpret_cast<F3>(fn(kApplyLabel))(list, item, uint64_t(int64_t(idx)));
    if (!g_shop || list != list_of(g_shop) || g_page == kTop || idx < 0 || idx >= int(g_rows.size())) return;
    const Row& r = g_rows[size_t(idx)];
    if (r.icon) attach_icon(item + kItemText, r.icon, 0, r.raw);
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
    void call_fn(const void* f) { b({0x48, 0xb8}), q(reinterpret_cast<uint64_t>(f)), b({0xff, 0xd0}); }
    void jmp_fn(const void* f) { b({0x48, 0xb8}), q(reinterpret_cast<uint64_t>(f)), b({0xff, 0xe0}); }
};
bool rel32_to(uint8_t* base, uint32_t site, uint8_t op, const uint8_t* to, size_t n) {
    const int64_t r = int64_t(to - (base + site + 5));
    if (r != int32_t(r)) return false;
    uint8_t c[32];
    std::memset(c, 0x90, sizeof c);
    c[0] = op;
    const int32_t v = int32_t(r);
    std::memcpy(c + 1, &v, 4);
    write_code(base + site, c, n);
    return true;
}
uint64_t call_target(uint8_t* base, uint32_t site) {
    if (base[site] != 0xe8) return 0;
    int32_t r;
    std::memcpy(&r, base + site + 1, 4);
    return reinterpret_cast<uint64_t>(base + site + 5) + int64_t(r);
}
bool slot_is(uint8_t* base, uint32_t slot, uint32_t f) { return rd<uint64_t>(reinterpret_cast<uint64_t>(base + slot)) == g_base + f; }
void set_slot(uint8_t* base, uint32_t slot, const void* f) {
    const uint64_t v = reinterpret_cast<uint64_t>(f);
    // vtables are in the read-only data segment; left rw- (a writable data page never turns read-only under the game)
    const uint64_t lo = reinterpret_cast<uint64_t>(base + slot) & ~0xfffull;
    mprotect(reinterpret_cast<void*>(lo), (reinterpret_cast<uint64_t>(base + slot) + 8 + 0xfff - lo) & ~0xfffull, PROT_READ | PROT_WRITE);
    std::memcpy(base + slot, &v, 8);
}

}  // namespace

void install_shop(uint8_t* base) {
    g_base = reinterpret_cast<uint64_t>(base);
    // mov rax,[r14] ; mov rdi,r14 ; call [rax+0x178] ; add eax,2 ; mov r15b,1 ; cmp eax,6 ; ja 0x3bb449
    static const uint8_t kInput[] = {0x49, 0x8b, 0x06, 0x4c, 0x89, 0xf7, 0xff, 0x90, 0x78, 0x01, 0x00, 0x00,
                                     0x83, 0xc0, 0x02, 0x41, 0xb7, 0x01, 0x83, 0xf8, 0x06, 0x77, 0x71};
    const bool ok = slot_is(base, kShopVt + kSlotBuild, kBuildRows) && slot_is(base, kShopVt + kSlotMotion, kFrameMotion) &&
                    slot_is(base, kListVt + kSlotApply, kApplyLabel) && !std::memcmp(base + kInputSite, kInput, sizeof kInput) &&
                    call_target(base, kHelpCall) == g_base + kSetHelp && call_target(base, kHelpMsgCall) == g_base + kSetMsgId;
    if (!ok) { std::fprintf(stderr, "weapon_transmog: shop row NOT installed (unexpected bytes)\n"); return; }
    uint8_t* page = alloc_near(g_base + 0x1680000, 0x1000);
    if (!page) { std::fprintf(stderr, "weapon_transmog: shop row NOT installed (no relay memory)\n"); return; }
    Emit m{page};
    // input relay (rsp 16-aligned here): r = shop_input(list, shop); -3 -> busy path; else the original dispatch
    uint8_t* in = m.p;
    m.b({0x4c, 0x89, 0xf7, 0x48, 0x89, 0xde});  // mov rdi,r14 ; mov rsi,rbx
    m.call_fn(reinterpret_cast<const void*>(&shop_input));
    m.b({0x83, 0xf8, 0xfd, 0x75, 0x0e});  // cmp eax,-3 ; jne +14
    m.jmp_abs(g_base + kInputBusy);
    m.b({0x41, 0xb7, 0x01, 0x83, 0xc0, 0x02, 0x83, 0xf8, 0x06, 0x76, 0x0e});  // mov r15b,1 ; add eax,2 ; cmp eax,6 ; jbe +14
    m.jmp_abs(g_base + kInputNone);
    m.jmp_abs(g_base + kInputTable);
    uint8_t* help = m.p;
    m.jmp_fn(reinterpret_cast<const void*>(&help_line));
    uint8_t* msg = m.p;
    m.jmp_fn(reinterpret_cast<const void*>(&help_msg));
    if (!rel32_to(base, kInputSite, 0xe9, in, sizeof kInput) || !rel32_to(base, kHelpCall, 0xe8, help, 5) ||
        !rel32_to(base, kHelpMsgCall, 0xe8, msg, 5)) {
        std::fprintf(stderr, "weapon_transmog: shop row NOT installed (relay out of range)\n");
        return;
    }
    set_slot(base, kShopVt + kSlotBuild, reinterpret_cast<const void*>(&build_rows));
    set_slot(base, kShopVt + kSlotMotion, reinterpret_cast<const void*>(&frame_motion));
    set_slot(base, kListVt + kSlotApply, reinterpret_cast<const void*>(&apply_label));
    helmet_off::add_loaded_hook(&on_mbs_loaded);
    std::fprintf(stderr, "weapon_transmog: shop row installed (Morgan: Weapon Look before Exit)\n");
}

}  // namespace dcp::weapon_transmog
