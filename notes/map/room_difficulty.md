# Difficulty (Normal / Hard / Infernal / Ultimate) and how a room advertises it

Addresses are eboot vaddrs. **(asm)** = read in capstone, **(inferred)** =
deduced from structure, **(unverified)** = guess. Builds on `online_room_attrs.md` sections 2, 5 and the second "## 7",
and `story_progress.md` sections 3-5. Runtime check: four live lobby rooms
(2026-10-27; r3 = an Ultimate room, solo, level 106).

## 1. Summary

* **The difficulty is one byte per hero, `hero+0x21a9` (the "tier")**: **0 = Normal, 2 = Hard, 4 = Infernal, 99 (0x63)
  = Ultimate** (asm). 1 and 3 exist in the tables but nothing can select them. The live session copy is the dword
  `[[platform+0x120]+0x84]` plus an "Ultimate" byte `[[platform+0x120]+0x70+0x19]` = (tier == 99).
* **It is chosen at the Temple by praying**: the prayer table (20 entries) holds six `DC_BUFFID_PRAY_CHANGE_DIFFICULTY`
  entries (indices 14..19) whose field `+0x14` is the tier to set. Picking one writes it through `FUN_00026b40` (asm).
  The only automatic change is a one-off town event after an ending: Normal ending -> Hard (2), Hard ending -> Infernal (4).
* **Ultimate unlock** = the hero has cleared Hard (`hero+0x6f >= 0x31`) **and** `hero+0x101 != 0`; `hero+0x101` is set
  once by the results-screen logic when a counter, most likely the Labyrinth of Chaos floor, reaches 8 (asm for the
  check; the meaning of the counter is inferred).
* **What the room advertises: the tier, unchanged between town and dungeon.** Packed int attr `0x53` bits [4:2] =
  0 / 2 / 4 / **5** (99 is squashed to 5, asm `bbb6e`), and the RoomInfo wire blob (bin attr 0x55 and 0x57, the same
  bytes) carries the raw u16 at wire offset **0x4c** = 0 / 2 / 4 / **99**. The live rooms agree: r3 (Ultimate)
  published 99, r0..r2 (level 14 / 20 / 28, below the Normal cap) published 0.
* Runtime confirmation 2 (2026-10-27): the same level-106 host prayed from Ultimate to Infernal and moved from round 3 to
  round 5; its packed [4:2] went 5 -> 4. So the tier follows the Temple choice, not the round, and a high level does not
  mean Ultimate.
* **Lobby-side decoding error (fixed 2026-10-27):** packed 5 had been read as "Infernal". Raw 5 is Ultimate; 4 is the
  only Infernal value.
* **Matchmaking is split by tier**: all three search builders send `{EQ, slot 10, own tier}`, the search packer also
  turns 99 into 5 (`b9216`), and the packed `0x53` filter is an exact match. So Ultimate, Infernal, Hard and Normal
  players never see each other in a random or quest search (asm on the client side; how the server matches is ours).
* Rating: **careful**. The tier chain and the decoding are asm-verified end to end and backed by runtime data. Still
  open: the exact Ultimate unlock counter, and the meaning of flag-word bits 0..3.
* Correction to `online_room_attrs.md` (second section 7): `FUN_003c1770` is the **Temple prayer** handler, not a town
  portal, and the 32-byte records from `FUN_0006a840` are **prayer offers**, not round records. A host does not pick up a
  new value when it enters a dungeon. The "0 observed in round 5" host was simply on Normal. The town event value is
  "4 if `FUN_00083ab0(hero) > 1` else 2", and it only fires at counter 0x2f / 0x31, not on every town visit.

## 2. Function table

