# Player colour variants (character "colour" choice)

Addresses are eboot-relative. "(unverified)" = inferred, not read in asm.
Companions: render_cmds.md 3.1 (sprite DrawCmd), mbs.md (Part table), ftx.md, story_progress.md (hero record).

## 1. Summary
The colour a player picks (hero record `+0x28`, 0..4) does **not** go through the colour-matrix path of the sprite
renderer. It selects a **different texture file**: `PLAYER/<Class>0N.FTX`, N = colour (00..04). Each of these is one
complete, separately painted 4096x4096 BC7 "arranged" atlas (Dwarf/Fighter have 2 extra sheets). The character's
single `<Class>00.MBS` is shared by all five colours; the body texture reaches the sprite through the per-anim
**texture-override banks/slots** (owner `+0x110` banks, `+0x130` slots, DrawCmd flag 0x10), with
bank 0 = weapon ("arms") FTX, bank 1 = shield FTX, bank 2 = body colour FTX.

So: no per-element colour data exists anywhere. The five presets are five full repaints; hair, skin, clothes and
boots are just regions of the same atlas. The game has no "colour element" concept and no mask texture on
characters.

Elements *are* physically separate in the data, though: every atlas piece (part id, 1:1 with a UV rect) is its own
textured quad in the MBS, and the part ids come in bands of 100 that look like body regions. That is what makes a
per-element recolour possible as a mod (section 5).

Rating: **careful**. The data path is fully read in asm. A per-element recolour feature needs either new art plus an
MBS edit (no engine change), or a small loader hook. It also needs someone to label which piece-id bands are hair,
boots and so on. That labelling is manual work per class, and the bands are only guessed (unverified).

## 2. Function table
| addr | proposed name | role | conf |
|---|---|---|---|
| 0x25370 | PlayerBodyFtxName(cls, colour) | jump table over 6 classes; colour 1..4 -> per-class 4-entry string tables (0x8bfdf0, 0x8bfe10, 0x8bfe30, 0x8bfe50, 0x8bfe70, 0x8bfe90), colour 0 **or >= 5** -> `PLAYER/<CLASS>00.FTX` (`dec esi; cmp esi,4; jae base`) | high (asm) |
| 0x251f0 | PlayerArmsFtxName(cls, weaponItemId) | weapon item id (`item+0x40 & 0x1ffffff`) range -> `PLAYER/<CLASS>00_ARMSnn.FTX` tables (0x8bfc30..) | high (flow), med (ranges) |
| 0x25330 | PlayerShieldFtxName(cls, itemId) | Fighter shield FTX | med |
| 0x39f3a0 | HeroPreview_RequestRes | town/creation preview: `hero+0x27` class + `hero+0x28` colour -> 0x25370 (asm 0x39f509..0x39f511), weapon (equip set `hero+0x21a6`) -> 0x251f0, shield -> 0x25330; requests resources into `this+0x380..0x3a0` (+0x3a0 = body FTX); caches colour at `this+0x3c4` | high |
| 0x39f620 | HeroPreview_Update (state machine) | once loaded: Anim_Load(this+0xb0, ...), sets anim flags `+0xb8 = (x & 0xefd7fff9) | 0x10280004` (bit 28 = tex override on; **bit 31 colour matrix not set**), then banks/slots: bank0 = arms -> slot 1 (Dwarf: slot 2), bank1 = shield -> slot 2, bank2 = body -> slot 0, Dwarf: slot 1 = bank2 child 1. Reloads when `hero+0x28 != this+0x3c0` (0x39fa6e) | high |
| 0x108970 | Player::BodyFtxName (vtable slot +0xac8) | `PlayerBodyFtxName(info+0xcb, info+0xcc)`, info = `player+0x9b8` (0x281ae0) | high |
| 0x1088b0 / 0x108910 | Player::ArmsFtxName (+0xab8) / ShieldFtxName (+0xac0) | from the equipped item (info+0x1e8 list) | high |
| 0x2a0040 | Player_RefreshAppearance | in-game: resets override slots on the 6 anim objects (`player+0x120, +0x10c0, +0x1390, +0x1660, +0x1930, +0x1c00`, 0x577fd0), calls vt+0xab8/0xac0/0xac8, then `29d450(bank, path)` + `29d530(slot, bank, child)`: bank0 arms -> slot r12d (from 0xcb9c0(info,5)), bank1 shield -> slot 2, bank2 body -> slot 0; Dwarf extra via `player+0x2980 == 7` | high (calls), med (Dwarf branch) |
| 0x29d450 / 0x29d530 | Actor_LoadOverrideFtx / Actor_SetTexOverride | fan-out to all anim objects of the actor (+ virtual vt+0xf50) | high |
| 0x1084d0, 0x1d21e0 | Player clone/afterimage setup | `90df0(anim, mbs vt+0xa78, ftx vt+0xa80)`, then `92950(anim, 0/1/2, arms/shield/body)`; generic 0x92dc0 / 0x1dbe40 then map **slot = bank+1** for these secondary anims (asm) | med |
| 0x577d20 | Anim_LoadOverrideFtx(anim, bank 0..3, path) | (re)loads FTX resource into `anim+0x110 + 8*bank` | high |
| 0x577ed0 | Anim_SetOverrideBank(anim, bank, path) | 577d20 + 577f00 | high |
| 0x577f00 | Anim_ClearSlotsOfBank | slots whose bank byte == bank -> 0xffff | high |
| 0x577fd0 | Anim_ResetTexSlots | 16 x 0xff at `+0x130` | high |
| 0x577fe0 | Anim_SetTexOverride(anim, slot 0..7, bank 0..3, child 0..7) | `anim+0x130+2*slot = {bank, child}` | high |
| 0x573bb0 | Layer_BuildDraw (mbs.md) | copies owner -> DrawCmd: tex-override slots (0x574f1e..0x5750aa), colour transform (0x574e41..0x574f10, 0x5750ec), flags | high |
| 0x5a7260 | DrawCmd_Execute (render_cmds 3.1) | colour matrix build 0x5a78bb..0x5a7aa6; per-part texture from override slot 0x5a8ef0 | high |
| 0x575e90 / 0x57a0a0 / 0x577110 | Anim clone / masked copy (mask bit 0x4000 = colour transform) / reset | the only writers of owner `+0x20e/+0x20f` and colour-transform bit 31 found by operand scan | high (what they do), see open item 1 |

