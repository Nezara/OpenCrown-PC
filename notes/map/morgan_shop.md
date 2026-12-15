# Morgan's Magic Item Shop menu (adding a "Weapon look" row)

PS4 addresses are eboot-relative; Vita addresses are 1.09 Thumb VAs (`update109.elf`). Tags: (asm) = read in the disassembly, (inferred) = follows from structure or a
matching use, (unverified) = a guess. Companions: town_split.md (shop stages), edit_character_menu.md (Customize technique), mbs.md.

## 1. Summary
- Morgan's shop is the sysobj class **DcSysObj_Shop** (name string at 0x74e41c; ctor **0x3badd0**, 0x4e20 B, vtable
  0xb24cb0, factory 0x2b95b0 type 0xb). It derives from **DcSysObj_TownEvent** (ctor 0x3665d0), the shared base of
  all town shop counters. **DcSysObj_Tower** (Lucain, ctor 0x3caef0, vt 0xb2a458) derives from DcSysObj_Shop and
  overrides only row 1 and the frame motions. The stage is `T_Shop00` (stage 6). That the brb of T_Shop00 places
  the Shop sysobj is inferred from the names and the row texts. The brb was not read.
- The top menu is **not an Act window**. It is a list widget embedded in the sysobj at **+0x3ba0** (List base
  0x481660, subclass vt 0xbad618). The sub-screens it opens are Act windows (window manager `ctx+0xa8`, factory
  0x4af4b0, ids 0x11 / 0x12 / 0x13).
- Rows are **built in code** (0x3bae90, vt+0x1118): five `0x480e20` items, five labels pushed as strings, count = 5.
  Selection dispatch = a 7-entry jump table in 0x3bb2c0 (vt+0x590), states 0x8a..0x8d / 0xa3.
- **The background is built from pieces in data, not one picture** (stage/Menu_US.mbs, motions SHOP_0/1/2): one
  "banner" cell (cell 70) and **one row-plate track per row** (cell 123, five tracks, 50 units apart). The banner's
  length, its bottom cap and the five row bullets are geometry in cell 70, sized for exactly 5 rows. The Inn menu
  already has a **6-row variant of the same banner** (cell 76, motion INN_1) that uses the same texture regions. So a
  sixth row needs **no new pixels**, only MBS data edits (or a motion swap for a prototype).
- **No network traffic**: none of the shop / sub-window code calls the command builder 0x9d570 or the request entry
  0x43cac0 (static scan of the address ranges, asm).
- Rating: **careful**. Row, label, count and dispatch are small, asm-verified patches (Customize-style relays). The
  extra row plate needs an MBS edit through CPK mod support, which is the most work. The transmog flow itself needs
  new UI (section 5) and a save-format decision. That part is high effort and out of scope here.

