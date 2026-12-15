# Edit character menu (creation / edit screen) and its Color row

Addresses are eboot-relative. "(unverified)" = inferred, not read in asm.
Companions: colour_variants.md (colour -> FTX path, preview 0x39f3a0 / 0x39f620), story_progress.md 2.3 / 9.2
(CreateScreen states, SystemMsg sheet), port/src/hle/skip_offers.cpp
(existing relays in the same function).

## 1. Summary
The "Edit character" screen and the "Create character" screen are **one object**, the CreateScreen task
(ctor 0x3ac9b0, vtable 0xb18d98, update 0x3ad160 -> 0x3adbf0). The title (SystemMsg 0x347 "Edit character" /
0x348 "Create character") and the last row (0x353 "End edit" / 0x354 "Create") are picked in 0x3a0bd0 by whether the
working hero's uid already exists in the file (0x89580 != -1). The inn entry path into this object goes through
HeroMenu 0x3a69e0 / 0x3a6560 (creation object per player). The inn side itself was not traced (unverified).

The visible menu is an **EditList** at `menu+0xf60`, a subclass (vtable 0xb171a8, ctor 0x3a07e0) of a generic list
widget (base ctor 0x481660, vtable 0xbabad0, 31 subclasses). Its 8 rows are generic list items (base 0x4809d0, 18 users;
row vtable 0xb16eb8). Each row has a label text, a value text and an arrow-glyph text. The frame comes from
`stage/Menu_<lang>.mbs` motion 0x22. The preview on the right is a separate task, HeroPreview (0x3d0 bytes,
vtable 0xb16dc0), at `menu+0xf5d8`. It reads the working hero through its `+0xa8` pointer and reloads by itself when
hero+0x28 changes.

Colour change flow: in state 1, 0x3a1c70 maps input to a row command. On the Color row, left/right returns 1 and stores
the direction. The state machine moves to state 4, which wraps `hero+0x28` in **0..4 (two immediate 4s at 0x3ae7c0 and
0x3ae7c9)**, re-texts the rows (0x3a0bd0) and goes back to state 1. The preview notices the new value and reloads.
Confirm on the Color row is ignored today (returns -1), so it is free for a "Customize" trigger.

Rating: **careful**. All patch points are small, asm-verified and local to this screen. The work is in the custom
sub-screen: reusing the game's own list needs about four relays and some row-text juggling, and the live preview has a
texture-cache problem (section 5.4).

