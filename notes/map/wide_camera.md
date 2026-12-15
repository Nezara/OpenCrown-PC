# Wide camera in online adventures

Method: capstone only (a scan over every function for `mov r,[x+0xc0]` followed by
bounds/pos reads, and for callers of the ViewCamera accessors). No Ghidra. Claims marked asm / inferred / unverified.
Builds on `town_split.md` (3.5, 4.2).

## 1. Summary

- Rating: **needs high effort / careful** for the full design. The *view* half (own camera follows local players) is
  routine and already designed in `town_split.md` (hooks at 0x374c7a / 0x374d7a). The hard half is that the ViewCamera
  rectangle (`sys+0xc0 +0x9c..+0xa8`) is read **directly by ~60 functions**, most of them enemy / object AI that use it
  as "is on screen" (gameplay). With a wide per-machine view the host's and guest's meaning of "on screen" diverge
  everywhere at once. The shared "gameplay rectangle" therefore cannot be a camera hook alone: it has to be a second
  rectangle that replaces the bounds for the GAMEPLAY readers (below), while VIEW readers keep the real one.
- Good news: nearly all readers go through two tiny accessors and one getter, which are single patch points:
  `ViewCamera::Left 0x11390` (int bounds+0x9c), `Right 0x113a0` (+0xa4), `Top 0x113b0` (+0xb0 - see note), `Bottom 0x113c0`
  (+0xb8), `CenterX 0x113d0` ((0x9c+0xa4)*0.5), `GetScrollLimitA/B 0x11430 / 0x11440` (+0xcc / +0xd0, settable via
  0x113f0 / 0x11410, which also set +0xd4 = 30 as a timer). Callers: Left 25, Right 23, CenterX 35, Limit 18/12. (asm)
  The remaining direct readers (list in 2) read +0x70/+0x74 (pos), +0x9c..+0xa8 (bounds) or +0xc4 (zoom) inline.
- I did **not** find a player screen-edge clamp that reads the ViewCamera. No function that touches player-only fields
  (`+0x7e4` stage idx, `vt+0xde0`) also reads the view bounds, and the 11 functions that both iterate players
  (0x28fcc0 / 0x2c4a00 / 0x28c090 callers) and read the camera are camera/stage code (0x3721a0, 0x375690, 0x376310),
  the net executor (0x2b9d0), background layers (0x74aa0, 0x76540, 0x3b4510) or enemy/HUD code (0xdab30, 0x1e1c10,
  0x236880, 0x33a570). So the "soft wall" is probably implemented elsewhere - either through the camera sysobj state
  (+0xa70..0xb30) by a path I did not enumerate (access through `[obj+0x998]->+0x220 -> 0x281ae0` camera getter), or as
  stage collision data. **Open, highest priority** (see 6).

## 2. Readers (who reads sys+0xc0 / camera sysobj)

How the view camera is reached (asm): `obj->vt+0xd8` returns "sys" (also `0x281620(obj)` = `[[obj+0x998]+0x20]`);
ViewCamera = `sys+0xc0`. Camera sysobj (`DcAI_SysObj_Camera`) = `0x281ae0([[obj+0x998]+0x220])`, used with
`0x3760e0(cam, mode)` (set camera mode/event id, mode table 0x74bd60) and `0x376950/0x376920` (read mode, byte `cam+0x5b`
mapped through table 0x74bd90; `cam+0xafd` flag). Act = `obj->vt+0xd0` (+0x88 stage object, `+0xf0` stage idx, +0x90
player manager, +0xb0/+0xb8 other managers).

### GAMEPLAY readers (found)

| Address | What it does | Evidence |
|---|---|---|
| 0x374be0 `Camera::PlayerBounds` | union of player positions in the current stage; ext callers 0x168330, 0x2211c0, 0x2306d0, 0x302030 (not 0x3721a0 etc.) | asm |
| 0x302030 (string `SLEEP_FLOOR`) and 0x2211c0 | scripted/event objects: use PlayerBounds to place/time an object (door / floor transition style) and call `0x3760e0(cam, 6)` to switch the camera mode; 0x302030 also writes obj pos from stored `+0x870..878` | asm, role inferred |
| 0x2306d0, 0x168330 | other PlayerBounds users; 0x168330 also calls 0x373e60 | asm (role unverified) |
| 0x373e60 | "is any of players 0..3 hitbox outside the view rect (bounds +0x9c..+0xa8)?" returns bool; clears cam+0xafd. Called by AIUpdate 0x3721a0, 0x376510, 0x168330 | asm |
| 0x3721a0 `Camera::AIUpdate`, 0x373a00 ComputeFrame, 0x375170, 0x375530, 0x375690, 0x376310, 0x376770, 0x465020 | the camera's own target/zoom logic; clamps to bounds, uses +0x70/+0x74/+0xc4. 0x376770 writes the view pos +0x70/+0x74 and an object's pos from cam+0xa70 (snap, "cut") | asm |
| 0x200880 (+ caller 0x200860) | follower/pet AI (owner at `+0x1e0`): compares owner x with view left/right (`0x11390/0x113a0` + margin constants) and sets owner `+0x420` (-1.0); spawns/teleports next to owner when owner is off-screen | asm, role inferred |
| 0xf4b90 / 0xf4a50 (caller of 0xf4a50 is 0xf4b90) | owner x vs view pos +0x70, same idea | asm |
| 0x1118b0 | object step using view pos +0x70 | asm (role unverified) |
| ~45 further AI/vtable methods that call `0x11390 / 0x113a0 / 0x113d0` (all take `this+0x1e0` owner and `this+0x3f0` pos): 0x1659e0, 0x1cca00, 0x1d0190, 0x1e9d30, 0x1efc40, 0x20ea90, 0x211220, 0x211550, 0x21b3f0, 0x224330, 0x235d10, 0x275a50, 0x276ed0, 0x2dbb40, 0x31e2b0, 0x3d3350, 0x3d40f0, 0x3fb8d0, 0x415f20, 0x454380, 0x4d88b0, 0x74310, 0xf2240, 0xf4260, 0xf6160, 0xf6540, 0xf7580, 0x121f40, 0x1237e0, 0x162200, 0x1686c0, 0x169190, 0x169a30, 0x16a6c0, 0x1749d0, 0x2615d0, 0x262ee0, 0x270c50, 0x3049c0, 0x31f7a0, 0x3ec4c0, 0x3f5180, 0x3fb7b0, 0x3fdaf0, 0x3fe5b0, 0x3ffad0, 0x4096d0, 0x423400, 0x4b8840 | enemy / projectile / effect AI: almost all are "am I on screen / spawn at screen edge / despawn off screen" (inferred from the accessor pairs; classification per function not done) |
| 0x41510 (called only from `GameServer::ExecCommand` 0x2b9d0), cmd cases at 0x41c10, 0x43204, 0x433f5 | per-command handlers that place effects at view centre `(left + (right-left)*k)` and call 0x47d3a0 / 0x47d1c0 (spawn / hit-test) | asm; also reads view in 0x2b9d0 itself at 0x2efca (pos +0x70/+0x74) |
| 0x23e5c0 | spawns an effect at (obj x, bounds top +0xa0 ...) | asm |
| 0x39a610 (caller 0x39ad80) | uses +0x80/+0x84 (view screen size?) in a direction-normalised effect | asm (role unverified) |
| 0x3d3350 | reads view pos +0x70 and camera-sysobj state `+0xab0` | asm |
| 0x4d8eb0 | enemy/object logic with `0x4adce0()` getter; reads `[x+0xc0]` and `0x11450` (`ViewCamera.timer +0xd4 > 0`) | asm |

### VIEW readers

| Address | What it does |
|---|---|
| 0x74aa0, 0x76540 (strings `Stage2`, `Stage0Layer`), caller 0x72bf0 | parallax / stage layers, read bounds and `0x11430/0x11440` and `0x113d0` |
| 0x3b4510 (strings `bgparts`, `bgfloor`, `layer_main`, `tutomsg_last`) | stage background parts incl. zoom +0xc4 |
| (moved to GAMEPLAY, see section 8: 0x464b90 is not a background cull) | | 
| 0x339f50, 0x339c40, 0x33a570, 0x33bc30, 0x33c1f0 (callers 0x1e1c10, 0x33a0a0, 0x33bc10, 0x1e1b80, 0x33c1c0) | tile/layer grid: visible cell range = (bounds - obj pos) / cell size, clamped by `this+0x38c0` (two shorts) | 
| 0x2b1200 (caller 0x2b1860), 0x320790, 0x366230, 0x371180, 0x375860 | misc: bounds / zoom reads in camera-adjacent and render helpers (role unverified) |
| 0x42ddc0, 0x3a69e0 | big UI/scene functions reading zoom +0xc4 (likely draw) (unverified) |
| 0x577110 | not ViewCamera: field +0xc0 of another struct (false positive) |