## 2. Function table (PS4)
| addr | proposed name | role | conf |
|---|---|---|---|
| 0x3665d0 | DcSysObj_TownEvent::ctor | list +0x3ba0 (0x481660, vt 0xbad618), title item (0x480e20, 0x5c0 B) appended, 4 choice lists +0x4848..+0x4860 (class 0x369180, 0x1430 B), two Interface_<lang>.mbs players +0x4870 / +0x4b40; list pos +0x3bd0/+0x3bd4 = (-520, -155) | asm |
| 0x366f90 | DcSysObj_TownEvent::Update (state byte +0x104) | the open path calls vt+0x1118 (BuildRows) at 0x36764c, then loads **stage/Menu_<lang>.mbs/.ftx** into the list (0x481c80 at 0x367670) and sets the cursor motion vt+0x10c8(3). The backdrop player +0x38d0 also gets Menu_<lang> (0x576c70 at 0x367028) and motion vt+0x10c8(0) (0x3676d2) | asm |
| 0x3badd0 | DcSysObj_Shop::ctor | base ctor, vt 0xb24cb0, name, `+0x38c0 = 0xb` (shop kind), `+0x4e10 = -1` | asm |
| **0x3bae90** | DcSysObj_Shop::BuildRows (vt+0x1118) | title 0x3cd (0x481260 on +0x3bf8), 5x {0x56f340(0x5c0), 0x480e20, w = 200 (0x74b688), h = 50 (0x74b684), +0x320 = 0.75/0.75, 0x481f50 append}, 5x 0x4853c0(list, 0x3ce..0x3d2), **SetCount(5)** = 0x36aab0(+0x4810, 5) at **0x3bb09a**. Tutorial (story state 2): disables rows 0,1,2,4 and tops up gold to the repair cost | asm |
| **0x3bb2c0** | DcSysObj_Shop::MainMenu (vt+0x590) | on entry: cursor motion vt+0x10c8(3), list fade. Then `r = list->Update()` (vt+0x178 = 0x482a90) at 0x3bb3c7. **0x3bb3cd `add eax,2; cmp eax,6; ja 0x3bb449`**, table 0x74e3c4. Ends with the help line 0x3664d0(this, help_id[cursor], ...) | asm |
| 0x3bb490 | Shop::OnBuy (vt+0x708, state 0x8a) | opens **Ui_Shop** (window 0x13) via 0x4b0780(wm, player), `+0xf8 = hero`, `+0xa970 = kind` (0xb -> 0, 0xc -> 1). If no window: SetState(0xa4) | asm |
| 0x3bb600 | Shop::OnSell (vt+0x710, state 0x8b) | opens **Ui_ItemBox** (window 0x12) via 0x4b0730, `+0xd6c |= [0xc15b30]` (sell mode) | asm (call), inferred (mode) |
| 0x3bb750 | Shop::OnAppraise (vt+0x718, state 0x8c) | same window 0x12, `+0xd6c |= [0xc15b34]` (appraise mode) | asm (call), inferred (mode) |
| 0x3bb8a0 | Shop::OnRepair (vt+0x720, state 0x8d) | sub-state +0x104: 0 opens window 0x11 (0x4b06e0). Otherwise it sums the equipped items' repair cost (0x1cbc0 per item, hero+0x178, count hero+0x4ca) and moves the sub-state machine `+0xa8` to state 1 or 2. State 1 re-enables rows 0,1,2,4 | asm (flow), inferred (meaning) |
| 0x3cb9d0 | Tower::OnRow1 (Tower vt+0x710) | Lucain's override of row 1 | asm (slot) |
| 0x3bbc00 | Shop::FrameMotion(phase) (vt+0x10c8) | `phase <= 4 ? 0x166 + phase : -1` -> SHOP_0, SHOP_1, SHOP_2, SHOP_CURSOR, SHOP_CURSOR_1 | asm |
| 0x3cc030 | Tower::FrameMotion | table 0x74eab0 (TOWER_*) | asm |
| 0x3bbc20 | Shop::(vt+0x10d0) | tutorial hook: story state 2 -> vt+0x10d8(2) | asm |
| 0x2a22d0 | SysObj::OnStateEvent(id) | state id 0x83..0xdc -> vtable slot (0x8a -> +0x708 ... 0xa3 -> +0x7d0) | asm |
| 0x3664d0 | TownEvent::SetHelpLine(id, show) | help/message window (0x4b09e0 / 0x4b0990) text +0x3e0: **0x6b500(text, id) + 0x5910a0** at 0x366542..0x366557 (same pair as Customize) | asm |
| 0x4853c0 | List::AddLabelById(list, id, sheet) | looks the string up, then **vt+0x210 = 0x4851e0 AddLabel(list, const char*)** (std::string push into list+0xc70) | asm |
| 0x485560 / 0x485620 | List::SetRowDisabled(i, on) / IsRowDisabled(i) | bit0 of byte +0x28 of the 0x30-byte label entry (vector at list+0xc78) | asm |
| 0x36a780 / 0x36aab0 | List::SetCount (vt+0xe0) -> LabelVec::Resize | | asm |
| 0x481f50 | List::AppendItem | push into the item vector +0x68/+0x70 | asm |
| 0x4af4b0 | WindowMgr::Open(id) | id 1..0x43, table 0x7570c0, slot `wm+0x78+id*0x20` | asm |
| 0x52c900 | Ui_Shop::ctor (window 0x13, 0xa980 B, vt 0xbbaad0) | 0x52d780 sets title 0x3ce, 0x52dc60 Update: buy confirm via 0x4b0aa0 (window 0x2a) + 0x4ec630(dlg, 0x3d5, name, price) + 0x4ec620(dlg, item, 0) | asm |
| 0x4e4860 | Ui_ItemBox::ctor (window 0x12, 0xb630 B) | 0x4e54a0 picks the title 0x3cf / 0x3d0 | asm |
| 0x4c6db0 | window 0x11 ctor (0x16a40 B) | 0x4c82e0 uses title 0x3d1 "Repair"; also opened from 0x511340 | asm (ids), role inferred |
| 0x4eca50 | message window ctor (window 0x26; 0x27 too) | 0x650 B, type +0x640 (0x4ecb30), text +0x3e0; openers 0x4b0990 / 0x4b0930 | asm |