## 2. Function table
| addr | proposed name | role | conf |
|---|---|---|---|
| 0x3a6560 | HeroMenu_GetCreateObj | allocates / returns the per-player CreateScreen (calls 0x3ac9b0) | high (caller) |
| 0x3ac9b0 | CreateScreen::ctor | vt 0xb18d98 (lea 0xb18d88 + 0x10). Builds +0xd0 (0x3a0100), EditList +0xf60 (0x3a07e0), +0x51c0 item-box backup, sub-object +0xf5d0 (vt 0xb1b260), MBS player +0xf600 (Menu_<lang> via 0x25860/0x258a0 -> 0x5770f0), preview task (0x56f0c0(0x3d0) + 0x58d610, vt 0xb16dc0) -> +0xf5d8. Sets EditList frame motion 0x22 (0x481ea0), builds rows (0x3a0a30) | asm |
| 0x3ad160 | CreateScreen::Update (vt+0x60) | wrapper: new hero via 0x89c20 / existing copied in, 0x3a0bd0, calls 0x3adbf0; result 1 -> **0x3a1e80 commit**, 0 -> item box restored | asm |
| 0x3adbf0 | CreateScreen::States | state byte (0x58dca0) through jump table 0x74dca8: 0 fade-in 0x3adcaa, 1 main 0x3ade0f (input at 0x3aec33..), 2 name 0x3ade65, 3 message editor 0x3adfd6, **4 colour 0x3ae077**, 5 voice 0x3ae0a8, 6 test play 0x3ae0d6, 7 discard? 0x3ae1ac, 8 fade-out 0x3ae259, 9 skip offer 0x3ae348. State >= 10 -> `ja 0x3ade03` = return -1, nothing done | asm |
| 0x3a07e0 | EditList::ctor | base 0x481660, vt 0xb171a8, blank hero at +0xc48 (0x82990), help bar +0x2e20 (0x496f60), 11 hit rects +0x4164, touch flags +0x4240..+0x424a = 0 | asm |
| 0x3a0a30 | EditList::BuildRows | 8 x (0x56f340(0xc70), 0x4809d0, vt 0xb16eb8, texts at +0x370 / +0x5b0 / +0x7f0 / +0xa30, 0x481f50 append); title window +0x58 (0x480e20, 0x5c0 B) | asm |
| 0x3a0bd0 | EditList::SetHero / Refresh(list, hero) | copies the hero into list+0xc48 (= menu+0x1ba8, field-wise like 0x3a1e80), title 0x347/0x348 (0x481260), help 0x3af/0x355, then per row (jump table 0x74d8c0) sets label and value text; ends with vt+0xe0(list, 8) (row count) and 0x3a1a70 (hit rects) | asm |
| 0x3a1900 | EditList::UpdateHelp(row) | row == 2 (Voice) -> help text 0x1b7 at +0x3120, else cleared (0x58fa30) | asm |
| 0x3a1a70 | EditList::LayoutHitRects | 11 rects (stride 0x14) from list pos +0x30/+0x34, width +0xa0, height +0xa4 | asm |
| **0x3a1c70** | **EditList::RowInput(list, left, right, confirm)** | cursor `+0x958`, row jump table 0x74d93c. Returns a row command 0..7 or -1. Plays SE 0x2a / 0x2b (vt+0xb0) and calls 0x3a1900 | asm |
| 0x3a1c10 | EditList::Draw (vt+0x188) | base list draw 0x483cb0 + help bar 0x4974c0(+0x2e20) | asm |
| 0x3a2110 / 0x3a2200 | EditList::HitTest / OnPointerPress | 11 rects; press sets `+0x4240 + hit` = 1 if the pointer belongs to this player | asm |
| 0x3af370 / 0x3af380 | List::GetCount / SetCount (vt+0xd8 / +0xe0) | `+0x968` | asm |
| 0x482a90 | List::Update (vt+0x178) | generic cursor move / pointer / cancel; returns -2 on cancel (written at 0x483029) | asm (cancel), med (rest) |
| 0x483cb0 | List::Draw (base) | draws frame and items through virtuals (no direct callees) | med |
| 0x481660 | List::ctor (base) | vt 0xbabad0; 3 MBS players +0xe0 / +0x3b0 / +0x680, cursor block +0x950.., count +0x968, sub-window +0x970 | asm (layout), roles of +0x3b0/+0x680 unverified |
| 0x481c80 / 0x481ea0 | List::LoadMbs(mbs, ftx) / List::SetFrameMotion(id) | `0x5770f0(list+0xe0, ...)` / `0x578f40(list+0xe0, id)` | asm |
| 0x481ae0 | List::GetItem(i) | `items[+0x68..+0x70][i]` or 0 | asm |
| 0x4809d0 | ListItem::ctor (base) | generic row (own MBS player, 0x52910), used by 18 menus | asm (callers) |
| 0x39fbb0 / 0x39fdb0 | EditRow::Draw / Update (row vt+0xb0 / +0xb8) | draws +0x370 / +0x5b0 / +0x7f0 / +0xa30 (0x6bb00 / 0x6e2e0) | asm |
| 0x3a1e80 | Hero_CommitFromMenu(list, slot) | working hero -> file hero (0x88cf0): copies +0x00..+0x29 (so **+0x28 colour and +0x29 voice**), +0x2c..+0x135, memcpy +0x138 (0x2074 B), +0x21ac..+0x21cf; new uid -> 0x88d20 | asm |
| 0x6b500 | Text_SetMsgId(text, id) | links the text object into the global text manager ([0xc1acd0]+0x158..0x170) and tail-calls 0x5915d0 | asm |
| 0x5915d0 | Text_SetFromSheet(text, id) | `+0x1b4 = -1`; id >= 0 and < sheet count `[[text+0x38]+0xf8]+0x14` -> `0x58f0e0(text, tbl[id])`, `+0x1b4 = id`. **Not** the 0x591450 resolver that skip_offers hooks | asm |
| 0x58f0e0 | Text_SetString(text, utf8) | sets literal text (also used with std::string data at 0x3a100c) | asm (use) |
| 0x39f3a0 / 0x39f620 | HeroPreview_RequestRes / Update | see colour_variants.md. Reload rule at 0x39fa5e: `+0x3c0 = +0x3c4; if hero+0x28 != that -> state 1 (re-request)`. `+0x3c4` = colour at request time (0x39f5ba) | asm |

