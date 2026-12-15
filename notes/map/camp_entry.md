# Camp entry / exit (Camp_A/B/C, rounds 11-13) and a dev "camp from town" trigger

Scope: how the game gets into a camp round and out of it again, and the smallest way to start one from town. The cooking
minigame itself is out of scope (see `camp_cooking.md`). Everything below is from capstone plus earlier maps (`town_session.md`, `town_split.md`,
`online_room_attrs.md`).

## 1. Summary

- **The camp is an ordinary round load.** The round-end machine `Act::Mode5_RoundEnd` (`0x42ddc0`) picks the next round
  index in its state 2 (writes `Act+0x114`). After a **story round** the choice is a jump table on the current round
  (`Act+0x108`): round 0 (GhostshipCove) -> 11 Camp_A, round 3 (MysticRuins) -> 12 Camp_B, round 6 (AncientLabyrinth)
  -> 13 Camp_C, every other round r -> r+1 (or 0 after 8). In the labyrinth (round 17) a camp follows every third floor.
  When `Act+0x114` is 11..13, state 10 skips the world map and goes straight to state 0xd, which calls
  `RequestSetupScene` (`0x30c70`) with the round name. From there it is the normal scene change: GameServer request
  0x5dc -> host broadcasts SETUP_SCENE 0x7dc -> every member's `Act::Mode2_Play` / round-end sets mode 4 (SetupScene).
  (asm)
- **What the camp reads from the run:** only a small per-run record at `Act+0x93b0` (9 x 8 bytes, one per dungeon round
  0..8: value + flag), filled at each story round end and cleared when the camp ends. It selects **alternative camp
  objects** (`0x37bda0`: object type -> variant if "round r cleared with value v (+ flag)"); with an empty record the
  function returns -1 = no variant, so a camp entered from town gets the base object set (asm for the reads; "base set
  is a usable set of ingredients" is unverified). No other inventory of collected food was found in the entry path.
- **Leaving the camp:** the camp sysobj (`DcSysObj_Camp`, ctor `0x3772e0`, sysobj type 0xd) ends its round with
  `RequestRoundEnd(kind 0xc)` (`0x32290` from `0x379cb0`). Round end kind 0xc: state 2 reads the camp id (0/1/2 from
  `campobj+0x4418`) and sets next round 1 / 4 / 7; the result window opens (kind 0xc variant); answer 0 -> world map
  (state 0xb), whose "Return to town" brings the whole party to Town00; answer 1 -> this player returns to town alone.
  Nothing in the exit depends on having come from a dungeon. (asm; the result window's content for kind 0xc is
  unverified)
- **Trigger:** from town, one call `0x32250(gs, "round/Camp_A.brb", -1, 0, nullptr)` on the game thread, host/offline
  only, Act in mode 2. Same call the game uses to start the Tutorial. Online, the host's request is executed by the
  host's GameServer and pulled guests along by SETUP_SCENE 0x7dc (the normal path), and the room is kept (the host-bit
  rule only drops it in town / tutorial).

Rating: **careful**. The entry/exit chain is fully read in asm and reuses existing game paths; the risks are runtime
ones (allies not instantiated when departing from town without the stable, town + camp both resident, result window
content after a town-entered camp), each needing one test run.

## 2. Functions

