# Own camera + shared fight lock on the Vita 1.09 eboot (port map for Android)

Target: `update109.elf` (fixed-address Thumb-2, text 0x81000000..0x81772664, data 0x81773000). Source of
truth for the behaviour: `port/src/hle/own_camera.cpp` and `notes/map/wide_camera.md` sections 8..12.9 (PS4 Pro).
Tags: **(asm)** read in capstone on update109.elf (and the PS4 side), **(inferred)** from
structure / call shape, **(unverified)** guess.

Every address here was read on `update109.elf` (1.09), not the 1.06 `update.elf` (text end 0x817b7784). Vtables live in
the text segment, so data references were scanned in both segments.

## 1. Summary

Everything the PC patch touches exists on 1.09 with the same design: the camera sysobj is command-driven (SendDiffs
builds commands 1, 2, 3, 5, 6 and sends them through NetObj::Send; only OnObjectCommand applies them), the section
group is the same `DcBSGItem_ScrollCheck` state machine (wait / run / end, lease renew through SetLimitA/B, live-enemy
count, host-only 0x9ca send), and the gate inputs (net flags + slot table, Act round/stage, player records, local test,
IsHost) all have 1:1 equivalents. All patch sites were found and their bytes read.

Differences that change the patch shape (all asm):
- **AIUpdate has one player loop, not two.** PS4 0x372845 / 0x372b25 are a compiler-unswitched copy of one loop; on
  1.09 it is a single loop with the `r14b` condition inside: **one site, 0x8128bc46**.
- **PlayerBounds** (0x8128a98c) has one validity loop (0x8128aa02, `flags & 2` tested inside) and a rect loop that
  fetches each *marked* player again through the getter (0x8128aae2). Filtering 0x8128aa02 is enough (an unmarked
  player is skipped by the rect loop); 0x8128aae2 may be filtered too, it handles NULL (`beq.w` to the loop end).
- **SetLimitB is a plain `bl`** (0x812f3306) followed by the epilogue, not a tail jump.
- **NetObj::Send is `ldr.w r2,[rX,#0xa8] ; blx r2`** (6 bytes, `blx r2` alone is 2 bytes): see 4.3 for the two patch
  shapes.
- **OnObjectCommand entry** is `push {r4,lr} ; cbnz r1,...` (4 bytes, the cbnz is PC-relative): a relay must
  re-encode it.
- Command type word is at `cmd+0xc` (PS4 `cmd+0x10`).

Rating: **careful** (not high effort). Every hook is a 4-byte BL/BLX or B.W replacement in range of the code cave;
the Android runner already has the two building blocks (BLX into an ARM `svc` stub, and `Cpu::call` from an SVC
handler back into guest code, used by the qsort comparator). Missing on Android: an SVC hook registry, the side
datagram channel (type 7), a vblank counter accessor, and a cave allocator shared with skip_offers (section 6).

## 2. PS4 -> Vita 1.09 table

