# Split town: per-player camera, local shop instances, drag-along on departure

Addresses are eboot-relative. Tags: **(asm)** = read in capstone disassembly (or
Ghidra pseudo-C cross-checked against asm), **(inferred)** = deduced from structure/usage, **(unverified)** = guess / needs the
run. Baseline (not repeated): `town_session.md` 3/5/7/11, `net.md` 3/10, `online_room_attrs.md`. The game data file `round/Town00.brb` was read from the
dump only to list its stage records (names/order below, no data copied).

## 1. Summary and ratings

**Overall: needs high effort**, but the pieces are very unequal:

| piece | rating | why |
|---|---|---|
| A. own camera per machine, shared street | **careful** (2 relay hooks + 1 mute, no scene logic) | camera = bounding box of player objects, local read-only code; one open point (does a remote camera command fight the local one, 4.2) |
| B. guest enters a shop as a local instance | **needs high effort** | the shop is a full scene load (SetupScene) whose barriers, GameServer requests and CREATE_PLAYER traffic all assume every connected peer takes part; needs a "detach" primitive that does not exist |
| C. return to the street at the saved position | **careful / needs high effort** | position save/restore is trivial (player Vec3 at +0x3f0); re-joining the host's street = the Accept-Connect path (works for mid-quest join), unproven for a peer the host still counts as a member |
| D. host enters a shop (street owner leaves) | **needs high effort / policy decision** | all host-only logic (request executor, NPCs) lives on the host; see 5.3 |
| E. host departure drags everyone | **careful** for attached peers (native 0x7dc), **needs high effort** for detached peers | native follow exists (town_session 11.3); detached peers need an out-of-band trigger (room data) + abort + AC |

Key findings:
1. **There is no shop lock.** (asm) `STEP_CHECK_HOSTCTRLID` / `STEP2_CHECK_HOSTCTRLID` are only debug labels of SetupScene sync
   steps 0xc / 0xe in `42b470` (a barrier, `43aff0`), not a door/shop lock. What looked like turn-taking is the scene-change
   design: **any** peer's door interaction becomes a `SETUPSCENE_REQUEST` that only the host executes, and the host then
   broadcasts `0x7dc` to everyone (4.1). Once the party is inside a shop stage, every machine runs the shop UI for its own
   local player at the same time; the shop code sends nothing on the network (5).
2. **Every named place is its own stage of `Town00.brb`** (12 stage records), none is just a window over the street (3.1).
3. **The camera is a replicated "sysobj" that frames the bounding box of all valid player objects whose stage index equals
   `Act+0xf0`** (`374be0`, asm). Per-machine camera = restrict that loop to the local player (2 call sites, bytes in 6).
4. **Natural isolation exists in the receive path**: `9e980` drops *object* commands whose (round, stage) tag differs from the
   receiver's `Act+0x108` / `+0xf0` (town_session 11.3), but scene-level and GameServer commands are **not** tag-checked, so a
   peer in another stage still injects barrier / request traffic into the host. A shop instance therefore needs an explicit
   "network muzzle" (6.4), not just a different stage.
5. **Recommended architecture: "islands + attach".** Keep the room and Rudp link; a player entering a shop *detaches*
   (self-only slot table, self-is-host, muzzled RX/TX), runs a normal offline-style SetupScene, and *attaches* again through
   the existing Accept-Connect (AC) path when it comes back. The shared street exists only while the host stands in it (5.3).

## 2. Function table

