# Transmogrify on Vita 1.09 (OpenCrown Mobile)

Port of PC Transmogrify (port/src/hle/weapon_transmog*.cpp) to the Vita 1.09 eboot (US PCSE00019,
update109.elf). Code: android-port/src/hle/transmog.cpp, transmog_shop.cpp, transmog_logic.h (copy of the PC logic),
android-port/src/customize/vita_shop_rows.{h,cpp} (6-row frame). Installed after Customize (tools/mobile_run/main.cpp).

Confidence: **asm** = read in update109.elf (capstone, Thumb); **install** = bytes / slot values checked by
transmog_install before patching; **run** = seen working in the desktop mobile_run.

Asia (PCSH00050): none of these addresses are in hle/region.cpp's table, so `region::remap` fails and Transmogrify
stays off there with the log line "transmog: off on the Asian 1.09 eboot (sites not mapped for it)". Not guessed.

## 1. Data

| What | Address / offset | Conf. |
|---|---|---|
| Master item table, 660 x 0x1c (kind +4, look +0x10, icon +0x14) | 0x817d8bac | asm + install (look sets per kind = PC: 5:20-27, 6:4-11, 7:36-43, 8:28-35, 9:44-52, 10:53-60, 11:12-19) |
| Item record: id bits 0..24 at +0x40, equipped bit 30, 0x54 B | same as PC | asm |
| Hero (save format, 0x21d0): class +0x27, OCC block +0x116, uid +0x1f6c, sets +0x178 (9 x 0x354), set count +0x352 (byte), current set +0x21a6 | same as PC | asm (Customize) |
| Save file: SaveFile 0x81379df0([ctx+0x90]); heroes +0xa480 (74), player uid +0xaf1e4 | | asm (Customize) |
| CtxOf(actor) 0x8119a5c8 | | asm |

## 2. Engine hooks (transmog.cpp)

| Hook | Site | Conf. |
|---|---|---|
| Player arms / shield name (vtable): generic 0x811ecef1 / 0x811ecf31, Fighter 0x810a6607 / 0x810a6647 (same body). Slots = Player::BodyFtxName slot - 8 / - 4: 0x81607c84, 0x816691b0, 0x8166c92c, 0x816748ec, 0x816d7854, 0x817066a8, 0x8172dde8, Fighter 0x81608780 | slots | asm + install + run (log "weapon item 187 (look 4) drawn as item 190") |
| Body: info = 0x8119a5b2(player); 0 -> 0; GetWeapon 0x8115e26a / GetShield 0x8115e2e4 (info+0x1a8); class = sxtb info[0x9f]; ArmsFtxName 0x81026bb0(cls, id) / ShieldFtxName 0x81026e5e | | asm |
| Peer's block: PlayerInfo_Slot 0x811ee2cc(info) | | asm (Customize) |
| HeroPreview `bl ArmsFtxName`: 0x812a77a0 (preview r4), 0x812a78c8 (sb); `bl ShieldFtxName`: 0x812a7756 (r4), 0x812a7914 (sb). Record recomputed: hero = [preview+0x78], EquipSet_GetWeapon 0x81020de8 / GetShield 0x81020e2a on the current set; used only when its id = r1 | blx | asm + install; not run (Select player screen not scripted) |
| Icon: Item_SetIcon `bl IconIndex 0x8101fd30` at 0x8101ffae (IconIndex reads +0, +0x40 only) -> guest copy with the id swapped; the element background stays the record's | blx | asm + install + run (log "icon of item 187 drawn as item 190", look-page icons) |
| Dropped weapon: `bl Item_LostDescriptor 0x8101f7d8` at 0x810cff62, 0x810f4eee, 0x810f4f06, 0x810f4f1e, 0x8119cb58 (returns a static table entry) | blx | asm + install + run (preload: "dropped item 187 drawn as item 190 (player/fighter00_arms02_lost.ftx)"); a real knocked-out weapon not seen |
| Online inject / learn: Customize's relays M (0x81030ba0) / N (0x812c27ac) call `CustomizeExtras` after Customize's own work, on every request / slot assign | | install; online not run here |

## 3. Shop (transmog_shop.cpp)