### 2.1 Globals and the gate inputs
| item | PS4 Pro | Vita 1.09 | conf. | evidence |
|---|---|---|---|---|
| game sys (VM) pointer | `[0xc1dc40]` (array of 4) | **`[0x817eeaa4]`** (array of 4; getter `0x810729c6` = `[0]`, `0x810729b8` = `[i]`) | asm | ctor `0x81072fa4` (= PS4 0x7c590) stores `this` into the first free of 4 slots at 0x817eeaa4 (0x8107305a..0x81073076) |
| sys +0x78 psys (NetCtrl sys) | +0x78 | **+0x58** (alloc 0xb610, ctor 0x813946e6) | asm | ctor 0x81073092; vita_join_109.md "Sys = [[0x817eeaa4]+0x58]" |
| sys +0x80 GameServer | +0x80 | **+0x5c** (alloc 0x9070, ctor 0x8102ef2e) | asm | ctor 0x8107310a; group state 0 passes `[sys+0x5c]` to IsHost (0x812f337e) |
| sys +0x88 Act | +0x88 | **+0x60** (alloc 0xa03c, ctor 0x812d0818) | asm | ctor 0x81073126; `0x812c8904([sys+0x60])` = PS4 0x43bed0 |
| sys +0x90 player/object manager | +0x90 | **+0x64** (alloc 0x3f8, ctor 0x811c6204) | asm | ctor 0x81073192; count passes `[sys+0x64]` to the id lookup 0x811ca626 |
| sys +0xc0 ViewCamera | +0xc0 | **+0x7c** (alloc 0x338, ctor 0x81015c56) | asm | ctor 0x810730d2; lease renew / in-view read `[sys+0x7c]` |
| psys flags & net mask | `psys+0x16908 & [0xc15b20]` | **`psys+0xb4a8 & [0x8183e684]`** | asm | slot recompute 0x81393472 (= PS4 a06c0): iface `+0xb4b0` vt+0x6c (= PS4 +0x16910 vt+0xf0) -> or / bic the mask `[0x8183e684]` into `+0xb4a8` (0x813934a2..0x813934c8) |
| NetCtrl slot table | `psys+0x16918 + 0x1c*i`, 0xff unused | **`psys+0xb4b4 + 0x1c*i`** (dword), 0xff unused | asm | 0x81393526 / 0x81393580..0x81393598 (`cmp r2,#0xff`) |
| my slot (rx log only) | `psys+0x168f0` | `psys+0xb490` (byte) | asm (join map) + inferred | vita_join_109.md |
| local mask global | `[0xc15b20]` (+0x2c = player flag mask) | **`[0x8183e684]`** (+0x2c likewise) | asm | local test 0x810294fc; PlayerBounds 0x8128aa14..0x8128aa22 `[0x8183e684+0x2c] & player+0x680` (= PS4 +0x810) |
| Act round | Act+0x108 (9 = Town00) | **Act+0xcc** | asm | 0x812c8904: `cmp [r0+0xcc],9 ; [r0+0xb4]==0` = PS4 0x43bed0 |
| Act stage | Act+0xf0 | **Act+0xb4** | asm | same; PlayerBounds compares `player+0x654` with `[Act+0xb4]` (0x8128a9c4, 0x8128aa36) |
| GameServer player record i | `[gs+0x80] + 0xa8 + 0x23b0*i` | **`[gs+0x5c] + 0x7c + 0x23ac*i`** (i < 4) | asm | 0x8119b48c..0x8119b494 `mla r0, r7, #0x23ac, gs ; adds r0,#0x7c ; bl 0x810294fc` |
| local-player test | `0x271a0(rec)`: kind `+0x21e0 == 0`, `!(+0x21e4 & mask)` | **`0x810294fc(rec)`**: kind **`+0x21dc`** == 0 (and != -1), `!(+0x21e0 & [0x8183e684])` | asm | 0x810294fc..0x81029524. Index byte `+0x21d8` != 0xff = `0x81029526` (= PS4 0x271c0 / +0x21dc) |
| IsHost | `0x26220(GameServer)` (vt+0x178 -> 0x9ffa0) | **`0x810283c0(GameServer)`** (vt+0xb0 -> 0x81391dc8) | asm | same shape; called in group state 0 at 0x812f3380 |
| player getter | `0x2c4a00(mgr, i)` = `[mgr+0x120+0x20*i]`, 0 for i > 3 | **`0x811c6cb4(mgr, i)`** = `[mgr+0xa8+0x10*i]`, 0 for i < 0 or > 3 | asm | 155 callers; actor vector `mgr+0x68..+0x6c` (0x10-byte entries, actor at +4) as PS4 +0xa0..+0xa8 (0x20, +8) |
| player valid (state) | `0x28fcc0`: `int8 p+0x103 > int8 0x82` | **`0x8119b3ba`**: `p+0x98` not in {0x80, 0x81, 0x82} (same set) | asm | |
| player stage | p+0x7e4 | **p+0x654** | asm | PlayerBounds 0x8128aa36, AIUpdate 0x8128bc9c |
| player x / prev x / vx | +0x3f0 / +0x3fc / +0x408 | **+0x304 / +0x310 / +0x31c** | asm | AIUpdate 0x8128bcd6..0x8128bcde, PlayerBounds 0x8128aa5c; y = +0x308 (inferred, = PS4 +0x3f4) |
| player flags | +0x810 | +0x680 | asm | as above |
| spawner id on an actor | actor+0x2a04 | actor+0x21f4 | asm | 0x811ca636..0x811ca640 |

### 2.2 ViewCamera
| field / function | PS4 | Vita 1.09 | conf. | evidence |
|---|---|---|---|---|
| view L / R (float) | +0x9c / +0xa4 | **+0x7c / +0x84** | asm | getters 0x8101522e / 0x81015220 (PS4 0x11390 / 0x113a0) |
| view A / B (float) | +0xb0 / +0xb8 | **+0x90 / +0x98** | asm | getters 0x81016112 / 0x81016120 (PS4 0x113b0 / 0x113c0) |
| sentinel pair | +0xa0 / +0xa8 | +0x80 / +0x88 | asm | in-view test 0x812f2d82..0x812f2ddc (+/-100000.0) |
| lease limit left / right (int) | +0xcc / +0xd0 | **+0xac / +0xb0** | asm | |
| lease timer | +0xd4 (30) | **+0xb4** (30) | asm | |
| SetLimitA / SetLimitB | 0x113f0 / 0x11410 | **0x8101616a / 0x81016176** (`movs r2,#0x1e ; str.w r1,[r0,#0xac/#0xb0] ; str.w r2,[r0,#0xb4]`) | asm | only caller: lease renew 0x812f3184 |
| GetLimitA / GetLimitB | 0x11430 / 0x11440 | 0x81016182 / 0x81016188 | asm | 15 / 15 callers |
| lease active (`+0xd4 > 0`) | 0x11450 | 0x81012f50 | asm | |
| lease tick (decrement, reset to -/+10,000,000, end flag +0xb8) | inside 0x11890 (118ac..118d7) | 0x810151e4 | asm | "no lease" = 10,000,000 as on PS4 |
| +0x70 pos, +0xc4 zoom | +0x70 / +0xc4 | not mapped (the patch does not use them; +0x50 / +0xa4 by the uniform -0x20 shift, unverified) | - | |