## 3. Data structures

### 3.1 CreateScreen (menu) object, offsets used here
| off | meaning |
|---|---|
| +0xb8 | player index (r15 / esi passed to SetState vt+0xb0 = 0x58dcb0) |
| +0xf60 | EditList (3.2); so menu+X = list+(X-0xf60) |
| +0x18b8 | = list+0x958, cursor row 0..7 |
| +0x1ba8 | = list+0xc48, **working hero** (0x21d0, save layout); colour byte **+0x1bd0**, voice **+0x1bd1** |
| +0x3b14 | = working hero +0x1f6c, compared with preview+0x3c8 to re-bind the preview (meaning not read) |
| +0x51b4 | = list+0x4254, direction of the last left/right: 0 = left (decrement), 1 = right (increment) |
| +0x51c0 | item box backup (0xa410) |
| +0xf5d8 | HeroPreview* (`+0xa8` hero ptr, `+0x3c0/+0x3c4` colour caches, `+0x3c8` bind key, `+0x3cc` byte) |
| +0xf8d0 | app/context (`+0x90`, `+0xa8` window mgr, `+0x130` pad, `+0xf0` system) |
| +0xf8d9 / +0xf8da | discard flag / new-hero flag (story_progress.md) |

### 3.2 EditList (list-relative)
| off | meaning |
|---|---|
| +0x00 | vt 0xb171a8 |
| +0x28 | context (same as menu+0xf8d0) |
| +0x58 | title window (text 0x347 / 0x348) |
| +0x68 / +0x70 | item vector begin / end (8 rows) |
| +0xa0 / +0xa4 | row width / height (floats, also used for hit rects) |
| +0xe0 | frame MBS player (Menu_<lang>.mbs, motion 0x22) |
| +0x958 | cursor row |
| +0x966 | flags (bit 3 set in ctor, bit 7 checked by 0x481ea0) |
| +0x968 | row count (8) |
| +0xc48 | hero copy (= menu working hero) |
| +0x2e20 / +0x2ee0 / +0x3120 | help bar / help text (0x3af or 0x355) / row help (0x1b7 on the Voice row) |
| +0x4160 | voice sample handle (0x69040) |
| +0x4164 + 0x14*k | 11 hit rects |
| +0x4240 + k | touch-hit flags: 0 name, **1 / 2 colour left / right**, 3 / 4 voice left / right, 5..9 rows 3..7 (as read by 0x3a1c70) |
| +0x4254 | direction (see 3.1) |

### 3.3 Row item (0xc70, vt 0xb16eb8)
`+0x350` width (= list+0xa0), `+0x354` height 0x3c, `+0x370` label text, `+0x5b0` message text (rows 3..6, another
text type 0x6e220), `+0x7f0` value text, `+0xa30` arrow glyph text (an `@#(33)`-style icon macro, only when
0x6770(6) is true), `+0x8d0` flags. Text objects: set with 0x6b500(id) or 0x58f0e0(utf8). The value text is
refreshed by 0x5910a0.

### 3.4 Rows (jump table 0x74d8c0 in 0x3a0bd0 / 0x74d93c in 0x3a1c70 / 0x74dd00 in the state-1 dispatch)
| row | label id | value | input -> command -> state |
|---|---|---|---|
| 0 | 0x349 Edit name | name string | confirm -> 0 -> state 2 |
| 1 | **0x34a Color** | `base[class] + hero+0x28` | **left/right -> 1 -> state 4; confirm ignored** |
| 2 | 0x34b Voice | `base2[class] + hero+0x29` | left/right -> 2 -> state 5; confirm plays the sample (0x69040), stays -1 |
| 3..6 | 0x34f, then 0x34e / 0x34d / 0x34c (order inferred) | message | confirm -> 3..6 -> state 3 |
| 7 | 0x353 End edit / 0x354 Create | - | confirm -> 7 -> state 8 (or 9 = skip offer) |