| addr | proposed name | role | conf |
|---|---|---|---|
| `0x26b40` | `Players_SetTier(players, tier, slot)` | writes `hero+0x21a9` of the slot's player (slot must be in use), session `+0x84`, Ultimate byte via `FUN_00024a30(tier==99)`, `+0x88` = first-half flag (`FUN_00086ee0`) | high (asm) |
| `0x26820` | `Player_SetHero` (tier part) | when a hero record is loaded into a local player: copies `hero+0x21a9` into the player and into session `+0x84`, then sets the Ultimate byte (26a06..26a51) | high (asm) |
| `0x4296a0` | client connect state machine | joiner copies the host's per-player byte into `+0x84` (`42a8c1`; from `online_room_attrs.md`) | med |
| `0x3c1770` | `Temple_PrayUpdate` | selected prayer: required loop `rec+4` <= `FUN_00086f50(hero0)`, gold `rec+8` taken from `slot+0xaf238`, if the buff type's id word == 0x43 (CHANGE_DIFFICULTY) -> `FUN_00026b40(players, rec+0x14, 0)` at `3c2490` | high (asm) |
| `0x3bcc40` | `Temple_BuildPrayList` | lists entries whose `rec+4` <= loop; entry **19 (Ultimate)** also needs `byte[players+0x1a9]` = `hero0+0x101` != 0 (`3bd173..3bd183`) | high (asm) |
| `0x3bc900` / `0x3bd2e0` | prayer row widgets | grey out (loop < `rec+4`); for entries 14..19 a second flag when `FUN_00083ab0` < `rec+4` | med |
| `0x6a840` | `PrayTable_Get(i)` | `i <= 19` -> `0xbf16a0 + i*32` (pointer at `0xbc2368`, RELATIVE reloc) | high (asm) |
| `0x6a860` | `PrayTable_Name(i)` | message-sheet lookup for the row text | med |
| `0x10020` | `BuffType_Get(id)` | `id < 0x21c` -> `0x8bc630 + id*24`; entry 0x67 = `DC_BUFFID_PRAY_CHANGE_DIFFICULTY` (name ptr at +8, id word 0x43 at +0x10) | high (asm) |
| `0x3c6a80` | `Town_DifficultyUpEvent` | if hero0 counter == 0x2f (`FUN_00086e20`) or == 0x31 (`FUN_00086e30`): for each local slot in that state, tier = 4 if `FUN_00083ab0(hero0) > 1` else 2, then notices 0x55b / 0x55c / 0x55d with the new level cap | high (asm) |
| `0x24e40` | `Session_DifficultyIndex` | `[+0x84]`, 99 -> 4, then table `0x6aa4d0` {0,0,1,1,2}: 0 = Normal, 1 = Hard, 2 = Infernal **or Ultimate** | high (asm) |
| `0x24a40` / `0x24a30` | `Session_IsUltimate` get / set | byte `+0x19` of the `+0x70` sub-block; ~50 readers | high (asm) |
| `0x4f950` | `LevelCap(tier, firstHalf, ultimate)` | ultimate -> 254, firstHalf -> 34, else table `0x6abcb0[tier]` = {34, 64, 64, 98, 98}, out of range -> 98. 0-based caps, so 35 / 65 / 99 / **255** | high (asm) |
| `0xe3c80` (and `e2b00`, `e3d30`, `e3e50`, `e4a10`, `c8ba0`) | `Actor_EffectiveLevel` | `min(byte[actor+0xca], LevelCap(...))`: `actor+0xca` is the raw level | high (asm) |
| `0x86f50` | `Hero_Loop` | `hero+0x6f`: 0x2e..0x30 -> 1, 0x31..0x32 -> 2, > 0x32 -> 3, else 0 (number of endings seen) | high (asm) |
| `0x83ab0` | `Hero_StoryTier` | 0x30/0x31 -> 2, >= 0x32 -> 4, else 0 | high (asm) |
| `0x83ae0` | `Hero_MaxTier` | `hero+0x101` != 0 -> 99, else `FUN_00083ab0` (callers 27430, 48e070, 48e160; used with `LevelCap`) | med |
| `0x87180` / `0x871b0` | `Hero_CanEnd(mode)` / `Hero_EndLoop(mode)` | ending scene `FUN_004c3ea0` passes mode = `Session_DifficultyIndex` (`4c3fc4`): mode 0 needs counter < 0x2e -> 0x2e, mode 1 needs == 0x30 -> 0x31, mode 2 needs == 0x32 -> 0x33; plus 9 per-mode flags `hero+0x77.. / 0x80.. / 0x89..` (`FUN_0008a900`) | high (asm) |
| `0x519d70` | results-screen state machine | sets `hero+0x101 = 1` + notice 0x53c when a counter == 8 (`51bf6d..51d42a`), `hero+0x102 = 1` + 0x53d at 0x62; when Ultimate is on, notice 0x55f at 0xc34e | high (asm) / counter meaning inferred |
| `0x438d00` | `Act::BuildRoomInfo` | `info[0x54] = (u16)[+0x84]` at `4393ef..4393f6`; `info[0x65]` = `byte[actor+0xca]`; `info[0x60+n]` / `info[0x64]` = `[[actor+0x1e0]+0x39e0]` | high (asm) |
| `0xbba60` | `BuildRoomAttrs` | packed `0x53` [4:2] = `(tier<<2)&0x1c`, tier == 99 -> 0x14; bin 0x57 (len <= 0xff) and 0x55 (len <= 0x100) are both a copy of the serialized blob at `DcNet+0xe58` | high (asm) |
| `0xb8fd0` | search packer | slot 10 value: 99 -> 5 (`b920e..b921a`) | high (asm) |
| `0x50f2e0` / `0x4d3e80` / `0x5131f0` | search builders | all send `{op 1, slot 10, [+0x84]}` (`50f41a`, `4d4172`, `5132f1`) | high (asm) |
| `0x29320` | `Players_PadOption(players, k)` | byte `slot+0xaf208+pad` for local player k (`FUN_0008bd20`), feeds flag-word bits 0..3 | high (asm) / meaning open |
| `0x5102f0` | menu toggle | flips that per-pad byte between 0 and 1 (`FUN_0008bd30`); also written in `FUN_003a9950` | med |
| `0x39e050` | NPC talk step | increments `hero+0x21a7` via `FUN_00082f10` after the first half: **0x21a7 is not the difficulty** | med |