### 2.3 Camera sysobj (`DcAI_SysObj_Camera`)
Ctor **0x8128d54e** (name 0x815be330 at 0x8128d7d0), primary vtable **0x817408c8** (block 0x817408c0). Camera-only
slots: +0x84 = command factory 0x8128deae (types 0..6, command ctor 0x810a0b66, vtables type0 0x81740df0, 1 0x81740e40,
2 0x81740e90, 3 0x81740ee4, 4 0x81740f34, 5/6 0x81740f84), +0x8c = OnObjectCommand, +0x124 = 0x8128a298, and
+0x20c..+0x22c = 0x8128b778, 0x8128c8f0, 0x8128ca84, 0x8128cbfe, 0x8128ce2e, 0x8128d022, 0x8128d0ac, 0x8128d284,
0x8128d38a (asm). Object fields (asm): applied values +0x9ac.. (PS4 +0xa70), wanted values +0x9ec.. (PS4 +0xab0),
attached object `[cam+0x1a4]` (PS4 +0x1e0) with pos +0x6f0..+0x6f8 (PS4 +0x880..), player manager `[cam+0xcc]` inside
AIUpdate's frame (`fp`).

| PS4 | Vita 1.09 | role | conf. |
|---|---|---|---|
| 0x3721a0 AIUpdate | **0x8128b778** (vt+0x20c, size 0x1178) | camera AI; calls 0x8128b24a x2, 0x8128b6a6, PlayerBounds at 0x8128ba56, lease clamp 0x8128c52a..0x8128c5a2 | asm (call sequence matches 3722ae..3737c1 one-for-one) |
| 0x374be0 PlayerBounds | **0x8128a98c** (7 callers) | union rect of valid players; `(r0 = out rect, r1 = obj, r2 = flags)` | asm |
| 0x373a00 | 0x8128b24a | frame / zoom fit (callers AIUpdate x2, 0x8128d284) | asm |
| 0x373e60 | 0x8128b6a6 | (not patched on the PC either) | asm |
| 0x376190 | 0x8128d022 (vt+0x220) | camera caller of PlayerBounds | asm |
| 0x376510 | 0x8128d284 (vt+0x228) | | inferred |
| 0x371a30 OnObjectCommand | **0x8128e02a** (vt+0x8c) | type `ldrsh [cmd+0xc]`, tbh 0..6: 0 -> 0x8107ff0e (PS4 0xca2e0), 1 cmd+0xb4.. -> `[cam+0x1a4]+0x6f0..` and cmd+0x118.. -> +0x9ac..+0x9b4, 2 -> +0x9b8..+0x9c0, 3 -> +0x9c4/+0x9c8, 4 word cmd+0x116 -> +0x9dc, 5 -> +0x9d4 (abs), 6 -> +0x9d8 (abs); > 6 -> 0x81087cb2 (PS4 0xcda50); returns 1 / 0 | asm |
| 0x371ca0 SendDiffs | **0x81289ea8** (caller 0x8128a24a = PS4 0x371ba0) | five commands, same order as PS4: types 1, 2, 3, 5, 6 | asm |
| NetObj::Send (`vt+0x168`) | **`vt+0xa8`** = 0x8108af46 -> 0x8105c52a; uses only r0 (obj), r1 (cmd) | | asm |
| non-camera PlayerBounds callers 0x168330 / 0x2211c0 / 0x2306d0 / 0x302030 | 0x810e4d34 / 0x8115b146 / 0x811672f6 / 0x81201c36 (order not matched one-to-one) | event objects | asm (callers), pairing inferred |

### 2.4 Screen wall, move commit (confirmation only)
| PS4 | Vita 1.09 | conf. | evidence |
|---|---|---|---|
| 0x2b1200 screen wall | **0x811bc01e** | inferred (strong) | identical size 0x65a; reads `[sys+0x7c]` +0x7c / +0x84 with the +/-100000 sentinel, writes x `+0x304` |
| 0x2b1870 (status for players outside the lease) | 0x811bc678 | inferred | next function; GetLimitA/B caller |
| AIUpdate x clamp 0x3734c5..0x373564 | **0x8128c52a..0x8128c5a2** (lease active -> GetA x2 shift left edge, GetB x2 shift right edge; skip branches `0ee0` at 0x8128c54a / 0x8128c582) | asm | same call pattern as PS4 |
| 0xf3b90 move commit | 0x810998bc | inferred | calls GetA x2 / GetB x2 (0x81099afa..0x81099b70), writes x +0x304 |
The lease therefore works the same way: a renew every frame from the running group, a 30-frame timer, and every
reader reads `+0xac/+0xb0` directly, so the PC's "write our own limits each tick via SetLimitA/B" works unchanged.

### 2.5 Section group (`DcBSGItem_ScrollCheck`)
Ctor **0x8147677c** (called from the BSG item parser at 0x81057d4a, case "type 0x21", object **0x274** bytes, PS4
0x368), primary vtable **0x81763474** (block 0x8176346c; secondary pointers at +0x78, +0xb8, +0xd8, +0x158).