## 3. Data structures

### 3.1 Hero record (save, story_progress.md 4)
- `+0x27` s8 class 0..5; `+0x28` u8 **colour 0..4** (creation state 4 cycles 0..4); `+0x29` u8 0..1 (creation
  state 5; meaning not established).
- Player info struct (`player+0x9b8`, ctor 0x2a3c0, vtable 0x8c08f8): `+0xcb` class, `+0xcc` colour. The offset
  difference (0xa4) suggests a copy of the hero header at info+0xa4 (unverified: copy site not read).

### 3.2 Anim owner (the 0x860-byte animated object; offsets as used by 0x573bb0)
| off | meaning |
|---|---|
| +0xb8 u32 flags | bit 28 (0x10000000) **texture override enabled** -> DrawCmd `+0x1f5 |= 0x10`; bit 31 **colour transform** -> `+0x1f5 |= 0x40`; bit 14 -> 2, bit 30 -> 0x20, bit 15 -> 4, bit 32 -> 0x80 (DrawCmd +0x1f5) |
| +0xd8 | base FTX (the one paired with the MBS; for players a placeholder, e.g. `Dummy_<Class>.ftx` has two 2x2 textures, unverified that this is the one loaded) |
| +0x110 + 8*b | 4 override FTX banks (b = 0..3) |
| +0x130 + 2*s | 8 override slots {s8 bank (0..3, else none), u8 child index} |
| +0x20e / +0x20f | colour factor byte / **colour-matrix preset** (-> DrawCmd +0x232 / +0x233) |
| +0x210..+0x23c | custom 3x3 matrix rows (row r at +0x210 + 0x10*r, 3 floats) -> DrawCmd +0x240..+0x26c |
| +0x240/+0x244/+0x248 | per-row output scale -> DrawCmd +0x270/+0x274/+0x278; +0x24c byte -> +0x27c |

