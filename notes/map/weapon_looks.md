# Weapon looks: how the equipped weapon picks its sprite (for a "weapon transmog")

PS4 eboot vaddrs, Vita 1.09 vaddrs (`update109.elf`).
Tags: **asm** = read in capstone, **inferred**, **unverified**.
Companions: colour_variants.md (3.4 files, slots), customize_online.md (hero sync, 0x31140 wrapper), story_progress.md (save layout).

## 1. Summary
Rating: **careful**; sections 6-8 add the icon and the dropped weapon (the look path is short and fully read; the work is in the per-player sync and the side file, as for Customize).

1. **The look is a pure function of (class, item id).** `PlayerArmsFtxName` 0x251f0(class, id) builds a temporary item from
   the id alone (0x1cc40), takes its **look index** = byte **+0x10 of the static master item table** (0xbdbc90, 660 x 0x1c,
   eboot .data, not a CPK file) and maps a per-class range of that index to `PLAYER/<CLASS>00_ARMSnn.FTX`. Rank, enchantments,
   durability and the per-item random bytes play no part. **asm**
2. The same look index also selects the **dropped-weapon object** (`*_armsNN_lost.mbs/.ftx/.mcb`, descriptor table 0xc19d20,
   index = look index) used by RefreshAppearance (preload) and the weapon-drop actor. "_lost" = the weapon knocked out of the
   hand lying on the floor (`DcDropItem_PlayerItem`, inferred from the drop path 0x2efeb0 -> 0x14d590).
3. **Online: nothing look-specific travels.** The hero record (9 equipment sets of 0x54-byte items + current set index
   +0x21a6) is serialized whole; every machine recomputes the look from the item id with the identical table (Vita 1.09
   table is byte-identical, asm compare). A transmog therefore needs our own value, synced like Customize.