| PS4 field | Vita | meaning | conf. |
|---|---|---|---|
| +0x5b..+0x5e | **+0x3c..+0x3f** | state levels (outer +0x3c: 0 wait, 1 run, 2 end; sub-state +0x3d) | asm (SetState 0x813e8550) |
| +0x60.. | +0x40.. | per-level timers (level 1 = +0x44) | asm |
| +0x50 | +0x30 | state flags (enter bit 0x800 << level) | asm |
| +0x20 parent, +0x28 first child, child +0x40 next | **+0x10, +0x14, child +0x20** | item tree | asm (count 0x812f3002) |
| +0x1f0 root / manager | **+0x168** | (vt+0x60 = `[[this+0x168]+0x320]` = sys) | asm |
| **+0x1f8 item id** | **+0x16c** | group identity (child id passed to 0x811ca626) | asm |
| +0x214 x (float), vt+0x2b0 = (int)x | +0x188 float, **vt+0x14c** = 0x81476e38 `(int)[this+0x188]` | base x | asm |
| +0x220 item type | +0x194 | child type 0x23/0x24/0x27/0x0a | asm |
| +0x24e bit 3 | +0x1ae bit 3 | active flag | asm |
| +0x340 / +0x341 | +0x250 / +0x251 | started | asm |
| +0x342 (d2 bit2 "always in view") | +0x252 | | asm (parser 0x81057dcc) |
| **+0x344 / +0x348 range** | **+0x254 / +0x258** | | asm (parser 0x81057d64 / 0x81057d6c) |
| **+0x34c lease** (d2 bit1) | **+0x25c** | | asm |
| +0x34d end-by-count (bit0) | +0x25d | | asm |
| +0x34e no auto end (bit3) | +0x25e | | asm |
| +0x34f use threshold (bit4) | +0x25f | | asm |
| +0x350 | +0x260 | fight entered | asm |
| +0x354 threshold | +0x264 | | asm |
| +0x35c (100) | +0x26c | | asm |
| +0x360 Town00 special | +0x270 | | asm |
| +0x361 random roll | +0x271 | | asm |
| child +0x36f bit 7, child +0x362 & 2 | child +0x27f bit 7, child +0x262 & 2 | count / wake filters | asm |

| PS4 vtable slot | Vita slot | role |
|---|---|---|
| vt+0x60 dispatcher 0x4647e0 | vt+0x28 = 0x812f33b0 | outer state switch |
| vt+0xa0 SetState(level, v) 0x58da30 | vt+0x44 = 0x813e8550 | |
| **vt+0xa8 SetState0(v)** | **vt+0x48** = 0x8146d88c | end = `vt+0x48(this, 2)` |
| vt+0xc0 Update 0x58dab0 | vt+0x54 = 0x813e8a66 | |
| **vt+0xd8 sys** | **vt+0x60** = 0x812df04a | |
| vt+0x280 is-ScrollCheck | vt+0x134 | parent count recursion |
| **vt+0x2b0 base x** | **vt+0x14c** | |
| vt+0x320 wake / vt+0x328 sleep (children) | vt+0x184 / vt+0x188 | |
| vt+0x370 reset 0x464740 | vt+0x1ac = 0x812f30e4 | |

| PS4 function | Vita 1.09 | role | conf. |
|---|---|---|---|
| 0x4647e0 | 0x812f33b0 | dispatcher (state 0 -> 0x812f330e, 1 -> 0x812f3184, 2 -> wake children) | asm |
| **0x464870** state 0 | **0x812f330e** | on enter: clear +0x1ae bit3, children vt+0x188, `+0x270 = 0x812c8904(Act)`; else in-view -> `0x81012f50([sys+0x7c])`, IsHost -> `0x812d948e(root)` + `0x812de5f2(root)` (**sends 0x9ca**: `movw r1,#0x9ca` at 0x812de608), `+0x250 = 1, +0x251 = 0, vt+0x48(1)` | asm |
| **0x464b90** in-view | **0x812f2d62** | `+0x252` -> 1; ViewCamera sentinel -> 0; overlap of `[x+0x254, x+0x258]` with L/R/A/B; `+0x270` | asm |
| **0x464970** state 1 + lease renew | **0x812f3184** | sub-state +0x3d 0 (spawn wait: wake children, 0x812f2eca or timeout) / 1 (fight: count, end); then lease | asm |
| **0x464e30** live-enemy count | **0x812f3002** | parent count if parent vt+0x134, then type-0x23 children (direct or under a 0x0a child) with actor found by id (0x811ca626) and `0x8119a608(a,0) == 0` and `0x8119a5b8(a) > 0` | asm |
| 0x464cd0 spawn complete | 0x812f2eca | | asm (call site) |
| 0x58dbc0 / 0x58dbe0 enter test-and-clear | 0x813e8896 / 0x813e88be | | asm |
| 0x43bed0 Town00 test | 0x812c8904 | | asm |
| 0x4477c0 / 0x44d6c0 | 0x812d948e (`root+0x38c = root+0x388`) / 0x812de5f2 (send 0x9ca) | | asm |
| 0x26220 IsHost | 0x810283c0 | | asm |