### 3.3 DrawCmd (0x280 B) texture overrides and colour matrix
- Override slots: **DrawCmd +0x110 + 0x10*s, s = 0..7**, each {FTX bank ptr, s8 child}. Written by BuildDraw from
  the owner (asm 0x574f29..0x5750aa). mbs.md says +0x90 for the ctor zero-init; the slots actually used are at
  +0x110.
- In Execute, when `+0x1f5 & 0x10`: **slot index = part byte +7** (the MBS "FTX child index"); texture =
  `slot.bank->vfunc+0xe8(slot.child)` (0x5a8ef0..0x5a8f0e). So part +7 is a *slot* number on override-enabled
  sprites, and a plain child index otherwise.
- Colour matrix (permutation bit 2, PS cb slot 2, 0x30 B): built **once per DrawCmd before the part loop**
  (0x5a78d2..0x5a7aa6). No per-part code clears bit 2, so it applies to every part of the sprite. Layout: 3 float4
  rows `(m_r0, m_r1, m_r2, scale_r)`, `scale_r = 1/(row sum) * cmd[+0x270 + 4r]` (all three scales 1.0 if row 0 sums to 0).
  Preset 1..5 (`+0x233`) reads 9 coefficient arrays at 0x79f950..0x79fa50 (5 floats each, 0x20 apart); 0 or >= 6 =
  custom matrix at +0x240. The five presets are the five **non-identity RGB channel permutations** (exactly one 1.0
  per row, read from the table). This is a palette swap for the whole sprite.
- Mask texture slot (+0x70): **not written by Layer_BuildDraw**, so MBS sprites never get a mask (asm: no store to
  +0x70..+0x88 in 0x573bb0). It belongs to other users of the command. Nothing like "R = hair, G = cloth" exists.

### 3.4 Files (user's dump, DRACRO.CPK `player/`; checked with dcp_tex / dcp_sprite)
- `<Class>00.mbs` (one per class) + `<Class>00..04.ftx` (the 5 colours, each one 4096x4096 BC7 atlas
  "`<Class>0N_arranged000`"; Dwarf00 and Fighter00 have 3 textures: main + 2048/4096-wide extra sheets) +
  `<Class>00_armsNN.ftx` (weapon looks) + `_lost` variants + `Dummy_<Class>.ftx` (2 x 2x2 placeholder).
- Part table, from aggregate counts over Amazon00 / Fighter00 / Dwarf00:
  - part +7 (slot): Amazon 0 = body, 1 = weapon. Fighter 0 body, 1 weapon, 2 shield. Dwarf 0 body, 1 body sheet 2,
    2 weapon. This matches the slot wiring in 2a0040 / 39f620.
  - **part +0 id = atlas piece id, 1:1 with (slot, UV rect)** (880 ids / 880 UV rects in Amazon, 512 in Fighter).
    Every cell (pose) is assembled from these pieces, so each piece is a separate quad and can be retextured
    or tinted on its own.
  - Ids come in **bands of 100**: Amazon 0xx..3xx, 5xx, 6xx, 10xx/11xx, 15xx/16xx, 20xx/21xx, 25xx..27xx, 30xx, and
    50xx = weapon. Fighter 30xx-32xx = weapon, 40xx = shield. Paired bands (10/11, 15/16, 20/21) look like
    left/right limb segments (**unverified**: no name table; which band is hair/boots is unknown).
  - part +8 visibility mask: small group bits (Fighter 1/2 = weapon/shield pieces, 32/128/256 others; Amazon 1/2).
    These are toggles for optional pieces, not colour groups.
  - ColorSet (per-part vertex colours, 6 x RGBA8): most parts use row 0 (all white). Some parts use shaded rows
    (Fighter: about half of the part instances). Rows are shared between parts.

