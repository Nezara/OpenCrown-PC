# Customize Edit-character menu hook sites on the Vita 1.09 eboot

Target: `update109.elf` (Thumb-2, fixed at 0x81000000). All addresses were read with capstone. PS4 side: edit_character_menu.md,
port/src/hle/custom_colours.cpp ("hooks: menu"). Tags: (asm) = read in the disassembly, (inferred) = follows from
structure or matching use, (unverified) = a guess.

## 1. Summary
The CreateScreen object is the per-player creation object (0xea70 B, ctor 0x812a7e1a, vtable base 0x8174b890, vptr =
base+8 = 0x8174b898). Its EditList sits at **menu+0xc30** (PS4 +0xf60) and the working hero at **list+0x9f8**
(= menu+0x1628; PS4 list+0xc48). Vita pointers are 4 bytes, so most offsets shrink. Vtable slots are exactly half of
the PS4 slots (PS4 vt+0xb0 SE -> Vita +0x58, +0xe0 SetCount -> +0x70, +0x178 Update -> +0xbc, +0x188 Draw -> +0xc4) (asm).

The PS4 wrapper CreateScreen::Update 0x3ad160 does not exist as its own function on Vita. It is the `arg == 2` branch
(0x812affcc..) of the object's vt+0x28 method **0x812af648**. Everything else has a 1:1 counterpart. List::Update is a
**direct `bl`** on Vita, not a virtual call. Each hook is a 16-bit immediate or a 32-bit `bl`. All of them fit the
skip_offers / own_camera technique (rewrite the `bl` / `b.w` to a stub in the text zero tail).

Rating: **routine** for the hook sites (all are found and byte-checked, and every call site is a plain `bl` with AAPCS
registers). It becomes careful only if the class-dependent wrap needs a 14-byte relay (section 3.1).

## 2. Summary table PS4 -> Vita
| item | PS4 | Vita 1.09 | bytes at the Vita site | tag |
|---|---|---|---|---|
| state 4 wrap, decrement (`mov cl,4`) | 0x3ae7bf | **0x812aedea** `movs r4,#4` (16-bit) | 04 24 | asm |
| state 4 wrap, increment (`cmp eax,4; jg`) | 0x3ae7c7 | **0x812aedee** `cmp r4,#4` (16-bit), then `ble` 0x812aedf0 (00 dd), `movs r4,#0` 0x812aedf2 | 04 2c | asm |
| Color value text SetMsgId call | 0x3a15de..0x3a15f0 | **0x812a5d0a** `bl 0x8105d2ee` (32-bit), refresh `bl 0x813eb054` at 0x812a5d10 | b7 f5 f0 fa | asm |
| Text_SetMsgId | 0x6b500 | 0x8105d2ee (469 callers) | | asm |
| Text_SetFromSheet | 0x5915d0 | 0x813ea3d2 (id field text+0x13c, bounds `cmp r0,r4; bls` 0x813ea3f2) | | asm |
| Text_SetString(text, utf8) | 0x58f0e0 | 0x813e9c48 (177 callers) | | asm |
| text refresh | 0x5910a0 | 0x813eb054 (301 callers) | | asm |
| text font (row 0 value, id 3) | 0x6b9d0 | 0x8105d62e (call 0x812a5c16, `movs r1,#3`) | | inferred |
| EditList::RowInput call | 0x3aec6f | **0x812aeb40** `bl 0x812a67fe` | f7 f7 5d fe | asm |
| EditList::RowInput | 0x3a1c70 | 0x812a67fe (1 caller) | | asm |
| List::Update call (-2 = cancel) | 0x3aecb8 `call [rax+0x178]` | **0x812aebe0** `bl 0x81368ade` (direct; = vt+0xbc) | b9 f0 7d ff | asm |
| List::SetCount / GetCount | 0x3af380 / 0x3af370 (vt+0xe0 / +0xd8) | 0x814ca5fc / 0x814ca5f4 (vt+0x70 / +0x6c), count at list+0x7c8 | | asm |
| List::GetItem(i) | 0x481ae0 | 0x81367b1e (items list+0x54..+0x58, 4-byte ptrs) | | asm |
| row SE play (vt+0xb0) | 0x2a / 0x2b | vt+0x58 = 0x81367c24 -> 0x8105b44a(snd, id, 1); 0x2a / 0x2b | | asm |
| Hero_CommitFromMenu call | 0x3ad3df -> 0x3a1e80 | **0x812b00bc** `bl 0x812a61f2` | f6 f7 99 f8 | asm |
| EditList::SetHero, first frame (existing hero) | 0x3ad2ad | **0x812b005a** `bl 0x812a5504` (r1 = r5 = file hero) | f5 f7 53 fa | asm |
| EditList::SetHero, first frame (new hero) | 0x3ad374 | **0x812b0050** `bl 0x812a5504` (r1 = sp+0x50, fresh hero) | f5 f7 58 fa | asm |
| CreateScreen::States call | 0x3ad3c4 -> 0x3adbf0 | **0x812b00a2** `bl 0x812ae7f6` (r0 = menu, r1 = 1) | fe f7 a8 fb | asm |
| HeroPreview_RequestRes | 0x39f3a0 | 0x812a7856 (caller 0x812a7ab8 in Update 0x812a79a2) | | asm |
| PlayerBodyFtxName call in it | 0x39f511 -> 0x25370 | **0x812a792e** `bl 0x81026ed4` | 7f f5 d1 fa | asm |
| HeroPreview_Update reload rule | 0x39fa5e | 0x812a7c4e (`+0x2fc = +0x300`; hero+0x28 != it -> vt+0x44(1,0)) | | asm |
| preview pointer in menu | menu+0xf5d8 | menu+0xe7f4 | | asm |
| touch flags | list+0x4240.. | list+0x3790.. (11 B); press handler 0x812a6a68 | | asm |
| save file getter | 0x81810 | 0x81379df0 | | asm |
| hero by index / find by uid / new | 0x88cf0 / 0x89580 / 0x88d20 | 0x81380124 / 0x81381196 / 0x813807d6 | | asm |