The overlap test is the same predicate as PS4 0x464b90 (asm, 0x812f2e20..0x812f2e5a), written with lo = x+0x254,
hi = x+0x258, L/R/A/B = int view +0x7c/+0x84/+0x90/+0x98: true if `(lo > A && lo <= L) || (hi < B && hi >= R) ||
(lo <= L && hi >= R) || (lo >= L && hi <= R) || +0x270`; PS4's second clause `!(lo > L && B <= hi) && hi >= R` is the
union of the Vita's second and third. So `overlaps()` in own_camera.cpp ports unchanged (field offsets aside).

## 3. Fight-lock control flow on 1.09 (asm, 0x812f3184)
```
r7 = group, r4 = sys (vt+0x60)            ; 0x812f3188..0x812f3190
sub-state +0x3d == 0: wake children, 0x812f2eca(r7) -> vt+0x44(1,1); timeout +0x44 >= 0x8146c1b4(60,n)*10 -> vt+0x44(1,1)
sub-state +0x3d == 1: enter -> +0x260 = 1
   if (+0x25d || +0x25f): thr = +0x25f ? +0x264 : 0 ; end = (0x812f3002(r7) <= thr)    <- count call 0x812f32ac
   else end = 1
   if (!+0x25e && end) vt+0x48(r7, 2)                                                    <- 0x812f32c6..0x812f32ce
lease (any sub-state): if (+0x25c && (r4 = [sys+0x7c])):
   r5 = vt+0x14c(r7) + [r7+0x254] ; r6 = vt+0x14c(r7) + [r7+0x258]
   bl 0x8101616a (r0 = r4, r1 = r5)                                                      <- 0x812f32fe
   bl 0x81016176 (r0 = r4, r1 = r6)                                                      <- 0x812f3306
   pop.w {r4-r8, pc}
```

## 4. Patch sites (bytes as in update109.elf, little-endian halfword order)

All sites are halfword aligned and within +-16 MiB of the cave at 0x81772700.. (the farthest, 0x8128a14a, is
~5.1 MiB away), so every 4-byte replacement can be `bl`/`b.w` to a Thumb relay or `blx` straight to an ARM
`svc #n ; bx lr` stub. "BL ok" = a 4-byte BL/BLX at the site replaces exactly one complete instruction (or two
complete 16-bit ones) that is not a branch target.

### 4.1 Player filter (PS4 `cam_player`)
| PS4 site | Vita site | original | registers at the call | BL ok | notes |
|---|---|---|---|---|---|
| 0x374c7a, 0x374d7a (PlayerBounds validity loops) | **0x8128aa02** | `3c f7 57 f9` = `bl 0x811c6cb4` | r0 = fp = mgr, r1 = r7 = i; PlayerBounds' caller return address = **`[sp, #0x4c]`** (push.w 9 regs 0x24 + vpush 4 s-regs 0x10 + sub 0x1c; LR is the last pushed word) | yes | the one validity loop (flags & 2 inside) |
| (rect loop; no PS4 equivalent) | 0x8128aae2 | `3c f7 e7 f8` = `bl 0x811c6cb4` | r0 = fp, r1 = r7; `[sp,#0x4c]` again | yes | optional: only reached for players the first loop marked |
| 0x372845, 0x372b25 (AIUpdate) | **0x8128bc46** | `3b f7 35 f8` = `bl 0x811c6cb4` | r0 = `[fp+0xcc]` = mgr, r1 = r5 = i | yes | one site for both PS4 sites; caller = camera always |

Camera-caller test (PS4: return address inside 0x370f00..0x377000): on 1.09 the camera callers' return addresses
are exactly **0x8128b30b** (0x8128b24a, call at 0x8128b306), **0x8128ba5b** (AIUpdate, call at 0x8128ba56) and
**0x8128d041** (0x8128d022, call at 0x8128d03c); event callers return to 0x810e4e37, 0x8115b269, 0x81167493,
0x81201d69 (asm). Prefer the exact set; a range would be about [0x81289b00, 0x8128e200) (inferred extent of the
camera class code).

### 4.2 OnObjectCommand (PS4 `rx_mute`, entry 0x371a30)
| Vita site | original | shape |
|---|---|---|
| **0x8128e02a** (entry) | `10 b5 09 b9` = `push {r4, lr} ; cbnz r1, 0x8128e032` (then `00 20 9c e0` = `movs r0,#0 ; b 0x8128e16c`) | `b.w relay` (4 bytes, replaces both 16-bit instructions). Relay: `push {r4,lr}` ; `cbz r1, ret0` ; ask the host (r0 = cam, r1 = cmd, type = s16 `[r1+0xc]`) ; drop -> `movs r0,#1 ; pop {r4,pc}` ; else `b.w 0x8128e032` (the type load `ldrsh.w r2,[r1,#0xc]`). ret0: `movs r0,#0 ; pop {r4,pc}`. The "unhooked entry" for the local apply is the same relay entered after the ask (or a second 3-instruction copy: `push {r4,lr} ; cbz r1,ret0 ; b.w 0x8128e032`). r2 / r3 are free at the entry (loaded before any read). |