| addr | proposed name | role | conf. |
|---|---|---|---|
| 0x42ddc0 | `Act::Mode5_RoundEnd` | round-end machine (Act+0x5c state). State 2 picks next round (below), state 10 branches, state 0xd requests the round, 0xe SetMode(4) | asm |
| 0x42e6e5..0x42e725 | state 2 entry | clears `Act+0x10c`, byte `Act+0x110` (town chosen), `Act+0x118 = -1` (entry idx); jump table 0x753fe8 on kind-5 | asm |
| 0x4301db | state 2, story / default kinds | sets bit (1 << round) in save word +0x1c (cleared rounds), then jump table 0x754014 on `Act+0x108` | asm |
| 0x4302ae / 0x430bab / 0x430b91 | round 0 / 3 / 6 -> next 0xb / 0xc / 0xd | `Act+0x114` and `Act+0x94e4` = camp round | asm |
| 0x430bc5 | other rounds | next = round+1 if round <= 7 else 0 | asm |
| 0x43023a | round 17 (labyrinth) | n = `Act+0xac + 1`; next 0x11 unless n % 3 == 0, then camp by `(n/3 - 1) % 3`: 0 -> 0xb, 1 -> 0xc, 2 -> 0xd | asm |
| 0x4302c8 | state 2, kind 0xc (camp end) | camp handle `[[gamesys+0x90]+0x240]`; if set and `Act+0xa4 == 0`: `0x378c40` camp id 0/1/2 -> next 1 / 4 / 7 (0x430b5a, 0x43111c, 0x431102); `Act+0xa4 != 0` -> 0x11; no camp object -> round+1 rule | asm |
| 0x4304bc..0x4305c1 | state ? (stats), per-round record | for rounds 0..8: `Act+0x93b0 + r*8` = stage-data `+0x49c` of the current stage (`0x479b50(stageMgr, Act+0xf0, 0)`), byte `+4` = 1 for kinds 1/2; kind 0xc clears all nine | asm |
| 0x430d17..0x430d4f | state 10, answer 0 | kinds 0xe/5 elsewhere; `Act+0x114 - 0xb <= 2` -> SetState(0xd) (no world map), else SetState(0xb) world map (0x431249) | asm |
| 0x42ee44 | state 10 kind dispatch | table 0x753fa4 on kind-3: 3 leave, 4/8..0xb -> 0xf, 5/6/7/0xc/0xe/0xf and 0..2 -> answer test 0x43098e, 0xd/0x13 -> 0x42f7cc, 0x10..0x12 -> 0x18 | asm |
| 0x42fbe3 / 0x430d54 | state 0xd load | every 10th frame: if byte `Act+0x110`: Town00 (entry 9 for kind 7, else 1); else `0x4aa90(Act+0x114)` round-table entry, `30c70(gs, name, Act+0x118, -1, 0, 0, 1, -1, -1, 0, 0)` | asm |
| 0x42e8eb | state 6, kind 0xc | skips the stats send `33cf0`, still opens window 0xa via `0x4af4b0` + `0x520fb0(kind)` | asm |
| 0x30c70 | `GameServer::RequestSetupScene` | builds cmd 0x5dc (args below), sends to all via gs vt+0x160 | asm |
| 0x32250 | `RequestSetupScene` short form | `(gs, name, idx, u8 flag, ptr)` -> `30c70(gs, name, idx, -1, 0, 0, flag, -1, -1, flag, ptr)`; Tutorial start uses `(gs, "round/Tutorial.brb", -1, 0, 0)` (0x3a7d0e) | asm |
| 0x2ba9c | GameServer SETUPSCENE_REQUEST exec | host only (IsHost gate 0x2ba57); ignored only if Act mode == 5 and cmd+0xcd == 0 (0x2bab4); i.e. a mode-2 request is accepted | asm |
| 0x32290 | `GameServer::RequestRoundEnd(gs, kind, u8* ctrl)` | cmd 0x5f0, kind at cmd+0x28; exec 0x2c51b -> `43cd50(act, kind, act+0x104+1, 0, act+0x128)` (skipped while Act mode 5 or Act+0xec bit c15b58) | asm |
| 0x43cd50 | `Act::BroadcastRoundEnd` | sends 0x7e3 (kind, next, ...) -> all members SetMode(5) | asm |
| 0x3772e0 | `DcSysObj_Camp::ctor` | base `DcSysObj_Event` (0x366090), vtables 0xb00ad8.., size 0x4420; camp id `+0x4418` = 0/1/2 from current round 0xb/0xc/0xd, `+0x441c = -1`, `+0x38c0 = 0xd` | asm |
| 0x2bb8c4 (in `0x2b95b0`) | sysobj factory, type 0xd | `new(0x4420)` + camp ctor; handle stored at `[sysmgr+0x240..0x250]` (0x2bc5bf) | asm |
| 0x378c40 | `Camp::Id` | returns `+0x4418` | asm |
| 0x378c80 | `Camp::ResourceName(i)` | 0 -> `stage/camp_common00.mbs`, 1 -> `.ftx` | asm |
| 0x379730 | camp AI state dispatch (vtable slot 0xb02940) | sub-state 0 -> 0x379750 (run), 1 -> 0x379cb0 (end) | asm |
| 0x379750 | camp run state | sets flags in `gamesys+0x90`, player cursors (`0x37a450`), barrier `0x69b70`, windows; the cooking flow (other map) | asm (partly) |
| 0x379cb0 | camp end state | if Act mode == 5: next sub-state; else every `60 / players` frames `RequestRoundEnd(0xc)` | asm |
| 0x37bda0 | camp object variant pick | `0x470e0(campId)` object table (0x3c-byte rows, count `0x47100`); 10 object types get a variant row when `Act+0x93b0[r]` == 1/2 (+flag byte) | asm |
| 0x37c6c0 | camp setup (vtable slot 0xb02330, second class) | spawns camp objects (`0x315b0` x many), uses 0x37bda0 | asm (partly) |
| 0x43a5a0 | `Act::SetupStage` | camp keep rule: entering a camp saves the previous round name at `Act+0xc0` and sets `Act+0xb9 = 1`; leaving a camp back to that saved round also sets it; `0x479960(stageMgr, name, !Act+0xb9)` (inferred: keep the previous round resident) | asm / inferred |
| 0x479960 | `StageMgr::SetRound` | stores the round name (`+0x5c0`), `+0x5b8 = (name == "round/Town00.brb")` | asm |
| 0x43bc60 | `Act::PublishRoomInfo` | host bit on unless (`stageMgr+0x5b8` == 1 and not town stage 1/9) or round 0xe; a camp keeps the room | asm |
| 0x428ef0 | `Act::Mode2_Play` | first call `0x428f17 call 0x58dbc0` (`e8 a4 4c 16 00`), then the 0x7dc "go" bit test 0x428f38 -> SetMode(4) | asm |