## 3. Data

### 3.1 Hero record (0x21d0 B; in a file at payload `0xa4d0 + f*0xaf8d4 + k*0x21d0`, f = DATA 1..3, k = character)

| off | meaning |
|---|---|
| `0x26` | u8 level, 0-based (the same value the actor carries at `+0xca`; caps above are 0-based) |
| `0x6f` | story counter: < 0x2e before the Normal ending, 0x2e/0x2f after it, 0x30 = Hard running, 0x31 after the Hard ending, 0x32 = Infernal running, 0x33 after the Infernal ending |
| `0x101` | u8 **Ultimate unlocked** (Temple entry 19 visible; `Hero_MaxTier` = 99) |
| `0x102` | u8 second one-shot flag of the same results-screen block (notice 0x53d at counter 0x62; meaning unverified) |
| `0x21a7` | NPC conversation step (not difficulty) |
| `0x21a9` | u8 **tier: 0 Normal, 2 Hard, 4 Infernal, 99 Ultimate** |

Persistence: `hero+0x21a9` is inside the record and is reloaded into the session by `FUN_00026820`, so it is the
saved choice (inferred from the load path; a test save has a level-61 hero at counter 0x30 with tier 0,
which fits a hero switched back to Normal at the Temple).

### 3.2 Prayer table (`0xbf16a0`, 20 x 32 B, `FUN_0006a840`)
`+0x00` index, `+0x04` required loop (`FUN_00086f50` >= this; 100 = never), `+0x08` gold cost, `+0x0c` second
amount (unverified), `+0x10` buff type id (`FUN_00010020`), `+0x14` parameter. Entries 0..13 are the other prayers
(`DC_BUFFID_PRAY_*`: ticket conversions, LP, score, gold, duplicate, rank-up, item effect). Entries **14..19** are type
`PRAY_CHANGE_DIFFICULTY`, cost 0:

| entry | tier (`+0x14`) | needs loop | extra | = |
|---|---|---|---|---|
| 14 | 0 | 1 | - | Normal |
| 15 | 1 | 100 | - | never offered |
| 16 | 2 | 1 | - | Hard |
| 17 | 3 | 100 | - | never offered |
| 18 | 4 | 2 | - | Infernal |
| 19 | 99 | 2 | `hero0+0x101 != 0` | **Ultimate** |

So once the hero has seen an ending, it can switch freely among the unlocked tiers at the Temple. Only the praying
player's own slot (slot 0, `edx = 0` at `3c2484`) gets its `hero+0x21a9` changed. The session dword is shared by all.

### 3.3 RoomInfo fields (struct / wire offsets, see `online_room_attrs.md` 2)