### 4.3 SendDiffs NetObj::Send sites (PS4 `own_send`, `call [rax+0x168]`)
r0 = r5 = camera at every site; the function is `vt+0xa8`; Send reads only r0, r1.
| # / type | PS4 | Vita bytes | cmd reg | patch shape |
|---|---|---|---|---|
| 1 / type 1 | 0x371d98 | 0x81289fb2 `d2 f8 a8 20` (`ldr.w r2,[r2,#0xa8]`, r2 = vtable from `ldr r2,[r5]` 0x81289fae) + 0x81289fb6 `90 47` (`blx r2`) | r1 = r7 (set at 0x81289fb0) | `bl hook` at 0x81289fb2 + `00 bf` nop at 0x81289fb6; hook: fn = `[r2+0xa8]` |
| 2 / type 2 | 0x371e3c | 0x8128a08e `d2 f8 a8 20` + 0x8128a092 `90 47` | r1 = r7 (0x8128a08c) | as #1 |
| 3 / type 3 | 0x371eeb | 0x8128a14a `d2 f8 a8 20` + 0x8128a14e `90 47` | r1 = r8 (0x8128a140), r2 = `[r5]` (0x8128a13c) | as #1 |
| 4 / type 5 | 0x371f51 | 0x8128a1aa `d1 f8 a8 20` (`ldr.w r2,[r1,#0xa8]`, r1 = vtable) + 0x8128a1ae `39 1c` (`adds r1,r7,#0`) + 0x8128a1b0 `90 47` | r1 = r7 | `bl hook` over 0x8128a1ae..0x8128a1b1 (`adds` + `blx`); hook: r1 = r7, fn = r2 |
| 5 / type 6 | 0x371fb8 | 0x8128a20c `d1 f8 a8 20` + 0x8128a210 `31 1c` (`adds r1,r6,#0`) + 0x8128a212 `90 47` | r1 = r6 | `bl hook` over 0x8128a210..0x8128a213; hook: r1 = r6, fn = r2 |
Each command is a stack object (`sp+0x35c`, `sp+0x238`, ...) destroyed by 0x81391792 right after the send, so the
local apply (OnObjectCommand on the same `cmd`) must happen inside the hook, as on the PC.

### 4.4 Fight lock
| PS4 site | Vita site | original | registers | BL ok |
|---|---|---|---|---|
| 0x4648ea `call 0x464b90` (in-view) | **0x812f335e** | `ff f7 00 fd` = `bl 0x812f2d62` | r0 = r4 = group; result in r0 (`cmp r0,#0 ; beq`) | yes |
| 0x464944 (lock started, dev probe) | 0x812f3398 | `01 20` `movs r0,#1` (then `strb.w r0,[r4,#0x250]` 0x812f339e) | r4 = group | (observe only) |
| 0x464ae2 `call 0x464e30` (count) | **0x812f32ac** | `ff f7 a9 fe` = `bl 0x812f3002` | r0 = r7 = group; compared with r6 (threshold) | yes |
| 0x464b06 `call [rax+0xa8]` (end, 1 -> 2) | 0x812f32c6..0x812f32ce | `39 68 38 1c 8a 6c 02 21 90 47` = `ldr r1,[r7] ; adds r0,r7,#0 ; ldr r2,[r1,#0x48] ; movs r1,#2 ; blx r2` | r7 = group | (observe only; `bl` over `movs r1,#2 ; blx r2` possible) |
| 0x464b53 `call 0x113f0` (SetLimitA) | **0x812f32fe** | `22 f5 34 ff` = `bl 0x8101616a` | r0 = r4 = ViewCamera, r1 = r5 = left, **group = r7** (PS4 r15) | yes |
| 0x464b65 `jmp 0x11410` (SetLimitB) | **0x812f3306** | `22 f5 36 ff` = `bl 0x81016176` (not a tail jump; next `bd e8 f0 81` pop.w) | r0 = r4, r1 = r6 = right, r7 = group | yes |

### 4.5 What the host handlers read / call (Vita constants for own_camera.cpp)
- `gs = [0x817eeaa4]`; `ps = [gs+0x58]`; online = `[ps+0xb4a8] & [0x8183e684]` and >= 2 slots with `[ps+0xb4b4+0x1c*i] != 0xff`.
- `act = [gs+0x60]`: round `[act+0xcc]`, stage `[act+0xb4]`.
- `player(i) = [[gs+0x64] + 0xa8 + 0x10*i]`; valid = `u8 p+0x98` not 0x80..0x82 and `p+0x654 == stage`; x `f32 p+0x304`.
- `record(i) = [gs+0x5c] + 0x7c + 0x23ac*i`; local = `0x810294fc(record)` (or `+0x21dc == 0 && !(+0x21e0 & [0x8183e684])`).
- `is_host = 0x810283c0([sys+0x5c])` (guest call), sys = group `vt+0x60` (or gs).
- view rect = int of `f32 vc+0x7c / +0x84 / +0x90 / +0x98`, `vc = [sys+0x7c]`; lease on = `vc+0xb4 > 0`, limits `vc+0xac / +0xb0`.
- group: id `+0x16c`, outer state `u8 +0x3c` (1 = running), range `+0x254 / +0x258` + base `(int) f32 +0x188` (= vt+0x14c),
  `+0x270`; count = guest `0x812f3002(grp)`; end = guest `[[grp]+0x48](grp, 2)`; SetLimitA / B = guest
  `0x8101616a / 0x81016176(vc, v)`; unhooked in-view = guest `0x812f2d62(grp)`.