Note on bounds: `+0x9c..+0xa8` are the view rectangle in world units derived from pos and zoom by ViewCamera::Update
(0x10ac0 / 0x110b0 via 0x11890). So every "bounds" reader sees the *local* view; with a wider local view the gameplay
meaning (spawn triggers, off-screen sleep) would change only if the readers use the same ViewCamera object. This is the
patch lever: give gameplay readers a second, host-owned rectangle by redirecting the accessors (below).

### Patch levers (design implications)

1. Redirect accessors `0x11390 / 0x113a0 / 0x113b0 / 0x113c0 / 0x113d0` (each 8-29 bytes) to the **gameplay rectangle**
   for the GAMEPLAY callers, and leave VIEW callers (74aa0, 76540, 3b4510, 464b90, 339f50 family) on the real rectangle.
   Since the accessors take `this` = ViewCamera, the redirect has to be per call site (hook the call, or split by caller
   address) - a global change would also change drawing. Cheapest: a second ViewCamera-shaped struct whose pointer is
   substituted at the `sys+0xc0` load of each GAMEPLAY function (the `mov r,[x+0xc0]` sites in 2 are known).
2. The inline readers (pos +0x70/+0x74, zoom +0xc4, bounds) are listed above; none of the GAMEPLAY ones depends on
   anything except this struct (inferred).
3. `PlayerBounds` (0x374be0) is already a clean "union of player positions in the stage" - a natural source for the
   shared host-owned rectangle (compute it from all four players, which is what every machine does today).

## 3. Authority of the camera sysobj online

- `Camera::AIUpdate 0x3721a0` has **no IsHost / mirror guard** in the part read (first ~100 instructions): it runs on
  every machine; the gates read were `0x440170(Act+0x88)` (stage flag; true if `[Act+0x90]+0x90 & flag(0xc15b20+0x2c)` else
  `0x47a230`), `0x438bb0` (stage state == 0xf) and `0x4b01e0` lookups. (asm)
- `0x371ba0` (post-update): `0xef4f0` (big per-state switch, jump table 0x6e6540, value saved), then
  `if byte[cam+0xb2c]==0 and !(byte[Act+0x140] & 1): 0x371ca0 (SendDiffs)`, then `0x372000`, then it applies
  zoom to the ViewCamera `+0xc4`. So `Act+0x140 bit0` is read on **Act** (`vt+0xd0` result), not the camera. (asm)
- `0x371ca0 SendDiffs`: first gate `0x43d5a0(Act+0x88)` = (`stage+0x108 == 9 && stage+0xf0 == 2`, i.e. a specific stage
  state) - if true it skips the countdown at `cam+0xb54`; then compares tracked pairs `+0xab0` vs `+0xa70` etc. and sends
  sub-commands through `obj->vt+0x168`. No IsHost test inside. (asm)
- **Who sets `Act+0x140 bit0`: not found.** A byte/dword store scan over the whole image for `[reg+0x140]` finds 23 stores
  (none obviously on Act); a read scan finds the same field tested with mask 3 in `0x1d0f60 / 0x1d0fb0 / 0x1d1000`
  (siblings of enemy/boss AI methods) and mask 2 in `0x483cb0`. Plausible meaning: "replay/demo or mirror mode", set
  through a flags helper I did not locate. (unverified)
- Net effect (inferred): all machines run the camera AI and all try to send diffs; which copy wins is decided by the
  NetObj layer (object owner = creator) - town_split question 1 remains unanswered by asm. The cheap experiment from
  `town_split.md` T0/T1 (log pos +0x70 and rect from 0x374be0 on both machines) answers it at runtime.

## 4. Off-screen enemies: update / replication

- No evidence of a global "off-screen entities do not update" pass in the object manager: the ~45 enemy/effect methods
  that read view left/right do so **inside their own update** (spawn at edge, despawn / suppress when outside), i.e. the
  gating is per-AI, not in the scheduler. (inferred from call patterns; per-function role unverified)
- `ExecCommand 0x2b9d0` runs requests only on the host (`IsHost`), so enemy-spawn *commands* are host decisions; their
  screen-relative positions are computed in the command handlers (0x41510) from the **executing machine's** view rect, so
  the host's local view defines edge spawns - with a host-wide rectangle those readers should use the shared rectangle.
- Replication of enemies: not examined (spawn/AI objects are net objects; no skip-if-offscreen check found in
  `0x371ca0` or `0x2b9d0`). (unverified)

## 5. Reusable position placement

- Stage start: `Act::Mode4_SetupScene 0x42b470`, step `STEP_SETUP_RESPAWN` (string ref 0x42bf86): calls `0x2c4e10`
  (iterates the stage entity array at `[ObjMgr+0xa0 .. +0xa8]`, stride 0x20, pointer at +8, and calls `0xd79a0` on each
  sysobj from `0x281ae0`) which iterates entries of the matching stage (`byte[entry+0x17] == stage idx`, `vt+0x30 == 1`)
  and calls `0xc3110` (-> `0xbcf60`, `0xbcf90`; also called by `0x6a400`). This looks like "place spawn points / players
  at stage start" (inferred, not read in detail).
- Net: `DC_GAMESERVERCMD_RESPAWN_REQUEST` (serializer 0x35990) and `_RESPAWN_NOTIFY` (0x35a60) - a host-validated respawn
  command pair; its executor in `ExecCommand` is not located yet. A pull-in that reuses it would put the player at the
  respawn point rather than at a requested position (unverified).
- Direct position write: player/actor position is Vec3 at `obj+0x3f0 / +0x3f4 / +0x3f8` (asm; used all over, e.g. 0x376770,
  0x221241, 0x302030 write it directly). A pull-in can simply write these three floats on the local player (and rely on
  the normal position replication) - exact replication field for players not read (unverified).
- Door/scene transitions: `RequestSetupScene 0x30c70` and `DC_SCENEMANCMD_SETUP_SCENE` (0x4355f0) carry the stage index;
  `town_split.md` documents that path (moves all members).

## 6. Function table

| Address | Proposed name | Role | Conf |
|---|---|---|---|
| 0x11390 / 0x113a0 | `ViewCamera::GetLeft/Right` | int(bounds+0x9c / +0xa4) | asm |
| 0x113b0 / 0x113c0 | `ViewCamera::GetTop/Bottom` (names unsure: +0xb0 / +0xb8) | int | asm |
| 0x113d0 | `ViewCamera::GetCenterX` | (0x9c+0xa4)*0.5 | asm |
| 0x113f0 / 0x11410 / 0x11430 / 0x11440 | `ViewCamera::SetLimitA/B`, `GetLimitA/B` | +0xcc/+0xd0, sets timer +0xd4 = 30 | asm |
| 0x11450 | `ViewCamera::IsLimitTimerActive` | `+0xd4 > 0` | asm |
| 0x281620 / 0x281ae0 | `Obj::GetSys` / `Sys::GetCameraObj` | `[[obj+0x998]+0x20]` / camera sysobj from `[Act+0x220]` | asm / inferred |
| 0x3760e0 | `Camera::SetModeEvent(cam, id)` | table 0x74bd60 | inferred |
| 0x376950 / 0x376920 | `Camera::GetMode` / `IsModeFree` | `cam+0x5b` via table 0x74bd90 | asm |
| 0x373e60 | `Camera::AnyPlayerOutsideView` | tests players 0..3 hitboxes against view bounds | asm |
| 0x376770 | `Camera::SnapToTarget` | writes view pos from cam+0xa70 and object pos | asm |
| 0x200880 | follower AI (off-screen catch-up) | view-edge compare | inferred |
| 0x41510 | `GameServer::ExecCommandImpl` (21-case switch) | places effects at view centre | asm |
| 0x464b90 | `SectionGroup::IsInView` | GAMEPLAY: decides child activation (section 8) | asm |
| 0x2c4e10 / 0xd79a0 / 0xc3110 | stage-start respawn placement chain | `STEP_SETUP_RESPAWN` | inferred |
| 0x35990 / 0x35a60 | RESPAWN_REQUEST / NOTIFY serializers | | asm (strings) |

