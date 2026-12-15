# Camp cooking minigame (Camp_A/B/C, rounds 11..13)

Rating: **careful -> needs high effort for the bot hook.** The minigame itself is a small, readable set of classes
(camp controller AI, 5 CampObj classes, 13 commands). The hard part is the human input path: the step that turns
"cursor position + grip" into a grab/drop request runs through the engine's generic fairy-touch framework
(SysObj base, interface at sysobj+0x430), whose dispatcher is only partly located (section 7, open questions).

Tools: capstone only; nothing here comes from pseudo-C. "asm" = read in the disassembly; "inferred" =
deduced from field use or names, not traced end to end; "unverified" = guess.

## 1. Summary

- The camp scene places one **DcSysObj_Camp** (factory kind 1 sub 0xd, ctor 0x3772e0, 0x4420 B) whose AI
  component **DcAI_SysObj_Camp** (ctor 0x378f50, 0x1040 B, vtable object 0xb02050) runs the minigame. The AI
  update (vt+0x260) is **0x37ce60**. (asm)
- The camp items are **CampObj** objects (factory kind 2, "CampObj" in the category table 0xc03ae8). Subtype
  ranges select the class (factory 0x2b96b8 / 0x2baa21, asm). The subtype is stored in obj+0x7b8:
  | sub | ctor | size | vtable obj | role (see 4) |
  |---|---|---|---|---|
  | 0..3 | 0x37ec70 | 0x4190 | 0xb040a8 | class A, 4 per camp; hands an item to a player (state 14 = attach to the cursor) (inferred) |
  | 4..7 | 0x3818c0 | 0x3bc0 | 0xb05698 | class B; a held class-B object blocks touching plates (37e6a3); seasoning? (unverified) |
  | 8..11 | 0x382d70 | 0x4cc0 | 0xb06ca0 | class C = **cookware** (cook stage +0x38c2, COOK_STATE_UP) (asm) |
  | 12..15 | 0x388eb0 | 0x4190 | 0xb08290 | class D = **plate of player (sub-12)** (eat state, EAT_UPDATE) (asm) |
  | >= 16 | 0x38ca10 | 0x3bf0 | 0xb09888 | class E = **food / ingredient**, index sub-16 into the camp food table (asm) |
  All CampObjs share one AI class (AI factory kind 2 -> ctor 0x38f130, 0xa70 B, vt obj 0xb0ae90) that owns the
  DC_CAMPCMD_REQUEST/NOTIFY/EAT_UPDATE/COOK_STATE_* commands. (asm)
- Each player's **hand is the ordinary fairy cursor** (`SysObj_Cursor`, kind 1 sub 4, ctor 0x398180, 0x3950 B,
  AI `DcAI_SysObj_Cursor` ctor 0x3999a0, update 0x39ad80, see fairy_cursor.md). There is no camp-specific cursor.
  **Act::EnsureCursors 0x438420 creates all four cursors (object ids 0xb..0xe, player i = id-0xb) for every slot,
  NPC and empty slots included** (asm). Bots therefore already own a cursor object; it is just hidden and never fed.
- Exclusion of AI/NPC slots happens in three places (asm, section 3): the camp hides their cursor
  (0x37a363/0x37a3a0/0x37a3e0/0x37a420), Cursor_Update returns for NPC slots (0x39ae8e), and the cursor has no pad
  object for a slot without a controller id (0x39b8d6 -> 0x39ae1b).
- **NPCs already eat**: during cooking the camp AI loops over NPC slots every 15 frames and, if their plate holds a
  ready food, sends a REQUEST that puts the plate into the eat state (0x37d5b0..0x37d807). The eat result applies
  the food buff to the slot's character with no human check (0x38c0c0). So a human can feed an NPC by dropping
  food on its plate; NPCs never pick up, cook or carry anything. (asm)
- Network model: actions are host-authoritative. Any peer sends DC_CAMPCMD_REQUEST to a CampObj; only the object
  owner (host, `vt+0x150` = not remote, remote = obj+0x760 bit 0) applies it and broadcasts NOTIFY +
  COOK_STATE_SHARE. Cursor motion is replicated with the generic cursor commands CMD_CURSOR_MOVE / CLICK. (asm)

## 2. Camp controller (DcAI_SysObj_Camp) and the DcSysObj_Camp object

### 2.1 State machine (asm)
AI framework: `vt+0xa0 SetState(level, value)` (0x58da30) writes byte `+0x5b+level`, zeroes timer
`+0x60+4*level`, raises "entered" flag 0x800<<level in +0x50; `0x58dbe0(this,1)` / `0x58dc00(this,1)` = "level 1 /
level 2 state just entered" (test and clear). Timers count frames.
- Level 0 `+0x5b` = 0xaa while the camp runs (CampObj::CanTouch 0x37e66a requires `+0x5b == 0xaa && +0x5c == 0`).
- Level 1 `+0x5c` (jump table 0x74c2e0, update 0x37ce60):
  - **0 = cooking.** First frame: un-pause the rest timer (timer+0x614 = 0, 0x37d095), place the 4 per-player
    sprites at each character (0x37d150..0x37d3a5, offsets table 0xe63440 built from 0x74c2c0) and **move cursor i
    to its player's seat** (cursor+0x3f0/+0x3f4, 0x37d38a). Every frame: Camp_ShowCursors 0x37a330, the local
    tutorial 0x37a570, the NPC auto-eat loop. Leaves to state 1 when the rest timer object reports 0 (0x4c2040).
  - **1 = time up.** On entry camp+0x4414 = 1, `0x33cf0(PlayerMgr, bit3, 0, IsHost)`; waits for a message/voice
    (camp+0x441c, `0x687e0`) and 5 s (`+0x64 > 60/div*5`, 0x74bfc4 = 5.0), then state 2.
  - **2** -> state 3 immediately.
  - **3 = exit.** Every 5 s broadcasts AI command id 6 (generic, `0xffd50`) via vt+0x168; its executor calls
    `vt+0xa8(1)` unless level 0 is already 1 (0x37bbff) (ends the camp; exact effect unverified).
- Level 2 `+0x5d` (20 states, table 0x74c104) is used only by the **tutorial** 0x37a570 (message ids 0x574..0x584
  through 0x37b1d0, progress counter = record+0x3c of the local player, skip flag +0x1030). (asm for flow,
  "tutorial" inferred from message windows and the counter.)

### 2.2 Rest timer (asm)
The timer is a UI object made by `0x4b0c10` in the AI ctor (0x379333) and found later with
`0x4b0c20(scene window manager +0xa8)`. Value **timer+0x610 = 0x176f = 5999 frames** (set by 0x4c2010 at
0x37936c), decremented by 1 per frame in its update 0x4c1f90 while timer+0x614 == 0 (pause flag, 1 at creation).
Ends when +0x610 == 0 (0x4c2040). The count is per machine (frame based, no periodic sync seen);
REST_TIME_ZERO_NOTIFY forces it to 0 everywhere (0x37bca0). Sender of REST_TIME_ZERO_REQUEST: not found
(only the factory 0x37b650 builds it) (open).