| What | Address | Conf. |
|---|---|---|
| Shop sysobj vtable 0x817520ec: BuildRows +0x888 (slot 0x81752974 = 0x812b59c5), FrameMotion +0x860 (slot 0x8175294c = 0x812b5949; 0x166 + phase) | slots | asm + install + run |
| Lucain's tower vtable 0x81754e14: own functions, so the Shop slots leave it alone | | asm; tower not run on Mobile |
| BuildRows 0x812b59c4: ctx = CtxOf(shop); list = shop+0x3020; title [shop+0x306c] SetTitle 0x813670f8(t, 0x3cd); 5 x Alloc 0x813c9878(0x490) + ctor 0x81366e36(p, ctx), w = int(float 0x815be208) -> +0x2c8, h = int(float 0x815be204) -> +0x2cc, scale 0x3f59999a -> +0x2a0/+0x2a4, AppendItem 0x81367f26; labels AddLabelById 0x8136a91e(list, 0x3ce..0x3d2, sheet 0x810271b2()) | | asm + run (6th item built the same way) |
| MainMenu 0x812b5f56: `bl List::Update 0x81368ade` at 0x812b602e, then `adds r1,r0,#2 ; cmp r1,#6 ; mov.w r2,#1 ; bhi 0x812b60b4` (r2 = SetHelpLine show flag; tbb: -2 cancel 0x812b608a, -1 none, rows 0..3 states 0x8a..0x8d, row 4 Exit 0x812b60a6). Patched: `bl relay` + 4 nops; relay = shop_input(list r5, shop r6), r2 = 0 for -3 (busy), flags of `cmp r0+2, #6` for the bhi | 14 bytes | asm + install + run |
| SetHelpLine 0x812835f6(shop, id, show) call at 0x812b60e6; its SetMsgId 0x8105d2ee(win+0x320, id) call at 0x81283650 (custom help text) | blx | asm + install + run |
| List vtable 0x8176c47c (shared): apply-label +0x5c (slot 0x8176c4d8 = 0x8136a5fd); refresh +0x68, count +0x6c, set count +0x70, Update +0xbc, AddLabel(const char*) +0x108. List: items +0x54/+0x58, scroll +0x7b4, cursor +0x7b8 | | asm + run |
| IsDisabled 0x8136a6e6, SetRowDisabled 0x8136a6b0, Select 0x81368266(list, i, 0, 1) | | asm + run |
| Text: SetMsgId 0x8105d2ee, SetString 0x813e9c48 (copies), TextRefresh 0x813eb054; item text +0x2e0 | | asm + run |
| ItemName 0x8101edc0(rec, std::string*) (Dinkumware: +4 data / SSO, +0x14 size, +0x18 cap), PlainName 0x8103fc46(id), AttachIcon 0x8105ec8c(text, rec, n, 0) ("@#(36)" tag) | | asm + run |
| Dialog: wm = [ctx+0x70]; DlgOpen 0x813799fc(wm, PlayerIdx 0x81283422(shop)); DlgGet 0x81379a1a; text dlg+0x320; yes/no as the buy confirm 0x81350d00..0x81350d14 ([dlg+0x44] vt+0x48 (dlg+0x44, 0); dlg+0x4dc = 2; byte dlg+0x738 = 1); result dlg+0x4d4 (2 yes, 0/3 no, 1 pending) | | asm + run (YES path) |

## 4. 6-row frame (customize/vita_shop_rows.cpp)

stage/Menu.mbs (FMBS 0x6e, one file, no language; DRACRO_PATCH.CPK over DRACRO.CPK). SHOP_0..2 = motions 358..360,
INN_0..2 = 2..4; banner cells: shop 70 idle / 69 open / 68 close, Inn 76 idle / 75 open-close; the Inn's 6th plate
track (y = 120). Parts matched by (flags, texture, UV rect); the close cell's faded pieces get new vertex sets with the
shop's own idle -> close colour map. Output: SHOP6_0..2 = motions 471..473, 1,369,904 bytes; relocated with
Fmbs_RelocateAndSwap 0x814d70a0 (byte 0x17 bit 2). Hooked at Customize's MBS done point (0x813ce5fa; non-alias banks go
to `CustomizeExtras::mbs_done`, which returns the new image for res+0xcc). Conf.: offline render + run (open / idle /
close shots). Without Customize: 5-row frame (6 rows still work, the last plate has no frame art).