| addr | proposed name | role | conf |
|---|---|---|---|
| 0x30c70 | `GameServer::RequestSetupScene(gs, round, entryIdx, ?, marker, ...)` | builds cmd 0x5dc (round name +0x38.., entry idx), sends via vt+0x160 (`32240` -> `69ff0`). Only 0x5dc constructor besides factory `2a3c0` / `33d050` | asm |
| 0x32250 | wrapper `RequestSetupScene(gs, round, idx, flag, ptr)` | callers `428970` (Act start, case 6 -> Town00 idx -1), `4312d0`, Tutorial `3a69e0/3abcb0` | asm |
| 0x32290 | `GameServer::RequestRoundEnd(gs, kind, ctrlPtr)` | cmd 0x5f0, `kind` in cmd+0x28; handled by `2b9d0` -> `43cd50(kind)` -> 0x7e3 transition to every member (town_session 6) | asm |
| 0x2b9d0 | `GameServer::ExecCommand` | cmd vt+0x28 = IsRequest (returns 1 for 0x5dc; `34920`); **if IsRequest and not `IsHost`: return 1 without executing** (0x2ba49..0x2ba70). Host path ends in `43f200` (0x2f03c) | asm |
| 0x26220 / 0x9ffa0 | `GameServer::IsHost` / `NetCtrl::IsHost(x)` | `byte[x+0x168f0] == byte[x+0x168f1]` (my slot == owner slot) | asm |
| 0x2a3c0 | `GameServer::NewCommand(id)` | factory, ids 0x5dc.. (jump table, `id - 0x5dc <= 0x53`) | asm |
| 0x43f200 | `Act::SendSetupScene` | builds 0x7dc (name, next stage, stage data, `Act+0xa4..0xb4` block), `Act vt+0x160 Send(cmd, 1, 1)` | asm |
| 0x4355f0 | `SceneMan::OnCommand` | case 0x7dc at 0x435f19: clears a bit, `Act+0x108 = RoundNameToIndex(name)`, copies the cmd into `Act+0x9228`, ORs `c15b2c|c15b90` into `Act+0xec` (0x435fd8); prints `NextStageIndex = Act+0xf8` | asm |
| 0x428ef0 | `Act::Mode2_Play` | per frame: clears bit 19 of `Act+0xec`, tests `Act+0xec & c15b2c` at 0x428f38 -> `SetMode(4)` | asm |
| 0x43cac0 | `Act::UseExit(mapObj, ctrlPtr, ...)` | a stage exit/door object was used. Reads `obj+0x3cc` type, `+0x3ac` target stage, `+0x3b0` target link, `+0x3c4` flags. Flag 2 clear: `30c70(Town00-or-current round, link idx...)`; types 0x2709/0x270a: `9d9e0` + RoundEnd kind 0x12/0x11; types 0x270b..0x270f: RoundEnd kinds 0xe,0xd,7,6,5 | asm |
| 0x43cd00 / 0x366040 | `Act::UseExitByIndex(idx, ...)` / `SysObj::UseExit(idx)` | `43cac0(Act, stage.items[idx]+...)`; 20 callers incl. street door sysobjs `3ac250`(Inn), `3b2d40`, `3c6f40`, Entrance `39ca90`, Stable `3bc040` | asm |
| 0x541aa0 | `DcUi_TownMenu::Warp` | `this+0x798` in 0..7 -> link name Inn / Temple00 / Shop / MagesTower / FightersGuild / Castle / Stable / Entrance -> `479bb0` -> `30c70(Town00, link+0x390 ...)` (the town-map warp) | asm |
| 0x479bb0 | `StageMgr::FindLinkByName(name)` | `450d10(mgr, 6, 0)` + `451b60`; result `+0x390` u16 = destination stage index | asm |
| 0x3ce7d0 / 0x396e80 / 0x397350 / 0x3c3130 / 0x3c6a80 | door/shop sysobj `Update`s ending in `RequestSetupScene` | link names Castle / Temple00 / MagesTower / Inn(?) / Town00 "Enter" marker; none of them or their windows builds a network command (5) | asm (names), inferred (roles) |
| 0x3cda90 | `DcSysObj_Town::Update` (street) | caches the street's portal map objects by name (PortalInn, ToEntrance, PortalFightersGuild, PortalShop, PortalCastle, PortalTower, PortalStable, PortalTemple, EventLock); story hints | asm |
| 0x4d88b0 | `DcUi_TownSign::Update` | arrow to the next objective: stage 0 -> Portal{FightersGuild,Shop,Temple,Castle,Tower}/ToEntrance, stage 1 -> PortalTown/PortalGate | asm |
| 0x39ca90 | `DcAI_SysObj_Entrance::Update` (stage 1) | gate/arena/last-boss portals: windows, then `43cd00(Act,3..)` -> RoundEnd; states 5/7 `9d9e0` + kinds 0x10/0x11 | asm / inferred |
| 0x3bc040 | `DcAI_SysObj_Stable::Update` (stage 9) | pays gold (`save+0xaf238`) in state 2, state 4 `43cd00(Act,1,0,0xff)` -> RoundEnd; state 6 `9d9e0` + kind 0x12 | asm (flow), inferred (purpose) |
| 0x3721a0 | `DcAI_SysObj_Camera::AIUpdate` (vtbl 0xaffd40 slot +0x430) | camera target/zoom from players, writes sub-state at this+0xa70..0xb30 | asm |
| 0x374be0 | `Camera::PlayerBounds(out rect, camObj, flags)` | loops player idx 0..3 via `2c4a00(ObjMgr, i)`; keeps players with `28fcc0` (state > 0x82), `(+0x40*8 & c15b4c) == 0`, state not 0x87/0xca/0xd0, **`player+0x7e4 == Act+0xf0`**; min/max rect of `28c090` positions (+0x3f0 Vec3 + offset) | asm |
| 0x373a00 | `Camera::ComputeFrame(...)` | calls 374be0 with flags 3; clamps to the view-camera bounds (`sys+0xc0 +0x9c..0xa8`) | asm / inferred |
| 0x371ba0 | camera post-update | if not already flagged and `sys+0x140 bit0 == 0`: `371ca0` (send diffs) then `372000` | asm |
| 0x371ca0 | `Camera::SendDiffs` | compares the three tracked states (+0xab0 prev vs +0xa70 cur ...) and sends object sub-commands 1,2,3,5,6 (`3718f0` is the factory, types 0..6) via obj vt+0x168 | asm |
| 0x371a30 | `Camera::OnObjectCommand` | applies sub-commands 1..6 into this+0xa70..0xa9c (target Vec3s, zoom, ushort, two floats) | asm |
| 0x11890 / 0x10ac0 / 0x110b0 | `ViewCamera::Update` (sys+0xc0, vptr 0x8bf8e0) | smooths pos (+0x70/+0x74), zoom (+0xc4), clamps; `10180` ctor, `10310` reset | asm / inferred |
| 0x9e980 | `NetCtrl::ReceiveCommand` | header layout in 3.3; object commands tag-checked at 0x9ec1f..0x9ec87, others not | asm |
| 0x69ff0 | `NetObj::Send(cmd, flags, ctrl)` | common TX funnel (GameServer, Act; AI objects reach it through `d3be0`) -> `[this+0x70]->vt+0x130` | asm |
| 0x9d5e0 | `Command::WriteHeader+Serialize` | writes the 0x14-byte header (net_trace "TX") | asm (net_trace comment) |
| 0xa06c0 / 0x9d9e0 / 0x9bb70 | `ApplyConnectedSlots` / `DissolveSession` / `LeaveIfSignedIn` | as in town_session 2 | asm |
| 0x43f570 / 0xa0200 | `Act::EnterAcceptConnect` / `Sys::EnterAcceptConnectIfGuest` | `SetMode(3)` = AC (valid in Act modes 2 and 5) | asm |
| 0x43bc60 | `Act::PublishRoomInfo` | host-bit rule; 0x43bd46 `75 2a` patched to nops by the caller's work | asm |

