# Vita 1.09: camp cooking (for the cooking bots on Mobile)

US eboot `update109.elf` (PCSE00019), all from its disassembly unless marked (run) = seen in a run of the desktop Mobile
build on 2026-12-07. What the pieces do is in `camp_cooking.md` (PS4); this file only maps it. The Vita camp code is the
same source compiled for Thumb: same functions in the same order, same state / request / item numbers, same jump tables.
Struct offsets differ (32-bit pointers); interface vtable slots are PS4 / 2. User: `android-port/src/hle/camp_bots.cpp`.
Asian eboot: none of these addresses are in the region table, the bots stay off there.

## Context and slots

| what | PS4 | Vita |
|---|---|---|
| game context | `[0xc1dc40]` | `[0x817eeaa4]` |
| flag masks (dwords) | 0xc15b20 | 0x8183e684: +0 NPC slot, +4 guest left, +0xc Act "go" bit, +0x4c cleared first |
| ctx: platform sys / PlayerMgr = GameServer / Act / ObjMgr | +0x78 / +0x80 / +0x88 / +0x90 | +0x58 / +0x5c / +0x60 / +0x64 |
| ctx: window mgr / view info / frame counter | +0xa8 / +0xb8 / - | +0x70 / +0x78 / +0xbc |
| my slot / host slot (s8) | ps+0x168f0 / f1 | ps+0xb490 / +0xb491 (IsHost 0x810283c0 -> 0x81391dc8) |
| slot i: type (0 local, 1 remote, -1 vacant) / flags | pm+0x2288 / 0x228c, stride 0x23b0 | pm+0x2258 / +0x225c, stride 0x23ac |
| slot occupied / human | 0x27190 / 0x271a0 | 0x810294e6 / 0x810294fc |
| ObjMgr: object vector (begin, end) | om+0xa0, 0x20-byte entries, object +8 | om+0x68, 0x10-byte entries, object +4 |
| cursor i / camp sysobj | om+0x1a0+0x20i / +0x240 | om+0xe8+0x10i (0x811c5b8a) / om+0x138 |
| touch dispatcher (not run for NPC slots) | 0x2b8b00 | 0x811c5ba0 |
| rest timer | `[wm+0x738]`+0x610, paused +0x614 | `[wm+0x3b4]`+0x4b0, paused +0x4b4 (0x81379ab4, IsZero 0x81308ebc); starts at 5999 (run) |

## Objects

| field | PS4 | Vita |
|---|---|---|
| state u8 / AI | +0x103 / +0x9b8 | +0x98 / +0x7fc |
| held part / position f32 x, y / touch interface | +0x3e8 / +0x3f0 / +0x430 | +0x300 / +0x304 / +0x340 |
| subtype s32 (0.. bubble, 4.. dish, 8.. pan, 12.. plate, 16.. food) | +0x7b8 | +0x628 |
| kind (2 = CampObj) / item & 0x1ffffff | +0x2980 / +0x29c4 | +0x2170 / +0x21b4 |
| link u16 / stage s8 / cook timer s32 | +0x38c0 / c2 / c4 | +0x2db8 / +0x2dba / +0x2dbc |
| food: target pan id u16; pan: seasoning bits u32 | +0x3bb8 | +0x3028 (ApplyRequest 0x8129d326) |
| bubble: button rects f32 x0 y0 x1 y1, flip / serve | +0x3bbc / +0x3bd0 | +0x302c / +0x3040 (OnClick 0x81294570) |
| bubble: lock s32, > 0 = does not open | +0x3bec | +0x305c (Hover 0x812943fe) |
| object id | 0x6a4b0(ai) | 0x8105c708(ai) = s16 `[ai+0x50]`+0x6c (entity vtable 0x817710dc, getter 0x81470ca0) |

Classes (vtable object, vptr = +8): base 0x81742008, bubble 0x81742ae4, dish 0x817435c0, pan 0x817440a8, plate 0x81744b84,
food 0x81745664. Interface vptrs (value at obj+0x340): bubble 0x8174353c, dish 0x81744024, pan 0x81744b00, plate 0x817455e0,
food 0x817460c8. Interface slots: +0xc CanTouch(if, p), +0x20 OnClick(if, p, vec2*), +0x24 Hover(if, p, vec2*),
+0x34 HeldOver(if, p, target obj+0x300), +0x38 HeldClick(if, p, target obj+0x300 or 0), +0x3c attach, +0x40 release.