## 3. Data

### 3.1 Act (`[gamesys+0x88]`, gamesys = `[eboot+0xc1dc40]`)
| off | meaning |
|---|---|
| +0x5b / +0x5c | mode (2 play, 4 SetupScene, 5 round end) / sub-state |
| +0x68 | frame counter (state 0xd retries every 10) |
| +0xa4 | byte, labyrinth run flag (camp end goes to 0x11 when set); cleared 0x42f88b |
| +0xa8 / +0xac / +0xb0 / +0xb4 | labyrinth floor counters (0xac picks the camp) |
| +0xb8 / +0xb9 | "same round reloaded" / camp keep flag (`43a5a0`) |
| +0xc0 (string, buf +0xc8) | round name before the camp |
| +0x104 | stage chain counter (passed +1 to every round end) |
| +0x108 | current round index (9 town, 11..13 camps) |
| +0x110 | byte: town chosen (world map "Return to town"); cleared in state 2 |
| +0x114 / +0x94e4 | next round index |
| +0x118 | entry index for the next round (-1 default) |
| +0x268 (string) | requested round name |
| +0x93b0 + r*8 | r = 0..8: dword stage value (stage data +0x49c), byte +4 = kind 1/2 flag; cleared at camp end |
| +0x9314 | result-window answer (0 continue, 1 town alone, 2 -> state 0xf) |

`gamesys+0x80` = GameServer (`gs`, first arg of 30c70 / 32250 / 32290), `+0x90` = sysobj manager (camp handle at
`+0x240`), `+0xb0` = stage manager. (asm)

### 3.2 RequestSetupScene command (0x5dc), as `0x30c70` fills it
`cmd+0x38` round name (strncpy 0x3f), `+0x78` marker string (r8, optional), `+0xb8` entry index (edx), `+0xbc` ecx,
`+0xc0/+0xc4` current round / stage, `+0xc8` stack arg 3, `+0xcc` stack byte 1, `+0xcd` (Act mode == 5), `+0xce`
stack byte 4, `+0xcf` stack byte 2, `+0x28` 16 bytes from stack ptr 5. Ctrl byte = IsHost unless r9 points at one.

## 4. Dependencies, online, open points