## 3. Data structures

### 3.1 Town00 stages (`Act+0xf0` values)
Order of the 12 top-level stage records in `round/Town00.brb` (count at header +0x2c = 12, asm-consistent with `479bb0` link
lookups). The index = record order is **(inferred)**; it is confirmed by three independent facts: runtime 0 = street, 1 =
right-hand area, 2 = inn (town_session 11.3), and the host-bit rule `(Act+0xf0 | 8) == 9` (stages 1 and 9) which then means
"Entrance (quest gate) and Stable", exactly the two quest-departure areas.

| idx | stage file / label | what it is | separate scene? |
|---|---|---|---|
| 0 | `bg25a` "TOWN" | the street: NPCs, door/link items named Temple00, Shop, MagesTower, Stable, Castle, FightersGuild, Entrance, Jail, EventLock | main town scene |
| 1 | `bg01a` "ENTRANCE" | gate area: PortalTown, PortalGate (world map), PortalLastBoss, PortalArena | yes |
| 2 | `T_ChrSelect00` | **Inn** (tavern interior, save/character select) | yes |
| 3 | `T_FightersGuild00` | Adventurer's Guild | yes |
| 4 | `T_Castle00` | Castle | yes |
| 5 | `T_MagesTower00` | Lucain's tower ("Tower") | yes |
| 6 | `T_Shop00` (label MAGICIANS_GUILD) | "Shop" - which shopkeeper this is (Morgan / Lucain) is **unverified** | yes |
| 7 | `T_Temple00` | Temple | yes |
| 8 | `T_Result00` ("A_Result") | quest result stage | yes |
| 9 | `bg41a` "STABLE" | Stable (paid departure, 3bc040) | yes |
| 10 | `T_ChrSelect_Enter` | "Enter" stage (new-game/entry marker) | yes |
| 11 | `T_Prison00` | Jail | yes |