**Colour name ids** (SystemMsg_<lang>.fms, the sheet in story_progress.md 9.2; 5 consecutive ids per class), jump
table 0x74d8f8 at 0x3a10c8: class 0 -> 0x367, 1 -> 0x36c, 2 -> 0x376, 3 -> 0x371, 4 -> 0x37b, 5 -> 0x380; id =
base + colour; class > 5 -> 0x367 + colour. **No range check on the colour**: value 5 shows the *next* block's first
string (for class 5 it shows the first voice name, 0x385). Voice names: table 0x74d8e0, 0x385 / 0x387 / 0x38b / 0x389 /
0x38d / 0x38f + voice. The value text is set at **0x3a15de..0x3a15f0** (`lea rbx,[r15+0x7f0]` / `call 0x6b500` /
`call 0x5910a0`). This block is reached only from the Color row: jumps at 0x3a10c2, 0x3a10e9, 0x3a15be..0x3a15d8. The
hero pointer is in `[rbp-0x368]`, the row object in r15.

## 4. Change and commit, asm
- **State 4** (0x3ae077): `eax = hero+0x28`; dir = +0x51b4. Dir 0: `eax == 0 ? 4 : eax-1`
  (0x3ae7bf `mov cl, 4` = **b1 04**). Dir 1: `eax+1` (0x3ae093). Both then do `cmp eax, 4 ; jg -> 0`
  (0x3ae7c7 = **83 f8 04 7f 04**). Then it stores `[menu+0x1bd0]`, calls 0x3a0bd0(list, hero) to re-text the rows,
  re-binds the preview only if `menu+0x3b14 != preview+0x3c8` (resets +0x3c0/+0x3c4 to -1 and +0x3cc to 0, calls vt
  +0xa8(1) and +0xa0(1, 0)), SetState(1), and sets `menu+0x51 |= 0x80`. Voice (state 5, 0x3ae0a8) works the same with
  range 0..1.
- **Preview**: the same hero is still bound, so nothing is re-bound. HeroPreview_Update sees `hero+0x28 != +0x3c0`
  (0x39fa6e) and goes to its state 1, which runs 0x39f3a0 again: PlayerBodyFtxName(class, colour) -> 0x57cbb0
  request -> `+0x3a0`, then `+0x3c4 = colour`. Value 5 loads `PLAYER/<CLASS>00.FTX`, the colour-0 file
  (0x25370 fallback).
- **End edit**: row 7 -> 0x3aed03 -> state 8 (or 9). State 8 returns `[+0xf8d9] ^ 1`. In 0x3ad160 a result of 1 ->
  0x3a1e80(list, slot), which writes the working hero (+0x28 included, raw byte) into the in-memory save hero; 0 ->
  discard. The **disk save** happens later, outside this screen (not traced, unverified). Note: 0x3a1e80 does not copy
  hero bytes **+0x2a..+0x2b** and **+0x136..+0x137**. Edits there are dropped and the file keeps its values.

## 5. Patch points for "Customize" (value 5)

### 5.1 (a) Allow 5 and show our text
- Range: **0x3ae7c0** imm `04 -> 05` (wrap on decrement) and **0x3ae7c9** imm `04 -> 05` (wrap on increment). That is
  two data bytes and no relay. Nothing else in this screen limits the value (the text and the preview have no checks).
- Text: relay on the 7-byte `lea rbx,[r15+0x7f0]` at **0x3a15de** (instruction boundary, followed by
  `mov rdi,rbx ; call 0x6b500` at 0x3a15e5). Relay: redo the lea. If `byte [[rbp-0x368]+0x28] == 5`, call
  `0x6b500(rbx, -1)` (links the text and clears the id, since a negative id sets no text), then
  `0x58f0e0(rbx, "Customize")`, then jump to 0x3a15ed (`mov rdi,rbx ; call 0x5910a0`). Otherwise jump back to 0x3a15e5.
  A generic alternative: a private-id hook at the **0x5915d0** bounds check (0x5915fc `cmp [rax+0x14], r14d ; jbe`)
  that serves ids >= 0x7f00 from our table. Then the relay only sets `esi` to such an id. That would serve all 132 users
  of 0x6b500. The existing skip_offers hook on 0x591450 does **not** cover this path.
- Optional help line: 0x3a1900 shows 0x1b7 only for row 2. A relay there could show a "Confirm: customize" line for
  row 1 / value 5 (same text technique on +0x3120).

### 5.2 (b) Detect confirm on Color with value 5
- Today row 1 ignores confirm: 0x3a1cde handles only left/right and the touch flags 0x4241/0x4242. Returned codes > 7 are
  dropped twice (0x3a1e38 `cmp ebx,7 ; ja` returns -1; 0x3aec84 `cmp eax,7 ; ja`). So a new command code would need
  two more patches.