## 3. Details per item

### 3.1 State 4 colour wrap (item 1)
States 0x812ae7f6: `bl 0x813e89b0` gets the state, `cmp r0,#9 ; bhi.w 0x812af488` (state >= 10 -> return -1, the same
"freeze" state 10 as on PS4), and `tbh` at 0x812ae8a6. The targets are: 0 0x812ae8be, 1 0x812ae9a4, 2 0x812aec08,
3 0x812aeec2, **4 0x812aedbe**, 5 0x812aee6c (voice, range 0..1), 6 0x812af100, 7 0x812af1a4, 8 0x812af222,
9 0x812af2ba (asm).
State 4: `r0 = [fp+0x2fc]` = menu+0x1640, so the colour is `ldrb r4,[r0,#0x10]` = menu+0x1650 = hero+0x28.
The direction is `[menu+0x43d4]` (lr): 0 -> `subs r4,#1`, 1 -> `adds r4,#1`. Then:
```
812aede6  cmp r4,#0 ; bge 812aedee
812aedea  movs r4,#4        (04 24)  <- cap on decrement
812aedec  b 812aedf4
812aedee  cmp r4,#4         (04 2c)  <- cap on increment
812aedf0  ble 812aedf4 ; movs r4,#0
812aedf4  ldr.w r2,[fp,#0x2fc] ; adds r0,r1,#0 ; ldr.w r5,[fp,#0x2f0] ; adds r1,r5,#0 ; strb r4,[r2,#0x10] ; bl 0x812a5504
```
Patching both immediates 04 -> 05 allows 0..5 for every class (asm). Registers at 0x812aede6..0x812aedf4: **live** r1
(= list, menu+0xc30, used at 0x812aedf8), r4 (value), r5-r8, sb (kind), sl, fp. **Free**: r0, r2, r3, ip, lr. A
class-dependent cap can replace the 14 bytes at 0x812aede6..0x812aedf3 with `b.w stub` + `nop`s. The only branch
targets inside are 0x812aedee and 0x812aedf4, both local. Class = `ldrb [[fp+0x2f0], #0x27]`; resume at 0x812aedf4.
After the store, state 4 calls SetHero(list, hero) at 0x812aee02. It re-binds the preview only if
`menu+0x3594 (hero+0x1f6c) != preview+0x304`, then SetState(kind, 1) via vt+0x4c and sets `menu+0x30 |= 0x8000` (asm).