- Online: the request goes to every member; only the host's GameServer executes it and broadcasts 0x7dc, so a guest
  pressing the trigger would move the whole room (gate it to host/offline). Guests in other town stages: same rules as
  any host departure (`town_split.md`). Camp sync uses CAMPCMD_* (vita_net.md). Room stays open in the camp (43bc60).
  Online result window has a 16 s timeout that picks "Return to town" = leave (town_session.md 12.1).
- Port hook pattern (asm-independent, read from the source): modules in `port/src/hle/*.cpp` with
  `install(uint8_t* base)` called from `port/tools/dcp_run/main.cpp:410-424`; byte-checked rel32 retargets into relay
  pages from `alloc_near` (`weapon_transmog.cpp:370-411`, `own_camera.cpp:655-790` incl. `save_args/restore_args`);
  env switches via `std::getenv("DCP_...")`. Dev-only gate: CMake `option(DCP_DEV_CAPTURE ...)` (port/CMakeLists.txt:141,
  compile definition on `dcp_run` only), F12 in `render_loop.cpp:213`, and `port/packaging/make-zip.sh:33` refuses a
  build dir whose CMakeCache has `DCP_DEV_CAPTURE:BOOL=ON`. `cpu_compat` patches 0x428f28 (andn) on old CPUs; no overlap
  with 0x428f17.
- Open: (1) are the selected allies instantiated in a camp loaded straight from town (the stable departure is round
  end kind 0x12, which goes through state 0x18, not mapped)? (2) what window 0xa shows for kind 0xc; (3) meaning of
  stage-data +0x49c and of the kind 1/2 flag (route / variant?); (4) memory with Town00 kept resident during the camp
  (`Act+0xb9` path, inferred); (5) score / "bonus multiplier" fields were not located (not needed for the trigger).

## 5. Recommended trigger (dev only)

1. Files: `port/tools/dcp_run/dev_camp.{h,cpp}`, compiled into `dcp_run` only inside `if(DCP_DEV_CAPTURE)` (or a new
   `DCP_DEV_CAMP` option plus a second grep in `make-zip.sh`); `install(base)` called in `main.cpp` after
   `weapon_transmog::install`, under `#ifdef`; hotkey (e.g. F8) in `render_loop.cpp` next to F12 sets an
   `std::atomic<int>` request (camp 0/1/2, default from `DCP_DEV_CAMP=A|B|C`).
2. Hook: retarget `call 0x58dbc0` at **0x428f17** (expect `e8 a4 4c 16 00`) to a relay that saves rdi/rsi, calls
   `dev_camp_tick(act = rdi)`, restores and jumps to `0x58dbc0`. Runs on the game thread at the start of every
   mode-2 Act frame.
3. `dev_camp_tick`: consume the request only if `Act+0x5b == 2`, `Act+0x108 == 9`, `(Act+0xec & [0xc15b20+0xc]) == 0`
   (no scene change pending), `Act+0xa4 == 0`, and IsHost (`[ps+0x168f0] == [ps+0x168f1]`, ps = `[gamesys+0x78]`; true
   offline). Log and drop otherwise.
4. Call `0x32250([gamesys+0x80], "round/Camp_A.brb" | B | C, -1, 0, nullptr)` once. Nothing else to set: the camp
   sysobj derives its id from the round, the per-round record at `Act+0x93b0` may stay zero (base objects). Optional
   for variant ingredients: write `Act+0x93b0 + r*8` = 1 or 2 and byte +4 = 1 before the call (meaning unverified).
5. Exit: play the camp; at the result / world map choose "Return to town" (world map = whole party, native path). The
   next round offered is 1 / 4 / 7 (UnderCitadel / MoldyDungeon / MageTower) if continuing instead.

Risks / unverified: allies may be missing (then test with a party that departed through the stable and inject at
round end instead: in state 2, overwrite `Act+0x114` with 0xb..0xd after the game writes it, e.g. at the common state-2
continuation `0x4306bc` that every branch jumps to; what that block does was not read); town + camp resident together (Act+0xb9); result window behaviour for a town-entered camp; online
guests standing in a shop stage when the host triggers.