## 7. Open questions (priority)

1. **Player screen-edge clamp**: not found. Next steps: (a) dump all stores to player `+0x3f0` (movss with disp 0x3f0
   whose source is a clamped value) in the player class vtable, (b) check the camera sysobj state `+0xa70..0xb30`
   readers outside 0x370f00-0x377000 (they go through `0x281ae0` - scan for `0x281ae0` callers that then read
   `[x+0xa70..]`), (c) runtime: set a breakpoint-style log on the guest when a player is pushed back at the screen edge.
   The enemy-AI `0x11390` family might also be the wall (e.g. wall objects), not tested.
2. Who sets `Act+0x140 bit0` and what it means (replay? mirror?). Stores to Act+0x140 not located statically.
3. Camera sysobj authority (no IsHost guard in AIUpdate / SendDiffs; ownership decided by NetObj).
4. Per-function classification of the ~45 enemy/effect readers (spawn vs sleep vs cull). A script that dumps the compare
   pattern (accessor result vs `this+0x3f0` and the result used) per call site would do it.
5. Exact player respawn / position replication path for the pull-in.


## 8. Second pass (additions and corrections)

### 8.1 Correction: 0x464b90 is a gameplay activation trigger, not a background cull (asm)

Class around `0x4647e0 / 0x464870 / 0x464970 / 0x464b90 / 0x464cd0` (state byte `+0x5c`, children = intrusive list
`this+0x28`, next pointer at child `+0x40`, flag `this+0x24e` bit 3, `this+0x342` disable byte, `this+0x344/+0x348` range
offsets, `vt+0x2b0` = base x):
- `0x464b90` = "does my x-range overlap the **view rect**" via `0x113b0/0x113c0/0x11390/0x113a0` (also returns "in view" when the
  bounds are still the initial sentinel). (asm)
- `0x464870` (state 0 update): if not yet active and `0x464b90` is true -> activates; when it becomes inactive it calls
  `child->vt+0x328` on every child, and `0x464970` calls `child->vt+0x320` on children of type 0x23/0x24/0x27/0x0a.
  So this is the stage's **section / object-group activation by scroll position**: children (enemies / items) are
  woken or put to sleep depending on whether the group's range is inside the *local* view. (asm for the calls; naming inferred)
- `0x464970` is the **only writer of the view scroll limits** (`0x113f0 SetLimitA`, `0x11410 SetLimitB`, +0xcc/+0xd0, timer +0xd4=30). (asm)
- `0x465020` interpolates a value (`this+0x348 -> +0x34c`) by the view x position inside `[x+0x340, x+0x344]` (scroll-driven
  parameter). (asm)
- Consequence: this is exactly the kind of reader the wide camera must feed with the **shared gameplay rectangle**
  (answers section 4: yes, off-screen groups are put to sleep, per-group, using the local view).

### 8.2 Player screen-edge clamp: still not found, what was ruled out

- `0x373e60` callers: `0x3721a0` (AIUpdate), `0x376510`, `0x168330`. In AIUpdate it only clears `cam+0xafd`; in `0x168330`
  (an event object that moves a target to the player union and then sets camera mode 6 via `0x3760e0`) it decides whether
  to give up the event (`0x3760e0(cam,1)`). It writes no player position: **not a wall, not a push-back**. (asm)
- `0x3721a0` loops players (lines 0x372830..0x3729b0) comparing `player+0x3f0 - player+0x3fc` with constants and
  `player+0x408` (velocity); it computes the camera target/zoom fit, no writes to players. (asm)
- External code drives the camera through its sysobj fields: many objects set `cam+0xaec/+0xaf0/+0xaf4` (speed params),
  OR flags into `cam+0xaf8` (flag values from table `0xc15b20`) and set the focus target `cam+0xad4/+0xad8/+0xadc`
  (e.g. 0x13c9e0, 0x245760, 0x2fbf40, 0x2fbfc0, 0x2fc0c0, 0x2fc1a0, 0x3a69e0, 0x3fbc40; the +0xaec/+0xaf4/+0xaf8 triple in
  0x10f530, 0x120f00, 0x163350, 0x176530, 0x2209e0, 0x22f910, 0x253bf0, 0x262990). These are the "camera request" API
  used by bosses / events. (asm; the exact flag meanings unknown)
- `0x2d9c40` (in the DcAI_PiratesManager neighbourhood, 0x2d9730) spawns 6 type-0x6a objects at `limitA/limitB` (3 stacked
  vertically, direction +1/-1) using `0x11430/0x11440`: wall objects at the scroll limits for one event. It is a boss/event
  wall, not the general edge wall. (asm; purpose inferred)
- A scan for functions that touch player-only fields (+0x7e4 / +0x2980 / +0x2c95) together with min/max clamps and view
  reads gave only 0x294670 (HUD-like, calls Cam_Transform 0x5714e0), 0x4b1000, 0x1c3360, 0x3400d0 (not read).
- Working hypothesis (unverified): the left/right "soft wall" is not a view-bounds read in player code. Candidates:
  (a) a collision/obstacle object created per player or per section from the scroll limits (type 0x6a family), (b) the
  tile/collision window functions 0x339c40 / 0x33a570 / 0x33bc30 / 0x33c1f0 (actor-class methods, size 0x38c0+ shorts), whose
  vtable thunks are 0x33a0a0 / 0x33bc10 / 0x1e1b80 / 0x33c1c0 and which compute "visible cell range = (view bounds - pos)/cell"
  for the object itself - possibly the player collision map window. Reading 0x33a570 (3193 B) and 0x1e1c10 is the next step.

### 8.3 Camera authority (asm + inferred)

- The camera sysobj is created by the class factory (`DcAI_SysObj_Camera` ctor 0x370f20, name registered in 0x2bc6c0), with
  `DC_SCENEMANCMD_CREATE_CAMERA` (name getter 0x440eb0) as its create-command id. `AC_STEP_SETUP_CAMERA` (Act state in
  0x4296a0, address 0x42a3d8) runs **on every machine**: it calls `ViewCamera::Init 0x10970(sys+0xc0, act+0x2d8)` locally. (asm)
- `sys+0xc0` ViewCamera is built in the sys constructor 0x7c590 (alongside DcPolyBeamMan, DcVirtualMachine), i.e. one per machine.
- `AIUpdate` and `SendDiffs` carry no host test; `SendDiffs` uses `obj->vt+0x168` = NetObj::Send to all members (`town_split.md`
  sec. 4.1), and `OnObjectCommand` (0x371a30) applies any received sub-command 1..6. Therefore (inferred): **every machine
  runs the camera AI and every machine broadcasts its diffs, last writer wins**; today they agree because all
  machines see the same player union. A per-machine wide camera therefore needs both the RX mute (6.2c) and either TX
  suppression (6.2d) or a host-only rectangle; otherwise the guest's camera deltas move the host camera.
- `sys+0x140`: ctor 0x7c590 zero-initialises `sys+0x138..0x147` (xmm store at +0x138) and stores a pointer at `sys+0x138`.
  The writer of bit0 was **not found** even with whole-image store scans for `[reg+0x140]` (byte/dword/qword, lea). It is
  read with mask 1 in 0x371ba0 and mask 3 in 0x1d0f60 / 0x1d0fb0 / 0x1d1000 (`vt+0xd0` result) - so it is probably a
  scene-wide mode bit set through a helper that writes via a computed address. Open.

### 8.4 Remote player positions (not done)

Not reached in the time box. Lead: object commands go through `OnObjectCommand`-style virtuals (type word at `cmd+0x10`;
see 0x371a30 for the shape); the player class (size > 0x38c0, state byte `+0x103`, stage idx `+0x7e4`) should have the
equivalent receiving virtual that writes `+0x3f0..+0x3f8`. (unverified)


## 9. Arena wall found; no general screen-edge wall found (2026-10-30)