### 3.2 Color value text (item 2)
EditList::SetHero 0x812a5504 has a row loop (`tbh` 0x812a5bee). Color row 1 = 0x812a5ca6: label `SetMsgId(row+0x2e0, 0x34a)`,
then `lr = (s8)hero+0x27`, `r4 = hero+0x28` (hero = `[fp+0x29c]`), `r5 = row+0x620`, `r7 = row+0x7c0`. The class goes
through `tbb` 0x812a5cdc (class > 5 -> 0x367). The bytes 03 06 0c 09 12 0f give class 0 0x367, 1 0x36c, 2 0x376,
3 0x371, 4 0x37b, 5 0x380, each `+ colour`, the **same ids as on the PS4**. Voice ids are the same as on the PS4 too
(0x385/0x387/0x38b/0x389/0x38d/0x38f) (asm). There is no range check on the colour.
```
812a5d08  adds r0,r5,#0        (28 1c)
812a5d0a  bl 0x8105d2ee        (b7 f5 f0 fa)   SetMsgId(row+0x620, id)    <- retarget to stub
812a5d0e  adds r0,r5,#0 ; bl 0x813eb054          refresh
812a5d14  arrows: std::string from literal 0x815be630 -> SetString(row+0x7c0) 0x813e9c48 ; refresh
```
Every class branch converges on 0x812a5d08, so the `bl` is reached only from the Color row. Stub: if `r4 == 5`, call
`0x8105d2ee(r0, -1)`, then `0x813e9c48(r0, "Customize")`, and return. Otherwise `b.w 0x8105d2ee`. At the call r0
(text), r1 (id), r2, r3, ip and lr are caller-saved. r4 = colour, r5 = text, r6 = row and r7 = arrow text are
callee-saved and must be preserved (asm). SetMsgId leaves r1 untouched and ends with `bl 0x813ea3d2`
(SetFromSheet: `text+0x13c = -1`, negative or out-of-range id -> no text) (asm), so id -1 behaves as on the PS4.
Row 0 value style (PS4 plain_row0_value): Vita 0x812a5c02.. sets `row+0x69c |= 4`, `+0x6b0/+0x6b4 = 1`,
`+0x6f0..+0x6fc` floats (text offsets +0x7c, +0x90/+0x94, +0xd0..+0xdc), then 0x8105d62e(text, 3) (asm). Which of these
corresponds to PS4 text+0xf4/+0xf8/+0x130..+0x13c and the font field (PS4 text+0x200) is (unverified).

### 3.3 RowInput (item 3)
State 1 (0x812ae9a4): first frame (0x813e8936) calls 0x81368264(list) and clears `menu+0xea65` and the 11 touch flags
at menu+0x43c0. Not a new hero (`menu+0xea66 == 0`) and pad action 2 -> SE 0x36, state 6. Then 0x812a6756(list) runs
and the preview floats are set. The pad helper is 0x8103e40a (PS4 0x44f20): `sb = act(0x27)`, `r6 = act(0x28)`,
`r3 = act(0)`.
```
812aeb3a  adds r0,r4,#0 ; mov r1,sb ; adds r2,r6,#0
812aeb40  bl 0x812a67fe     (f7 f7 5d fe)  RowInput(list, left, right, confirm)  <- retarget to stub
812aeb44  ldr.w r6,[fp,#0x304]   (kind reloaded)
812aeb48  cmp r0,#7 ; bhi 812aebdc ; tbb  (0 -> state 2, 1 -> 4, 2 -> 5, 3..6 -> 3, 7 -> skip-offer test / 8 / 9)
```
At the call: r4 = list, r5 = pad object, r7 = menu, r8 = menu+0xe000, fp = frame (kind at `[fp+0x304]` and
`[fp+0x2e0]`), sl = 1. The stub must preserve r4-r11 (AAPCS); sb is dead after the call.
RowInput 0x812a67fe: cursor `ldr r5,[r0,#0x7b8]` (**list+0x7b8**, PS4 +0x958), row `tbh` 0x812a6828, touch flags
`[list+0x3790+k]`, direction `[list+0x37a4]` (0 left, 1 right). It returns 0..7 or -1. It plays SE through
`[vt+0x58]` (0x2a for commands 1/2, 0x2b for 0 and 3..7) and calls 0x812a5000(list, old cursor) (UpdateHelp, PS4 0x3a1900).
Confirm on row 1 is ignored (row 1 tests only r2/r3 and flags +0x11/+0x12) (asm). The voice sample uses
list+0xa1f / +0xa21 (hero class / voice) and the handle at list+0x36b0.
Offsets: list in menu **+0xc30** (ctor 0x812a7e70 `add.w r8,sb,#0xc30`, EditList ctor 0x812a5252); working hero
**list+0x9f8** (memcpy 0x2a at SetHero entry, `addw r0,r6,#0x9f8` in the ctor); list context **list+0x20** (inferred:
`[[list+0x20]+0x90]` -> save getter in commit, as menu+0xea60 in the update).