### 2.3 Field layout (asm unless noted)
DcAI_SysObj_Camp (0x1040 B):
| off | type | meaning |
|---|---|---|
| +0x1e0 | ptr | owner DcSysObj_Camp |
| +0x5b..+0x5e, +0x60..+0x6c | u8 / u32 | state levels and per-level frame timers (framework) |
| +0xa70[4] | s32 | NPC auto-eat countdown per slot (reset to 15 after a request) |
| +0xaa0[4] | ptr | per-player record (0x48 B): +0 scene, +8 s32 (-1, 0 if the slot had an actor at ctor), +0xc s32 **camp score** (clamped 0..999999999), +0x10..+0x39 copy of 0x2a bytes from slot+0xa4 (ctor), +0x3c s32 tutorial progress, +0x40 u16 AI type id |
| +0xac0[4] / +0xad0[4] | s32 | cooldowns (10 frames) for CURSOR_ON_OFF on / off requests |
| +0xae0[4] | u16 | **hover target id per player** (object under player i's hand, 0xffff none), written by CURSOR_ON_OFF_NOTIFY (0x37bd35) |
| +0xae8[4] | u8 | "hovered this frame" per player (set by CampObj::OnCursorOver 0x37e32f) |
| +0xaec | s32 | total camp score (0x37ba8f) |
| +0x1030 | u8 | tutorial done / skip |

DcSysObj_Camp (0x4420 B, ctor 0x3772e0, vt obj 0xb00ac8): +0x38c0 = 0xd (kind), four 0x2d0-B sprite players
+0x38d0/+0x3ba0/+0x3e70/+0x4140 (one per player, pos at +0x70 of each), +0x4410[4] "flash played" per player,
+0x4414 time-up flag, **+0x4418 camp variant 0/1/2 from round 11/12/13** (0x37745c), +0x441c message id (-1).
Overrides: +0xad8 0x378c80 loads stage/camp_common00, +0xbe0 0x378e40 ticks the 4 sprites.

## 3. Per-player hands: creation and the AI/NPC exclusion (asm)

Slot record = PlayerMgr (`scene+0x80`) + 0xa8 + i*0x23b0; absolute offsets from PlayerMgr: **+0x2284 + i*0x23b0
controller/peer id, +0x2288 low dword type (-1 vacant), +0x228c bit 0 = NPC** (matches midquest_drop_rejoin.md).
Helpers: `0x27190(slot)` = low type == 0; `0x271a0(slot)` = low type == 0 and NPC bit clear ("human");
`0x29e90(PlayerMgr, id)` = index of the non-NPC, non-vacant slot whose +0x2284 == id (camp AI uses id 0 = local
player for the tutorial).

1. **Creation, no exclusion.** 0x438420 (from Act code 0x428970 / 0x431910 / 0x4320f0) calls
   `0x43eda0(Act, 0xb+i, i)` for i = 0..3 whenever `objmgr+0x1a0+i*0x20` is empty or dying; 0x43eda0 sends
   SCENEMANCMD_CREATE_CURSOR 0x7d6 (kind 1, sub 4, creator = my slot) via `Act vt+0x160(cmd,1,1)`. Lookup:
   `0x2b9500(objmgr, i)` = `[objmgr + 0x1a0 + i*0x20]`.
2. **Camp hides NPC cursors.** Camp_ShowCursors 0x37a330 calls Cursor::Show 0x398f20 (`+0x38cc = 0`) for each slot
   with type != -1 and NPC bit clear. NPC branches: **0x37a363, 0x37a3a0, 0x37a3e0, 0x37a420** (`jne` after `test
   [bit0], hi dword`). The update start 0x37a450 hides (0x398f40, `+0x38cc = 1`) the same set. A hidden cursor
   ignores CMD_CURSOR_MOVE / CLICK (0x39ba54, 0x39bb5e).
3. **Cursor_Update skips NPC slots.** 0x39ad80: player = `vt+0x1c8() - 0xb`; **0x39ae88 `test [slot+0x21e4], bit0`
   / 0x39ae8e `jne exit`** (slot+0x21e4 = abs +0x228c, the NPC flag). Before that: the input object
   `vt+0x7b0` = 0x39b880 returns null if slot+0x2284 == 0xff (0x39b8d6) or the cursor's 0x29bfc0 is set ->
   exit at 0x39ae1b; Act+0xec bit 6 must be set (0x43d680, exit at 0x39ae23). After: if the slot type >= 2 the
   controller must be connected (`[scene+0x110]+0x2480+ctrl`, 0x39af12).
4. Touch-level gate (unverified that the camp path uses it): `0x271a0` (human) is called by the generic touch code
   0x28c210 / 0x28c570 and by CampObj 0x37e820 (class B state 5 / class E state 0 helper).

## 4. Cursor input path and the narrow points

Per frame on the machine that has the pad (fairy_cursor.md 2): Cursor_Update 0x39ad80
-> input object `0x7d950(sys, ctrl)` (0x920 B, base + ctrl*0x920) -> buttons `0x44930(input, 0x2a)` (grip; 0x29
also counts while the fairy is active) and `0x44ba0` (released) -> position from touch 0x39a1e0 or right stick
0x399d00 (`0x43cf0(mgr,4/5)`), applied by 0x39a610 to cursor-AI +0xabc/+0xac0 (screen px, centred) -> then:
- **CMD_CURSOR_MOVE** (cursor AI command id 0, class vt obj 0xb11660, 0x138 B, made at 0x39b2c0) whenever the
  position changed or the grip is held: +0x11c/+0x120 f32 position in camera 0x28 space (0x5714e0 from camera 0x29),
  +0x124 u8 grip held, +0x125 u8 moved/snap, +0x126 u8 snap-and-fairy, +0x128/+0x12c optional target pos,
  +0x130 u8 target valid. Sent with **cursor-AI `vt+0x160(cmd, 1, 1)`** (0x39b4d7).
- **CMD_CURSOR_CLICK** (id 1, vt obj 0xb116e8, 0x128 B, 0x39b512) on grip release: +0x11c/+0x120 position, +0x124
  u8 button (0x29 or 0x2a pressed). Sent the same way (0x39b5bc).
- Executor 0x39ba00 (cursor AI vt+0x130, runs on every machine that receives the command; checks only that the
  cursor is not hidden): MOVE -> cursor sysobj **+0x38fc/+0x3900 = position, +0x38f8 = grip, +0x38f9 = previous
  grip**, optional AI +0xabc/+0xac0; CLICK -> sprite position, click animation, **AI +0xb18 = 1 (click latch),
  +0xb1a = button**. Accessors (not in the function index): 0x399790 cursor->WasClicked, 0x3997c0 ConsumeClick
  (+0xb19 latch), 0x3997b0 / 0x39bd30 AI click / button.
- Cursor sysobj: +0x3910 = **held object** (pointer to the CampObj sub-object at obj+0x3e8; 0x399870 getter),
  attach 0x398d40, release 0x398740 (calls held+0x48 interface vt+0x80(player)), state write/read for joins
  +0xb98 0x398a70 / +0xba0 0x398bd0 (fields +0x38c4..+0x38f9 and the held object).

CampObj side (asm unless noted):
- Touch interface at obj+0x430 (vtable inside each class block, thunks subtract 0x430): slot +0x48 -> 0x37e2b0
  **OnCursorOver(player)**: marks camp-AI +0xae8[p], and every 4th frame (`(sys+0x140 + p) & 3 == 0`) sends
  CURSOR_ON_OFF_REQUEST(p, cursor type id) when the hovered object changes; slot +0x20 -> 0x28c570 (generic, human
  only, ends in vt+0x4e8 which returns 0 for CampObjs); slot +0x28 -> 0x37ec40 -> 0x28be10 (generic hit info).
  The caller of these interface slots for the camp (the code that compares cursor position with objects and
  decides "grab") is **not located** (open question 1).
- `vt+0x4d0` = **CampObj::CanTouch(player)** 0x37e610: camp in cooking (AI +0x5b 0xaa, +0x5c 0), no popup window
  (0x4b0680), not "holding a class-B object while I am a plate", then class hook `vt+0x4d8` (A 0x380f70,
  B 0x395bc0, C 0x383810, D 0x3897e0, E 0x38d0f0).
- `0x37e9f0(obj, mode)` = "not pointed at": walks the 4 hover ids (+0xae0) and the 4 cursors' held objects; mode 1
  empty hand, 2 any held, 3 holding food (sub > 0xf), 4 holding class B. Used by state handlers for highlights.
- Action requests: **0x37d850(campObjAI, state, sendArg, player, cursorAction, linkObj)** builds
  DC_CAMPCMD_REQUEST (flags 0x46: cursor op + link id + 2) and sends `AI vt+0x160(cmd, 1, sendArg)`. Call sites:
  class A state 14 0x380c0a (state 5, **attach to the player's cursor**), class C 0x38635f / 0x38681a / 0x3871b8
  (state 3), class D 0x389bee (state 5), class D 0x38b44e (state 7), plate eat 0x38c9a5, class E 0x38d061 (state 2,
  **release from the cursor**). 0x37e0c0 (vt+0xbb8) = reset: state 0xa4, release.

**Narrowest points for a slot without a pad:**
1. Pad level: the input object (`vt+0x7b0` 0x39b880 -> `0x7d950`) plus the NPC exit 0x39ae8e. Everything after it
   (position, grip, MOVE/CLICK, replication) is the normal human path.
2. Command level: build CMD_CURSOR_MOVE / CLICK for cursor i and send them through cursor-AI `vt+0x160(cmd,1,1)`
   (factory `vt+0x120` = 0x39b930, ids 0 / 1). This sets the same fields a real pad would (pos, grip, click latch)
   and replicates with an existing command, provided the cursor is shown.
3. Action level: DC_CAMPCMD_REQUEST to a CampObj AI (0x37d850 or a hand-built 0x148-B command), bypassing cursors.

## 5. World objects and cooking (asm unless noted)

- SysObj framework: action state byte **obj+0x103**, set by `vt+0xba8(state)`; the SysObj update 0x294670 calls
  `vt+0x528(obj+0x103)`; CampObj base 0x37e500 maps state 0..14 to `vt+0x1098 + 8*state`. Per-frame update is
  vt+0xbe0 (camp 0x378e40, cookware 0x384280). Link field **obj+0x38c0 (u16) = id of the linked object** (food in
  a cookware / on a plate), resolved with `0xa14b0(objmgr+0x78, id)` -> AI, AI type 5, `[AI+0x90]+0x1e0` = object.
- State handlers per class (vtable 0x1098 + 8*s):
  - A: s12 0x37fc20, s13 0x3802d0, s14 0x380590 (uses +0x3be4 sub-action and **+0x3be8 player** written by a
    REQUEST with flag 8; for food-type ids picks message 0x562/0x5c3 - action by camp variant). Hooks +0x8e0
    0x3810d0, +0x8f8 0x3815a0, +0x900 0x381250, +0xbe0 0x37f400, +0xc08 0x37f1e0.
  - B: s1 0x382660, s5 0x3822f0, s6 0x382a10, +0x1110 0x382ad0, extra +0x1130 0x382c90 / +0x1138 0x382d30 /
    +0x1140 0x382b10.
  - C cookware: s0 0x385a30, s1 0x386100, s2 0x386550, s3 0x386b10, s4 0x386fc0, s6 0x3872e0; +0x1110 0x3835b0
    (CanSetState), +0x1118 0x383650 (SetState), +0x1120 0x383660; per frame 0x384280; big shared helper 0x387570
    (6452 B, called from many states, not read).
  - D plate: s0 0x38aee0, s1 0x38b0d0, s5 0x38b1f0, s6 0x38b970, s7 0x38ba30, **s8 0x38bb10 eat**; +0x1110 0x389480,
    +0x1120 0x389520; hooks +0x8e0 0x3895f0, +0x8f8 0x389a50, +0x900 0x389870.
  - E food: s0 0x38e310, s1 0x38e3c0, s2 0x38e520, s9 0x38edb0, s10 0x38eff0, s11 0x38f050; +0x1110 0x38cdf0,
    +0x1118 0x38cef0.
- **Cook stages** (cookware, asm): ctor +0x38c2 = 0xff (empty), +0x38c4 = 0, +0x4cb4 = 0. Per frame (0x384280):
  if +0x38c2 is 1..3 and obj+0x103 not 0/5 and the linked food is valid (food+0x2980 == 2, sub >= 0x10):
  `+0x38c4++`; threshold = food param `+0x30 + 4*(stage-1)` (frames, per food kind); on reaching it the
  **owner** (0x3843da) sends COOK_STATE_UP once (+0x4cb4 latch). COOK_STATE_UP executor (0x38f5cf, every machine,
  only sub 8..11): +0x38c4 = 0, **+0x38c2++**, +0x38c8 = 1, +0x4cb4 = 0. So stage 1 -> 2 -> 3 -> 4; stage 4 is
  past the last timed stage (burnt, inferred; the eat code branches on stage 3 vs 4 at 0x38c70e). Per-player
  hover countdown bytes +0x38d0..+0x38d3.
- **Food parameters**: `0x46fb0(item id = food+0x29c4 & 0x1ffffff)`: item table 0xbdbc90 (0x294 x 0x1c B), item
  category +4 must be 0x15, food index +8 < 0x28 -> record `[0xbc2330] + idx*0x54`. Used fields: +0/+4 effect
  amounts (/100.0), +8 and +0x1c two effect blocks chosen by food+0x3bba (outer / middle pots, see 12.1), +0x30/+0x34/+0x38
  stage times. Camp layout table: `0x470e0(variant)` (pointer table 0x8c36d0), count `0x47100(variant)`, 0x3c-B
  records indexed by sub-16 (0x37e440) (spawn data, unverified).
- Positions: per-player seat offsets 0xe63440 (4 x vec2, from 0x74c2c0); item positions come from the layout
  (brb) and the variant table (not decoded).

## 6. Eating, score, buffs (asm)

- Plate state 8 (0x38bb10): eat animation speed per frame = -0.02 (0x74c024), **0.25 (0x74c028) while player p's
  cursor clicked** (plate+0x448 player bit and cursor AI +0xb1a via 0x39bd30), clamped to [1.0, 3.0]; on the bite
  event (+0x3c89 bit 0x20) the plate advances its sub-state and sends **EAT_UPDATE** (id 0xb, 0x28 B, no payload)
  via plate-AI `vt+0x160(cmd, 1, slotOccupied)` (0x38c07b).
- EAT_UPDATE executor 0x38c0c0 (CampObj AI 0x38f5b4, only plates sub 12..15): player p = sub-12, actor =
  `0x26f90(slot p)`; bites left plate+0x3bb8 (2/1/0 pick the phase); **buff applied to the slot's character with
  `0xd55f0(actor, buff 0x2d.., ...)`** (DC_BUFFID_COMMON_CAMP_*; no human/NPC check -> **NPC allies get the food
  buff**); then ADDBUFFDISP_REQUEST (display only) and ADDSCORE_REQUEST(p, score, pos); tutorial counter -> 9;
  burnt/done branch on food+0x38c2 == 3 / 4.
- ADDSCORE_NOTIFY (camp AI 0x37b999): popup at the position, record[p]+0xc += score, camp AI +0xaec += score,
  party score `0x47b1f0(scene+0x88 +0x128, score, -1)`. ADDBUFFDISP_NOTIFY (0x37bb2f) only spawns a popup.
- NPC auto-eat (camp AI state 0, 0x37d5b0..0x37d807, asm): for slots with the NPC bit, countdown +0xa70[i]; at 0 it
  queries the plate (kind 2, sub 0xc+i, `0x2c4a20`), checks the linked food (state 2, sub >= 0x10) and sends
  DC_CAMPCMD_REQUEST to the plate AI: state 8, flags 0x46, player i, link = plate id, `vt+0x160(cmd,1,
  slotActor->vt+0x150())`; countdown 15.

## 7. Commands and online ownership (asm)

Command base `0x9d570(cmd, id)` (id u16 at +0x10, payload from +0x28); generic base `0xffd50` (0x120 B, payload
from +0x11c). Send helpers on any AI: `vt+0x160(cmd, a, b)` = 0xd3be0; `vt+0x168(cmd)` = 0x6a070 =
`vt+0x160(cmd, 1, vt+0x150())`; `vt+0x150` = not remote (`!(obj+0x760 & 1)`). Exact routing of a/b (local exec,
host-only, broadcast) not traced (bones.md 6 has the same question).

Camp AI commands (factory vt+0x120 = 0x37b650, executor vt+0x130 = 0x37b8e0):
| id | name | size | payload | executor |
|---|---|---|---|---|
| 2 | ADDSCORE_REQUEST | 0x40 | +0x28 player, +0x2c score, +0x30/+0x34 pos, +0x38 popup arg | owner only -> NOTIFY id 3 via vt+0x168 |
| 3 | ADDSCORE_NOTIFY | 0x40 | same | score add + popup (6) |
| 4 | ADDBUFFDISP_REQUEST | 0x40 | +0x28 player, +0x2c/+0x30 pos, +0x34, +0x38 value, +0x3c | owner -> id 5 |
| 5 | ADDBUFFDISP_NOTIFY | 0x40 | same | popup only |
| 6 | (generic 0xffd50) | 0x120 | - | end of camp: vt+0xa8(1) |
| 7 | REST_TIME_ZERO_REQUEST | 0x28 | - | owner -> id 8 |
| 8 | REST_TIME_ZERO_NOTIFY | 0x28 | - | timer+0x610 = 0 |
| 9 | CURSOR_ON_OFF_REQUEST | 0x30 | +0x28 player, +0x2c u16 hover id (0xffff off) | owner -> id 0xa |
| 0xa | CURSOR_ON_OFF_NOTIFY | 0x30 | same | camp AI +0xae0[p] = id |

CampObj AI commands (factory 0x38f1b0, executor 0x38f380):
| id | name | size | executor |
|---|---|---|---|
| 0 | DC_CAMPCMD_REQUEST | 0x148 | owner only: `vt+0x1110(state,cmd)` gate, `vt+0x1118(state,cmd)` apply, broadcast COOK_STATE_SHARE (0xd, +0x28 = obj+0x38c2), build NOTIFY (id 1, copy, +0x14 = vt+0x1f0()) and `vt+0x160(n,1,1)`, apply 0x38f620 locally |
| 1 | DC_CAMPCMD_NOTIFY | 0x148 | 0x38f620 on every machine |
| 0xb | EAT_UPDATE | 0x28 | plates: 0x38c0c0 |
| 0xc | COOK_STATE_UP | 0x28 | cookware: stage++ |
| 0xd | COOK_STATE_SHARE | 0x30 | obj+0x38c2 = +0x28 |
REQUEST / NOTIFY payload (from 0x38f620 / 0x37d850): +0x2e u8 target state (0xff none, applied with vt+0xba8),
+0x11c u32 flags, +0x120 s32 player, +0x124 u16 link id (flag 4 -> obj+0x38c0), +0x128 u8 / +0x12c s32
(flag 8, class A only -> +0x3be4/+0x3be8), +0x130 u16 (flag 0x10, food -> +0x3bb8), +0x132 u16 (flag 0x20, class B
-> +0x3bb6; also food +0x3bbc = +0x134, food +0x38c2 = +0x138), **+0x139 s8 cursor op (flag 0x40): 1 = attach
obj+0x3e8 to cursor[player] (0x398d40), 2 = release (0x398330)**, +0x13c/+0x140 vec2.

Ownership: the host creates the camp objects and the cursors (CREATE_CURSOR sent by Act with creator = my slot), so
on guests they are remote copies (inferred from the +0x760 checks). Host-authoritative: REQUEST, COOK_STATE_UP
generation, ADDSCORE/ADDBUFF/REST/CURSOR REQUEST -> NOTIFY. Per-peer: cursor MOVE/CLICK (sent by whichever machine
has the pad, executed on every machine), the rest-timer countdown, the tutorial, EAT_UPDATE generation (plate state
runs everywhere; duplicates are presumably filtered by the send routing, unverified).
What a guest needs to see a bot hand: the cursor shown (`+0x38cc = 0`, done locally by 0x37a330, which skips NPC
slots on unpatched builds) and MOVE commands for that cursor. The **held item** follows from NOTIFY (0x38f620 attaches
it to cursor[p] on every machine) and the cook/eat results from COOK_STATE_* and score NOTIFYs, all existing
commands; CURSOR_ON_OFF only drives highlights.

## 8. Hook candidates for bot cooking

**A. Synthetic pad for bot slots (pad level).** Make 0x39b880 return a fake 0x920-B input object for NPC slots,
skip the NPC exit at 0x39ae8e, and show NPC cursors (0x37a363/0x37a3a0/0x37a3e0/0x37a420). The bot "presses" grip
(button 0x2a via 0x44930 / 0x44ba0) and steers the right stick or the touch record. Confirmed: gates, input lookup,
MOVE/CLICK replication. Unverified: whether the downstream touch dispatch (open 1) also rejects non-human slots
(0x271a0 is used by generic touch code); per-frame stick steering is closed-loop (read cursor +0xabc/+0xac0).
Guests on old builds keep the bot cursor hidden (their 0x37a330 skips NPCs) so they ignore its MOVE; the cooking
results still replicate.

**B. Drive cursor i with cursor commands (command level, host).** Each frame on the host: Cursor::Show(cursor i)
(0x398f20), then send CMD_CURSOR_MOVE (pos, grip) and on release CMD_CURSOR_CLICK through cursor-AI
`vt+0x160(cmd,1,1)`, as 0x39b4d7 / 0x39b5bc do. Confirmed: command layouts, executor effects, existing protocol (no
desync for old guests). Unverified: same touch-gate question as A; camera-space conversion (0x5714e0, cameras
0x29 -> 0x28) must be reproduced for +0x11c/+0x120.

**C. Direct CampObj requests (action level, host only, no cursor input).** Use 0x37d850 or hand-build
DC_CAMPCMD_REQUEST with player = bot slot: take an item (class A state-14 pattern: REQUEST state 5, +0x139 = 1,
link), drop into cookware, take out, put on a plate, and let the existing NPC auto-eat loop finish. The NOTIFY
attaches the item to cursor[bot] on all machines (visible hand even if never moved). Confirmed: REQUEST/NOTIFY
execution and attach/release fields, eat path, NPC buff. Unverified: the exact state ids and flag combinations
per action (only the call sites in 4 are known), and what each class's vt+0x1110 gate expects, so this needs the
state handlers of C/D/E read first. Least dependence on the touch framework; best fit for host-side bots.

## 9. Function table

| addr | name | role | conf |
|---|---|---|---|
| 0x3772e0 | DcSysObj_Camp::ctor | sprites, variant +0x4418 from round 11/12/13 | asm |
| 0x378c80 / 0x378e40 | Camp::LoadRes / Camp::Update | camp_common00 / tick 4 sprites | asm |
| 0x378f50 | DcAI_SysObj_Camp::ctor | 4 player records, timer UI (5999 frames) | asm |
| 0x37ce60 | CampAI::Update (vt+0x260) | level-1 state machine, NPC auto-eat loop | asm |
| 0x37a330 / 0x37a450 | CampAI::ShowCursors / HideCursors | humans only (NPC skip branches) | asm |
| 0x37a570 | CampAI::Tutorial | local-player tutorial messages | asm (role inferred) |
| 0x37b1d0 | CampAI::ShowMessage | message window | inferred |
| 0x37b650 / 0x37b8e0 | CampAI::CreateCommand / Execute | camp commands 2..0xa | asm |
| 0x379fe0 | CampAI vt+0x8d8 | cooldowns, CURSOR_ON_OFF off requests | asm |
| 0x378660 | CampAI helper | called at intro and after eating (not read) | - |
| 0x38f130 | CampObjAI::ctor | AI for all CampObjs | asm |
| 0x38f1b0 / 0x38f380 | CampObjAI::CreateCommand / Execute | REQUEST, NOTIFY, EAT, COOK_* | asm |
| 0x38f620 | CampObjAI::ApplyRequest | flags, cursor attach/release, link ids | asm |
| 0x37d850 | CampObj::SendRequest | build REQUEST flags 0x46 | asm |
| 0x37e0c0 | CampObj::RequestReset (vt+0xbb8) | state 0xa4 + release | asm |
| 0x37e2b0 | CampObj::OnCursorOver(p) | touch interface +0x48; CURSOR_ON_OFF_REQUEST | asm |
| 0x37e500 | CampObj::StateDispatch (vt+0x528) | state -> vt+0x1098+8s | asm |
| 0x37e610 | CampObj::CanTouch(p) (vt+0x4d0) | cooking phase, popup, class hook | asm |
| 0x37e9f0 | CampObj::NotPointedAt(mode) | hover/held checks | asm |
| 0x37e440 | CampObj::FoodLayout | variant table record | asm |
| 0x37e1d0 | CampObj::SubStateHelper | 0xa8 sub-object state + vt+0xbb8 | partial |
| 0x384280 | Cookware::Update (vt+0xbe0) | cook timer, COOK_STATE_UP | asm |
| 0x383300 / 0x383cf0 | Cookware hooks +0xc88 / +0xc08 | COOKWARE layer lookup | partial |
| 0x38bb10 | Plate::StateEat (s8) | eat speed, EAT_UPDATE | asm |
| 0x38c0c0 | Plate::OnEatUpdate | buff to actor, ADDBUFF/ADDSCORE | asm |
| 0x380590 | ClassA::State14 | REQUEST state 5 + attach for +0x3be8 player | asm |
| 0x38cef0 | Food::SetState (vt+0x1118) | REQUEST state 2 + release | partial |
| 0x46fb0 | Item::FoodParam | item id -> 0x54-B food record | asm |
| 0x470e0 / 0x47100 | CampLayout table / count | per variant | asm |
| 0x398180 | SysObj_Cursor::ctor | kind 1 sub 4 | asm |
| 0x398f20 / 0x398f40 | Cursor::Show / Hide | +0x38cc | asm |
| 0x398d40 / 0x398740 / 0x398330 | Cursor::Attach / Release / Drop | held object +0x3910 | asm (Drop partial) |
| 0x3992c0 | Cursor state anim | open/closed hand per player | asm |
| 0x3999a0 | DcAI_SysObj_Cursor::ctor | | asm |
| 0x39ad80 | CursorAI::Update | NPC exit, pad, MOVE/CLICK | asm |
| 0x39b880 | CursorAI::GetInput (vt+0x7b0) | ctrl id -> input object | asm |
| 0x39b930 / 0x39ba00 | CursorAI::CreateCommand / Execute | MOVE (0) / CLICK (1) | asm |
| 0x438420 / 0x43eda0 | Act::EnsureCursors / SendCreateCursor | 4 cursors, ids 0xb..0xe | asm |
| 0x2b9500 | ObjMgr::Cursor(i) | `[+0x1a0+i*0x20]` | asm |
| 0x2c4a20 | ObjMgr::Query(kind, out, ?, sub) | object list | asm (args partial) |
| 0x27190 / 0x271a0 / 0x29e90 | Slot::Occupied / IsHuman / FindByCtrl | slot predicates | asm |
| 0x294670 | SysObj::Update | calls vt+0x528(+0x103) | asm |
| 0x58da30 / 0x58dbe0 / 0x58dc00 | AI SetState / Entered1 / Entered2 | framework | asm |
| 0x9d570 / 0xffd50 | Command base ctors | | asm |
| 0x6a070 / 0xd3be0 / 0xf7eb0 | AI Send / Send(cmd,a,b) / IsLocalOwner | | asm (routing unverified) |
| 0x4c2010 / 0x4c2040 / 0x4c1f90 | Timer Set / IsZero / Update | rest timer | asm |
| 0xd55f0 | Buff::Apply(actor, ...) | buff system entry | inferred |
| 0x47b1f0 | PartyScore::Add | | inferred |

(Not camp: 0x396d50 = DcSysObj_Castle, kind 1 sub 0xa, sits in the same address range.)

## 10. Dependencies and open questions

Depends on: SysObj framework (0x28xxxx, touch interface at +0x430, state +0x103), AI framework (0x58dxxx,
0xc9xxx, 0xd3xxx), fairy cursor (fairy_cursor.md), PlayerMgr slots, buff system (0xd55f0), popup manager
(0x4b06xx/0x526f10/0x527220), item table 0xbdbc90.

1. **Who calls the touch interface (obj+0x430 slots +0x20/+0x28/+0x48) for camp objects and turns grip/click into
   REQUESTs** (the human "grab" trigger), and whether that path checks 0x271a0 (human). Open: writers of
   cursor-AI +0xb19 / readers of cursor +0x38f8 outside the cursor (none in 0x376000..0x39f000), or the callers of
   class hooks +0x8e0 (0x28bf34, 0xdcb31) and of the touch interface through the obj+0x430 sub-object.
2. Exact state ids per action (pick up from table, drop into cookware, take out, plate, season) and class B's role;
   read class C/D/E state handlers and their vt+0x1110 gates.
3. Send routing of `vt+0x160(cmd, a, b)` (0xd3be0 / 0x69ff0): which combinations execute locally, go to the host,
   or broadcast; whether EAT_UPDATE from guests is dropped.
4. REST_TIME_ZERO_REQUEST sender (skip button / all players done?) and the end-of-camp effect of command 6.
5. obj+0x2980 meaning on food (== 2 means "ready/valid" here; it is also the generic hit kind in 0x28be10).
6. Cursor slot type values of +0x2288 low dword (0 / 1 / >= 2) used by Cursor_Update's pad-connected check.

## 11. Runtime: request ids (runtime-observed)

Source: `DCP_DEV_CAMP_LOG=1` (port/tools/dcp_run/dev_camp_log.cpp, DCP_DEV_CAPTURE builds only) in an offline Camp_A
started from town with `DCP_DEV_CAMP_AT=3000` (dev_camp.h), one human (slot 0, Edwin), slots 1..3 vacant, no NPC
allies. The cursor was driven by the input script's new `@x,y` touchpad finger (pure.h) plus TOUCHPAD presses. Every
line below was seen in the run logs (runs r2/r3/r4, see the end of this section); "asm" marks what was then read in the
disassembly to explain it. This section supersedes the class roles in section 1 where they differ.

### 11.1 Corrections to sections 1..10

- **Class A (sub 0..3) is not an ingredient.** It is the per-cookware *action bubble*: object pos above cookware
  `sub+8` (A0 above the left pan). Its OnClick 0x3815a0 (asm) needs the paired cookware (`sub+8`) to have a cook stage
  (`+0x38c2 > 0`), the slot occupied (0x27190, not the human test), the cursor empty, and picks a **sub-action by
  button rect**: rect0 = obj+0x3bbc..+0x3bc8 (x0,y0,x1,y1), only while 0x37b520(A) is true -> sub-action 0; rect1 =
  +0x3bd0..+0x3bdc -> sub-action 1. Observed rects (object space): A0 rect0 (-419,-239)-(-316,-135), rect1
  (-290,-239)-(-187,-135); A1 (-200..-97 / -71..32), A2 (19..122 / 148..251), A3 (238..341 / 367..470), all y -239..-135.
  Sub-action 0 = **flip** (cookware state 4, +100 score), sub-action 1 = **serve** (cookware state 5 and class B attached
  to the cursor). The first bubble screen shows both buttons; later only rect1 (0x37b520 false).
- **Class B (sub 4..7) is the dish carrier** of cookware `sub+4`: serve attaches B to the cursor (link = the food), a
  click on a plate moves the food to the plate. Nothing seasoning-like was seen.
- **Ingredients are the class E food objects themselves** (sub 16+, item id `+0x29c4 & 0x1ffffff`, e.g. sub 20 item
  0x7d = the shellfish). Taking one spawns a replacement E object with the same sub (log "obj added", id 0x97).
  Class C cookware, B and D plates report pos (0,0); their hit areas come from elsewhere.
- **Positions:** obj+0x3f0/+0x3f4 and the CMD_CURSOR_MOVE/CLICK position (+0x11c/+0x120) are the same space:
  **1280x720, centred, = cursor screen px (+0xabc/+0xac0, 1920x1080 centred) * 2/3**. Food examples (object space):
  sub16 (-414,73), sub18 (14,105), sub19 (-266,14), sub20 (-49,112), sub21 (72,112), sub23 (255,112), sub25 (415,-277),
  sub27 (345,167), sub28 (-376,166), sub29 (433,190), sub30 (207,163). Cookware 0 (left pan) was hit at object
  (-326,-140); plate 0 at (-326,320) and (-283,321).
- **Touch interface slots differ per class** (vtables read from the file, asm): iface vt = obj+0x430 = class vtobj +
  0x14e8 (A, C) / +0x1500 (B, E) / +0x14f0 (D). +0x48 (hover) is A 0x381250, B 0x37e2b0, C 0x383940, D 0x389870,
  E 0x38d490 (thunks `add rdi,-0x430; jmp`), so 0x37e2b0 (section 4) is class B's only. +0x40 = OnClick: A 0x3815a0,
  B 0x28c8f0, C empty (ret), D 0x389a50, E 0x38d650. +0x70 = "clicked while held, with target": B 0x382b10, E 0x38d910.
  +0x78: B 0x382d20, E 0x38e000 (called by Cursor::Attach 0x398d40 via 0x398f00). +0x80: B 0x382d50 (release, from
  Cursor::Drop 0x398330 via 0x398429).
- vt+0x168 of the CampObj AI is 0xd3f70 = `jmp 0x6a070` (section 7 named 0x6a070 directly; same function).
- **REQUEST flags are not always 0x46.** SendRequest 0x37d850 always builds 0x46; hand-built requests use 0xa
  (A sub-action), 0x12 / 0x10 (food -> target id in +0x130), 0x62 (B release onto a plate) (table below).

### 11.2 Click -> request path (open question 1, answered)

**Touch dispatcher 0x2b8b00** (ObjMgr method, r15 = objmgr: cursors `+0x1a0+i*0x20`, touchable list `+0x408..+0x410`
of iface pointers; called from 0x58e0c0, return 0x58e104). Per cursor slot i (loop 0x2b8e60..0x2b9397, asm):
1. Gates: cursor AI 0x39b680 **IsActive** (returns 0 for slots with the NPC flag: `test [slot+0x21e4], [0xc15b20]`
   at 0x39b6e1; for type >= 2 the pad must be connected) at 0x2b8e98; 0x39ad60 (fairy actor +0x1bb) at 0x2b8ea8;
   then **if PlayerMgr+0x9099 != 0: skip vacant slots (+0x2288 == -1) and non-human slots (0x271a0)** at
   0x2b8ec0..0x2b8eed. **PlayerMgr+0x9099 was 1 in this offline run** (logged in the table), so the human-only test is
   active offline too. Writers of +0x9099 (linear scan): set 0x26b13 / 0x270d5 / 0x2fb8b, cleared 0x279f9 (not read).
2. Hit test over the touchables: iface +0x18 CanTouch(player) (0x37e610), +0x10, +0x28 HitTest (stack args), best
   target kept.
3. Target iface **+0x48 Hover(player, &pos)** (0x2b92b4); if the cursor holds an object, held iface +0x68 (over
   target); unless already marked, +0x58.
4. **If the cursor AI click latch is set (0x3997b0 = AI +0xb18, set by CMD_CURSOR_CLICK, i.e. on grip release):
   target iface +0x40 OnClick(player, &pos)** (0x2b9322, return 0x2b9325), then `target+0x14 |= 2`,
   `target+0x1c = player`.
5. If clicked and the cursor holds an object: held iface **+0x70(player, target obj+0x3e8 or 0)** (0x2b937d, return
   0x2b9380).
The per-class OnClick / hover / held-click handlers then send the REQUESTs (table). **They test only 0x27190 (slot
occupied, `low type == 0`), never 0x271a0** (asm: 0x381704, 0x38d6cc, 0x389abc, 0x381392, 0x3839b2, 0x3898e2,
0x38d546). So the human-only gates for a bot slot are exactly: Cursor_Update 0x39ae8e (section 3), 0x39b680 in the
dispatcher, and the +0x9099-guarded 0x271a0 at 0x2b8ee6. A request built directly (hook C in section 8) passes none
of them.
Held-item watchdog 0x37e820 (from B state 5 0x3822f0 and E state 0 0x38e310, asm): for a human holder it resets the
item when 0x271c0/0x44a80 report the pad gone; for a non-human holder only when slot+0x21e4 has the bit at
[0xc15b20+4] and the cursor holds nothing. A bot holding an item is therefore not force-dropped (inferred).

### 11.3 Action -> request (runtime-observed, player 0)

Grip = TOUCHPAD (pad button 0x100000) while the finger is down; **a click is the grip release** (CMD_CURSOR_CLICK,
button 1). Pressing alone sends CMD_CURSOR_MOVE grip 1 and does nothing else.

| action (human input) | handler (return addr) | REQUEST sent (to object: state, flags, player, op, link, extra) | follow-ups (all observed) |
|---|---|---|---|
| hover a food | E Hover 0x38d490 (0x38d60e) | food: **9**, 0x46, p, op 0 | leaving: food state 10 (0x38edb0 -> 0x38ef30, p -1), then reset 0xa4 op 2 (0x37e0c0 -> 0x37e19a) |
| **take ingredient** = click a food | E OnClick 0x38d650 (0x38d868) | food: **0**, 0x46, p, **op 1** (attach obj+0x3e8 to cursor[p]), link ffff | Cursor::Attach -> E iface +0x78; cursor holds the food; a replacement food spawns |
| hover cookware while holding | C Hover 0x383940 (0x383b17) | cookware: 0, 0x46, p, op 0 (re-sent every few frames while hovering) | - |
| **drop in cookware** = click cookware while holding food | E held-click iface+0x70 -> 0x38d910 (0x38da92) | food: **15**, **0x12**, p, op 0, **+0x130 = cookware id** (flag 0x10 -> food+0x3bb8) | food SetState 0x38cef0: food **2**, 0x10, p -1 (0x38d00e); SendRequest(cookware, **2**, op **2** release, link food) from 0x38d066; cookware s2 0x386550: ADDSCORE 100 (p -1, 0x3869c9), cookware **3** (0x38681f), food s2 -> food 3; cookware s3 0x386b10 -> cookware 0 (0x386fa6) = cooking (stage 1, +0x38c4 counts) |
| bubble appears | A hover 0x381250 (0x381482) / A update 0x37f830 (0x37fa4e) | A: **12**, 0x46 | shown while cooking; again after each COOK_STATE_UP |
| **flip** = click A rect0 | A OnClick 0x3815a0 (0x381885) | A: **14**, **0xa**, p, op 0, **+0x128 = 0** (sub-action), +0x12c = p | A s14 0x380590: cookware **4**, 0x46, p, op 2, link food (0x3809ad); cookware s4 0x386fc0: ADDSCORE 100 (p -1, 0x387265), SendRequest(cookware 3) (0x3871bd); A reset 0xa4 |
| cook timer | Cookware::Update 0x384280 (0x38442b) | COOK_STATE_UP (no payload), owner | stage 1 -> 2 at t = 301 frames (this food), 2 -> 3 at t = 300 |
| **take out (serve)** = click A rect1 | A OnClick 0x3815a0 (0x381885) | A: **14**, **0xa**, p, op 0, **+0x128 = 1** | A s14: cookware **5**, 0x46, p, op 0, link food (0x380aa7); SendRequest(**B sub cookware-4**, **5**, p, **op 1** attach, link food) (call 0x380c0a, return 0x380c0f); cursor holds B |
| hover plate while holding B | D Hover 0x389870 (0x3899f8) | plate: 0, 0x46, p | - |
| **put on plate** = click own plate while holding B | D OnClick 0x389a50 | SendRequest(plate, **5**, p, op 0, link food) (call 0x389bee, return 0x389bf3) | 0x389ef0 (0x38a357): B **6**, **0x62**, p, **op 2** release, **+0x132 = plate id**, **+0x134 = 0x3f19999a (0.6f)**, **+0x138 = cook stage (2)** -> food+0x3bbc / food+0x38c2; cookware **6** (0x389d88); plate s5 0x38b1f0 -> SendRequest(plate **7**) (return 0x38b453); B and cookware reset 0xa4 later |
| **eat** = click own plate with food | D OnClick 0x389a50 (0x389ec1) | plate: **8**, 0x46, p, op 0, link food (re-sent on every click; repeats in state 8 only speed up) | plate s8 0x38bb10: EAT_UPDATE (0x38c081) per bite; 0x38c0c0: ADDBUFFDISP (value 19 idx 0; then idx 1 value 1, idx 2 value 1 +0x3c 10), SendRequest(plate **7**) between bites (0x38c9aa); bites-left +0x3bb8 3 -> 2 -> 1; last bite: plate 6 -> 0xa4, food object removed, **ADDSCORE p 0 score 900 arg 60**, record[0] score 0 -> 900, total 1100 |

Every REQUEST was executed on this (host) machine by 0x38f380 (return 0xcb69d), followed by COOK_STATE_SHARE
(0x38f47d), NOTIFY (0x38f559) and the local ApplyRequest 0x38f620 (SetState from 0x38f67f). NOTIFY was sent but not
executed locally (offline). The camp-AI commands (ADDSCORE, ADDBUFFDISP, CURSOR_ON_OFF) are executed from 0xcb738.
Score: "put in pan" and "flip" give 100 each to player -1 (party total only), eating gives the per-player score.

### 11.4 Per-slot table at cooking start (camp entered from town)

```
slot 0: type 0 human (+0x228c 0x0) ctrl 0 char 0x20474fe00 | cursor 0x20460a3c0 hidden -> visible | score 0
slot 1..3: type -1 vacant (+0x228c 0x0) ctrl 1..3 char 0 | cursor present, +0x38cc = 0 ("visible") | score 0
PlayerMgr+0x9099 = 1; camp variant 0; 24 camp objects (A 4, B 4, C 4, D 1 (sub 12 only), E 11)
```
All four cursors exist (as section 3 says), vacant ones never hidden but skipped by the dispatcher (vacant slot) and
not drawn. **Only one plate (sub 12) is created for a one-player camp**, so a bot slot would also need its plate.
The save used has no hired NPC allies (no NPC slot), so the NPC auto-eat REQUEST (0x37d792) and an NPC row were
**not observed**; hiring allies by script was not attempted (needs bones/tavern progress in the scripted save).

### 11.5 Not observed / still open

- NPC allies in a camp, the NPC auto-eat REQUEST, NPC cursor flags (no allies in the save).
- REST_TIME_ZERO_REQUEST: never sent in the time-up run (r4, 0 hits). The timer runs out locally: at vblank 9748
  camp lv1 went 1 -> 2 -> 3 in one frame, END (command 6) was sent from 0x37d563 and executed (0xcb69d), then
  CURSOR_ON_OFF_REQUEST (hover ffff) from 0x37a15a hid cursor p0. Who sends REST_TIME_ZERO (guest? online only?)
  is still open.
- Seasoning: no seasoning action exists in the observed flow; 0x37b520 (enables rect0) not read.
- Burnt food (stage 4) and the score for stage 3 food.
- Send routing online (offline only here).

### 11.6 Logs

Runs (scratchpad, copies of the save, never the real one): `cc/r1` (press-only grab attempt), `cc/r2` (take ->
cookware -> flip; wrong serve click), `cc/r3` (full chain take -> cookware -> flip -> serve -> plate -> eat 3 bites,
score 900), `cc/r4` (same as r3, run on to the end of the camp; time-up at vblank 9748).
Recipe: `DCP_DEV_CAMP_AT=3000 DCP_DEV_CAMP_LOG=1 DCP_SAVE_ROOT=<copy> DCP_USER_DIR=<copy> dcp_run.exe <eboot.bin>
--input in.txt --shots N=path,...` (dev-capture build); `in.txt` lines `frame buttons [@x,y]` (touch finger raw
0..1919 x 0..942, a click is the release).

## 12. NPC allies run 2026-12-07 / bot

Ally run (a human cooking for three NPCs) and the bot runs (`port/tools/dcp_run/camp_bots.*`,
DCP_BOT_COOK=1). Supersedes 11.4 / 11.5 where they say "no allies" and "no seasoning".

- NPC slots: type 0, +0x228c = 1, ctrl 0xff; one plate per occupied slot (sub 12 + slot), 27 camp objects for four.
  NPC auto-eat (REQUEST plate state 8, ret 0x37d792) starts by itself once food is on an NPC's plate.
- Handlers (CanTouch, Hover, OnClick, HeldClick) accept an NPC slot as player; only the dispatcher 0x2b8b00 skips
  NPCs. Calling the interface slots for an NPC works for the whole chain take -> pan -> season -> stir -> serve -> plate.
- **Stir (flip)**: pan state 4 at stage <= 2 sets +0x38c4 to the stage's threshold (0x383763..0x3837f0), so
  COOK_STATE_UP follows at once. It does nothing at stage 3 (0x383763; the button is off, 0x37b520). Without stirring the
  timer does the same. Past the stage-3 threshold = stage 4 (not seen at run time). Timer stops in pan state 0 (an
  empty hand points at the pan / its bubble) and 5.
- **Seasonings** = items 0x71..0x75 (game's test: 0x38d9e4, only these may enter a pan with stage > 0). Names
  (ItemList_US order, 0x71..0x98 = the 40 food records): 0x71 salt, 0x72 garlic, 0x73 sake / "Cooking Wine",
  0x74 spices, 0x75 pepper. Camp A: 73 71 72; B: 73 71 74; C: 73 71 75. In the data: food record +0x30..+0x38 (cook
  times) = 0 and layout record dword 1 = -1; main foods have neither.
- Using a seasoning destroys the object; a new one spawns at its place in state 11 when the old one is dropped in, and
  becomes 0xa4 after record +0x3c frames (240 for all five; foods 700..9999), divided by 0x18240(0) if that is >= 2.
  One put back (HeldClick target 0: state 1) is in 0xa4 again about 45 frames later. Dish B put back: B 5 -> 1 -> 0xa4,
  pan 5 -> 1 -> 3, stage kept.
- A held food / dish refuses CanTouch for everyone (0x38d0f0 / 0x395bc0), so a click on something in another hand
  reaches nothing in the game itself.
- Deadlock seen: pan in state 0 while its bubble is closed (0xa4) and an empty hand stays on the bubble. The bubble
  opens only from pan state 3 (0x3813a8). Moving the hand off clears it.
- An idle human hand still hovers (P1's starts over pan 2's bubble) and stops that pan's clock.
- NPC cursor: invisible because +0x38dc = -1. Cursor::Show 0x398f20 each frame + target +0x38fc/+0x3900, or
  CMD_CURSOR_MOVE with +0x127 = 1, shows and moves it. Held items follow. World -> cursor space is x 1.3 in the camp.
- At time up the results screen waits for a button, then the next round loads.

### 12.1 Score and buffs of a dish (asm 0x389ef0, 0x38c0c0; checked against run scores in camps A and B)

- Multiplier u134 = stage factor (table 0x74c860: stage 1 = 0.2, 2 = 0.6, 3 = 1.0, 4 burnt = 0.3) x one record factor per
  seasoning in the dish: +0x40 salt, +0x44 garlic, +0x48 wine, +0x4c spices, +0x50 pepper. Each counts once.
- Score = trunc(record dword +4 x multiplier), given on the last bite. 2520 = herring 1500 x 1.2 wine x 1.4 salt;
  9072 = barracuda 4500 x 1.2 x 1.4 x 1.2; 7056 = hare 3500 x 2.016; camp B 2640 = bat 2000 x 1.1 spices x 1.2 wine.
- Food record = item id - 0x71 (item table 0xbdbc90 dword +8), base 0xbda4d0, 0x54 bytes.
- Buff = trunc(block value / 100 x multiplier + 0.45). Bite 1: block[0] CAMP_HP_HEAL (% of max HP); bite 2: block[1]
  CAMP_YO_DAMAGE_UP and block[2] CAMP_HI_DAMAGE_MITIGATION; bite 3: block[3] CAMP_SCORE_GET_RATE_UP. Block = record +8
  in the outer pots (0, 3), +0x1c in the middle ones (1, 2) (food+0x3bba, set at 0x3836db..0x3836f0).
  The score does not depend on the pot.
- The 5th and 8th dish a player eats in a camp sends DC_GAMESERVERCMD_EXTEND_REQUEST (plate +0x3bbc, thresholds at
  0x74c7b0); effect not traced.
- Boss meats (layout flag 1) appear only if that boss was beaten earlier in the same run (0x37bda0).

Mains: base score | outer pots HP/dmg/def/score | middle pots | salt garlic wine spices pepper. "b" = boss meat. Fried
name = outer pots is inferred.

    camp A (wine salt garlic)
    76 Ham Steak / Ham Soup                    2000 | 1000/200/200/200 | 800/100/300/100 | 1.3 1.3 1.3 1.1 1.1
    78 Seared Hare / Rabbit Stew               3500 | 800/200/300/200 | 800/300/200/200 | 1.2 1.4 1.2 1.1 1.1
    7a Roasted Salamander / Diced Soup         2000 | 1000/100/100/100 | 800/100/200/200 | 1.3 1.3 1.3 1.1 1.1
    7c Deep-fried Herrings / Herring Soup      1500 | 800/200/100/100 | 800/100/100/200 | 1.4 1.2 1.2 1.1 1.1
    7d Sauteed Oysters / Oyster Stew           1500 | 600/100/200/300 | 800/200/100/200 | 1.3 1.3 1.3 1.1 1.1
    7e Paella / Mussels Bouillabaisse          2000 | 1000/100/200/200 | 1000/200/100/200 | 1.2 1.2 1.4 1.1 1.1
    7f Barracuda Meuniere / Creamy Stew        4500 | 1000/400/200/200 | 1000/200/400/200 | 1.2 1.4 1.2 1.4 1.1
    80 Lobster Thermidor / Lobster Soup        3500 | 600/200/200/300 | 800/300/100/200 | 1.4 1.2 1.2 1.1 1.1
    77 b Chimera Steak / Pot Roast             8000 | 2000/600/200/400 | 2000/200/600/500 | 1.2 1.2 1.4 1.1 1.1
    79 b Killer Rabbit Filet / Royale          8000 | 1400/200/500/400 | 1400/500/200/400 | 1.2 1.2 1.4 1.1 1.1
    7b b Deep-fried Gazer / Gazer Soup         5000 | 800/400/200/800 | 800/200/400/800 | 1.2 1.4 1.2 1.1 1.1
    81 b Deep-fried Kraken / Cacciatore        8000 | 2000/300/700/400 | 2000/700/300/400 | 1.4 1.2 1.2 1.1 1.1
    camp B (wine salt spices)
    82 Pea Croquettes / Potage                 2000 | 1000/200/100/200 | 800/100/200/300 | 1.4 1.1 1.2 1.1 1.2
    83 Boar Piccata / Slow-cooked Stew         3500 | 1200/200/300/200 | 1200/300/200/200 | 1.2 1.1 1.4 1.1 1.2
    85 Escargot / Snail Soup                   1500 | 800/100/100/300 | 1000/100/100/200 | 1.3 1.1 1.3 1.1 1.3
    86 Stir-fried Bat / Bat Soup               2000 | 600/100/200/600 | 600/200/100/600 | 1.2 1.1 1.2 1.1 1.4
    87 Stuffed Cabbage / Cabbage Soup          1500 | 1000/200/100/200 | 1000/100/200/200 | 1.3 1.1 1.3 1.1 1.3
    88 Onion Rings / Onion Soup                1500 | 1000/100/100/200 | 800/100/200/200 | 1.3 1.1 1.3 1.1 1.3
    89 Sauteed Carrots / Carrot Soup           1500 | 800/200/100/200 | 1000/100/200/100 | 1.3 1.1 1.3 1.1 1.3
    8a Grilled Snake / Snake Stew              3500 | 800/300/200/100 | 800/200/200/200 | 1.2 1.1 1.2 1.1 1.4
    84 b Sauteed / Stewed Minotaur Tongue      8000 | 2000/700/200/400 | 2000/200/700/400 | 1.2 1.1 1.4 1.1 1.2
    8b b Harpy Egg Omelette / Drop Soup        8000 | 2000/100/400/400 | 2000/400/100/400 | 1.4 1.1 1.2 1.1 1.2
    camp C (wine salt pepper)
    8c Grilled Enoki / Enoki Soup              1500 | 800/100/200/200 | 800/200/100/200 | 1.3 1.1 1.3 1.3 1.1
    8d French Fries / Potato Potage            1500 | 800/100/200/100 | 600/200/100/200 | 1.3 1.1 1.3 1.3 1.1
    90 Smoked Beast Cutlet / Hearty Meat Soup  3500 | 1000/100/300/200 | 1000/300/100/200 | 1.2 1.1 1.4 1.2 1.1
    91 Toasted Bread / Macaroni Soup           2000 | 800/100/200/200 | 800/200/100/200 | 1.3 1.1 1.3 1.3 1.1
    92 Deep-fried Scorpion / Scorpion Soup     3500 | 1000/100/300/100 | 800/300/100/200 | 1.2 1.1 1.4 1.2 1.1
    94 Fried Beans / Bean Soup                 1500 | 800/300/300/300 | 1000/300/300/200 | 1.3 1.1 1.3 1.3 1.1
    95 Roast Ham Steak / Roast Ham Soup        3500 | 1000/100/300/200 | 1000/300/100/200 | 1.2 1.1 1.4 1.2 1.1
    98 Roasted Chicken / Chicken Soup          4500 | 1200/200/400/400 | 1200/400/200/400 | 1.4 1.1 1.2 1.2 1.1
    7f b Barracuda (as in A)
    8e b Sauteed Myconid / Myconid Soup        4500 | 1200/300/100/900 | 1200/100/300/900 | 1.2 1.1 1.2 1.4 1.1
    8f b Worms / Gelatinous Worm Soup          3500 | 800/300/200/300 | 1000/200/300/200 | 1.4 1.1 1.2 1.2 1.1
    93 b Demon Heart                          10000 | 2000/900/300/400 | 2000/300/900/400 | 1.2 1.1 1.2 1.4 1.1
    96 b Wyvern Steak / Soup                   4500 | 1600/200/600/300 | 1600/600/200/300 | 1.4 1.1 1.2 1.2 1.1
    97 b Red Dragon Steak / Stew              15000 | 3400/1800/1000/1500 | 3400/1000/1800/1500 | 1.2 1.1 1.2 1.4 1.1

### 12.2 Times and limits

- Game frames: main food landing (pan state 2) about 180; seasoning flight about 82; bubble locked 60 after each landing
  (+0x3bec); a stir (pan state 4) 110..145; pan emptying after serving (state 6) about 148; an NPC eats about 256. A
  dish takes at least about 640..780.
- A seasoning may be thrown while the main food or another seasoning still flies (0x38d910 / 0x38cdf0 / 0x38ebe1: its
  bit is set on landing), not during a stir (pan CanTouch needs state != 4).
- For a non-pad cursor the engine's smoothing (0x398fe0 / 0x571de0) is capped at 20 px a frame; writing the position
  +0x3f0 / +0x3f4 as well as the target is not.

### 12.3 The bot's pot rules (`camp_bots.cpp`, replaces "own pan first, one free per human")

- `watch_pots()` records who put the main food into each pot (`g_pot[].by`, until the pot is empty). One pot is kept free
  per human who is not cooking: the one they last cooked in, at first the leftmost.
- A bot whose pot gets a human's food takes any other free pot, the leftmost included (`LOST pot .. moves to pot ..`);
  if there is none it waits, longest wait first.
- Takeover: if a human uses more than one pot, a bot without one takes a pot of his that no human hand has moved on,
  clicked or carried toward for 180 frames (`kUnattended`), and cooks on from what is in it (seasoning bits = pan+0x3bb8,
  bit item - 0x71). He keeps the pot he touched last. A click by him makes the bot yield as usual.
- A human click on a pot, or a dish let go of for a human, holds the bot off for 120 frames (`kPotHold`), counted only while
  the dish can be clicked (pan state 0 / 3, nothing falling in, bubble lock +0x3bec <= 0); 20 (`kBurnHold`) if it would burn
  within 150. A moving or closed (+0x38f8: button / finger down) hand on it: for as long as it moves or is closed
  (+ 90 frames). Then the bot goes on with its dish.
- A human who keeps a bot's dish in the hand for more than 60 frames counts as using that pot: the bot starts another dish
  in a free pot (leftmost included) and resumes the old one once it is back and the new one is served.
- Speed: one block of constants at the top, `DCP_BOT_SPEED` scales them. On top, the player's pace `DCP_BOT_COOK_SPEED=25..200` (percent of the tuned pace, launcher
  slider "Ally cooking speed", default 100; `cook_speed_percent` / `cook_frames` in camp_bots.h) scales every tuned step and the
  short rests (yield, failed step, no food, hand empty); the timeouts and the game-time rules (kLastDish, kPotHold, ...) stay.
  Host / offline only: a guest drives no slot, so its own setting does nothing. Food choice:
  `main_score()` = score reachable with this camp's seasonings, then the sum of the four buffs, read from the food records;
  also decides between free pots. `kTaste` can override single mains (empty).
- DCP_DEV_CAMP_LOG=1 wrote to unbuffered stderr, about 1 ms a line (1.8..2.9 ms a frame, worst 14..31); now collected and
  written twice a second.

### 12.4 Online (two copies on one PC, local lobby, 2026-12-07)

- Runs: host with bots + a release 1.3 guest who does nothing; + a fork guest (bots off) cooking by script, without delay
  and with DCP_NET_DELAY_MS=90 on both; + a fork guest with bots on; a fork host with bots off + a guest with bots on; guest
  process killed mid-camp. A release 1.3 host and a 1.3 guest who cooks were not run (no camp trigger / no `@x,y` there).
- F8 from town keeps the party: the guest takes slot 1 (the first ally goes), the two other allies stay NPCs.
- Slot type (+0x2288) on a machine: 0 = its own hero, and on the host the NPCs; 1 = remote: on the host a guest's hero, on a
  guest the host's hero and all the NPCs. Flags +0x228c: bit 0 NPC, bit 1 ([0xc15b20+4]) the hero of a guest who left.
  0x27190 (type == 0) is the send argument of the handlers, not a gate: called for a remote slot they send nothing.
- `camp_bots.cpp` counts every occupied non-NPC slot as a human (a remote one too) and drives an NPC slot only if its type is
  0 and bit 1 is clear. Something a bot let go of for a guest is given with SendRequest 0x37d850 (food state 9, then 0 with op 1).
- The game drops whatever the hero of a guest who left holds (0x37e820: bit 1 and type 0), about 10 s after the process
  is gone; a bot there can carry nothing, so the bots leave that slot alone.
- Scores, dishes per plate, pot stages and seasoning bits were the same on both machines in every full run; both reached the next
  round. With the 1.3 guest the camp results and HP agreed too.
- A release 1.3 guest sees the NPC hands: their cursors are not hidden (+0x38cc = 0) and CMD_CURSOR_MOVE with +0x127 = 1 shows
  them. They trail the host's a little (smoothing capped at 20 px a frame); held items mostly sit at the hand.