- Cheapest: retarget the **`call 0x3a1c70` at 0x3aec6f** (e8 rel32) to a DCP_SYSV stub (own_camera.cpp style). The
  arguments are rdi = list, sil = left, dl = right, cl = confirm (0x44f20 actions 0x27 / 0x28 / 0, left/right inferred
  from the direction values). The stub calls the original, then: if `cl && [list+0x958] == 1 && byte [list+0xc48+0x28]
  == 5`, it opens our sub-screen and returns -1. At that point r13 = menu, and the player index is in `[rbp-0x2c4]`,
  the caller's frame (also in r15d at 0x3aec7b).
- To freeze the game menu while our screen is open: SetState(menu, player, **10**) (vt+0xb0 = 0x58dcb0, as
  skip_offers' relay B does with 9). States >= 10 hit `ja 0x3ade03` in 0x3adbf0 and return -1 every frame, with no
  input and no state work. The list and the preview are separate tasks and keep drawing (unverified, but they are
  drawn and updated outside 0x3adbf0). Leave with SetState(..., 1). Re-entering state 1 only runs its first-frame reset
  (0x3ade0f: 0x483300 is an empty function, it clears +0xf8d9 / +0x51a0..+0x51aa), which is what every sub-state does
  anyway.

### 5.3 (c) Drawing: reuse versus overlay
- The look is the generic list widget: frame = `Menu_<lang>.mbs` motion 0x22 on list+0xe0; rows = generic list items
  with their own MBS player (highlight per row through the base, roles of +0x3b0 / +0x680 unverified); texts = engine
  text objects. All of it is drawn by 0x3a1c10 -> 0x483cb0 and the row draw 0x39fbb0.
- **Reuse the same EditList in a "custom mode"** (recommended, exact look, live preview stays on the right):
  1. On entry, keep the game in state 10 (5.2) and save the 8 rows' texts (or just rebuild with 0x3a0bd0 on exit).
  2. Re-text the rows yourself: `row = 0x481ae0(list, i)`, then `0x6b500(row+0x370, -1)` + `0x58f0e0(row+0x370, "Head")`,
     value on `+0x7f0` (a colour name: `0x6b500(row+0x7f0, base[class] + n)` uses the game's own localised name),
     arrows on `+0xa30`, and `0x5910a0(text)` to refresh. **8 rows exist and the count stays 8.** The Fighter element
     list in element_swap.cpp has 7 elements (head, torso, shoulders, arms, legs, sword, shield) + "Back" = exactly 8,
     so no row-count change is needed. Fewer rows: List::SetCount 0x3af380 (whether the base then hides items >= count
     is unverified).
  3. Input: in custom mode the 0x3aec6f stub does not call 0x3a1c70. It handles left/right/confirm itself (cursor from
     `+0x958`, which the generic List::Update keeps moving) and returns -1. Because the game is in state 10, 0x3aec6f is
     not even reached. So either run our input from the port each frame, reading the pad the way 0x44f20(pad, 0x27 /
     0x28 / 0) does, or use a custom state handled by a relay on the 0x3adc88 `ja` instead of state 10. Cursor up/down
     and cancel live in List::Update (vt+0x178, called at **0x3aecb8**, -2 = cancel -> state 7). In state 10 this call
     is skipped, so cursor movement must also be ours. The other choice is to stay in state 1 and add a second relay on
     0x3aecb8 that maps -2 to "leave custom mode".
  The relays needed: range bytes, value text at 0x3a15de, the 0x3aec6f stub, and either state 10 + own input or a
  0x3aecb8 relay. All are in this one screen, the same technique as skip_offers.cpp (byte-checked sites, near relay page)
  and own_camera.cpp (rel32 call -> DCP_SYSV C++).
- **Port-side overlay** (ImGui, like dcp_run chat_box.cpp / ime_box.cpp): simpler input and no game-state juggling, but
  it would only imitate the frame and highlight (the art is in Menu_<lang>.ftx; ImGui would need that texture or a
  look-alike). The text renderer and font differ from the game's. It is realistic as a first prototype. The reuse path
  is the one that "looks the same" and is not much bigger, because the text-object calls are just 0x6b500 / 0x58f0e0 /
  0x5910a0.

### 5.4 Live preview
- The preview reloads only when `hero+0x28` differs from its cache. To force a reload for an element change at the
  same value 5, write `preview+0x3c4 = -1` (preview = `[menu+0xf5d8]`). The next 0x39fa5e copies it to +0x3c0, finds a
  mismatch and re-requests.
- Problem: value 5 requests `PLAYER/<CLASS>00.FTX`, the same path as colour 0. If the resource manager (0x57cbb0)
  returns the already-resident resource, no new texture upload happens and element_swap (which works at upload) never
  runs again (cache behaviour unverified). Also, any colour-0 character on screen (an ally, an online peer) shares that
  texture. Better options:
  1. Update the already-uploaded GPU texture in place from the port renderer when the plan changes (no game reload at all).
  2. Give 5 its own path: patch the fallback in 0x25370 (`dec esi ; cmp esi,4 ; jae base`, colour_variants.md) to
     serve e.g. `PLAYER/<CLASS>05.FTX` through the port's file layer as a copy of 00 that element_swap then recolours.
     The per-class 4-entry tables would need a 5th entry or a relay.

## 6. Is colour 5 safe in the save (who reads hero+0x28 / player-info +0xcc)
Operand scan over the full disassembly: functions reading byte +0x27 and +0x28 (hero) or +0xcb and +0xcc (player info
= hero copy at info+0xa4). No `cmp byte [r+0x28|0xcc], 4/5` exists anywhere (no validation or clamp found).
| reader | what it does with the value | 5 |
|---|---|---|
| 0x25370 PlayerBodyFtxName (via 0x39f3a0, 0x108970 Player vt+0xac8, **0x2dfc60** another tail-caller) | colour 1..4 table, else 00 | safe: colour-0 look |
| 0x3a0bd0 value text | `base[class] + colour` | wrong name (neighbour block); vanilla game shows it too |
| 0x39f620 preview cache | compare only | safe |
| 0xa9a70 / 0xaecf0 | stream serializers (writer vt+0x18, byte copy); callers 0x34b20, 0x4409b0, 0x441300 / 0xcbcc0 | raw copy |
| 0xc45e0 / 0xc5890 | byte-buffer writers of +0x27 / +0x28 / +0x29 (chain 0xc6300 -> 0xc3330) | raw copy |
| 0xb0470 (from 0xcbf40, player-info net reader) | reads the hero header into info+0xa4 raw; 0xcbf40 then **restores the old +0xcc** when owner vt+0xdd8 is true (0xcc078..0xcc098), so some actors keep their local colour (meaning of 0xdd8 not read) | raw, safe |
| 0x104360, 0x344290 | copy info +0xcb / +0xcc from one player info to another (clone / copy actors) | raw |
| 0x1ae530 (vtable method) | passes (class, colour) to 0x30e150 -> object +0x38e8 / +0x38ea; consumer not traced | unverified |
- Online: peers get the raw byte. An original-code peer (or Vita / Mobile under the same code) shows colour 0 for a 5
  (fallback). The element plan itself is not in the game data, so other machines see colour 0 unless our own sync
  (room attrs / lobby) carries it.
- HUD / portraits: no colour-dependent HUD icon found. The scan found no function that reads +0xcc next to an
  interface-motion choice, and the town class icon (0x541700) uses the class only. Readers that load
  the hero through a getter and read only +0x28 (without +0x27 nearby) are not covered by this scan (unverified).
- Saving: the byte goes to the save as-is. Running the save without the port later gives the colour-0 look and a
  wrong colour name, with no crash path found.

## 7. Dependencies / open questions
- Engine: text objects (0x6ac00 ctor, 0x6b500 / 0x5915d0 / 0x58f0e0 / 0x5910a0), MBS players (0x52910, 0x5770f0,
  0x578f40), task base (0x58d610, state 0x58dca0 / 0x58dcb0 / 0x58dc40 first-frame), pad 0x44f20, SE vt+0xb0,
  resources 0x57cbb0.
- Open 1: how the inn reaches this screen (HeroMenu 0x3a69e0 state that builds 0x3a6560). It is the same object
  because of the 0x347 / 0x353 strings, but the entry path was not read.
- Open 2: whether List::Draw / ListItem draw the highlight from the row MBS or the list's +0x3b0 / +0x680 players. This
  only matters for an overlay copy.
- Open 3: 0x57cbb0 cache behaviour for a re-request of the same FTX path (decides 5.4 option 1 or 2).
- Open 4: confirm that the list and preview keep drawing while the menu sits in state 10 (expected: they are separate
  tasks / drawn via vt+0x188).
- Open 5: hero +0x2a / +0x2b (not committed by 0x3a1e80) and the meaning of hero +0x1f6c (preview bind key).