All shops (inn, temple, item shop, tower, guild, castle) are full stages: entering one is a **full SetupScene**
(`STEP_SETUP_*`), not a menu over the street. Menus inside a shop are local windows of the Act window manager (`sys+0xa8`).
Every shop stage has a `ToEntrance`/`FromEnter`/`ToTemple`-style link back to the street (names in the brb).

### 3.2 Scene-change request path (asm unless stated)
```
door/link object used  -> Act::UseExit (43cac0) -> RequestSetupScene (30c70)  [cmd 0x5dc, "request"]
  -> NetObj::Send (69ff0) -> every member receives it; GameServer::ExecCommand (2b9d0) runs it only where IsHost (2ba57..2ba70)
  -> host: SendSetupScene (43f200) builds 0x7dc, broadcasts   (host also stores Act+0x9284.. via its own receive)
  -> every machine: SceneMan::OnCommand case 0x7dc (435f19) sets Act+0xec |= c15b2c|c15b90
  -> Act::Mode2_Play (428f38) sees the bit -> SetMode(4) = SetupScene (STEP_SETUP_* with SYNC barriers)
  -> end of SetupScene: PublishRoomInfo (43bc60)
```
`30c70` flags: `cmd+0xcd` = (Act mode == 5) (request made during round end; the host then ignores it unless set, 0x2baba);
the ctrl byte sent with the cmd is `IsHost` unless `r9` points at one. Special exits (`43cac0` types >= 0x2709) skip this path and
use RoundEnd (0x5f0) instead.

### 3.3 Receive header (0x14 bytes, offsets from the header start, asm in `9e980`)
`+0x04` u32 object generation, `+0x08` u16 command id, `+0x0a` u16 object key (0 = plain NetCtrl command, 0xffff = scene-level
none, else `slot*2000 + idx` into the table at `this+0x78`, 4 x 0x5a20 bytes, stride 32), `+0x0c` dest-slot mask (bit n = peer n),
`+0x0d` sending player index, `+0x0e` round tag, `+0x0f` stage tag, `+0x10` byte compared with the slot table, `+0x11` owner
slot (0xff = unspecified; any other value != `byte[this+0x168f1]` drops the command, 0x9ea42), `+0x12` target slot for scene-level
unicast. Decision tree: dest bit for my slot (0x9eb11..0x9eb1b) -> plain id: `a1710` -> object key found: tag
`(+0xe,+0xf) == (Act+0x108, Act+0xf0)` **or** `obj vt+0xf0()-2 > 3` -> `obj vt+0x138`; key not found: `+0x12 == my slot` -> `SceneMan`
(`43d020` + `440210`). Plain and scene-level commands are **never** tag-checked.

### 3.4 Platform sys (`NetCtrl`, sys+0x78) fields used here
`+0x168f0` my slot, `+0x168f1` owner slot (IsHost = equal), `+0x16908` flag word (bit 0 = "I am a guest"), `+0x16910` DcNetIf,
`+0x16918 + 0x1c*i` slot table (value = peer index, 0xff = free; `+0x16920 + 0x1c*i` = assigned/connected byte), `+0x16a38` error code.
Player index == room slot in the traces (`0 1 255 255`), so the **local player index is `byte[+0x168f0]`** (inferred; confirm by
the log in test T0).

### 3.5 Player / camera fields
Player object (`ObjMgr = sys+0x90`, `2c4a00(ObjMgr, i)` = `[ObjMgr + i*0x20 + 0x120]`, i < 4): position Vec3 at `+0x3f0/0x3f4/0x3f8`
(plus the offset at `+0x2c00..`), state byte `+0x103`, **stage index `+0x7e4`**. GameServer player record: `gs+0xa8 + i*0x23b0`.
Camera sysobj: target/zoom block at `+0xa70..0xb30`; view camera `sys+0xc0`: pos `+0x70/+0x74`, zoom `+0xc4`, bounds `+0x9c..+0xa8`.

## 4. Answers

### 4.1 Q1 - shop structure, entry, lock
- Stages: table 3.1. Entry: door/link map objects in the street are used through `43cac0` (via `43cd00` / `366040` from the door
  sysobjs), or via the town-map warp `541aa0`. Both end in `RequestSetupScene` (30c70) with `Town00` and the link's stage index.
  A shop's own sysobj returns to the street the same way (30c70 with the street link, or the "Enter" marker).