### 3.4 List::Update, count, items, rows (item 4)
`812aebdc ldr.w r0,[fp,#0x2ec] ; bl 0x81368ade (b9 f0 7d ff) ; mvns r1,#1 ; cmp ; bgt exit ; ... == -2 -> SetState(kind,7)`
(asm). 0x81368ade is the base List::Update (53 direct callers; also EditList vt+0xbc). Stub: call it, map -2 to "leave
page" and return -1. r0 is the only argument; r4-r11 must be preserved (the caller uses r6, r7, fp after it).
EditList vtable (vptr 0x8174b488): +0x14 HitTest 0x812a699c (11 rects at list+0x36b4, stride 0x14), +0x20 OnPointerPress
0x812a6a68, +0x58 SE 0x81367c24, +0x6c GetCount, +0x70 SetCount, +0xbc List::Update, +0xc4 EditList::Draw 0x812a6724
(asm). Rows: 8 x ctor 0x812a4934 (0x960 B, PS4 0xc70), appended with 0x81367f26 (asm). Row text offsets: **label +0x2e0,
message +0x480 (setter 0x813ea2a4), value +0x620, arrows +0x7c0** (PS4 +0x370/+0x5b0/+0x7f0/+0xa30). Row width +0x2c8,
height +0x2cc = 0x3c (asm). SetHero ends with `vt+0x70(list, 8)` and 0x812a53e8(list) (hit-rect layout, PS4 0x3a1a70).
Whether the base list hides items >= count is (unverified), as on the PS4.

### 3.5 Commit, open, States (item 5)
In vt+0x28 = 0x812af648, the `arg == 2` branch 0x812affcc runs. First frame (0x813e8896): hero = 0x81380124(file+0xa480,
[menu+0x88]). If `0x8137b1aa(hero)` is nonzero (existing) -> **0x812b005a** SetHero(menu+0xc30, hero). Otherwise a
fresh hero at sp+0x50 (0x8137b716 ctor, 0x8137fd9c init) -> **0x812b0050** SetHero(menu+0xc30, sp+0x50). After that
the touch flags are cleared and the item box (0x1482 x 8 = 0xa410 B) is backed up to menu+0x43e0 (asm).
`812b009e movs r1,#1 ; mov r0,sl ; bl 0x812ae7f6` (**0x812b00a2**). Result 1 -> **0x812b00bc** `bl 0x812a61f2`
(r0 = menu+0xc30, r1 = [menu+0x88] slot), then vt+0x48(3). Result 0 -> item box restored, vt+0x48(3 or 1). Other ->
nothing (asm). A stub on the States call can read r0 (menu), compare the result and must preserve sl (menu) and sb.
Commit 0x812a61f2: hero = list+0x9f8; file = 0x81379df0([[list+0x20]+0x90]); idx = 0x81381196(file+0xa480, hero)
(find by uid); -1 -> 0x813807d6(heroes, ctx, ?, slot, ...) new hero; else copies into 0x81380124(heroes, idx) (asm, copy
layout not re-read).

### 3.6 HeroPreview (item 6)
Ctor 0x812a7432 (0x310 B, PS4 0x3d0; called from the menu ctor 0x812a80b4), vtable near 0x8174b810 (exact vptr
unverified). The menu keeps it at **menu+0xe7f4** (read in states 0/1/4). RequestRes **0x812a7856**:
`r1 = [this+0x78]` (hero ptr, PS4 +0xa8) ... `812a792e bl 0x81026ed4 (7f f5 d1 fa)` with r0 = (s8)hero+0x27,
r1 = hero+0x28 -> path in r8 -> 0x813d7398 request -> `+0x2e0` (PS4 +0x3a0), then `+0x300 = hero+0x28` (PS4 +0x3c4).
Registers at 0x812a792e: r4-r7 hold the other resource paths, sb = this. Only r0-r3 / ip / lr are free.
Update 0x812a79a2 at 0x812a7c4e: `+0x2fc = +0x300` (PS4 +0x3c0), compare with hero+0x28, unequal -> vt+0x44(this, 1, 0)
(re-request) (asm). Writing `preview+0x300 = -1` forces a reload, as on the PS4. Bind key **+0x304** (PS4 +0x3c8,
compared with hero+0x1f6c), flag byte **+0x308** (PS4 +0x3cc) (asm, state 4). 0x812a76f6 is a small function
(no `bl` callers) that returns body-name(class, colour) for `[this+0x78]`.