Handlers: CanTouch 0x81292d26 -> vt+0x26c; food OnClick 0x8129d03c, Hover 0x8129cfa4, HeldOver 0x8129d15a, HeldClick
0x8129d256; bubble OnClick 0x81294570, Hover 0x812943ac (opens, state 0xc, only from pan state 3, one try every 4
frames); pan Hover 0x812992fc; plate OnClick 0x8129afba, Hover 0x8129ad1e; dish HeldClick 0x8129594e.

## AIs and commands

| what | PS4 | Vita |
|---|---|---|
| state bytes, level 0 / 1 | ai+0x5b / +0x5c | +0x3c / +0x3d (SetState 0x813e8550; "entered" 0x813e8896 clears bit 0x800 of +0x30) |
| Camp AI: vptr / update / cooking | 0xb02060 / - / 0xaa, 0 | 0x81741ae8 / 0x81290ae2 / 0xaa, 0 |
| Camp AI: hover ids (s16 per player) | +0xae0 | +0x9fc |
| CampObj AI: vptr, execute, ApplyRequest | - | 0x81746154, 0x8129d79a, 0x8129d326 |
| AI vtable: IsOwner / Send(ai, cmd, 1, 1) / GetId | +0x150 / +0x160 / - | +0x9c / +0xa4 / +0xd8 |
| SendRequest(ai, state, send, player, op, link obj) | 0x37d850 | 0x8128fbdc (op and link on the stack) |
| NPC auto-eat | 0x37d792 | 0x81290fc0 (inside the Camp AI update) |
| command ctor (cmd, id) / end | 0xffd50 / - | 0x810a0b66 / vptr = 0x81607538, 0x81391792 |
| CMD_CURSOR_MOVE | vptr 0xb11670: +0x11c x, y, +0x124 grip, +0x127 moved | vptr 0x817495ac, 0x130 bytes: +0x118 x, y, +0x120 grip, +0x123 moved, +0x124 vec2, +0x12c (built at 0x812a15a8) |
| CMD_CURSOR_CLICK | - | vptr 0x81749600 |

Generic command offsets = PS4 - 4. Cursor: AI vptr 0x81749084, click latch AI+0xa44 (PS4 +0xb18), update 0x812a126e,
execute 0x812a192a; object: hidden u8 +0x2dc4 (PS4 +0x38cc), visible count s32 +0x2dd4 (+0x38dc), grip u8 +0x2df0
(+0x38f8), target f32 +0x2df4 / +0x2df8 (+0x38fc / +0x3900), held +0x2e04 (+0x3910). Show 0x8129fa8a, Hide 0x8129fa9e.

## Data

- Food record: 0x8103fee4(item): item table 0x817d8bac (0x1c bytes, 0x294 entries) +4 == 0x15, +8 = index < 0x28 -> food
  table 0x817e3480, 0x54 bytes, same fields as PS4 (+4 score, +8 / +0x1c buffs, +0x30 stage frames, +0x3c respawn, +0x40 factors).
- Food layout 0x81292e94(obj): 0x3c-byte record, hit rect ints at +0x28..+0x34.
- Hit rects (world, int x0 y0 x1 y1): pan i 0x815be36c + 0x10 i, plate i 0x815be3ac + 0x10 i. The PC's aim points are inside.
- Camera: CamIndex 0x8107351c(ctx, c) = c < 0x2b ? c + `[ctx+0x54]` * 0x2b : c; CamXform 0x813caa92(out, dst, src, in). World
  to cursor: dst = CamIndex(0x28), src = CamIndex(`[[ctx+0x78]+0x330]`). Cursor space is 1280 x 720, centre 0,0 (run), so the
  PC's pixel distances hold.

## Act (the hook, the dev trigger)

Act update 0x812d0de2 switches on the mode byte Act+0x3c (tbb at 0x812d0f24); mode 2 (play) = **0x812c41ec**, PS4 0x428ef0.
Hook: `bl 0x813e8896` at **0x812c41fa** (r0 = Act, r1 = 1; the result is overwritten by the next instruction, its only effect
is clearing bit 0x800 of Act+0x30). Act fields: round +0xcc (PS4 +0x108; 9 town, 11..13 camps), flags +0xb0 (PS4 +0xec),
labyrinth run +0x78 (PS4 +0xa4). Scene request: **0x81031bf0(GameServer, name, -1, 0, [sp] 0)** = PS4 0x32250, as the Tutorial
start 0x812a8c6a. Names: "round/Camp_A.brb" 0x815bea60, B 0x815bea74, C 0x815bea88.