- Lock: **none**. The "one at a time" impression is the request design: `0x5dc` is a request executed only on the host
  (`2b9d0` 0x2ba49..0x2ba70, asm) and its result (0x7dc) moves **all** members. What the other players see/do meanwhile: nothing
  special - they are carried into the same shop stage by the same 0x7dc and run the same shop sysobj, each with its own local
  windows (e.g. `396e80` case 2 creates a per-player object for each of the 4 player records). So parallel shopping inside
  *one* shop already works in the original; what does not exist is two players in *different* stages.
- During the transition all peers pass the SetupScene barriers (`STEP_SETUP_SYNC_STEP0..3`, `69b70`/`335e0`), objects are
  re-created, players re-created by CREATE_PLAYER; a peer that does not take part makes the others time out
  (`STEP_SETUP_OBJ_SCENE_START Time out` -> `9da90` error 0x14, asm in `42b470`).

### 4.2 Q2 - camera and remote players
- View camera: `sys+0xc0` (smoothing/clamp, `11890`). Target: `DcAI_SysObj_Camera` (`3721a0`), a replicated object created in
  SetupScene (`STEP_SETUP_CAM_SCENE_START`, `DC_SCENEMANCMD_CREATE_CAMERA` exists). It frames the **union rectangle of all valid
  player objects in the current stage** (374be0: `player+0x7e4 == Act+0xf0`), so in the original the camera follows the whole
  party and zooms out; it is not "host" or "interacting player" specific (asm).
- Replication: the camera sysobj sends its state deltas (sub-commands 1,2,3,5,6, `371ca0`) and applies received ones
  (`371a30`). Which machine's camera is authoritative (does a mirror skip `AIUpdate`?) is **unverified**; all machines see the
  same player positions so the values agree and the question never shows in the original. Remote players are ordinary player
  objects (CREATE_PLAYER + per-object serialize); town has no private command family (town_session 1.5). Update rate: not
  measured (**unverified**); use `NETTRACE` TX/RX counts while walking (test T0).
- Own camera: (a) in `374be0` skip every player index != L (hooks at 0x374c7a and 0x374d7a, the two "who is valid" loops; the
  later loops only use flagged players), (b) ignore received camera sub-commands 1..6 (`371a30` entry) and optionally skip
  `371ca0`, so the two cameras do not overwrite each other. Zoom/bounds logic stays untouched. Feasible; the remaining question
  is the mirror behaviour in (b).

### 4.3 Q3 - letting one peer load a shop alone
What forces the follow: `0x7dc` -> `Act+0xec` bit -> `428f38` -> SetupScene (6.5). Options to avoid it:
1. **Do not send** the request: intercept at `30c70` / `43cac0` for destinations 2..7 from stage 0 (a "shop destination" set) and run a
   local scene change instead. Without more, the local SetupScene still talks to peers (barriers, TASKSYNC, CONNECTEDINFO,
   CREATE_PLAYER) and the host still treats the peer as a member -> must **detach** first.
2. Detach (all asm-grounded levers, composite behaviour **unverified**): `a06c0(sys, localSlot, {me only})` (remote players become AI,
   barriers see no peers), set `byte[+0x168f1] = byte[+0x168f0]` (IsHost true, so the local request executes and incoming
   commands with an explicit owner slot are dropped by 0x9ea42), suppress `9bb70`/`baba0` (no LeaveRoom, host bit untouched),
   mute RX (`9e980` @0x9eaf6, already a hook point of net_trace) and TX (`69ff0`). The Rudp/DcNet keepalive is below the game
   command layer (net.md 10: ~1 msg/s ping), so the link survives without game traffic. The NetCtrl connect-check tags
   (`Act+0x108/+0xf0` in 0x3e9) are only exchanged during join (`9f550`), so no timeout fires while detached (town_session 11.2).