## 4. Path, end to end
hero `+0x28` -> (town preview) 0x39f3a0 `PlayerBodyFtxName(hero+0x27, hero+0x28)` / (in game) player info `+0xcc`
-> vt+0xac8 0x108970 -> FTX path `PLAYER/<CLASS>0N.FTX` -> `Actor_LoadOverrideFtx(bank 2)` -> `Anim_SetTexOverride(slot 0,
bank 2, child 0)` + anim flag bit 28 -> BuildDraw copies slots to DrawCmd +0x110.. and sets +0x1f5 bit 0x10 -> Execute
binds `slot[part+7]` for each part. The colour-matrix fields (+0x233, +0x240.., +0x1f5 bit 0x40) are not involved.

## 5. Feasibility of a per-element recolour (port)
Ordered from cheapest to most work:
1. **Atlas repaint as a CPK mod, no code.** Recolour only the hair or boots pieces inside `<Class>0N.ftx` and ship
   it through the existing CPK mod support (1.0.7). Pieces are disjoint UV rects, so a tool can find each piece's
   pixel rect from the MBS (piece id -> UvSet) and hue-shift just those. Blockers: (a) labelling which piece ids
   are hair/boots/skin per class (manual; the 100-bands help); (b) writing BC7 back (or an uncompressed GNF format,
   if the FTX reader/loader accepts it; unverified); (c) it replaces a preset rather than adding a sixth. Colour
   values >= 5 fall back to 00 (0x25370), so more presets need a patch of the per-class 4-entry tables.
2. **Separate texture per element at runtime.** Move one element's pieces to a free slot: rewrite their part +7 in
   the MBS to slot 3 (unused for Amazon/Fighter/Dwarf; 8 slots and 4 banks exist). Then load an element FTX into
   bank 3 with `0x577ed0` / `0x29d450` and point slot 3 at it with `0x577fe0` / `0x29d530`, next to the existing
   calls in 0x2a0040 and 0x39f620. Each element FTX (for example one per hair colour) can then be swapped on its own. Needs
   the MBS edit, new art and a small hook. Slot 3 is still free only on the main anim: the secondary anims map
   slot = bank+1, so bank 2 already sits on slot 3 there and must be checked.
3. **Runtime tint through the ColorSet.** The vertex colours are bound straight from the loaded MBS buffer. A hook
   after MBS load (MbsRes_OnLoaded 0x572c30) could append colour rows and repoint `part +0xc` (low 16 bits) for the
   chosen piece ids. Assumption (unverified, shader not read): the colour is multiplied with the texel, so this only
   tints or darkens. Light hair can be tinted; dark boots cannot be made light. Rows are shared, so new rows are
   needed rather than edits to old ones. The buffer must be reallocated, because the file buffer is fixed-size.
4. **Colour matrix.** Owner bit 31 plus a custom matrix (`+0x20f = 0`, rows at `+0x210`) gives any 3x3 RGB
   transform, but for the **whole sprite** (skin included). One DrawCmd covers all parts of a layer, so a per-part
   matrix would mean changing the renderer's per-part loop. That is engine-side and expensive.
- Online: the peer only sends hero bytes (class/colour index). Any custom per-element choice is local-only unless
  it is added to our own sync (lobby/room attrs).

## 6. Dependencies / open questions
- Imports: none specific; resources through the engine loader (0x57cbb0 request, 0x57d190 release, 0x568800 engine).
- Open 1: who ever sets owner bit 31 / `+0x20f` outside the clone/copy/reset functions (0x575e90, 0x57a0a0,
  0x577110). An operand scan found no direct setter. It may be written through an embedded anim at an outer offset
  (not found for the candidates checked), or the feature may be unused in Pro (unverified).
- Open 2: meaning of the piece-id bands (hair/boots...). Cheapest check: in a debug build, hide one band (skip parts
  whose id/100 == k in the draw) and look.
- Open 3: `hero+0x29` (0..1) meaning; the copy site hero -> player info `+0xcb/+0xcc`; slot for arms in game
  (`0xcb9c0(info,5)` result); the Dwarf branch in 0x2a0040.
- Open 4: whether the PS multiplies vertex colour by texel (needed for option 3); shader table 0x79f890 entries
  not decoded.
- bones.md 0x16a extra record: not touched here; nothing in the colour path reads it.
