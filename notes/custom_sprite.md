# Custom Sprite

User-made body art per class. Two parts: a desktop app ("OpenCrown Custom Sprite", `CustomSprite.exe`, next to the
other OpenCrown exes) and a game option ("Custom Sprite", in the Edit / Create character screen next to "Customize").
Windows and Linux.

## Folder contract (the only thing the app and the game share)

`<OpenCrown root>/CustomSprite/<Class>/` with Class in {Fighter, Amazon, Elf, Dwarf, Sorceress, Wizard}
(game_class 0, 1, 2, 3, 4, 5).

- `sheet.png`  installed sheet, RGBA8. The body atlases of the class stacked top to bottom, left aligned, in FTX0 child
  order: child 0 (4096x4096) for every class, plus child 1 (2048x2048) for Dwarf. Only body pages: MBS part +7 is a
  texture slot (0 body, 1 weapon, 2 shield; Dwarf 0 body, 1 body sheet 2, 2 weapon), and the extra children of
  `<class>00.ftx` are the default weapon / shield, not part of the sheet; colour files 01..04 hold only the body
  children. Sizes: Fighter / Amazon / Elf / Sorceress / Wizard 4096x4096, Dwarf 4096x6144. Body pieces = parts with
  slot 0 (Dwarf: slots 0 and 1; slot == child for these). Written by the app's Install.
- `sheet.txt`  manifest, written with sheet.png. Lines: `version 1`, `class <Class>`, `base_colour <0..4>`,
  `page <child> <y> <w> <h>` per atlas (e.g. Dwarf: `page 0 0 4096 4096`, `page 1 4096 2048 2048`). The game checks the pages against its own atlas sizes; any mismatch = not
  used (default look, one log line).
- `work/`      the app's working files (extracted / imported layers). The game never reads it.

Missing folder / files, or Custom Sprite not chosen = the normal look. Bad file = normal look + one log line, never a
crash. Online: the player sees their own Custom Sprite on their own character, online too;
everyone else sees that character as a default character (colour 00). Sheets are never sent; a remote hero with
Custom Sprite is never looked up in this machine's CustomSprite folder.

## Pieces (= boxes)

A piece is a textured part of `player/<class>00.mbs`: part id -> pixel rect on its atlas, computed exactly like
element_swap.cpp load_class (min/max of UV corners 1..4, floor/ceil, clamped). Pieces with the same id are one box.
Two different ids can share a rect; the box list is per distinct (child, rect).

## Layers (app only)

A layer = `work/<name>.png` (same size as sheet.png, transparent everywhere it does not own) + `work/<name>.layer.txt`
(`version 1`, `class`, then `box <child> <x0> <y0> <x1> <y1>` per owned box; coordinates per atlas, not stacked).

- Extract pose layer: the boxes of every piece the current pose (motion, all frames) draws, copied from the current
  merged sheet, everything else transparent. Plus the dotted guide line.
- Guide line: on the 1-pixel ring just outside each owned box, every other pixel, colour #FF00FF opaque. Drawn into
  exported PNGs (Extract, Save full image) and as a toggleable overlay in the app; never into sheet.png.
- Import (Load image layer): for each owned box, the layer's pixels replace the box completely, alpha 0 included
  (that is how shorter hair erases the old hair). A pixel on a guide ring that still is exactly #FF00FF counts as not
  painted (keeps what is underneath). Painted pixels outside owned boxes are ignored and counted (warning shown).
  A PNG without a .layer.txt owns a box only where it paints a pixel no other painted box overlaps and its paint
  differs from the sheet under it (overlapping boxes must not claim their neighbours).
- Stack: Original sheet (chosen base colour) at the bottom, layers above; the topmost layer owning a box wins.
- Save full image: the merged sheet + guides for all boxes, with a .layer.txt owning every box (so it loads back).
- Install custom sprite: merged sheet (no guides) -> sheet.png + sheet.txt.

## Assembled pose export

Painting scattered sheet pieces is too hard, so Extract also offers "Assembled pose": `work/<name>.psd` (one layer
per piece, `piece <id>`, warped into the pose; a hidden guides layer; an empty "Paint here" layer on top) +
`<name>.pose.txt` (all mapping data). Import maps back per fan triangle: piece layers -> their own texels (changed
pixels only); "Paint here" / unknown layers / a flattened PNG -> the topmost piece under each pixel. The result is an
ordinary layer owning only the changed boxes. Sheet-position PNG extract stays as the second choice.

Pieces are named `<Part> · piece <id>` (body part from the element_swap id ranges,
`tools/custom_sprite/body_parts.h`; unlabelled = Other); import finds `piece <digits>` at the end of a name, so old
files still load. A hidden `all boxes (ignored)` layer sits under Paint here. The default weapon / shield (FTX children
1 / 2, Dwarf 2) are drawn as `ref <n> (ignored)` layers in draw order and as `ref` lines in the .pose.txt; a pixel
whose topmost thing is a reference takes no paint. Layers named `box ...`, `ref ...` or `... (ignored)` are never read.

## Other exports and app state

- Body part (PSD): every box of one body part at 1:1 in a shelf-packed grid, a closed folder per piece (art + hidden
  box), hidden `all boxes (ignored)`, `Paint here`; sidecar `<name>.parts.txt` (`version 1`, `class`, `base_colour`,
  `part`, `canvas`, `cell <id> box <child> <x0> <y0> <x1> <y1> at <x> <y>`). Piece layers change only texels that differ
  from the sheet; other layers composite onto the cell under them; flattened PNG + sidecar works too.
- Save full image as PSD: `sheet`, hidden `boxes (ignored)`, hidden `piece numbers (ignored)`, `Paint here`. Loading a
  .psd without a sidecar composites its visible non-ignored layers and owns the boxes that differ from the sheet.
- Project: `work/project_colour<N>.txt` (`layer <visible> <path>`, bottom first), written on every stack change,
  restored on Open class. Live reload polls each layer file + sidecars twice a second; the base for a re-import is the
  merge of the visible layers below it.
- Recolour: HSV hue / saturation, brightness, contrast, tint on All / one part / Other; alpha untouched; "Add as layer"
  writes `work/recolour_<n>.png` + .layer.txt owning the boxes it changed.

## Limits

Art can shrink or change inside a box, never grow past it (quad size is fixed by the MBS). Pieces are shared
between poses. Weapons / shield are not editable; the preview and pose exports show the default ones for reference.