3. Host side: nothing needs changing for the host to *ignore* the peer if RX of the peer's game commands is muted for it
   (needs a per-peer flag, or the peer's TX muzzle, which is why both muzzles are listed). Without the TX muzzle the host would
   process the peer's plain/scene-level commands (TASKSYNC, 0x7dd..0x7e1 set `Act+0xec` bits on the host!) - **risk R2**.
4. Return: restore slot table + owner slot, un-mute, then `43f570` (AC) so the host re-sends its street; afterwards restore the
   position (3.5). If AC against a still-registered member misbehaves (host `28330` expects a new peer, `a2cc0` assigned
   check passes), fall back to LeaveRoom + JoinRoom of the same room (fully native path, costs the Matching2 round trip; the host
   then converts the leaver to an AI copy via `a06c0`/`9e260`, exactly like a normal leave).

### 4.4 Q4 - departure (stables / portal) and drag-along
- Stage 1 (`39ca90`): portals PortalGate / LastBoss / Arena end in `43cd00` -> `43cac0` -> RoundEnd request (`32290`, kind from the
  exit object type: 0xe,0xd,7,6,5 for types 0x270b..0x270f; states 5/7 add `9d9e0` with kinds 0x10/0x11). Stage 9 (`3bc040`): pays gold
  (window 0x2f3 text), then `43cd00(Act, 1, 0, 0xff)` -> RoundEnd; state 6 `9d9e0` + kind 0x12 (asm; which state is the normal
  quest departure is **unverified**).
- RoundEnd (0x5f0) is executed by the host (`2b9d0` -> `43cd50(kind)`) which broadcasts 0x7e3; every attached member goes to Act
  mode 5 with that kind: world-map window (cursor broadcast 0x7e6), host picks, then 0x7dc starts the round (town_session
  6, 6.3). Attached guests are therefore dragged along natively, no extra code.
- Detached guests receive nothing (muted). Trigger for them: the host's room data. `BuildRoomInfo` publishes round (attr 0x4d /
  blob `+0x3a`), stage (blob `+0x54`) and sets openness 0 in Act mode 5 (online_room_attrs 3/4, asm), so the Matching2 shim sees
  "host left Town00 stage 0/1/9" (event 0x1106 payload) on the guest. Action on the guest: abort the shop (let the shop sysobj exit
  or call the SetupScene teardown through the normal scene change), un-detach, `43f570`. For a host already in a quest this is the
  proven mid-quest-join path (A-host/B-guest).
- Optional prompt: host side - hook `43cd00`/`43cac0` when `obj+0x3cc >= 0x270b` or stage in {1, 9} and `sys+0x16908` says
  "I am host": show "everyone will follow" and call the original only on confirm (the call is a pure function of its arguments,
  so a deferred re-call is safe, **inferred**). Guest side - before the attach/AC (detached) or before the native follow
  (hook 0x435fd8 `or eax,[r13+0xc]`: delay the bit by N frames while a banner is shown). Use the port's own overlay, not game windows.

### 4.5 Q5 - save / data safety
- (asm, static call graph) The shop/door sysobj `Update`s (`396e80`, `397350`, `3ce7d0`, `3c3130`, `3c6a80`, `3be420` family) call
  only `30c70` among GameServer wrappers; nobody in `0x390000..0x3d0000` (town sysobjs) or in the UI range `0x4d0000..0x560000`
  that touches shops constructs a command (`9d570`) except the quest-only windows `4f2e60/4fecd0/4ffbe0/524700` (rune / spell /
  item use) and the RouteSelect/Entrance/Stable objects. Buying/selling/repair/temple use `save = sys+0xe8` (`81810`) directly (e.g. gold
  `save+0xaf238` in the stable). So shop transactions are **local-save only and not host-authoritative** and cannot conflict when
  done in parallel on different machines. (The Inn writes the local save file; two processes have separate saves.)
- Shared state that *is* host-owned: the street's NPC/event objects and the GameServer request executor. Story-progress flags
  (`sys+0xf8`/`0x5b990`) are per local save.
- Risk: a shop left abruptly (host departure while a window is open) - windows live in `sys+0xa8`; SetupScene's `STEP_SETUP_CLEANUP`
  clears the stage objects but dangling modal windows were not checked (**unverified**, test T5).

## 5. Open questions

1. Which machine's camera sysobj is authoritative (mirror skips `AIUpdate`?) and how `sys+0x140 bit0` (371ba0) is set.
2. Is a send addressed only to myself delivered locally by `69ff0`/NetCtrl, and what exactly derives the dest mask (slot table vs room members)?
3. Host behaviour on AC from a peer that is still a registered member; duplicate player replica.
4. Local player index rule `L = byte[+0x168f0]` (and player rec flag `rec+0x74` meaning) - read from the T0 log.
5. Real labels of stages 6 (Shop) and 10; which Stable/Entrance state is the normal quest departure; what `3c3130` ("Inn" link) is.
6. Whether the Entrance/Stable ROUNDEND `9d9e0` states are reachable in normal play (they dissolve the session; relevant to the "keep party" patch).

## 6. Dependencies
`town_session.md` (session/AC/SetupScene), `net.md` 3/10 (room, Rudp keepalive), `online_room_attrs.md` (room info blob offsets used for
the host-position signal), `bones.md` (AI copies after `a06c0`), `formats_misc.md` (brb stage records), shim hooks in `port/src/hle/net_trace.cpp`.