**The player wall is the section "scroll limit" lease, not the view rect (asm).**
- ViewCamera has scroll limits `+0xcc` (left) / `+0xd0` (right), ints, and a lease counter `+0xd4`.
  Setters `0x113f0` / `0x11410` write a limit and set `+0xd4 = 30`. Getters `0x11430` / `0x11440`; `0x11450` = "lease
  active" (`+0xd4 > 0`).
- `ViewCamera::Update 0x11890` (118ac..118d7): decrements `+0xd4` each frame; on the last frame sets `+0xd8 = 1`;
  when the lease is 0 it resets `+0xcc/+0xd0` to -10,000,000 / +10,000,000 (no limit).
- The only setter caller is the stage section/object-group method `0x464970`. While the group is in state 1 (`+0x5c`,
  fight running) and its flag `+0x34c` is set, it renews the lease every frame with
  `[base + +0x344, base + +0x348]` (`base` = `vt+0x2b0`). The fight ends via `vt+0xa8(2)` when `0x464e30` (inferred:
  remaining enemy count) is not above `+0x354`. Activation from state 0 goes through `0x58dbe0` / `0x464cd0`
  (unread; likely "players reached the group").
- **Clamp:** `0xf3b90` (actor move commit; called from `0x2a3550`, a virtual method, no direct callers) clamps the
  new x (both the current and previous x pair) to `[cc, d0]` when the lease is active (f3ec8..f3fb2), then writes
  `+0x3f0..+0x404`. Other lease readers (`0x11450` callers): `0x73fb0`, `0xf40d0`, `0xf55d0`, `0x137540`, `0x1cca00`,
  `0x1e83c0`, `0x1e9610`, `0x235d10`, `0x2b1870`, `0x2e28b0`, `0x4d7dc0`, `0x4d8eb0`, `0x4d93c0`, plus the camera
  (`0x3721a0`, `0x373a00`) and the group (`0x464870`). Unclassified; likely more movers/AI respecting the same wall.
- The camera frame (`0x373a00`, 373de1..373e1f) is also clamped to `[cc, d0]` while the lease is active, so during an
  arena fight both the view and every actor stay inside the arena.

**Consequence for the wide camera (inferred):**
- The "soft wall" the design wants to keep **is** this arena lease. It is already world-space, not screen-space,
  and already host-independent data from the section group. Keeping it unchanged keeps arena behaviour.
- **Pull-in at a locked fight comes almost for free:** when the lease starts, the clamp in `0xf3b90` pushes any
  player outside `[cc, d0]` to the edge on their next move commit. Whether an idle player (no move commit that frame)
  is also clamped is unverified; a pull-in may still need an explicit position write.
- Outside fights the limits are +/-10,000,000: **no player wall found outside arena fights.** Camera zoom appears
  bounded (constants 0.6 / 1.0 / 500.0 at `0x74bb00..0x74bb08` used in `0x373a00`, inferred), so players far apart
  may simply leave the shared view today. Unverified.
- Camera-area functions that write `+0x3f0` (`0x371180`, `0x372000`, `0x376770`) write the camera's own attached
  object (`+0x1e0`) / itself, not players (asm).

**Runtime check that settles it (one minute, local 2-player):** outside any fight, walk P1 right and P2 left as far as
possible. If one stops at the screen edge, a screen wall exists elsewhere (probe `0xf3b90` and the `0x11450`
callers with `DCP_PROBE`); if they leave the screen, there is none. Then start an arena fight with one player far
back and see whether they are pushed in.

## 10. Runtime check (2026-11-01, scripted couch run, no human play)

Setup: one `dcp_run` with two local pads (dev-only: `DCP_INPUT2` scripts pad 1 in `port/src/hle/pad.cpp`;
`DCP_CAMLOG` / `DCP_CAMWATCH` / `DCP_CAMFORCE` in `port/tools/dcp_run/main.cpp`). P2 joins in the inn: P1 opens
Select player, P2 presses OPTIONS, P1 confirms Edwin, P2 creates a hero (story-skip dialog needs a LEFT before CROSS).
Leave tavern, walk right, decline "Go online?", walk on; the portal picks a random stage per run (Old Capital
labyrinth, Bilbaron, forests seen). A stock NPC (P3) joins in the stage.

**A. Screen wall outside fights: yes (runtime + asm).**
- Labyrinth (run s): P1 holds right, P2 holds left from v9200. Camera reaches min zoom 0.600 and stops at the stage's
  left scroll edge (L -1851, R -497.7); P2 stands at -1866, P1 stays at **-527.7 = R - 30.0 for 4000 frames** while
  holding right. Lease 0, limits +/-10,000,000 the whole time. Bilbaron room (run r): same, P1 388.3 = R 418.3 - 30
  for 3000 frames with the "Go!" arrow pointing right (`shots/r/v12600.png`).
- With P2 idle in the open (run u v9480-9590), the camera keeps following P1 at zoom 0.6 and the left screen edge
  **drags P2 along** (4 units/frame, P2 = L + 35 every sample). So nobody leaves the view and the camera never
  stretches past zoom 0.6; it follows the mover and the edge pushes the other player.
- The wall is `0x2b1200` (vtable thunk `0x2b1860`, this -0x3e8), called as `vt+0xf8` for every object of list
  `+0xf8` in the per-frame actor pass `0x3b500` (0x3b5b8, gated by `0x28fcc0` and `vt+0xf0`), for idle players too.
  It reads the **local ViewCamera** bounds `+0x9c / +0xa4` (skips when they are the +/-100000 sentinel), pushes the
  hitbox (`0x582b0(obj+0x120, 3)`) inside with `x += L - box.left + 1e-4` / `x += R - box.right - 1e-4` (setter
  `vt+0x10` at 0x2b143a / 0x2b14f3), clamps x to `[L + 1, R - 1]` (0x2b17e6..0x2b181e) and turns a pushed player
  with velocity `+0x408` in state `0xb0` into a wall bounce (0x2b155e..). Hardware write watch on P1/P2 x confirms
  the 0x2b143d / 0x2b1825 writes at runtime. Section 2 listed it as a VIEW reader ("misc"): it is GAMEPLAY.
- One exception seen (run r, Bilbaron start): P2 (low HP, getting hit) ended ~100 units outside the view while P1
  pushed right; not followed up (knockback / a state that skips the pass is likely).

**B. Arena start with a player far back: pulled in, also when idle (runtime).**
- Natural leases (runs t, v, u): the lease range is about one zoom-0.6 view wide (1342-1357 units) and starts at
  the current view's left edge, so with today's camera nobody is far outside at the start. In run u the lease
  `[-1000, 269]` began at v9596 with idle P2 at -1044.7 (45 outside): the camera frame slid in (L -1084 -> -1000) and
  P2 followed at L + 35.