## 3. Rows
| row | label id (SystemMsg_US) | help id (table 0x74e440) | dispatch | opens |
|---|---|---|---|---|
| 0 | 0x3ce Buy items | 0x3d7 | 0x3bb417 SetState(0x8a) | Ui_Shop (0x13) |
| 1 | 0x3cf Sell items | 0x3d8 | 0x3bb421 0x8b | Ui_ItemBox (0x12), sell mode |
| 2 | 0x3d0 Appraise items | 0x3d9 | 0x3bb42b 0x8c | Ui_ItemBox (0x12), appraise mode |
| 3 | 0x3d1 Repair equipment | 0x3da | 0x3bb435 0x8d | window 0x11 + cost confirm |
| 4 | 0x3d2 Exit item shop | 0x2f7 | 0x3bb40d 0xa3 | leave |
| cancel (-2) | | | 0x3bb3e8: if row 4 is enabled, select row 4 (0x482080) and SetState(0xa3) | |
Title 0x3cd = `##(P_SHOP)` macro. SetState = vt+0xba8. The cursor is list+0x958 (= sysobj **+0x44f8**). Cursor wrap and
movement are the generic List::Update 0x482a90 over the count (edit_character_menu.md). Nothing shop-specific limits it.

## 4. Adding a row (code side)
Two layouts. **A (recommended): append as row 5, below Exit.** Every existing index stays valid. **B: insert before
Exit.** Better UX, but the literal 4 (= Exit) at 0x3bb3e8 / 0x3bb3f9, the tutorial disables in 0x3bae90 / 0x3bb8a0
(rows 0,1,2,4), table 0x74e3c4 and table 0x74e440 all have to move. B can also be done as a 4<->5 remap of the
Update result and the cursor in relays.

| step | PS4 site | what | technique |
|---|---|---|---|
| item + label | after 0x3bb091 (last 0x4853c0), before 0x3bb096 | `p = 0x56f340(0x5c0); 0x480e20(p, ctx=r13)`; `+0x350 = 200, +0x354 = 50, +0x320 = 0x3f4000003f400000`; `0x481f50(list, p)`; then **`vt+0x210(list, "Weapon look")`**, a plain UTF-8 string, so no msg id and no 0x591450 hook | relay (like kInjectSite) |
| count | **0x3bb09a** `mov esi, 5` | imm 5 -> 6 | 1 byte |
| dispatch | **0x3bb3cd** `add eax,2 ; cmp eax,6 ; ja` | today index 5 -> eax 7 -> `ja` -> no action. Relay: `eax == 5` -> run our handler, then fall into the 0x3bb446 path (`r15b = 0` = busy) | relay (like kRowInput) |
| help line | **0x3bb449..0x3bb462** (`cmp rax,4 ; ja` -> `esi = 0`) | row 5 would show **msg 0 "Connecting with %s."** Must patch: pass a private id (0x5915d0 private-id hook from edit_character_menu.md 5.1) or relay 0x366542 to 0x6b500(-1) + 0x58f0e0(text) | relay |
| re-entry | 0x3bae90 runs on every menu open (vt+0x1118 from 0x36764c) | items are appended each time (original behaviour, unverified whether the sysobj is rebuilt per stage entry). Keep our append in step with it | check at runtime |
| handler | free state ids: we do not need one | from the dispatch relay open our own flow (section 5) and return to state 0x590 / MainMenu when done; or patch an unused Shop vtable slot (vtables are relocated data, patchable at load) | design |

Difference from Customize: Customize reused an existing row and a value slot (no new item). Here a real list item is
added, so we also need the item allocation, the label push, the count, and the help-text guard. The dispatch relay is
the same idea as kRowInput. The text uses the list's own string API (vt+0x210), so it is simpler than kSetMsgId/kSetString.

## 5. Background art (answer to the frame question)
**File**: `stage/Menu_US.mbs` (+ `stage/Menu_US.ftx`, 7 BC7 textures) in DRACRO_US.CPK, one per language
(Menu_UK/FR/IT/DE/ES, path tables 0x8c01e0 / 0x8c0210). It is an FMBS sprite bank (mbs.md), not a layout file. Two
MBS players draw the menu:
- **Backdrop** (sysobj+0x38d0): motions **0x166 SHOP_0** (open, 18 frames), **0x167 SHOP_1** (idle), **0x168 SHOP_2**
  (close). Each has 6 tracks: track 0 = cell 70 (banner), tracks 1..5 = cell 123 (row plate) at x = -420,
  **y = -130, -80, -30, 20, 70** (scale 0.35 x 0.9). SHOP_0 slides the plates in (cell 124 -> 123).