### 3.7 Touch (item 7)
11 flag bytes at **list+0x3790..+0x379a**, cleared in the EditList ctor (0x812a5372), the state 1 first frame and the
update first frame (menu+0x43c0). OnPointerPress 0x812a6a68 (vt+0x20): if the pointer's owner matches `list+0x44`, it sets
`byte [list + [list+0x18] + 0x3790] = 1`, so the current hit index is at list+0x18. HitTest 0x812a699c (vt+0x14) picks
the rect at list+0x36b4 + 0x14*k (asm). Flags as read by RowInput: +0 name, **+1 / +2 Color left / right**, +3 / +4 voice,
+5..+9 rows 3..7 confirm (asm). Same index meaning as on the PS4. On the page, a touch on a row's arrows sets the
same flags, and RowInput consumes them only in the game's own path. A stub that bypasses RowInput must read and clear
them itself (inferred from the PS4 behaviour; the game clears them only on state entry).

### 3.8 Save file and hero record (item 8)
Save getter **0x81379df0(sys)**: `idx = (s8)[sys+0x20eb15]`, returns `[0x8183c2d8 + idx*4]` (asm). sys = `[ctx+0x90]`
with ctx = `[menu+0xea60]` = `[list+0x20]` (PS4 `[ctx+0xe8]`, ctx = menu+0xf8d0). In 0x812af648 file+**0xa480**
(heroes) and file+**0xaf1e4** (player uid) are formed explicitly (`movw 0xf1e4 / movt 0xa`) (asm). The hero getter
0x81380124 uses stride **0x21d0** and index < **0x4a** (74) (asm). Hero record: class **+0x27** (sxtb), colour **+0x28**,
voice +0x29 (SetHero, RowInput, preview); uid **+0x1f6c** (0x81381196 `movw r2,#0x1f6c`; menu+0x3594 = hero+0x1f6c in
state 4) (asm). Note: find-by-uid 0x81381196 scans only the **first 16** heroes (`cmp r1,#0x10`) (asm). The PS4
counterpart 0x89580 was not re-checked for this.

## 4. Menu object offsets (Vita, menu-relative)
| off | meaning | PS4 |
|---|---|---|
| +0x30 | task flags (|= 0x8000 after states 4/5) | +0x51 bit 7 (inferred) |
| +0x80 / +0x84 / +0x88 | player index (unverified) / sub-mode (6 at ctor) / hero slot | |
| +0xc30 | EditList | +0xf60 |
| +0x1628 | working hero (= list+0x9f8); colour +0x1650, voice +0x1651 | +0x1ba8 |
| +0x3594 | hero+0x1f6c (preview bind key compare) | +0x3b14 |
| +0x43c0 / +0x43d4 | touch flags / direction (= list+0x3790 / +0x37a4) | +0x51a0 / +0x51b4 |
| +0x43e0 | item box backup (0xa410) | +0x51c0 |
| +0xe7f4 | HeroPreview* | +0xf5d8 |
| +0xea60 | app context | +0xf8d0 |
| +0xea65 / +0xea66 | cleared on state 1 entry (discard flag?, unverified) / new hero | +0xf8d9 / +0xf8da |

## 5. Dependencies, open questions
- Engine calls used by a Vita port of the page: GetItem 0x81367b1e, SetCount via vt+0x70, SetMsgId 0x8105d2ee, SetString
  0x813e9c48, refresh 0x813eb054, message setter 0x813ea2a4 (row+0x480), SE vt+0x58, SetHero 0x812a5504 (also the
  "refresh rows" call in leave_page), save getter 0x81379df0.
- Open 1: the Vita text-object fields for the row 0 value style and font (3.2). PS4 offsets do not transfer.
- Open 2: whether list items >= count are hidden by the base draw (as on PS4, untested).
- Open 3: find-by-uid scanning only 16 heroes. Harmless for the menu, but the PC commit() logic that reads
  `heroes[slot]` for new heroes works the same on Vita (slot < 0x4a).
- Not found / not needed: no separate Update wrapper (merged into 0x812af648, section 3.5); List::Update is not virtual
  at the call site. Nothing in the list was missed.