| struct | wire | content | difficulty? |
|---|---|---|---|
| `0x54` | **`0x4c`** u16 | tier raw: 0 / 2 / 4 / **99** | **yes, the only field** |
| `0x42` | `0x3a` | round index (attr 0x4d) | no |
| `0x44`/`0x46` | `0x3c`/`0x3e` | RandomDungeon / Arena params (attr 0x4e/0x4f) | no |
| `0x5c` | `0x54` | `word[scene+0xf0]` sub-id | no |
| `0x5e` | `0x56` | flag word: bits 0..3 = `Players_PadOption(k) == 1` for k = 0..3; 0x20/0x40/0x80/0x100 = slot 0..3 occupied; 0x200 = `FUN_00026220`; **0x400 = host counter > 0x2c** (`FUN_00477c60` -> `FUN_00086f00`, `4393c5`); 0x1000 = matching vslot `+0x258`; 0x8000 = stamped by `SetRoomInfo` | no |
| `0x60..0x63` | `0x58..0x5b` | class id `[[actor+0x1e0]+0x39e0]` of each occupied slot in order, 0xff = none. Written by the class constructors: 3 in `FUN_001a1410` ('Dwarf'), 5 in `FUN_0040a450` ('Wizard'); 0/1/2/4 in `1d1d60` / `102110` / `1af1d0` / `341260` (class names for these unverified) | no |
| `0x64` | `0x5c` | host's class id (same source) | no |
| `0x65` | `0x5d` | host's raw level `byte[actor+0xca]`, 0-based | indirect only |

The live rooms match: r3's flags 0x862a = bits 1 and 3 (pad options) + 0x20 + 0x200 + 0x400 + 0x8000. r1 with three
members has 0x20/0x40/0x80.

## 4. Decoding a room's difficulty on the lobby side

Preferred: the **int attr `0x53`**, which the lobby already stores. `t = (v >>> 2) & 7`:

| t | name | confidence |
|---|---|---|
| 0 | Normal | high (asm + 3 live rooms) |
| 2 | Hard | high (asm). No live Hard room seen yet |
| 4 | Infernal | high (asm + the live 5 -> 4 switch) |
| **5** | **Ultimate** | high (asm + live r3) |
| 1, 3 | Normal / Hard by the game's own table; never produced | high that they do not occur |
| 6, 7 | Unknown | cannot occur |

Equivalent from the bin attr **0x55 (or 0x57) wire u16 at offset 0x4c**: 0 Normal, 2 Hard, 4 Infernal, 99 Ultimate.
Both come from the same `info[0x54]`.

As a raw -> name table indexed by `t`: `["Normal", "Normal", "Hard", "Hard", "Infernal", "Ultimate"]`.

**Level > 99 is not a safe fallback.** The level byte is raw and not clamped. A hero that levelled past 99 in Ultimate
and then prayed back to Infernal (or Normal) still publishes that level, while its effective level is capped. The
reverse case also fails: a fresh Ultimate hero below 99 would not be caught. Use the tier field. The level only shows
that the hero has played Ultimate at some point.

Town vs dungeon: identical. `+0x84` has no writer on round entry (the three writers are the Temple / ending event,
hero load and client join), so a host publishes the same tier in town and in every dungeon.

## 5. Checking an Ultimate save (SAVE0.DAT, offsets = payload = file offsets)

For DATA f (0..2) and character k (0..2), base `B = 0xa4d0 + f*0xaf8d4 + k*0x21d0` (DATA 1, character 0: `0xa4d0`):

| offset | expect for the Ultimate hero |
|---|---|
| `B + 0x21a9` | **0x63 (99)** if the save was written with Ultimate selected (0 / 2 / 4 for the other choices) |
| `B + 0x101` | **1** (Ultimate unlocked) |
| `B + 0x6f` | >= 0x31 (Hard cleared); 0x32 / 0x33 if Infernal was played or cleared |
| `B + 0x26` | the level byte (0-based; live room showed 106) |
| `B + 0x27` | class id; probably equal to the room's host class byte (r3: 1), same numbering unverified |
| `B + 0x102` | 0 or 1 (second results flag, for interest) |

A hero with `+0x21a9 == 0x63` and `+0x101 == 0` would contradict this map.

## 6. Dependencies and open questions

* Imports: none specific. Data: prayer table `0xbf16a0`, buff-type table `0x8bc630` (relro), cap table `0x6abcb0`,
  index table `0x6aa4d0`. Message sheet ids 0x53c / 0x53d / 0x55b..0x55d / 0x55f (text not read).
* Open: (1) the exact counter behind the `hero+0x101` unlock (`[[app+0x88]+0xa8] == 8` in `FUN_00519d70`, read on the
  RandomDungeon path; most likely the Labyrinth of Chaos floor). (2) What the per-pad option byte `slot+0xaf208+pad`
  (flag bits 0..3) is. It is toggled in an online-menu routine (`FUN_005102f0`, caller `FUN_0050da90`), name unknown.
  (3) Whether `FUN_004296a0` also writes the joiner's `hero+0x21a9` (it writes `+0x84`; a guest's save would then pick
  up the host's tier, unverified). (4) A live Hard room, to see 2 on the wire (4 was seen on 2026-10-27).