4. **No free bits in the item.** The online item serializer 0xa8860 sends every field and all 32 bits of +0x40; the only
   spare bytes are the 2-byte paddings of the 8 enchant slots, which are not sent online and are uninitialised in real
   saves. => keep the choice in a side file keyed by hero uid, inject it into the hero padding (+0x116 block, 20 bytes left
   after Customize's 12) at the 0x31140 wrapper Customize already uses.
5. Hook: wrap the two `ArmsFtxName` vtable implementations (0x2dfba0, 0x1088b0; `rdi = player`) and the preview call
   0x39f49d; substitute the look item id, then call 0x251f0. Vita: 0x811ecef0 / 0x810a6606 and the preview 0x812a7856.

## 2. Function table (PS4)
| addr | name | role | conf |
|---|---|---|---|
| 0x251f0 | PlayerArmsFtxName(class, id) | temp item (0x1bd90 ctor, 0x1cc40 init id, rank -1) -> 0x214e0 look -> per-class range -> name table; out of range = `ARMS01` | asm |
| 0x25330 | PlayerShieldFtxName(class, id) | class 0 only: `master[id]+0x10 - 13` in 0..6 -> table 0x8bfdb0 (`SHIELD02..08`), else `SHIELD01`; other classes -> NULL | asm |
| 0x25370 | PlayerBodyFtxName | colour_variants.md | asm |
| 0x214e0 | Item_LookIndex(item) | 0x21520 special record ? `rec+4` (s16) : `master[id & 0x1ffffff]+0x10` (u8) | asm |
| 0x21520 | Item_SpecialGfxRecord | only kind 2 (with id bits 25..28 set) or kind 1 (consumables, runtime table 0xc190e0) -> 8-byte gfx table at 0xbd55a0; returns 0 for weapons/shields | asm |
| 0x215c0 | Item_LostDescriptor(item) | same look index -> 0x466e0 -> descriptor `{mbs, ftx, mcb}` (0x28 B) in 0xc19d20 (0x49 entries) | asm |
| 0x47120 | static init | fills the 0x49 descriptors (entry 4..11 Fighter arms lost, 12..19 Fighter shield lost, 20..27 Amazon, 36..43 Dwarf, 61..71 enemy weapons/crossbow/shield pick-ups) | asm |
| 0x46750 | ItemMaster_Get(id) | `0xbdbc90 + id*0x1c`, id < 0x294 | asm |
| 0x46ab0 / 0x46af0 | Item_IsWeapon / Item_IsShield | master kind in 5..10 / kind == 11 | asm |
| 0x2259c0 / 0x225af0 | Equip_GetWeapon / Equip_GetShield(container) | first item with kind test and **bit 30 of +0x40 (equipped)**; items at container+0x10, stride 0x7c, count = `[container+0x510]+0x352` (pointer to the save-format equipment set) | asm |
| 0x22f90 / 0x22ff0 | EquipSet_GetWeapon / GetShield(set) | same on a save-format set (items stride 0x54, count +0x352) | asm (22f90) |
| 0x2dfba0 / 0x2dfc00 | Player::ArmsFtxName / ShieldFtxName (vt+0xab8 / +0xac0) | `info = 0x281ae0(player)`; Equip_Get*(info+0x1e8); `0x251f0(info+0xcb class, id & 0x1ffffff)`; in 7 vtables (e.g. 0x8d4220) | asm |
| 0x1088b0 / 0x108910 / 0x108970 | same three, one more vtable (0x8d5830) | identical code | asm |
| 0x2a0040 | Player_RefreshAppearance (vt+0x8b0) | lost descriptor of the weapon -> handles +0xad0/+0xad8/+0xae0; arms name -> bank 0, slot 1 (+1 if `player+0x2980 == 7`) -> handle **+0xae8**; shield -> bank 1 slot 2 -> **+0xaf0**; body -> bank 2 slot 0 -> **+0xaf8**. Skips all binding when `0xcb9c0(info, 5)` != 0 (2a018a) | asm |
| 0x39f3a0 | HeroPreview_RequestRes | hero = `[this+0xa8]`; set = `hero+0x178 + 0x354*hero[0x21a6]`; 0x22f90 -> `0x251f0(hero+0x27, id)` at **0x39f49d**; 0x22ff0 -> 0x25330 at 0x39f4f2 | asm |
| 0x39f620 | HeroPreview_Update | state 2 -> 0x39f3a0; reload check compares **colour only** (`hero+0x28` vs `this+0x3c0`, 0x39fa6e) | asm |
| 0x2efeb0 | Player_DropWeapon (inferred name) | copies the equipped item (Equip_GetWeapon) into a drop request, stores `Item_LookIndex` (0x2f0172) | asm (calls), inferred (meaning) |
| 0x14d590 | DropItem init | copies an item record, picks its lost descriptor (0x215c0) | asm |
| 0x184490 / 0x1844b0 / 0x1844d0 | vt+0xa78/+0xa80/+0xa88 (MBS/FTX/MCB name) in 27 vtables | lost descriptor of the item held at `this+0x2984`; these are the DcDropItem classes (section 7) | asm |
| 0xa86a0 / 0xa8860 | EquipSet_Serialize / Item_Serialize | 10 items x (8 x {s16, u32}, +0x40 split 25/4/1/1/1 bits, +0x44, +0x48, +0x4c..+0x53) | asm |

Vita 1.09 equivalents:
| Vita | PS4 | note | conf |
|---|---|---|---|
| 0x81026bb0 | 0x251f0 | same ctor/init (0x8101bed0, 0x8101bb44), look 0x8101f7b8, same class ranges | asm |
| 0x81026e5e | 0x25330 | `master+0x10 - 13`, class 0 only | asm |
| 0x8101f7b8 / 0x8101f7d8 | 0x214e0 / 0x215c0 | lost descriptors 0x81869f00 (0x49 x 0x14) | asm |
| 0x8103f394 | 0x46750 | master table **0x817d8bac**, identical bytes to PS4 0xbdbc90 | asm |
| 0x811ecef0 / 0x811ecf30 | 0x2dfba0 / 0x2dfc00 | vt+0x558 / +0x55c; info = 0x8119a5b2(player), container info+0x1a8, getter 0x8115e26a (items at +0xc, stride 0x7c), class `info+0x9f` | asm |
| 0x810a6606 / 0x810a6646 | 0x1088b0 / 0x108910 | Fighter-vt variants (vita_customize_engine_109.md) | asm (per that note) |
| 0x8119cab2 / 0x810a2640 | 0x2a0040 / 0x104b10 | RefreshAppearance base / override | asm (per that note) |
| 0x812a7856 | 0x39f3a0 | HeroPreview_Refresh (arms + body) | asm (per that note) |

## 3. Data

### 3.1 Master item table (eboot .data, PS4 0xbdbc90 / Vita 0x817d8bac, 660 x 0x1c)
| off | meaning |
|---|---|
| +0x00 u32 | id (= index) |
| +0x04 u32 | kind. Weapons: 6 Fighter, 5 Amazon, 8 Elf, 7 Dwarf, 9 Sorceress, 10 Wizard; 11 Fighter shield; 12..20 armour/accessories; 1 consumables (sub-record in runtime table 0xc190e0); 3/4 pick-up enemy weapons |
| +0x08 u32 | index into the per-kind sub table (stats, 0x46d50 -> `[0xbc22d0..]` 4-byte entries) |
| +0x10 u8 | **look index** (arms / shield / lost-object) |
| +0x14 s32 | **icon index** (UseItem00.mbs motion 0x1b9 + index; read by 0x221e0), 1:1 with the look for weapons/shields |
| +0x18 u32 | flags (bit 2 tested by 0x46b50) |

### 3.2 Look index -> file
| class (info+0xcb) | weapon kind | look index range | files | count |
|---|---|---|---|---|
| 0 Fighter | 6 | 4..11 (4 = default) | `Fighter00_arms01..08` (+ `_lost`) | 8 |
| 0 Fighter shield | 11 | 12..19 (12 = default) | `Fighter00_shield01..08` (+ `_lost`) | 8 |
| 1 Amazon | 5 | 20..27 | `Amazon00_arms01..08` (+ `_lost`) | 8 |
| 2 Elf | 8 | 28..35 | `Elf00_arms01..08` (no `_lost`) | 8 |
| 3 Dwarf | 7 | 36..43 | `Dwarf00_arms01..08` (+ `_lost`) | 8 |
| 4 Sorceress | 9 | 44..52 | `Sorceress00_arms01..09` | 9 |
| 5 Wizard | 10 | 53..60 | `Wizard00_arms01..08` | 8 |
- Rule in 0x251f0: `nn = look - first + 1` when inside the class range, else `ARMS01` (so a foreign-class item gives the default look, never a crash).
- Name tables (eboot relro): 0x8bfc30 Fighter, 0x8bfc70 Amazon, 0x8bfcf0 Elf, 0x8bfcb0 Dwarf, 0x8bfd70 Sorceress (8 entries), 0x8bfd30 Wizard; shield 0x8bfdb0.
- CPK also has `Amazon00_arms00.ftx` (+ `_lost`) and `Sorceress00_arms00.ftx`, **referenced nowhere in the eboot** (no "ARMS00" string): two unused looks a transmog could offer through a custom name.
- Elf / Sorceress / Wizard never drop their weapon (descriptors 28..35, 44..60 have no files; inferred from 0x47120).

### 3.3 Item record (save 0x54 B; runtime copy 0x7c B with the same first 0x54)
| off | meaning |
|---|---|
| +0x00 + 8k (k 0..7) | enchant slot {s16 id (0xffff none), **2 bytes padding**, u32 value} |
| +0x40 u32 | bits 0..24 item id, 25..28 variant (special items), 29 set at creation, **30 equipped**, 31 flag |
| +0x44 / +0x48 | u32 x2 (0x186a0 at creation: durability / max, inferred) |
| +0x4c..+0x53 | rank (+0x4c), +0x4d, +0x4e, +0x4f random 0..2, +0x50/+0x51 stats bytes, +0x52/+0x53 0xff defaults |
- Equipment sets: hero+0x178 + set*0x354, 10 items, count +0x352, current set hero+0x21a6 (story_progress.md 4).
- The enchant-slot paddings are not written by 0xa8860 (online) and hold garbage in real saves (story_progress.md note).

## 4. Answers
1. **Inputs:** class = `info+0xcb` (preview: `hero+0x27`); item = first item in the current equipment set with weapon kind and bit 30; only
   `id & 0x1ffffff` is used. Look per item id via master `+0x10` (several ids share a look). Table is in the eboot, not a CPK file.
2. **Shield:** Fighter only, same mechanism (`+0x10` 12..19). Dwarf has no shield file; its slot 2 is the weapon (`player+0x2980 == 7` moves arms to slot 2).
3. **When:** RefreshAppearance runs only at scene setup (STEP_SETUP_CUSTOMSET, customize_online.md 3): town entry, quest start, stage change, return to town.
   Changing equipment in a menu does not re-run it until the next scene. The character create/edit preview (vt 0xb16dc0, owners CreateScreen 0x3ac9b0 and 0x3a40d0)
   calls 0x251f0 directly from the hero record's current set; it reloads only on colour change (0x39fa6e), so an equip change there is not
   re-evaluated (unverified whether another path resets the state). Whether the town inventory/equipment screen shows a sprite at all was not checked.
4. **Online:** hero record (incl. all 9 sets and +0x21a6) via 0xa9a70/0xaabe0; the player info's container points at the slot record's set
   (`container+0x510` -> set, count +0x352; asm), so the peer runs the same 0x251f0 on the same id. No look byte exists on the wire.
5. **Where to store:** not in the item (no spare transmitted bits; paddings are garbage and local-only). Side file `uid -> {weapon look id, shield look id}`;
   for online, a second record in the hero padding +0x116..0x135 (Customize uses 12 bytes, "OCC1"): e.g. "OTM1" + u8 weapon look + u8 shield look + check, injected
   and restored around 0x31140 exactly like Customize; read on peers from the slot record (`0x2e8670(info)`). Saves stay byte-identical.
   **Correction (run 2026-11-20, two-instance test):** hero+0x126..+0x135 is *not* free: by the time the slot record exists it holds a 16-byte name ("joinPlayer", "-----"), so only +0x116..+0x125 (Customize's "OCC1" block) survives. weapon_transmog.cpp carries its looks in the free bits 19..31 of that block's choice word.
6. **Icon:** separate function (`Item_SetIcon` 0x221e0, master `+0x14`), 1:1 with the look index for weapons/shields; one hook covers all screens (section 6).
7. **Hook:**
   - PS4: detour 0x2dfba0 and 0x1088b0 (`rdi = player`): `info = 0x281ae0(player)`, slot record `0x2e8670(info)` (or local hero for slot 0 offline) ->
     transmog look -> `return 0x251f0(info+0xcb, look_item_id)`. Store the choice as an **item id** (any id of the class's weapon kind) so 0x251f0 stays the
     single mapping; validate kind before use. Shield: 0x2dfc00 / 0x108910 -> 0x25330. Preview: patch the call at 0x39f49d (hero in `[r14+0xa8]`).
   - Vita 1.09: 0x811ecef0 / 0x810a6606 (-> 0x81026bb0), shields 0x811ecf30 / 0x810a6646, preview 0x812a7856.
   - Pitfalls: (a) takes effect at the next scene setup (handles +0xae8/+0xaf0 are cached until then; resources shared by name, so no reload cost for stock looks);
     (b) the lost-weapon object (0x215c0: preload 0x2a0130 and the drop actors) keeps the **real** look unless 0x215c0 is hooked too (section 7); (c) clones/afterimages call vt+0xab8 too, so they follow the hook (good);
     (d) 0xcb9c0(info,5) != 0 skips all binding (meaning unknown); (e) unused `ARMS00` files need a custom name string (keep it valid across the call, intern it);
     (f) Vita/old peers ignore the padding record and show the real weapon.

## 5. Dependencies / open questions
- Uses: resource manager 0x57cbb0, override banks 0x29d450/0x29d530 (colour_variants.md), hero sync 0x31140 / 0x26820 (customize_online.md).
- Open: meaning of `0xcb9c0(info,5)`; the exact drop trigger (0x2efe30 conditions); screen names of the 0x221e0 callers and the gear-change screen; whether the create/edit preview re-requests on equipment change; Fighter vs other vtable attribution of 0x1088b0 (0x8d5830) vs 0x2dfba0.

## 6. Item icon (follow-up)
**One central function draws every item picture:** `Item_SetIcon` **0x221e0**(item*, anim*, bool noTag). It is the only code in the
PS4 image that adds the icon motion base 0x1b9 (byte scan for `add/lea reg, 0x1b9`: one hit, asm). Vita 1.09 splits it in two:
`Item_IconIndex` **0x8101fd30**(item) and `Item_SetIcon` **0x8101ff96** (`addw r1, r0, #0x1b9` at 0x8101ffca), asm.

| addr | role | conf |
|---|---|---|
| 0x221e0 | icon index = `master[id]+0x14` (special kind-2 items with variant bits: `0x68ac20[(item+0)-0x175]+0x174`); -1 -> clear motion; else `0x578f40(anim, 0x1b9 + index)`; then overlay layers: Sorceress/Wizard weapons (kind 9/10) enable layer `item+0x4f` (0x577be0); bits 25..28 of +0x40 select tag layers 9 / 10+12 unless `noTag` | asm |
| 0x6d1f0 | helper: creates a `PLAYER/USEITEM00.MBS/.FTX` anim (name pointers at 0xbd54e0/0xbd54e8) and tail-calls 0x221e0 | asm |
| callers of 0x221e0 | 0x485ff0 (item detail panel; from 0x487d50, 0x495bf0), 0x48f390 (list rows; from 0x4901f0 <- 0x4c4760/0x4c89a0/0x4cefb0), 0x489e20 (from 0x4fdd80/0x50ca40), 0x4965b0, 0x4f44f0, 0x4f90d0 / 0x4f9dc0 (from 0x4f8940), 0x6d1f0 (from 0x48aff0, 0x4ec620, 0x51e510, 0x527700) | asm (calls); which screen is which: unverified |
| Vita 0x8101ff96 callers | 0x8105ec8c, 0x81329506, 0x8132d712, 0x8132e3d6, 0x8136b516, 0x8136ccf2, 0x8136e602, 0x813720e0 (8, same count as PS4) | asm |
| Vita 0x8102013c | second user of 0x8101fd30: range test `icon in 0xa5..0xbd` (special items; PS4 counterpart not located) | asm |

- **Atlas:** `player/UseItem00.mbs` + `UseItem00.ftx` (DRACRO.CPK; 725 motions). Icon cell = **motion 0x1b9 + icon index** (441 and up).
  Weapons/shields use 441..497, armour up to 580. Not in Interface_US / Menu_US.
- **Icons follow the look 1:1 (checked over the whole table):** for kinds 5..11 every look index has exactly one icon index and back
  (Fighter 0..7, shield 8..15, Amazon 16..23, Dwarf 24..31, Elf 32..39, Wizard 40..47, Sorceress 48..56). So the icon of item X = the icon of X's
  look: swapping the item id gives a matching sprite + icon pair. The unused `ARMS00` looks have no icon.
- Every screen passes the **item record** into 0x221e0, so one hook covers inventory, detail, shop, loot and the rest, unless a screen draws icons
  without it (the 0x1b9 scan finds none; a table-driven path would not show up: unverified). The online gear-change screen was not identified among the callers.
- Hook: PS4 detour 0x221e0 (prologue `55 48 89 e5 41 57`): if the record is transmogged, copy it to the stack, replace bits 0..24 of +0x40, call the
  original with the copy. Vita: detour 0x8101fd30 (returns the index; also feeds 0x8102013c, harmless for weapon ids) or 0x8101ff96.

## 7. Dropped weapon (`_lost`) (follow-up)
| addr | role | conf |
|---|---|---|
| 0x2efe30 -> 0x2efeb0 | Player_DropWeapon (inferred name): when the `player+0xd08` word is set and the checks pass, copies the **equipped weapon record** (Equip_GetWeapon, ymm copy of 0x79 bytes) into a request object (0xffd50, msg 0x13d3, type byte 0x47) sent through `player vt+0x168`; a second message (0x138b/0x138c, `vt+0x858`) carries `Item_LookIndex` (0x2f0172) | asm (copy), inferred (trigger: weapon knocked out of the hand) |
| callers of 0x2efe30 | 0x109550, 0x1a9440, 0x1dcff0 | asm |
| 0x4366a0 | scene command handler (from 0x4355f0, 0x436fb0, 0x436e10, 0x437a00, 0xcaa90): `0x2b95b0(..., item = cmd+0x74)` on **every machine** | asm |
| 0x2b95b0 | object factory (type, subtype, ..., item* as 7th arg); for drop items copies the record into `obj+0x2984` (ymm store 0x2bbb39) | asm |
| 0x185b80 | DcDropItem_PlayerItem ctor (vtable 0x96cc28; base DcDropItem 0x96ac50); the 27 vtables with 0x184490 are DcDropItem classes | asm |
| 0x184490 / 0x1844b0 / 0x1844d0 | DcDropItem vt+0xa78 / +0xa80 / +0xa88 = MBS / FTX / MCB name = `0x215c0(obj+0x2984)` -> descriptor (look index) in 0xc19d20 | asm |
| 0x14d590 | item-holding object init: copies a record to +0x90, takes the 0x215c0 names | asm |
| 0x2a0130 | RefreshAppearance preloads the equipped weapon's lost descriptor (handles +0xad0/+0xad8/+0xae0) | asm |
| Vita | 0x811f600c (= 0x2efeb0, calls 0x8101f7b8); 0x810f4ee6 / 0x810f4efe / 0x810f4f16 (= vt+0xa78..0xa88); 0x810cff42 (= 0x14d590); 0x8119cab2 (preload); lost descriptor fn 0x8101f7d8, table 0x81869f00 | asm (callers of 0x8101f7d8 / 0x8101f7b8), PS4 pairing inferred from shape |

- The dropped weapon is a **separate actor built from a copy of the real item record**, carried in a scene command and created on every machine.
  Each peer computes the look itself via 0x215c0 on `obj+0x2984`; the actor does not ask the player for a look (no owner access in 0x184490).
- Only Fighter (weapon), Amazon and Dwarf have lost files. Fighter shield lost files exist but no shield drop path was found (unverified).
  Elf / Sorceress / Wizard descriptors are empty.
- Hook: PS4 detour **0x215c0** (prologue `55 48 89 e5 53 50`), Vita **0x8101f7d8**: substitute the id on a stack copy when the record is transmogged.
  This covers the dropped actor (all DcDropItem classes call it; only player items will match), the 0x14d590 object and the preload at 0x2a0130
  (so the preloaded names equal the drop's and no load hitch occurs). Never modify the record: it is picked up and goes back into the equipment.
- Online: the peer runs 0x215c0 on the record from the scene command with no player pointer, so it must recognise the record -> **record matching** (section 8).

## 8. One hook upstream? (follow-up)
- The three visuals reach the id by **different paths**: sprite = vt+0xab8 -> 0x251f0(class, id) -> temp item -> 0x214e0 -> `master+0x10`;
  dropped weapon = 0x215c0(record) -> `master+0x10`; icon = 0x221e0(record) -> `master+0x14` (inline). The only shared point is `ItemMaster_Get`
  0x46750 (Vita 0x8103f394), also used by the name (0x209d0), price (0x1c6e0), stats (0x46d50), kind tests and drop logic. **Not suitable.**
- Recommended: **three thin wrappers sharing one lookup** `look_for(record) -> substitute item id or 0`:
  1. sprite: vt+0xab8 (0x2dfba0, 0x1088b0) + preview call 0x39f49d; shield vt+0xac0 (0x2dfc00, 0x108910) + 0x39f4f2. Vita 0x811ecef0 / 0x810a6606, 0x811ecf30 / 0x810a6646, preview 0x812a7856 / 0x812a775c.
  2. dropped weapon + preload: 0x215c0 (Vita 0x8101f7d8).
  3. icon: 0x221e0 (Vita 0x8101fd30).
  Wrappers 2 and 3 call the original on a **stack copy** with bits 0..24 of +0x40 replaced. Nothing writes the real record, so the save, the
  serializer (0xa8860), the name (0x209d0), the price (0x1c6e0 / 0x1cb90 / 0x1cbc0) and the stats stay untouched. Leave 0x214e0 alone (also feeds
  the 0x2efeb0 message).
- **Record matching:** key = the serialized fields only: 8 x {s16, u32} at +0..+0x3f (skip the 2-byte paddings, not sent online), +0x40 bits 0..28,
  +0x4c..+0x53 (+0x44/+0x48 durability may change in play: leave out, unverified). Local: side file uid + key -> substitute id. Online: the hero
  padding record carries the substitute for the equipped weapon (and shield); a peer compares a record with the equipped weapon of each slot record
  (`0x2e8670`, set `+0x21a6`). The dropped weapon matches its owner's equipped item because it is a byte copy.
- Effects: items in shops / loot / other lists are not transmogged and do not match. Two identical records (same id, enchants and bytes) would
  share a transmog (acceptable). Changing the transmog in town changes icons at once but the in-game sprite only at the next scene setup.