- **Cursor** (list+0xe0): 0x169 SHOP_CURSOR (blinking cells 135/136), 0x16a SHOP_CURSOR_1 (static, while a
  sub-window is open). The list positions it per row from list pos (-520, -155) + row * 50 (inferred from the row
  height 50 and list pos). It has no fixed slot count.

**Built from pieces (asm-checked part tables, menu_parts/*.csv):**
| piece | where | geometry (MBS units, origin = screen centre, about 1280 x 740 visible) | texture |
|---|---|---|---|
| row plate (the per-row "border") | cell 123, 4 parts: plate + 3 thin gold lines | 1644 x 66 units, drawn at 0.35 x 0.9 = about 575 x 59, pitch 50 | tex2 (Menu_arranged025, 4096^2) uv 0.750..0.869 / 0.969..0.981 |
| banner body | cell 70: untextured dark quads x -502..-337, **y -310..95** + a cap strip y 95..190 | stretched quads, so the length is pure geometry | colour only |
| banner bottom cap | cell 70 parts 2562..2565 at **y 86..200** | | tex2 uv 0.965..0.986 |
| row bullets | cell 70 parts 2538..2542, one per row at y -128, -78, -28, 22, 72 | | tex2 |
| ropes / emblem / title bar / letterbox | cell 70 (ropes to y 128/138, emblem tex1 uv 0..0.24) | | tex0/1/3 |

The **same banner exists in other lengths**. Only the length (+50 per row), the bullet count and the emblem differ:
Tower 3 rows (cell 73, body to y -5; Mages' Guild M_GUILD_1 also 3 plates, cell 101 not dumped), Temple / Fighters' Guild 4 plates (cells 67 / 98, not dumped), Shop 5 rows (cell
70, body to 95), **Inn 6 rows (cell 76, body to 145, cap at y 136..250, 6 bullets; motion INN_1 has 6 plate
tracks, the 6th at y = 120)**. Cell 76 = cell 70 with every lower piece moved down 50 and one more bullet. Its emblem
parts (2784/2785) use the Inn emblem UVs (tex1 uv 0.4775..0.71). The shop's are 2536/2537 (uv 0..0.24).

With 6 rows on the unchanged shop banner, the 6th plate (y 90..150) covers the bottom cap (y 86..200). The banner
does not visibly run out, but the cap is hidden and there is no 6th bullet (in a test render that ignores vertex colours and blend).

### Options, cheapest first
| # | option | work | result |
|---|---|---|---|
| 0 | prototype: relay Shop::FrameMotion 0x3bbc00 to return INN motions 2/3/4 for phases 0..2 | one relay | correct 6-row geometry at once, but with the **Inn emblem**, and INN_1 has extra tracks (c93 empties, c64 track 15, unverified what c64 shows) |
| 1 | **MBS data edit via CPK mod** (recommended): append one cell = copy of cell 76's part run with 2784/2785 replaced by 2536/2537 records (part records only point at existing uv/pos/colour sets, so no new vertices). Append a 7th track to SHOP_0/1/2 by repointing each motion's first-track index to a new contiguous run of 7 tracks at the end of the track table (+ frames: copy the plate frames with y = 120). Point track 0 at the new cell. Patch all 6 Menu_<lang>.mbs files | sections after the grown ones move, so header offsets + counts are rewritten. dcp_sprite already writes MBS (`helmet-off`) | exact, art stays original, **no texture change**, no code beyond section 4 |
| 2 | edited art (own image) via CPK mod | the FTX must stay the same format (BC7, tiled GNF 4096^2 for tex2). A *bigger* texture changes every UV of every part on that atlas, so do not resize. Put new pixels into free space of an atlas, or add an FTX child (needs part byte +7 = new index, and the loader child count). Still needs option 1's track/cell edit for the 6th plate position | heavy; only worth it if the user wants a new look, not just one more row |
| 3 | draw the 6th plate ourselves in code | play SHOP_CURSOR-like extra MBS player or submit a draw cmd for cell 123 at y 120 each frame (needs hooks in the sysobj draw + open/close animation sync) | moderate code, fragile (animation timing, fade alpha 0x5775d0) |
| 4 | no new row: put "Weapon look" as a sub-option of an existing row (e.g. a choice list after "Repair equipment") | uses the existing choice lists +0x4848..+0x4860 (class 0x369180) or a message window. No art | lowest risk; worse discoverability |

## 6. Sub-windows reusable for transmog
| need | candidate | open / ids | notes |
|---|---|---|---|
| pick a weapon from the item box | **Ui_ItemBox**, window 0x12, ctor 0x4e4860, opener **0x4b0730(wm, player)**, getter 0x4b0770 (`wm+0x2b8`) | mode flags at `+0xd6c` ([0xc15b30] sell, [0xc15b34] appraise); `+0xf8 = hero` (via `[+0x1f*8]`) | a third mode (filter weapons, return the pick) needs hooks in 0x4e54a0 / 0x4e59d0 (not read) |
| pick equipped gear | window 0x11, ctor 0x4c6db0, opener 0x4b06e0, getter 0x4b0720 (`wm+0x298`) | used by Repair | role inferred |
| list of looks (catalogue) | **Ui_Shop**, window 0x13, ctor 0x52c900, opener 0x4b0780, getter 0x4b07c0 (`wm+0x2d8`) | item list + preview + gold counter (0x6b640 with 0x280 / 0x286 and save+0xaf238 = gold) | its item source (shop stock) would have to be replaced; not traced |
| confirm with item + price | dialog window 0x2a via **0x4b0aa0(wm, player)**, text **0x4ec630(dlg, msgid, ...)** printf-style (0x3d5 "Buy %s for ##(PAY_GOLD)?"), item **0x4ec620(dlg, item, 0)** | as in 0x52df68..0x52df9e | how the yes/no result is read: not traced |
| message / notice | window 0x26/0x27 (ctor 0x4eca50), openers 0x4b0990 / 0x4b0930(type) | 0x3d4 "You don't have enough money." | |
| gold | save+0xaf238 (u32, capped 99,999,999 in 0x3bae90) | | |

## 7. Network
Static scan over 0x3665d0..0x36b000, 0x3bae90..0x3bc000, 0x4c6db0..0x4c9500, 0x4e4860..0x4e7000, 0x52c900..0x52f000:
no call to 0x9d570 (command builder) or 0x43cac0 (GameServer request) (asm). This matches town_split.md: shop actions only
touch the local save. A transmog look that other players should see is a different matter. It would need its own sync
(like customize_online.md), because equipment appearance travels with the hero record (unverified).

## 8. Vita 1.09 equivalents (asm unless noted)
| item | PS4 | Vita 1.09 |
|---|---|---|
| DcSysObj_Shop ctor (string ref) | 0x3badd0 | fn 0x812b5eda (ref 0x812b5f2e, string 0x815be888) |
| DcSysObj_Tower | 0x3caef0 | fn 0x812c02a6 |
| DcSysObj_TownEvent | 0x3665d0 | fn 0x8128412e |
| BuildRows (labels 0x3ce..0x3d2) | 0x3bae90 | **0x812b59c4**: title movw 0x812b59f2, labels 0x812b5a6a..0x812b5aaa (`bl 0x8136a91e` = AddLabelById), count is an **inlined resize, `cmp.w lr,#5` at 0x812b5ac6** |
| MainMenu | 0x3bb2c0 | **0x812b5f56**: List::Update `bl 0x81368ade` at 0x812b602e, `adds r1,r0,#2 ; cmp r1,#6 ; bhi` at **0x812b6032**, `tbb` 0x812b603e, SetState = vt+0x5d0 (r1 = 0x8a..0x8d / 0xa3), cancel 0x812b608a (row 4), help `cmp r7,#4` + `tbb` at 0x812b60ba (ids 0x3d7..0x3da, 0x2f7), SetHelpLine `bl 0x812835f6` at 0x812b60e6 |
| FrameMotion 0x166 + phase | 0x3bbc00 | inlined `tbb` in fn 0x812b57dc (0x812b595a `movs.w r0,#0x166`) (inferred: same table) |
| Ui_Shop / Ui_ItemBox ctors | 0x52c900 / 0x4e4860 | fn 0x81351622 / fn 0x813234d4 |
The Vita build uses Menu_<lang>.mbs from its own data (same motion ids assumed, unverified). An MBS edit has to be
checked against the Vita file separately.

## 9. Open questions
1. Confirm in the T_Shop00 brb that it places DcSysObj_Shop (inferred only).
2. Runtime check: does 0x3bae90 run once per shop entry (items appended each open?), and is the cursor motion really
   placed by row index (the 6th-row cursor position)?
3. How Ui_ItemBox returns a pick and how the 0x2a dialog reports yes/no (not traced). Both are needed to build the
   transmog flow from game windows.
4. Contents of INN_1 track 15 (cell 64) and the c93 tracks, before using option 0 as a prototype.
5. Where the weapon look would be stored (save layout, online sync). This is a design decision, outside this map.