## 5. Functions read (count: 44)
State / item base: 0x813e8550, 0x813e89ca, 0x813e8896, 0x813e88be, 0x813e8a66, 0x8146d88c, 0x812df04a, 0x81476e38.
ScrollCheck: 0x8147677c, 0x81057d30.. (parser case), 0x812f33b0, 0x812f330e, 0x812f3184, 0x812f2d62, 0x812f3002,
0x812f2eca (site), 0x812f30e4, 0x812f3160, 0x812c8904, 0x812d948e, 0x812de5f2. ViewCamera: 0x8101616a, 0x81016176,
0x81016182, 0x81016188, 0x81012f50, 0x81016112, 0x81016120, 0x8101522e, 0x81015220, 0x810151e4. Sys / net:
0x810729b8, 0x810729c6, 0x81072fa4, 0x81393472, 0x810283c0, 0x810294fc, 0x81029526, 0x8119b46c, 0x8119b3ba,
0x811c6cb4, 0x811ca626. Camera: 0x8128d54e, 0x8128deae, 0x8128e02a, 0x81289ea8, 0x8128a98c, 0x8128b778,
0x8108af46 / 0x8105c52a. Wall / commit (headers only): 0x811bc01e, 0x810998bc.

## 6. Android hosting survey (read-only)

**Can a patched BL reach a host C++ callback that reads guest memory and calls guest functions back? Yes, with
small additions.**
- Mechanism already in use by the game itself: import calls are `blx imm` from Thumb into ARM stubs that the runner
  rewrites as `svc #i ; bx lr` (`guest/module.h` `patch_import_stubs`). A hook stub is the same thing at a new
  address with a new number: a patched site `blx <ARM stub>` (4 bytes, Thumb BLX T2: target 4-aligned, H bit 0;
  `enc32` in skip_offers only emits BL / B.W, a BLX variant is a one-line change) lands in `CallSVC`, returns with
  `bx lr` to the Thumb caller.
- Calling back: `Cpu::call(fn, {args})` runs a guest function on a child core of the same host thread with the
  current guest stack (below sp) and returns r0; used today from an SVC handler by the libc qsort comparator
  (`hle/libc.cpp:559`), NGS (`ngs.cpp:552`) and NP callbacks (`np.cpp:252`). Count (0x812f3002), SetLimitA/B,
  `vt+0x48(2)`, IsHost (0x810283c0), the unhooked in-view (0x812f2d62), Send and the unhooked OnObjectCommand all take
  only core-register arguments, so `call` covers them. Guest memory: `cpu.mem().read<T>()` / `ptr()`.
- Registers: the handler sees r0..r12, sp, lr (`cpu.reg(i)`), can set r0 (and r2 for the RX relay's verdict) and
  leaves the rest; at BL sites r0-r3, ip, lr are caller-saved anyway.

**Missing:**
1. A hook SVC range: `Hle::on_svc` faults for `imm >= imports.size()` ("not an import stub",
   `guest/hle.cpp:255`) and `cpu.cpp` CallSVC special-cases only 0xfffffe / 0xffffff. Needs e.g. a registry for
   `svc #0xf00000+k` dispatched before the import check (no per-thread counting needed).
2. Cave sharing: the skip_offers warning uses 0x81772700..0x81772880 and refuses to install unless the **whole**
   0x81772700..0x81773000 is zero, so a camera installer that runs first would disable it. Either install camera stubs
   after skip_offers into 0x81772880.. (0x780 bytes left, enough: 6-7 ARM `svc` stubs of 8 bytes + two Thumb relays)
   or make both check only their own sub-ranges.
3. The patches must go in before the guest first runs (skip_offers does this from `mobile_run` main, line 299);
   patching later would need a JIT cache invalidation.
4. Side datagrams: the Android net copy has no type 7 (`net/udp_carrier.cpp:25` enum ends at `kPing = 6`; no
   `send_side`, no `Event::Side`, no `Carrier::on_side`/`send_side` in `carrier.h`, no `rudp::side_broadcast` /
   `set_side_handler`). Today an incoming type-7 datagram from a connected peer passes the header and session checks,
   updates `last_rx_ms` and `probe()`, then hits `default: break` (line 489): **silently dropped, harmless** (it only
   counts as liveness). So a PC host sending OCW1 datagrams to an Android guest is safe; the port needs the PC's
   kSide path copied (PC `udp_carrier.cpp:27/184/576/731`, `rudp.h:46..52`).
5. A vblank counter for the 6-vblank cadence and the log: `vcount_now()` exists in `hle/display.cpp:34` but is
   file-local.
6. Thread safety as on the PC: side datagrams arrive on the carrier thread, hooks run on the game's guest thread
   (camera AIUpdate and ScrollCheck update are assumed to share one guest thread, as on the PS4: unverified).
7. Cost: the player-getter hook runs ~12 times a frame; it should read `[mgr+0xa8+0x10*i]` itself rather than
   `call` the original. The in-view hook can also compute the original result in C++ (section 2.5 predicate, base x
   from `+0x188`) instead of one child-core call per waiting group per frame.

## 7. Open items
- The RX relay's "local apply" path and the SendDiffs gate at 0x81289ece (`0x812cedfe([sys+0x60])` nonzero skips the
  diffs) were not traced further; the PS4 had an equivalent mode test (0x371ba0 / sys+0x140), not mapped here.