- Synthetic (run v, `DCP_CAMFORCE=10000,11800,-300,300`: limits written every frame like `0x464970` does): lease
  `[-1122, -522]` with idle P2 (no input) at -1567, 445 outside. P2 is moved in over ~55 frames (-1567, -1528, -1484,
  -1445 ... -1087 = -1122 + 35) with the camera's left edge; every move is written by `0x2b1200` (write at `[rsp]
  0x2b143d`), none by `0xf3b90` or `0x2b1870`. Run u (lease `[-177, 422]`, P2 750 outside): same, ~60 frames.
  P2 then walking left inside the arena stops at the arena edge + 35.
- So the pull-in is: lease -> camera frame clamped to `[cc, d0]` (gradual, 0x373a00) -> view wall `0x2b1200` pushes
  every player (idle or not) into the view. `0x2b1870` (list `+0x118`, `0x3b635`) only toggles player status 0x42 /
  0x14 via `0x2841f0` / `0x283d70` for players outside the lease (asm, effect unread).

**Consequences for the wide-camera design (section 9 bullets):**
- "Soft wall = arena lease": **refuted in part.** The lease is the arena wall, but there is also a general screen wall
  `0x2b1200` on the local view rect. With a wider local view, players get a wider leash; online, each machine clamps
  its own players to its own view. The shared gameplay rectangle must feed `0x2b1200` (patch the `+0x9c/+0xa4` reads
  there, 0x2b1244 / 0x2b1258 / 0x2b1302) or players on different machines get different walls.
- "Pull-in at a locked fight almost free": **confirmed, mechanism corrected.** It comes from the camera clamp plus
  `0x2b1200`, works for idle players, takes about 1 s for 500-750 units. If `0x2b1200` is fed a wide rectangle the
  pull-in only reaches the wide rectangle; the arena itself is enforced by the camera frame, so the gameplay
  rectangle must also be clamped to `[cc, d0]` while the lease is active.
- "No player wall outside fights, players may leave the shared view": **refuted.** Max zoom-out is 0.600 (view about
  1353 units); beyond that the leading player stops at R - 30 (other player against a stage edge or pushing back) or
  drags the other player along.

## 11. Milestone 2 "own view" (2026-11-02, two instances on the mock lobby, no human play)

Code: `port/src/hle/own_camera.{h,cpp}` (installed from `port/tools/dcp_run/main.cpp` after
net_trace; one `target_sources` line in `port/CMakeLists.txt`). Nothing is patched unless `DCP_OWN_CAMERA=1`, so with
the switch unset the game code is byte-identical (source). Dev probe `DCP_CAMSECT=1` (main.cpp, base+0x464944) prints
one `SECT` line per section-group activation.

**11.1 Camera command model (asm + runtime; corrects section 3).**
- SendDiffs `0x371ca0` compares the AI's wanted values (`+0xab0..`, `+0xabc..`, zoom ...) with the applied ones
  (`+0xa70..`, `+0xa7c..`) and for each difference builds a command (ctor `0xffd50`; vtables `0xb00820` type 1,
  `0xb008a8` type 2, `0xb00930` type 3, `0xb00a40` types 5/6) and sends it with `call [rax+0x168]` (NetObj::Send) at
  `0x371d98 / 0x371e3c / 0x371eeb / 0x371f51 / 0x371fb8` (asm). It writes no applied value itself (asm).
- Only OnObjectCommand `0x371a30` (jump table `0x74bc58`) writes the applied values: type 1 `+0xa70..a78` plus the
  attached object `[cam+0x1e0]+0x880..888` from `cmd+0xb8..c0`, type 2 `+0xa7c..`, type 3 `+0xa88/+0xa8c`, type 4 word
  `+0xaa0`, type 5 `+0xa98`, type 6 `+0xa9c` (asm). Type 4 comes only from `0x376980` (called from `0xed200`) (asm).
- Commands are applied later from a queue, never inside the Send call (runtime: an in-send flag around the call never
  saw 0x371a30; no `0x9e980` frame on the stack either). The host applies its own commands; the guest applies the same
  counter stream (`cmd+8`) 2 frames later. The guest's own SendDiffs has no visible effect: its camera is a mirror of
  the host-owned camera (runtime, `DCP_OWN_CAMERA_RXLOG`).
- Consequence: a TX mute (SendDiffs returns at once) freezes the camera on BOTH machines (runtime, run `e1`: view stuck
  at L -809 R 3, zoom 1.0, players stopped by the wall at R-30 / L+20). Filtering the player loops alone changes
  nothing (run `f1`: views identical on both). So the two "mutes" of the brief are not the fix; what is needed is
  "drop the queued stream + apply our own sends locally".

**11.2 Hooks (asm-checked bytes; each site is compared before patching, any mismatch = nothing installed).**
| site | original | patched | what |
|---|---|---|---|
| `0x374c7a`, `0x374d7a` | `e8 81 fd f4 ff`, `e8 81 fc f4 ff` (call `0x2c4a00`) | `e8` -> relay `mov rdx,[rbp+8]` -> `cam_player` | PlayerBounds `0x374be0` "who is valid" loops; caller = 0x374be0's return address, only callers inside `[0x370f00, 0x377000)` (camera: `0x3721a0 / 0x373a00 / 0x376190`) are filtered, event objects (`0x168330`, `0x2211c0`, `0x2306d0`, `0x302030`) are not |
| `0x372845`, `0x372b25` | `e8 b6 21 f5 ff`, `e8 d6 1e f5 ff` | `e8` -> relay `xor edx,edx` -> `cam_player` | AIUpdate `0x3721a0` edge-push / direction-count loops |
| `0x371a30` | `55 48 89 e5 48 85 f6` | `e9 rel32 66 90` | OnObjectCommand: types 1, 2, 3, 5, 6 -> `rx_mute` (drop, return 1); type 0, 4, > 6 and the gate off -> displaced bytes + `jmp 0x371a37` |
| `0x371d98 0x371e3c 0x371eeb 0x371f51 0x371fb8` | `ff 90 68 01 00 00` | `e8 rel32 90` -> relay `mov r8,[rax+0x168]; mov rax,own_send; jmp rax` | `own_send`: calls the original Send slot (still sends), then applies the same command through the unhooked 0x371a30 entry |
`cam_player` returns NULL for a player that is not local while the gate holds, else the original `[ObjMgr+0x120+0x20*i]`.

**11.3 Gate (evaluated on every hook call; asm for the fields, runtime for the values).**
- Local player: the game's own test `0x271a0(record)`, record = `[gs+0x80] + 0xa8 + i*0x23b0`: `dword rec+0x21e0 == 0`
  (control kind: 0 local, 1 remote) and `!(dword rec+0x21e4 & [0xc15b20])`. Runtime: host P1 local / P2 remote, guest
  P2 local / P1 remote (OWNCAM lines). Couch players on one machine all have kind 0, so all count (asm; not run online
  with two pads).
- Online: `psys+0x16908 & [0xc15b20]` (psys = `[gs+0x78]`; runtime host 0x1, guest 0x41, 0 before the join) and at least
  two used slots (`!= 0xff`) in `psys+0x16918 + 0x1c*i`.
- Adventure stage: Act (`[gs+0x88]`) `+0x108` round not 9 (Town00, the game's own `cmp ecx,9` at `0x43bd35`), not -1,
  below 0xff; and at least one local player valid in the stage (`int8 p+0x103 > int8 0x82` as `0x28fcc0`, `p+0x7e4 ==
  Act+0xf0`). A dead / missing local player falls back to the shared behaviour.
- Runtime: gate 0 in town (round 9) on both, 1 from the stage on both (o2/o3 OWNCAM lines). In town with the hooks
  installed the views stay the shared mirror (o2 v3000-5400: host and guest L/R within ~5 units).

**11.4 Test runs** (`run.sh`, scripts `host1/join1`,
`host3/join3`; friends join in town ~v2900, host drags the party through the portal into a random stage ~v5500;
`DCP_CAMLOG=5` = a CAM line every 5 vblanks with view x, L, R, zoom, lease, P1/P2 x).
- `o3` (`DCP_OWN_CAMERA=1`, host walks right 300 frames then LEFT, guest walks RIGHT; runtime): views split and stay
  apart. v7000 host L -2264 R -910.7 (P1 -1725) / guest L -774 R 576 (P2 414); v7600 host -2264..-910.7 (P1 -2308 at the
  stage's left end) / guest 668..1940 (P2 1196); v9200 host -2264..-910.7 / guest 1013..2366. No oscillation: view-centre
  reversals with < 20 units of travel only at the walk start (2-4 units, v6585-6635, zoom settling) and 4 units over
  600 frames at v8230-8805 (guest). Shots `o3/shots/h7500.png` (host: P1 at the left edge, a goblin) vs `j7500.png`
  (guest: P2 at a chest, a different area).
- `b2` (same scripts, `DCP_OWN_CAMERA` unset; runtime): one shared view, identical on both (v7000 both L -486.6 R
  564.6); arena lease from v6800 on both; P1 held at L+30 (-449.8), P2 at R-31 (594) while walking apart. Older
  baseline `b1` (scripts host1/join1): the same.
- `o2` (`DCP_OWN_CAMERA=1`, both walk right, guest later left; runtime): views differ by up to ~1060 units while the
  guest leads (v7000 host -3390..-1783, guest -2464..-857), then both machines enter the same arena and show the same
  lease rectangle. Counters at v9990 (host / guest): queued commands dropped 1185/77/77/0/726/119 (types 1/2/3/4/5/6)
  on both, own sends applied locally 2184 / 2063, type 4 never seen. Shots `o2/shots/h7000.png` vs `j7000.png`.
- Failed designs kept for the record: `e1` (TX + RX mute: camera frozen), `f1` (filter only: still a mirror), `o1`
  (drop only commands with `0x9e980` on the stack: matched nothing; views differed only by ordering luck).

**11.5 Observations for milestone 3 (the gameplay rectangle).**
- **Screen wall vs remote replicas: no position fight (runtime).** `0x2b1200` does not pull a REMOTE player into the
  local view: the host's replica of P2 stayed up to ~1000 units outside the host view (o2 v6805-7445, 129 samples;
  o3 v6900-7700), the guest's replica of P1 likewise (o2 70 samples, o3 the whole walk). Replica direction reversals
  match the owner's one-for-one, about 5 frames later (o2: P2 owner 12 / replica 12, P1 11 / 11), so no rubber-banding
  from the wall. Why the wall skips replicas (actor pass gate `vt+0xf0`, or the net position overwriting it) is not
  read (inferred: one of the two). Each machine's wall now clamps only its own players to its own view (host P1 stops
  at the host view's edge, guest P2 at the guest's).
- **Remote replica lag on the host (runtime, cause not read).** o3: from v6650 the host's replica of P2 slowed to
  ~1.3 then 1.0 unit/frame while the guest's P2 ran at 4/frame; the gap grew to 1520 units (v7200), with a 20-unit
  back-and-forth at v7350-7390, then the replica ran at 4/frame and caught up by ~v7800. The guest's replica of P1
  tracked its owner within 22 units the whole run (no growing gap). o2 showed no such lag. Two stable offsets also seen: replica 12-13.5
  units past the owner while the owner was held by its own machine's wall or lease (o2 v7130-7450 -545.5 vs -559; o3
  1184 vs 1196). Milestone 3 must check whether this lag exists with the shared rectangle (it may be a host-side
  section / collision effect on a player in an area the host has not activated) before blaming the camera.
- **Section groups sleep on the host near the guest (runtime).** `0x464b90` tests the LOCAL view, so activation is
  per machine: o3 host SECT only v6458 (range -2671..-1324); guest also v7011 (-1130..271), v7234 (1454..3067), v7274
  (105..1377), none of which ever activated on the host. o2: the second section activated on the guest at v7082 but on
  the host only at v7488, when the host's own view arrived. Baseline (b1/b2): same frame on both. The host-only spawn
  part is gated by `0x26220` (asm), so enemies around a guest that walked ahead do not spawn: o3 `j7500.png` shows the
  guest alone in the area, `h7500.png` an enemy near the host. Milestone 3 must feed `0x464b90` the union of all
  players' views (or the gameplay rectangle) on the host.
- **Arena lease is per machine and only pulls that machine's players (runtime).** The lease comes from the local
  section activation (o2 guest lease 30 from v7085, host from v7488; o3 guest v7300-7900 with no enemies visible,
  host never). Inside it each machine clamps its own player: o2 v7800-10000 host P1 at -559 = arena R -529 - 30 while
  holding right, guest P2 at -1944 = arena L -1974 + 30 while holding left; the remote replica is not pulled in (o2
  host replica P2 at -545.5 outside the host view up to v7488). Milestone 3: the lease must be host-decided and shared,
  and the pull-in must reach players on every machine (each machine pulls its own local players into the shared
  rectangle).
- With per-machine views the stage scroll limits still apply per machine (o3 host view pinned at the left stage limit
  L -2264 while P1 stood at -2308, 44 units outside its own view; the wall uses the hitbox, see 10.A).

**11.6 Unverified.**
- Couch players plus a remote peer (two local pads on one machine online): asm says all count as local; not run.
- A peer without the feature: the host still sends every command, so a guest without the switch keeps the host's view
  (inferred from 11.1); a host without the switch and a guest with it: not run.
- Type 4 (mode word `+0xaa0`) is left shared; never sent in these runs, so its effect on a split view is unknown.
- `cmd+0xb8..c0` (attached object position for type 1) under local apply: views behave, the object itself was not
  checked.
- The replica lag in 11.5 (cause) and why the wall skips replicas (mechanism).

## 12. Milestone 3 survey: host-decided arena locks (2026-11-02, asm + data, no runtime)

"(asm)" = read in capstone; "(data)" = counted over the dump's `.brb`
files with a `.bsb` walker; "(inferred)" / "(unverified)" as usual.

### 12.1 What the "section group" is (asm + data)
- Class **`DcBSGItem_ScrollCheck`**, BSG stage item **type 0x21**, built in the item parser `0x5d5f0` (case 0x21 =
  `0x5eceb`, jump table `0x6af440`; name string set at `0x5ed6d`). Base ctor `0x44f340` (BSGItem), object 0x368 bytes,
  primary vtable address point `0xba9c30` (block at `0xba9c20`; secondary vtables `+0x3a0` at `this+0xa8`, `+0x4f0` at
  `+0xf0`, `+0x588` at `+0x118`, `+0x5a8` at `+0x1d0`). (asm)
- They live in the **round tree** (`.brb`), not in the art `.bsb` files: 1794 ScrollChecks in 14 of 17 `.brb`
  (0 in `.bsb`; RandomDungeon.brb not walkable). Parents: type 8 (1048), 0x0a Object (438), **0x21 itself** (217
  nested groups), 0x0b State (91). Typical path root 6 -> 7 -> 8 -> 0x21. (data)
- Payload (5 dwords, 0x14 bytes; explains the "0x21: 0x14" size in bsb.md) (asm `5ecf7..5eec3`):

| payload | field | meaning |
|---|---|---|
| d0 | `+0x344` s32 | range left offset from base x (1352/1794 are <= 0) |
| d1 | `+0x348` s32 | range right offset (always > d0) |
| d2 bit0 | `+0x34d` | end-by-count enabled (threshold 0 unless bit4) |
| d2 bit1 | `+0x34c` | **arena lease** (renew `+0xcc/+0xd0` while running) |
| d2 bit2 | `+0x342` | "always in view": `0x464b90` returns true at once |
| d2 bit3 | `+0x34e` | **no auto end** by count (23 items; ended by something else, unread) |
| d2 bit4 | `+0x34f` | use threshold `+0x354` |
| d3 | `+0x354` s32 | enemy-count threshold (0 in 1574 items) |
| d4 | `+0x35c` s32 | 100 in every item (meaning unread) |

Flag values in the data: 3 (526), 4 (511), 0 (504), 7, 0x12, 0xb, 0x16, 1, 0xa, 5, 0x10. (data)

Base-class fields used here (asm, `0x44f340` / `0x5d5f0` tail `61911..61937`): `+0x1f0` owner (BSG tree root /
stage-manager net object, arg 3 of the ctor), **`+0x1f8` item id**, `+0x20` parent item, `+0x28` first child, child
`+0x40` next sibling, `+0x220` item type, `+0x214` x (float; `vt+0x2b0` = `0x64100` = `(int)+0x214`), `+0x2ac` name.

### 12.2 Identity: name groups by the item id `+0x1f8` (asm + data; high)
- id = record id + `stage+0x310` (`0x5d618..5d633`), -1 only when the record has -1; **no ScrollCheck has id -1 and ids
  are unique per file** (data). Positions are NOT unique: e.g. LostWoods repeats the same (x, range) ScrollCheck under
  different type-8 parents (layout variants), so position is no key. Creation order would also work only if both
  machines parse the same tree identically; the id needs nothing beyond the same `.brb` (inferred).
- The game itself uses this id across machines: (a) BSG manager command **0x9c5** (handler `0x447415`) looks an item up
  with **`0x4481c0(mgr, id, root)`** (recursive DFS over `+0x28/+0x40` comparing `+0x1f8`) and calls `item->vt+0x318`;
  (b) enemies carry their spawner item's id at **actor `+0x2a04`** (setter `0x287520`), set from the create command
  field `+0x64` in `0x4366a0` (`436937..436a4c`), the SceneMan::OnCommand create path (`0x4355f0`), so the guest's
  replicas carry the same ids. (asm)
- Lookup from our code: no gs-rooted list found in the time box. Practical routes: (1) hook the `0x464b90` call
  (12.5): every waiting group passes through it once per frame with `this`, giving `this+0x1f8` and `this+0x1f0`
  (root) for free; (2) given the root, `0x4481c0(root, id, root)` (pure read) returns the object for a received id.
  The loader also keeps `stage+0x1c0+type*8` = last item created of each type (not a list). (asm; route 1 recommended)

### 12.3 State machine (asm; high)
Generic hierarchical state machine base (`0x58da30` family): state bytes `+0x5b..+0x5e` (levels 0..3), per-level
frame timers `+0x60..+0x6c`, flags `+0x50` (bit `0x800 << level` = "level just entered", test-and-clear
`0x58dbc0` level 0 / `0x58dbe0` level 1). `vt+0xa0 = 0x58da30 SetState(level, v)` (writes `+0x5b[level]`, zeroes the
timer, sets the enter flag, recursively resets deeper levels to 0); `vt+0xa8 = 0xf860 SetState0(v)`;
`vt+0xc0 = 0x58dab0 Update` loops `vt+0x60(state0)` until the state stops changing (`vt+0xb8 = 0x58da70`).
ScrollCheck `vt+0x60 = 0x4647e0` dispatches on `+0x5b`:
- **`+0x5b = 0` waiting** (`0x464870`): on enter: clear `+0x24e` bit 3, every child `vt+0x328` (sleep, `0x44fcc0`),
  `+0x360 = 0x43bed0(Act)` (Town00 special). Else if **`0x464b90`** (local view overlaps `[x+0x344, x+0x348]`, or
  `+0x342`) -> host only (`0x26220([gs+0x80])`): `0x4477c0(root)` (`root+0x580 = root+0x578`) and `0x44d6c0(root)` =
  **send cmd 0x9ca** through `root->vt+0x168`; then `+0x340 = 1` and `vt+0xa8(1)`. **0 -> 1 happens only here
  (`0x464944..0x464960`) and depends only on the local view.**
- **`+0x5b = 1` running** (`0x464970`), sub-state `+0x5c`:
  - `+0x5c = 0` (spawn wait): on enter (`0x58dbe0`) set `+0x24e` bit 3 and `vt+0x320` (wake, `0x44fc60`) on children of
    type 0x23/0x24/0x27 and 0x0a (unless `+0x362 & 2`). Goes to `+0x5c = 1` (`vt+0xa0(1,1)` at `0x464a77`) when
    `0x464cd0` = "every type-0x23 enemy item child (direct or under a 0x0a child) is in its state 1 and its actor
    exists", or by timeout `+0x64 >= (60 / [0x644ef0]) * 10.0` (about 600 frames; `0x464ac8`). (asm; table meaning
    inferred: frame step)
  - `+0x5c = 1` (fight): on enter `+0x350 = 1`. End: if `0x464e30() <= (+0x34f ? +0x354 : 0)` and `+0x34e == 0` ->
    **`vt+0xa8(2)` at `0x464b06`** (1 -> 2). With `+0x34d = +0x34f = 0` the count is not read at all (eax = 0) and the
    group ends at once unless `+0x34e`. (asm)
  - For any `+0x5c`, while `+0x5b = 1` and `+0x34c`: renew the lease with `[x+0x344, x+0x348]` (`0x464b0c..0x464b65`).
- **`+0x5b = 2` ended** (`0x4647e0` case 2): on enter wake all children (`vt+0x320`). The lease lapses 30 frames later.
- `vt+0x370 = 0x464740` reset: `vt+0xa8(0)`, clears `+0x340/+0x341` and `+0x24e` bit 3, sets `+0x361` by a random roll.
- **`0x464e30` counts live enemies**: type-0x23 children (direct or under a 0x0a child without `+0x362 & 2`) whose
  `+0x36f` bit 7 is clear, whose actor is found by id in `[gs+0x90]` (`0x2c3da0`: vector `+0xa0..+0xa8`, 0x20-byte
  entries, actor at `+8`, match `actor+0x2a04 == item+0x1f8`), with `0x287a30(actor,0) == 0` (side/team, inferred) and
  `0x281b60(actor) > 0` (HP at `[actor+0x9b8]+0xb0`, inferred); plus the parent's count when the parent is itself a
  ScrollCheck (`vt+0x280 = 0x640f0`: type == 0x21). Because replicas carry `+0x2a04` (12.2), **a guest's count does see
  host-spawned replicas** provided they are registered in `[gs+0x90]` on the guest (unverified). (asm)
- **Is the group a net object?** No per-group commands: its `vt+0x120` factory is `0x64010` (null) and `vt+0x130` is the
  base `0x6a1b0` (asm). The net traffic goes through the **root/manager** (`+0x1f0`; factory `0x4470f0` ids
  0x9c4..0x9cd, OnCommand `0x447380`, which drops commands whose `+0x16` bytes differ from Act `+0x108/+0xf0`):
  - 0x9ca (sent on host activation, no payload): guest handler `0x4475b6` only does `root+0x580 = root+0x578` when not
    host. It carries **no group id and activates nothing** on the guest. (asm)
  - 0x9c4 (host-only sender `0x4478c0`, broadcast `vt+0x160(cmd,1,1)`, caller chain `0x26240 <- 0x26150`, trigger
    unread, likely a member join): serializes the whole item tree (`0x445f50 -> 0x446090 -> 0x44fd20`), per item the
    state block `+0x5b..+0x5e`, timers, `+0x50` (`0x6a690`) and the ScrollCheck fields `+0x340..+0x360`
    (`vt+0x298 = 0x4644d0`; reader `vt+0x2a0 = 0x464610`). So a full host -> guest state copy exists and can set a
    guest group's state behind our back. (asm; when it is sent: unverified)
- Why the joiner gets stuck (inferred, not run): the guest activates from its own view, its children wake, but spawn is
  host-only; it reaches the fight sub-state by the 600-frame timeout and then waits for replicas the host has not
  spawned or that idle on the host (the host's group for that area is still asleep), or, for a `+0x34e` group, for an
  external end only the host's logic produces.

### 12.4 Direction / "forward" edge (asm + data)
- No direction field: the 5-dword payload is fully read (12.1) and the lease is just `[x+d0, x+d1]`. Groups are not
  ordered by x in the file (3 of 14 `.brb` have file order == x order). (asm + data)
- Rule that matches how activation works (inferred): a group activates when a view first overlaps its range, so at
  activation the activating view lies on the side the party came from. **Forward edge = the lease edge farther from
  the activating view's centre at activation time** (host computes it and broadcasts it with the lock). Stages that
  scroll left then also work.

### 12.5 Hook points (bytes checked in the eboot)
| need | site | original | how |
|---|---|---|---|
| activation gate (a)(b)(c), (5) | `0x4648ea` (only caller of `0x464b90`) | `e8 a1 02 00 00` | redirect the call. Host: `orig(this) OR any remote view rect overlaps [x+0x344, x+0x348]` (copy the overlap test `0x464c7b..0x464cb9`), false while a lock on another id is held. Guest: true only for the id the host announced, else false. Runs in the game's update thread inside the group's own update, so the game itself does the 0x9ca send, `+0x340` and `vt+0xa8(1)`. `+0x342` groups pass here too (their early return is inside `0x464b90`). |
| host: lock started | `0x464944` (dev probe site) | `66 41 c7 86 40 03 00 00 01 00` | just after activation; read `this+0x1f8`, range, `+0x34c` |
| host: lock ended | `0x464b06` | `ff 90 a8 00 00 00` (`vt+0xa8(2)`) | observe 1 -> 2 (or poll `+0x5b` of the locked group) |
| guest: end only by host | `0x464ae2` (call `0x464e30`) | `e8 49 03 00 00` | guest returns INT_MAX until the host said "ended", then INT_MIN; for `+0x34e` groups call `vt+0xa8(this,2)` from this hook (same thread and place as `0x464b06`) |
| guest: spawn-wait | `0x464a5e` (`0x464cd0`), `0x464ac8` | `e8 6d 02 00 00`, `ff 90 a0 00 00 00` | optional; only moves `+0x5c` 0 -> 1 |

- (5) Cleanest host activation for a remote player: the `0x4648ea` call hook with a union of view rects from our side
  channel. Do **not** call `0x58dbe0` / `0x464cd0` to "activate": `0x58dbe0` is only test-and-clear of the level-1
  enter flag, `0x464cd0` a spawn-complete check (asm). Calling `vt+0xa8(group,1)` from outside works mechanically
  (`0x58da30` only writes bytes/flags) but skips the 0x9ca send and `+0x340`, and must never run from a network thread.
- (6) Guest suppression (`0x464b90 -> false`): the group stays in state 0, its children stay asleep (`vt+0x328` on
  enter) and no lease is set. Not affected: `0x465020` (called from the camera `0x3721a0`, not a ScrollCheck method),
  the 0x9ca handler, replica creation (no item check seen on the `0x4366a0` path). Unknown: what child item sleep does
  to replicated enemies on the guest (`0x44fcc0` clears `+0x24e` bit 0x20 and the local bit `[0xc15b20]` in `+0x2a8`,
  then `0x58da10`); the 0x9c4 snapshot may still flip the state. Recommended instead: the "follow the host" gate
  above (guest activates the same id when told and ends when told), so children wake as on the host and a local
  lease exists for the clamp.

### 12.6 One-sided clamp (bytes checked)
Correction to 9/10: `0x373a00` `373de1..373e1f` (and the same in `0x3721a0` `0x37363d..0x373689`) is a **zoom fit**
(`zoom = max(zoom, viewW / (limitB - limitA))`), not an x clamp. The camera **x clamp** is in AIUpdate `0x3721a0`
`0x3734c5..0x373564`. Left = `limitA` / `+0xcc` side, right = `limitB` / `+0xd0` side:

| site | bytes | clamp | to drop that side |
|---|---|---|---|
| `0x3734ee` | `76 31` jbe | camera left (shift right when `limitA > viewL`) | `eb 31` |
| `0x37353d` | `76 25` jbe | camera right | `eb 25` |
| `0xf3f18`, `0xf3f9e` | `44 0f 47 e0` cmova | move commit left (both x values) | `0f 1f 40 00` |
| `0xf3f25`, `0xf3fab` | `76 05` jbe | move commit right | `eb 05` |

- `0x2b1200` needs no lease patch: it walls players to the local view, which follows the (now one-sided) camera
  clamp. The zoom fit can stay (it only keeps the view no wider than the arena).
- Other lease readers left as they are: `0x2b1870` (player status 0x42/0x14 for players outside `[cc, d0]`,
  `0x2b18a2` / `0x2b18ad`), `0x74aa0`, `0x76540`, `0xf40d0`, `0xf55d0`, `0x1115c0`, `0x113dc0`, `0x1cca00`, `0x1e83c0`,
  `0x1e8660`, `0x1e9610`, `0x231980`, `0x235d10`, `0x236880`, `0x2d9c40` (more movers / events; they may still clamp or
  flag actors on the back side, unverified). **Alternative with no code patches:** after the group's renew, overwrite
  the back limit with -10,000,000 / +10,000,000 ourselves (`0x11890` only resets both when the lease reaches 0, the
  readers read `+0xcc/+0xd0`), e.g. from the per-frame hook: one write covers every reader. Needs a hook after
  `0x464b65` (the renew tail-jumps into `0x11410`), e.g. at the ScrollCheck update return or our frame hook.

### 12.7 Open
1. Who registers replicas in `[gs+0x90]` on the guest (matters only if the guest ends by count instead of by message).
2. What ends a `+0x34e` group (cmd 0x9c5 `vt+0x318`? a logic item?).
3. When 0x9c4 is sent (`0x26150` trigger) and whether it would undo a forced guest state.
4. Effect of item sleep on replicated enemies on a guest whose group never activates.
5. Nested ScrollChecks (217): must descendants of the locked group be allowed to activate during the lock?

### 12.8 Shared fight lock built (2026-11-02; runtime)

Code: `port/src/hle/own_camera.cpp` (part of `DCP_OWN_CAMERA=1`), side datagrams `net::rudp::side_broadcast` /
`set_side_handler` (UdpCarrier type 7, `Carrier::send_side`; older builds drop it). Hooks (bytes built from the targets
and compared before patching): `0x4648ea` call 0x464b90 -> `group_in_view`, `0x464ae2` call 0x464e30 -> `group_count`,
`0x464b53` call 0x113f0 -> `lease_left` (relay passes r15 = group), `0x464b65` jmp 0x11410 -> `lease_right`.
- Guest sends its view (+0x9c/+0xa4/+0xb0/+0xb8) every 6 vblanks; the host starts a waiting group when its own view
  OR a guest's view passes 0x464b90's overlap test (re-implemented for a foreign rect, 464c21..464cbc) and lists its
  running groups (outer state +0x5b == 1) every 6 vblanks. A guest starts a group only when listed, ends it with
  vt+0xa8(2) when no longer listed, and its count reads INT_MAX meanwhile. No host message for 3 s = the game's rule.
- One-sided lease: forward = the way the starting view's centre moved over ~1 s (> 40 units), else the lease edge
  farther from its centre; the back limit is written as -/+10,000,000. First try (farther edge only, run `l1`) chose
  the wrong edge for a guest that had walked past the range middle and pulled the host ~3700 units forward.
- Run `l2` (host walks left, guest right): host "start (guest view)" group 1048582 dir +1 at
  v6895, guest "start (host)" at its v6852; lease [-10000000, 269] on both; guest P2 held at 220..239 (= 269 - 30)
  while holding right with enemies on it (`shots/j8000.png`); host P1 free at the stage's left end (-1870), not
  pulled in. Short group 1048604 started / ended on the host and was ended on the guest by the host's list.
- Open: a lock ending (scripted players do not fight; not seen end-to-end with a kill), couch + remote, 3-4 players,
  nested groups during a lock, host without the feature + guest with it.

### 12.9 Explored-extent direction + live-enemy hold (2026-11-02; runtime + human play)

- Play-test p3 (human): a chained wave started while the host's view drifted left; heading gave dir -1 and the right
  side opened ("players can exit an area prematurely"). Fix: forward = the side with less explored ground beyond
  the range (host keeps the widest view reach since the stage began, its own and guests'); heading only when the
  difference is under 200 units, then the farther edge. Run `l3` and play-test p4: dir +1 for every start, far edge
  held, walking back free, ends propagated.
- Play-test p4 (human): sections without an arena lease (+0x34c == 0) let one player keep walking ahead and wake
  section after section while earlier enemies lived. Also (asm 0x464a37..0x464b06) the game ends a group with
  enemies left when +0x34f is set: count <= +0x354 (with only +0x34d: count <= 0; neither: no count check).
- Fix: the host keeps each started group while running OR while 0x464e30 > 0; hold right = min(hi) of dir +1
  holders, hold left = max(lo) of dir -1 holders, appended to the type-2 message (older guests ignore the tail).
  Every machine writes its lease via 0x113f0 / 0x11410 each tick, tightened against an active game lease (+0xd4 > 0),
  so the camera clamp, 0x2b1200 and the move commit hold everyone. The host wakes no group whose range reaches past
  the hold (+50). A holder whose count has not changed for 120 s (running) / 60 s (ended by the game) is dropped.
- Runs `l4` / `l5`: guest got the host's hold (`lim [-2689, 2386]` on both in l4 after two groups ended with
  enemies left). Play-test p5 (human): five groups, four ended with enemies left; each hold released 6..34 s later
  when they were killed (none by the time-out); the one group that started during a hold lay inside it. User:
  "worked perfectly".
- Still open: couch + remote, 3-4 players, host without the feature + guest with it.

### 12.10 1.0.8 player report: walls after fights, replica at a wall (2026-11-03)

- Report: "invisible walls remain" after fights; "one passes, the other sees them walk into a wall / stand still".
  Host log (Downloads/last_run.log, host KIRYUHA): holds dropped by the stale rule only after 60 / 75 s (groups
  1048583, 1048901); short-lived joiners (UniverseOfGamer, VictorMax) and a lobby reconnect flipped the room to the
  shared camera and back mid-dungeon.
- Fixes (port, linux-port, android-port): kStaleDoneMs 60 s -> 10 s; host keeps the room on for
  5 s while a linked peer is unheard; owner-only x clamp in the move commit 0xf3b90: the two `call 0x11450` at
  0xf3ed8 / 0xf3f5e -> lease_on(vc, rbx = actor), lease off for a non-local player while the gate holds. Vita 1.09:
  move commit 0x810998bc, `bl 0x81012f50` at 0x81099af0 / 0x81099b58, actor r6 (hook_clamp; Mobile 0.1.7).
- Run c1 (host3/join3 scripts): hooks installed on both, leftover hold dropped after 600 vblanks, no crash. No human
  play-test of a remote player at a wall yet.