- Pairing of the four non-camera PlayerBounds callers with the PS4 event objects (not needed for the filter).
- ViewCamera +0x70 / +0xc4 (pos / zoom) not mapped (only the PC's log uses neither).
- 0x811bc01e (wall) and 0x810998bc (move commit) identified by size / call pattern / fields, not read through.
- Whether camera AIUpdate and the section-group update run on the same guest thread on 1.09 (needed for the
  unlocked group list on the PC side; unverified).
- Cross-play: a PS4 Pro host and a Vita guest use the same item ids (`.brb` ids, `+0x16c` / `+0x1f8`) only if the
  1.09 round trees match the Pro's (inferred; vita_cmds_109.md shows the command tables match, the `.brb` files were
  not compared).

## 8. Implementation (Android, 2026-11-02)
`android-port/src/hle/own_camera.{h,cpp}` (port of `port/src/hle/own_camera.cpp`, same log prefixes `own_camera:`,
`OWNCAM`, `OWNCAM-LOCK`, `OWNCAM-RX`), installed from `mobile_run` main right after skip_offers / confirm_button.
- **Host hooks**: `guest/hle.h` `hle_register_hook` hands out `svc #0xf00000+k`; `Hle::on_svc` dispatches that range
  before the import check. Eight ARM stubs `svc #n ; bx lr` at **0x81772880..0x817728c0**, Thumb relays from
  0x817728c0 (~0x48 bytes). skip_offers now zero-checks only its own 0x81772700..0x81772880; own_camera checks
  0x81772880..0x81773000. Shared assembler: `hle/thumb_asm.h` (BL / B.W / BLX T2 to ARM, cbz, b, literal pool).
- **Sites** (all byte-checked, plus the getter 0x811c6cb4, the base-x 0x81476e38 and the local test 0x810294fc whose
  logic is done in C++; any mismatch = nothing installed), patched bytes re-read in capstone after install:
  0x8128aa02 / 0x8128bc46 `blx` player stubs (C++ getter; PlayerBounds caller = `[sp+0x4c]`, camera set
  0x8128b30b / 0x8128ba5b / 0x8128d041); 0x8128e02a `b.w` RX relay (`push {r4,lr} ; cbz r1 ; blx S_RX (r2 = drop) ;
  b.w 0x8128e032`) and an unhooked copy for the local apply; 0x81289fb2 / 0x8128a08e / 0x8128a14a `bl SEND_A ; nop`,
  0x8128a1ae `bl SEND_5`, 0x8128a210 `bl SEND_6` (relay: replayed instruction, `push {r4-r6,lr}`, `blx r2` = Send,
  `blx S_LOCAL`, then the unhooked OnObjectCommand on the same command); 0x812f335e / 0x812f32ac / 0x812f32fe /
  0x812f3306 `blx` in-view / count / SetLimitA / SetLimitB stubs. Guest calls back through `Cpu::call` (0x812f2d62,
  0x812f3002, 0x8101616a / 0x81016176, 0x810283c0 IsHost cached per vblank, group vt+0x60 / vt+0x48).
- Cadences use the wall-clock vblank counter (`hle::vblank_count`) with "next due" scheduling (hooks run at the game's
  frame rate, not every vblank): hello every 30 vblanks, lock datagram every 6, `DCP_OWN_CAMERA_LOG=N` every N.
- Side datagrams: `android-port/src/net` got the PC's type 7 path unchanged (`Carrier::kSideMax` 512, `send_side`,
  `CarrierSink::on_side`, `rudp::set_side_handler` / `side_broadcast` / `side_peers`); test in `tests/test_net.cpp`.
- Launcher: Online page checkbox "Separate cameras when I host" (online.ini `own_camera`, default on) ->
  `--no-own-camera` -> `DCP_OWN_CAMERA=0`. Dev: `DCP_OWN_CAMERA_INSTALL=0` patches nothing (A/B).
- **Verified on Windows (two headless mobile_run, local dcp_lobby)**: both report
  `own_camera: separate cameras on for this room`; in the Lost Woods (round 5, stage 0) the gate holds on both
  (`gate 1 online 1`), each machine's own player is local (host P1, guest P2, guest flags 0x41), players of the
  other machine are filtered (~20k), queued camera commands 1/2/3/5/6 dropped and own SendDiffs commands applied
  locally (`local` grows), type 4 untouched, no fault. Offline: hooks installed, OWNCAM lines show `gate 0`.
- **Not verified**: the fight lock at run time (no section group started in the scripted runs: players stood at the
  stage start), a guest held at the lease edge, the hooks-on-one-thread question (no "second guest thread" line in
  the online runs, which is weak evidence), cross-play with a PC peer, and the picture itself (headless runs).
  Group ids: the id is `record id + stage base` from the `.brb` (PS4 12.2), and Vita <-> Pro cross-play already
  relies on the same ids for spawns (actor +0x21f4 / +0x2a04, command 0x9c5), so the lock should share across
  platforms (inferred, not compared at run time).
