# PS Vita GXP container and USSE shader ISA - the subset Dragon's Crown (Vita) uses

Spec for our own USSE -> SPIR-V translator (`android-port/src/gpu/spirv/`). Written from: the 252 shader programs of a
Vita dump (10 vertex + 242 fragment, 6,847 instructions), our own decoders, and facts about the
bit layouts read from a GPL reference (field positions and enum values only; no code or comments copied). Every statement below
was checked against the dumped programs unless it carries **UNVERIFIED**. "Not used" = zero occurrences in all 252 programs; those
parts are listed only so the decoder can refuse them loudly.

Conventions: bit 63 = MSB of the 64-bit instruction word (stored little-endian, 8 bytes each). `[hi:lo]` = bit range.
"reg" = one 32-bit register. "lane" = one component of a vector operand. Pseudo-asm in the examples is the output of
`usse_render.py` (`.xy` etc. are destination lane masks; `sa18.xyzw` means source lanes read from regs sa18+swizzle).

Verification already done: (a) decoding is total - all 6,847 words fall in exactly 13 classes, no unknown word; (b) all
don't-care bits are constant except the two NOP variants and the one SPEC word; (c) three programs were decoded by hand/symbolically
(`usse_sym.py`) and every result is an algebraically sensible effect (gray mix, fog mix, 3-segment tone curve, WVP transform);
(d) the six SOP2 variants reproduce, bit for bit, the six blend equations that `notes/map/render_cmds.md` s4 recovered independently
from the Pro build (so the SOP2 selector meaning below is confirmed, see 6.10).

---------------------------------------------------------------------------------------------------------------------------------
## 0. What has to be implemented (checklist from the measurements)

| class | count | what the game needs |
|---|---|---|
| V32NMAD | 2126 | ops mul/add/min/max (f32); vector, any swizzle of table 6.2 |
| VMAD (GPI form) | 1459 | dest = g0 * src1 + g1, 3- and 4-lane forms |
| VPCK | 1037 | f32->f32 lane gather (796), f32->u8x4 saturating pack with scale (240), f32->f16x4 pack (1) |
| VCOMP | 896 | reciprocal only (secondary programs) |
| NOP | 398 | ignore |
| VDP | 336 | 3-component dot product only |
| PHAS | 252 | ignore (identical word in every program) |
| SOP2 | 208 | 6 variants = 6 blend equations, reads/writes the framebuffer colour |
| VMOV | 113 | f32 move, unconditional, repeat 0/1/2 |
| SPEC | 10 | ignore (terminator of vertex programs) |
| VDUAL | 7 | one single word (7 identical copies) |
| VMAD2 | 4 | f32 a*b+c with 3-operand register form |
| V16NMAD | 1 | f16 multiply (one program) |

Never used (decoder must reject): predicates (all `pred` fields are 0), branches, loops, tests (VTST/VTSTMSK), texture sample
instructions (SMP), loads/stores (VLDST), integer ALU (I8/I16/I32 MAD, SOP3, SOP2M, bitwise), KILL, DEPTHF, SMLSI/SMBO,
temp registers (bank TEMP is never addressed; only the internal vec4 registers i0..i2), INDEX/INDEXED banks, GLOBAL bank,
uniform buffers other than the default one, dependent samplers, literal/thread/scratch/texture buffers, secondary-program
texture reads.

---------------------------------------------------------------------------------------------------------------------------------
## 1. GXP container

Little-endian. All "offset" fields are **relative to the address of the field itself** (add the field's own file offset); a count
of 0 may still carry a dangling offset. File size field == file length in all 252 programs (no trailing padding).

### 1.1 Header (0x9c bytes)

| off | size | field | observed |
|---|---|---|---|
| 0x00 | 4 | magic `47 58 50 00` ("GXP\0") | all |
| 0x04 | 1/1/2 | version major, minor, sdk version | 1 / 5 / 0x0200 |
| 0x08 | 4 | file size | = file length |
| 0x0c | 4 | binary guid | per program |
| 0x10 | 4 | source guid | per program |
| 0x14 | 4 | program flags (1.2) | see 1.2 |
| 0x18 | 4 | buffer flags: 2 bits per buffer index, 1 = loaded into registers, 2 = read from memory | 0x10000000 (= buffer 14, the default uniform buffer, in registers) when the program has uniforms, else 0 |
| 0x1c | 4 | texture unit flags 0 (4 bits per unit; 1 = non-dependent read, 2 = dependent) | 1 for the 126 textured fragment programs (unit 0), else 0 |
| 0x20 | 4 | texture unit flags 1 | 0 |
| 0x24 | 4 | parameter count | 0..14 |
| 0x28 | 4 | parameter table offset (rel. to 0x28) | |
| 0x2c | 4 | varyings offset (rel. to 0x2c) = vertex outputs / fragment inputs (1.4) | |
| 0x30 | 2 | **primary register count** (PA registers) | 2..36 |
| 0x32 | 2 | **secondary register count** (SA registers incl. scratch the secondary program creates) | 0..60 |
| 0x34 | 4 | temp register count | 0 (all) |
| 0x38 | 2 | temp register count of the selective-rate phase | 0 |
| 0x3a | 2 | primary phase count | 1 |
| 0x3c | 4 | **primary program instruction count** | 4..20 vertex, 2..36 fragment |
| 0x40 | 4 | primary program offset (rel. to 0x40) | |
| 0x44 | 4 | **secondary program instruction count** | 0, 3, 17, 19 |
| 0x48 | 4 | secondary program offset (rel. to 0x48) | |
| 0x4c | 4 | secondary program end offset (rel. to 0x4c) | equals start when empty |
| 0x50 | 4 | scratch buffer size | 0 |
| 0x54 | 4 | thread buffer size | 0 |
| 0x58 | 4 | literal buffer size | 0 |
| 0x5c | 4 | data buffer count (SA words occupied by literals) | 0 or 1 (= literal count) |
| 0x60 | 4 | texture buffer size | 0 |
| 0x64 | 4 | **default uniform buffer size in 32-bit words** | 0..50 |
| 0x68 | 4 | literal buffer data offset (rel. to 0x68) | always lands on the container table; ignore |
| 0x6c | 4 | compiler version | 0x00032a40 (all) |
| 0x70 | 4 | literal count | 0 or 1 |
| 0x74 | 4 | literals offset (rel. to 0x74) | |
| 0x78 | 4 | uniform-buffer-info count (memory-resident buffers) | 0 |
| 0x7c | 4 | uniform-buffer-info offset (rel.) | |
| 0x80 | 4 | dependent sampler count | 0 |
| 0x84 | 4 | dependent sampler offset (rel.) | |
| 0x88 | 4 | texture-buffer dependent sampler count | 0 |
| 0x8c | 4 | its offset (rel.) | |
| 0x90 | 4 | container count | 0, 1 or 2 |
| 0x94 | 4 | container table offset (rel. to 0x94) | |
| 0x98 | 4 | sampler query info offset (rel. to 0x98), 0 if none | non-zero in the 126 textured programs, always = end of the parameter table (1.6) |

File order seen: header, varyings, secondary program, primary program, literals, containers, parameter table, sampler-query block
(32 bytes, textured only), NUL-terminated parameter names (stripped programs have none). Instruction words are 8 bytes each, first
instruction at the program offset. **Program ends are given only by the instruction counts**: no instruction in any program has
its `end` field set (every decoded `end` bit is 0), so execute exactly `count` instructions, in order.

### 1.2 Program flags (0x14) - observed values
| value | n | meaning of the set bits |
|---|---|---|
| 0x838c1 | 109 | bit0 fragment, bit6 native colour output, bit7 reads the framebuffer colour (programmable blend), bit11 has a texture read, bits12/13/19 unknown (set in every fragment program except the two non-native ones) |
| 0x830c1 | 99 | same, no texture |
| 0x83841 / 0x83041 | 16 / 16 | native colour, **no** framebuffer read (no SOP2; shader writes o0 directly) |
| 0x80001 | 1 | fragment, non-native colour (F16 in PA0): flat-colour program `10ee1740a807708d` |
| 0x80805 | 1 | fragment, non-native colour, texture read: `b443a0ca91f6cc79` |
| 0x90004 / 0x90000 | 7 / 3 | vertex programs. bit2 meaning unknown; bits 19/20 set in all vertex programs |
Known flag bits (from the format, all unused here): bit1 per-instance, bit3 discard used, bit4 depth replace, bit5 sprite coord,
bits 8/9 native colour MSAA, bit14 buffer store, bit16 output undefined, bit17 index used, bit18 instance used. Unknown bits
(2, 11/12/13 meaning beyond "texture", 19, 20): **UNVERIFIED**, ignore them.

### 1.3 Parameter table (16-byte records)
| off | size | field |
|---|---|---|
| 0 | i32 | name offset, relative to the start of this record; NUL-terminated string (absent when stripped) |
| 4 | u8 | low nibble category (0 attribute, 1 uniform, 2 sampler, 3 aux surface, 4 uniform buffer); high nibble type (0 f32, 1 f16, 2 c10, 3 u32, 4 s32, 5 u16, 6 s16, 7 u8, 8 s8) |
| 5 | u8 | low nibble component count; high nibble **container index** |
| 6 | u8 | semantic (attributes: 0 none/1 attr/.../14 texcoord; samplers: 1 or 2 observed) |
| 7 | u8 | semantic index (bit 4 set = cube sampler; never set) |
| 8 | u32 | array size |
| 12 | u32 | resource index |

Container indices: 0..13 uniform buffers 0..13, **14 default uniform buffer**, 15 texture, 16 literal, 17 scratch, 18 thread, 19 data.
Used: attributes (category 0) container 0; uniforms (1) container 14; samplers (2) container 0. Category 3/4 not used.
Coverage: every parameter is f32 (type 0); array size is 1 except `_wvp` (4, vec4 rows); component counts 1, 2 or 4.

### 1.4 Varyings block
**Vertex program** (32 bytes at varyings offset):
| off | size | field |
|---|---|---|
| +0 | u64 | `attrib_pa_regs`: bit n = PA register n is consumed by the program (filled from a vertex attribute) |
| +8 | u64 | `untyped_pa_regs`: bit n = register n is raw attribute bits, not converted (0 in all) |
| +16 | u32 | vertex outputs 1 (see 4.1) |
| +20 | u32 | vertex outputs 2: 3 bits per texcoord set, bits 0..2 = TEXCOORD0 (see 4.1) |
| +24 | u32 | texcoord pack format, 1 bit per set (0 float, 1 half): 0 in all |
| +28 | u16 | semantic-index register offset (used only with flag bit17): 0 |
| +30 | u16 | semantic-instance register offset: 0 |

**Fragment program** (16-byte head, then descriptors):
| off | size | field |
|---|---|---|
| +0 | 8 bytes | zero in all |
| +8 | u8 | `fragment_output_start`: first PA register of the colour output when output is not native (0 in all) |
| +9 | u8 | 0 |
| +10 | u8 | **output parameter type** (codes of 1.3): 7 = u8 in 240 programs, 1 = f16 in 2 |
| +11 | u8 | output component count (4 in all) |
| +12 | u16 | descriptor count (0 or 1) |
| +14 | u16 | 1 if the program has a non-dependent texture read, else 0 |
| +16 | u32 | offset of the descriptor array relative to this field (always 4, i.e. descriptors start at +20) |
| +20 | 16 B x count | descriptors (4.2) |

Fragment output type distribution: 240 programs u8x4 (native colour, register o0), 2 programs f16x4 (PA0..PA1).

### 1.5 Containers, literals
Container record (8 bytes): u16 index, u16 unknown (0), u16 `base_sa_offset`, u16 `size` (in 32-bit words).
Observed: `{14, base 0, size = default uniform size}` and, when the program has a literal, `{19, base = default uniform size, size 1}`.
Literal record (8 bytes): u32 offset (within container 19), f32 value. One literal in 112 programs: offset 0, value 0.33333334 (1/3).
Dependent samplers, uniform-buffer-info, texture-buffer tables: all empty.

### 1.6 Sampler query block (0x98)
32 bytes starting exactly at the end of the parameter table: first u16 = 0x0301 (textured programs, 125) or 0x0302 (the f16 program),
rest zero. Meaning **UNVERIFIED**; not needed (the texture read is fully described by the fragment descriptor, 4.2).

---------------------------------------------------------------------------------------------------------------------------------
## 2. Parameters -> registers

* **Attribute** (cat 0): `resource_index` = first **PA register** (32-bit units) the attribute occupies: aPosition at pa0, colour at pa4,
  uv at pa8 (a 4-component attribute reserves 4 regs even when the shader reads only the first 2 or 3: e.g. `_aPosition` declared
  4 components at 0, `_aColor` at 4, `_aUV` at 8). The vertex stream fills pa[res .. res+componentCount-1] with f32 components; the
  stream's own component count/format comes from the game's vertex declaration, not from the GXP. `attrib_pa_regs` tells which
  PA regs the program actually reads: 0x3f3 = pa0,1,4-7,8,9 (2-D position: xy only), 0x3f7 adds pa2 (3-D position, programs `6e0c...`, `9fd6...`, `fa6d...`). Program `0dd01fe4aa76a7a5` (two position sets)
  reads {0,1,4-7,8,9,12,13,16-19}; `37be623ed7f884f5` (four morph position sets blended by weights `_K`) reads {0,1,4-9,12-17,20,21,24-29,32-35}.
* **Uniform** (cat 1, container 14): `resource_index` = **word offset into the default uniform buffer** and also the SA register
  index (container 14 `base_sa_offset` is 0 in all programs): `sa[container.base + resource_index + k]` = k-th f32 of the uniform.
  The host copies the first `default_uniform_buffer_count` words of the draw's default uniform data into `sa[0 ..)` before the
  program starts. Layout: scalars 1 word, vec2 2 words, vec4 4 words at **even** indices (alignment 2), arrays of vec4 contiguous
  (`_wvp` = sa0..sa15, row i at sa[4i..4i+3]). Names/offsets observed (words): `_wvp` 0 (arr 4), `_TexScale` 16 (vec2), `_aMatColor` 18,
  `_Rate` 22, `_K` 22; fragment: `_Fog` 0, `_GrayValue` 0 or 4, `_R_Rate`/`_G_Rate`/`_B_Rate` 0..14 (each vec4, 4-word stride), `_ToneCurve*` 4 words
  each from 0..46 depending on which other uniforms are present, `_Color` 0.
* **Literal**: `sa[container19.base + literal.offset]` = literal value (0.33333334 at sa6 / sa18 / ... = default uniform size).
* **SA tail**: registers from `default_uniform_size + literal_count` up to `secondary_reg_count - 1` are scratch written only by the
  secondary program (8 or 9 registers in the 112 programs with 17/19 secondary instructions; the 3-instruction ones have none). In the largest program sa52..sa59 are written, sa51 is left unused.
* **Sampler** (cat 2): `resource_index` = texture unit (0 in all). Bound to the descriptor of 4.2. Name `_Tex`.
* Uniform-buffer parameters (cat 4) and aux surfaces (cat 3): not used.
* Header `0x32` (secondary reg count) is the size to allocate for SA; `0x30` (primary count) for PA. The internal registers
  i0..i2 and the O registers are not counted in the header.

---------------------------------------------------------------------------------------------------------------------------------
## 3. Secondary vs primary program

* 168 of 242 fragment programs (56 each with 3, 17, 19 secondary instructions) have a **secondary program**; no vertex program does.
  All other programs have `secondary count == 0`.
* The secondary program is a **per-draw preamble that edits the uniform copy in SA**, not a per-pixel/per-vertex program: it reads SA
  uniforms/constants and writes SA scratch or overwrites uniform slots in place (e.g. `sa0.xy = sa0.xy * sa3`, `sa56 = 1/sa30`, ...). It only
  uses V32NMAD (mul), VCOMP (rcp) and a trailing NOP (the NOP carries bit50 = 1; the primary NOP has bit43 = 1, otherwise identical).
  There are no loads, texture reads or branches in it.
* **Execution**: per draw: (1) copy default uniform words to sa[0..N), literals to their sa slots; (2) run the secondary program once,
  in order, with SA as destination and sources (below); (3) run the primary program per vertex / per fragment starting from that SA
  state. The primary program only reads SA. In a SPIR-V translation, compute the secondary part once per invocation in the same function
  prologue (SA is a private array) or in a separate setup stage; per-invocation recompute is correct but redundant.
* **Bank rule in the secondary program**: every unified-store operand that the encoding writes as PRIMATTR (observed raw bank 2 for all dests/sources
  in the 1120 V32NMAD and 896 VCOMP words) **means the SA register file**; SPECIAL-bank constants keep working; internal registers unused there.
  (General rule: in a secondary program map TEMP/OUTPUT/PRIMATTR/SECATTR operands to SA; keep internal, constant and immediate operands.)
* Registers are modified in place and instructions read all sources before writing, e.g. sa30 is read by `rcp` first and only later overwritten.
  Follow program order exactly.
* 56 programs with 3 secondary instructions = `sa0.xy *= sa3; sa2.x *= sa3; NOP` (premultiply fog colour by fog factor).

---------------------------------------------------------------------------------------------------------------------------------
## 4. Varyings, texture reads, colour output

### 4.1 Vertex outputs -> O registers
The vertex program leaves its results in consecutive O registers (32-bit each). Layout (derived from the reference ordering and confirmed for
position/colour0/texcoord0 by the dumped programs): **position (4 regs: x,y,z,w clip space), then colour0 (4) if present, colour1 (4),
fog (2), texcoord0..9 (component count from vo2), point size (1)** - only position, colour0 and texcoord0 occur. Clip space is
Vulkan-style (+y down in framebuffer, z in [0,1]); no extra transform needed except what the host viewport does. Position is always
written; the 2-D programs write (x,y,1,1) or (x,y,0,1).

`vertex_outputs1` (+16): bit12 (0x1000) position, bit11 (0x800) colour0 - both seen; reference bits not seen: 0x400 colour1,
0x200 fog, 0x100 point size, bits0..7 clip distances 0..7. **Bits 24..31 = total number of O registers written** (4, 6, 8, 10 observed;
UNVERIFIED but fits all 10 programs: pos only 4, +uv 6, +colour 8, +both 10). Bits 25..27 are part of that byte.
`vertex_outputs2` (+20): 3 bits per texcoord set n at bit 3n: bit0 -> 2 components (xy), bit1 -> +1 (z), bit2 -> +1 (w). Seen: 1 (TEXCOORD0 = 2 comps).

| vo1 | vo2 | n | O layout |
|---|---|---|---|
| 0x04001000 | 0 | 1 | o0..o3 position |
| 0x06001000 | 1 | 1 | + o4,o5 texcoord0 |
| 0x08001800 | 0 | 1 | + o4..o7 colour0 |
| 0x0a001800 | 1 | 7 | + o8,o9 texcoord0 |

### 4.2 Fragment inputs: iterators and non-dependent texture reads
Each fragment descriptor (16 bytes) describes one pair "iterated varying -> PA registers" and "texture read -> PA registers". Registers are
allocated in this order with a running PA counter `pa_offset` starting at 0: **iterator first, texture result second**.

| word | bits | meaning |
|---|---|---|
| attribute_info | [3:0] | texcoord set used as the coordinate of the texture read; 0xF = no texture read |
| | [4] | centroid |
| | [9:8] | coordinate layout of the read: 1 = xy, 2 = xyw (projective), 3 = xyz. Observed 1 |
| | [10] | point-sprite coordinate instead of a texcoord set |
| | [11] | set in every texture read (0x900); meaning UNVERIFIED |
| | [15:12] | **iterated varying**: 0..9 TEXCOORDn, 0xA colour0, 0xB colour1, 0xC fog, 0xD fragment position, 0xF none. Seen: 0xA, 0xF |
| | [20] | with colours: values are f32 (seen set with 0xA) |
| | [23:22] | iterator components - 1 (3 -> 4 comps, seen) |
| | [29:28] | iterator format: 2 = f16, 1 = fixed10, 0 = u8 for colours (non-colour defaults to f32) |
| | [30] | point-sprite iterator |
| | [27:25] | constant 0b111 in all; unknown |
| resource_index | | sampler/texture unit of the read (0) |
| size | [5:4] | iterator PA register count - 1 (3 -> 4 regs) |
| | [7:6] | texture result PA register count - 1 (3 -> 4 regs f32; 1 -> 2 regs f16) |
| component_info | [5:4] | texture result element type: 3 = f32, 2 = f16, 0 = int |
| | [6] | "use the texture's own component count" - not set |

Observed descriptors (count is always 1 when present):

| attribute_info | size | comp_info | n | PA allocation |
|---|---|---|---|---|
| 0x0ED0A00F | 0x30 | 0 | 99+16 | colour0 -> pa0..pa3 (f32 rgba); no texture. header PA count 4 |
| 0x0ED0A900 | 0xF0 | 0x30 | 109+16 | colour0 -> pa0..pa3, **texture(unit 0, TEXCOORD0.xy) -> pa4..pa7 f32 rgba**. PA count 8 |
| 0x0000F900 | 0x40 | 0x20 | 1 | no iterator, **texture -> pa0..pa1 as f16x4** (pa0 = r,g halves; pa1 = b,a). PA count 2 |
| (none, count 0) | | | 1 | flat-colour program, no iterators. PA count 2 (output only) |

Semantics for the host: before running a fragment program fill PA exactly as above: `colour0` varying (perspective-correct interpolation of vertex
o4..o7), and `texture(sampler[res], texcoord0.xy)` as a normal filtered sample returning RGBA in the texture's logical channel order (the
sampler state/format come from the game's texture objects, not from the GXP). The texture is read once per fragment; there is no dependent
read, no LOD/gradient control. The `PHAS` word at the start of every program is the marker of that phase boundary (4.4). Vertex colour
alpha is propagated; texture alpha is only used by programs that read pa7 / pa5 (see examples: the plain `_Tex` program ignores tex.a).

### 4.3 Fragment output
* **Native colour** (flags bit6, 240 programs): the colour is the **O0 register**, one 32-bit register holding **u8 x4 (RGBA, byte0 = R)**. The programs
  end either with `vpck.u8.f32 o0.xyzw = ...` (no blend; 32 programs) or with `vpck.u8.f32 pa0.xyzw = ...` followed by a SOP2 that blends pa0 with o0
  and writes o0 (208 programs, flag bit7). There is no explicit "output" instruction: **the value of o0 when the last instruction has executed is the pixel**.
  Reading o0 before writing it (SOP2 source 1) yields the **current framebuffer colour** (u8 RGBA); this is what flag bit7 announces.
* **Non-native** (flags without bit6; 2 programs): output = PA registers starting at `fragment_output_start` (0), type from `+10` (f16), 4 components:
  pa0 = (r,g), pa1 = (b,a) as halves. Program `10ee...`: `vpck.f16.f32 pa0.xyzw = sa0,sa2` (uniform colour); `b443...`: `mul.f16 pa0.xyzw = 1.0 * pa0.xyz1` (opaque copy of a texture).
* No fragment program discards, writes depth, or uses sprite/position inputs.

### 4.4 PHAS
`PHAS` (`fa44070000000000`, class 6.11) is instruction 0 of every primary program. Ignore it: it only separates the hardware-issued texture-read phase
from the ALU phase.

---------------------------------------------------------------------------------------------------------------------------------
## 5. Registers and operand encoding

### 5.1 Banks
| name | short | what it is here |
|---|---|---|
| PRIMATTR | pa | vertex program: vertex attributes (read, but programs also write scratch into pa). fragment: iterators + texture results, also scratch/colour staging |
| SECATTR | sa | uniforms, literal, secondary scratch (read-only in the primary program in practice) |
| OUTPUT | o | vertex: output registers (4.1). fragment: o0 = framebuffer colour |
| TEMP | t | **never used** except as the encoding of internal registers (5.3) |
| FPINTERNAL | i | 3 internal vec4 registers i0, i1, i2 (4 independent f32 lanes each); the main working registers |
| SPECIAL -> FPCONSTANT | c | hardware constant table (5.5) |
| SPECIAL -> GLOBAL | g | not used |
| IMMEDIATE | imm | appears as an operand only with constant swizzles (value unused), see 6.2/6.9 |
| INDEX, INDEXED1/2, PREDICATE | | not used |

Bank selector decode (2-bit field + one class-specific extension bit):
* dest: ext 0 -> {0 TEMP, 1 OUTPUT, 2 PRIMATTR, 3 INDEXED1}; ext 1 -> {0 SECATTR, 1 SPECIAL, 2 INDEX, 3 INDEXED2}
* src0 (1-bit field): ext 0 -> {TEMP, PRIMATTR}; ext 1 -> {OUTPUT, SECATTR}
* src1/src2: ext 0 -> {0 TEMP, 1 OUTPUT, 2 PRIMATTR, 3 SECATTR}; ext 1 -> {0 INDEXED1, 1 SPECIAL, 2 IMMEDIATE, 3 INDEXED2}
Which extension bits exist per class: see the layout tables (6.x). Observed combos (raw -> name), primary program: dest TEMP/OUTPUT/PRIMATTR only;
src1 TEMP/PRIMATTR/SECATTR/IMMEDIATE; src2 TEMP/OUTPUT/PRIMATTR/SECATTR/SPECIAL. VMAD src1: TEMP(internal)/PRIMATTR/SECATTR. SOP2: dest o, src1 o, src2 pa.
Secondary: raw bank PRIMATTR everywhere, src2 SPECIAL.

### 5.2 Number granularity ("double register")
The register field is the raw `n`. For vector float classes the field counts **64-bit units**, so the 32-bit register is `2*n` (mod 256). Field width and
doubling per class/operand:

| class / operand | doubled | field bits | internal threshold |
|---|---|---|---|
| V32NMAD, V16NMAD, VMAD, VDP, VMAD2: all register operands | yes | 6 (dest/src1/src2), 6 (VMAD2 src0) -> 7 bit reg | doubled value >= 120 |
| VCOMP: dest, src1 | yes | 7 -> 8 bit reg | doubled value >= 248 |
| VMOV (f32 form): dest, src1 | yes | 6 | doubled >= 120 |
| VPCK | dest: no (7-bit n); src1: yes when the source format is float, otherwise not doubled and `n = c0b1 or (s1n*2)`; src2: yes | 7 | dest n >= 124; sources: doubled value >= 120 |
| SOP2: none doubled (7-bit n for all three) | no | 7 | n >= 124 |
| VDUAL | see 6.6 | | |

SPECIAL and IMMEDIATE operands are never doubled.

### 5.3 Internal registers via the TEMP range
After doubling, a TEMP operand whose number is at or above the threshold of 5.2 is an **internal register**: index = (value - threshold) >> 1 (doubled classes) or
value - threshold (SOP2, VPCK dest). In the encodings this reads as temp numbers 60/61/62 (VMAD/V32NMAD/VMOV: `dn` = 60 -> i0, 61 -> i1, 62 -> i2),
VPCK dest 124/125/126 -> i0/i1/i2, and src numbers 60/61 etc. Only i0, i1, i2 occur (i3 never). Internal registers are always f32 vec4: F16
operations read them as f32 and write f32 (UNVERIFIED for hardware, but never observed).

### 5.4 Lane mapping (the rule that matters most)
* **Internal register i<k>**: lane j (0..3 = x,y,z,w) is an independent 32-bit lane. Source lane = swizzle channel c -> `i[k].c`; destination lane j <- result lane j for each bit j of the mask. Any mask value 1..15 occurs.
* **Unified-store register file (pa, sa, o)** - 32-bit regs numbered consecutively. An f32 vector operand with base register R (after doubling) has lane j at register R+j:
  - as a **source**, lane j of the result is `reg[R + c]` where c is the swizzle channel of lane j (c up to 3 -> R+3 is allowed: `sa4.xyzw` reads sa4..sa7);
  - as a **destination**, only mask bits 0 and 1 occur (xy -> R, R+1; y alone -> R+1; x alone -> R). Result lane j goes to register R+j. Never mask bits 2/3 in unified destinations (measured: none of the ~1,550 f32 vector writes to pa/sa/o).
    So a 4-lane result is never stored to pa/sa/o directly; the programs compute into i-registers and move/pack.
* **f16**: lane j of an f16 vector at base R is the half j&1 of register R + (j>>1), low half first. Seen in: V16NMAD (1), VPCK dest f16 (1), tex result of one program.
* **u8**: 4 bytes in one register, byte j = lane j (R = lowest byte). Seen in VPCK dest, SOP2 operands, o0.
* Reads of a unified register after a write in the same instruction see the OLD value (all sources are read before any destination lane is written).

### 5.5 Constant table (SPECIAL bank, bit6 = 0)
Operand `c<n>` (n = raw SPECIAL field 0..63; GLOBAL when bit6 set, unused): 64 entries, each a pair of 32-bit words (T0[n], T1[n]).
* **f32**: lane selected with swizzle channel x -> T0[n]; y -> T1[n]; z,w -> T0[n] in the reference (UNVERIFIED, game never selects z/w).
* **f16**: the four lanes are the four halfwords of (T0[n], T1[n]) in this order: x = T0 low, y = T0 high, z = T1 low, w = T1 high. (This reproduces all
  four 64-entry f16 tables of the reference except two entries: n=12 x and n=16 x, where the reference lists 0.5 and 1.0 but the halfword rule gives 0. Not used.)
* Constant swizzle channels `0`, `1`, `2`, `h` in any source operand give 0.0, 1.0, 2.0, 0.5 without touching the register.
The game uses exactly three constants: **c0.xxxx = T0[0] = 0.0** (337x), **c1.yyyy = T1[1] = 1.0** (455x), and f16 **c15.yyyy** = high half of T0[15]
= 0x3C00 = 1.0 in the f16 program (the table value T0[15] = 0x3C000000, so the f16 lane y read gives 1.0).

Full tables (raw 32-bit words, index 0..63):
```
T0: 00000000 00000000 3F800000 3F800000 40000000 41000000 42000000 43000000 44000000 45000000 46000000 47000000 3F000000 3E000000 3D000000 3C000000
    3B000000 3A000000 39000000 38000000 402DF854 3FB504F3 40490FDB 3F490FDB 40C90FDB 41C90FDB 37800000 37800080 35D00D01 39888889 3CAAAAAB 3F000000
    00000000 00000000 3C003C00 44004000 54005000 64006000 74007000 34003800 24002800 14001800 04000800 35E2416F 39A83DA8 3E484248 4A484648 00000000
    00000000 30002555 00000000 00000000 00000000 00000000 00000000 00000000 FFFFFFFF FFFFFFFF FFFFFFFF FFFFFFFF 7FFF7FFF 7FFF7FFF 7FFF7FFF 7FFF7FFF
T1: 00000000 3F800000 00000000 3F800000 40800000 41800000 42800000 43800000 44800000 45800000 46800000 47800000 3E800000 3D800000 3C800000 3B800000
    3A800000 39800000 38800000 37800000 3EBC5AB2 3F3504F3 3FC90FDB 3EC90FDB 41490FDB 00000000 38000000 38000100 37B60B61 3B2AAAAB 3E000000 3F800000
    3C000000 00000000 3C003C00 4C004800 5C005800 6C006800 00007800 2C003000 1C002000 0C001000 00000000 00000000 00000000 36483A48 00004E48 00000000
    19550C44 3C003800 00000000 00000000 00000000 00000000 00000000 00000000 00000000 00000000 00000000 00000000 00000000 00000000 00000000 00000000
```
Entries 0-31 are f32 constants (0, 1, 2, small integers/powers of two, pi fragments, sin series terms); entries 32+ are f16-pair constants (so f32 reads of them are
meaningless). Only entries 0 and 1 (f32) and 15 (f16) matter for this game; all other entries **UNVERIFIED** against hardware.

### 5.6 Source modifiers
Per-class bit fields: negate and absolute value. Order when both: absolute first, then negate (`-|x|`). Seen: negate on src1 (V32NMAD 562x, VMAD 168x), negate on
gpi1 (VMAD 56x), negate on VMAD2 src (none), absolute: never. 6.x lists the bit positions; unused modifiers must still decode.

### 5.7 Common fields with no translation effect
`pred` (always 0 = unconditional), `skipinv` (always 1), `nosched` (scheduling hint), `sync` (always 0), `end` (always 0), `unk` bits. Ignore all but `pred`; refuse nonzero `pred`.

---------------------------------------------------------------------------------------------------------------------------------
## 6. Instruction classes

Dispatch: test the fixed bits (mask/value below) most-specific first (greater popcount of the mask). Class table with the 64-bit patterns
(fixed bits only; mask -> value):

| class | mask | value | opcode bits |
|---|---|---|---|
| VMAD2 | f800000000000000 | 0000000000000000 | [63:59]=00000 |
| V32NMAD | f800000000000000 | 0800000000000000 | 00001 |
| V16NMAD | f800000000000000 | 1000000000000000 | 00010 |
| VMAD | f820000000000000 | 1820000000000000 | 00011, bit53=1 |
| VDP | f820000000000000 | 1800000000000000 | 00011, bit53=0 |
| VDUAL | f000000000000000 | 2000000000000000 | 0010 |
| VCOMP | f800000000000000 | 3000000000000000 | 00110 |
| VMOV | f800000000000000 | 3800000000000000 | 00111 |
| VPCK | f800000000000000 | 4000000000000000 | 01000 |
| SOP2 | f800000000000000 | 8000000000000000 | 10000 |
| PHAS | ff70000000000000 | fa40000000000000 | 11111010 s 100 |
| NOP | f87001c000000000 | f800014000000000 | 11111 ---- 000 ... 101 |
| SPEC | f800000000000000 | f800000000000000 | 11111 (after PHAS, NOP tests; any other 11111 word) |

(All other opcode values - 01001 VTST, 01111 VTSTMSK, 01xxx VBW, 10001 SOP3, 10010 SOP2M, 10011..11010 integer MAD, 11100 SMP, 11111 BR/SMLSI/SMBO/KILL/LIMM/DEPTHF/VLDST - are not in the dump.)

Common to the vector classes: operand rules 5.1-5.7. Table notation: `field[bits]`.

### 6.1 Data types and conversions
* f32 reads/writes: raw 32-bit float. f16: IEEE half (round-to-nearest-even when converting, UNVERIFIED). u8 unpack: byte/255.0. u8 pack: `round(clamp(x,0,1) * 255)` (round-half-even in the reference).
* Packing 4 floats to u8x4: byte j = pack(float lane j); dest register holds them little-endian.

### 6.2 V32NMAD (f32) / V16NMAD (f16)  - "vector ALU with 2 sources"
| field | bits | meaning |
|---|---|---|
| pred | [58:56] | predicate (0) |
| skipinv | [55] | 1 |
| s1sw1011 | [54:53] | src1 swizzle bits 10..11 |
| sync | [52] | 0 |
| dbx | [51] | dest bank extension (0) |
| s1sw9 | [50] | src1 swizzle bit 9 |
| s1bx | [49] | src1 bank ext |
| s2bx | [48] | src2 bank ext |
| s2sw | [47:44] | src2 swizzle index into table S4 |
| nosched | [43] | |
| mask | [42:39] | dest lane mask |
| s1mod | [38:37] | src1 modifier: bit0 = negate, bit1 = absolute |
| s2mod | [36] | src2 absolute |
| s1sw78 | [35:34] | src1 swizzle bits 7..8 |
| dbank | [33:32] | dest bank select |
| s1bank | [31:30] | src1 bank select |
| s2bank | [29:28] | src2 bank select |
| dn | [27:22] | dest reg (doubled) |
| s1sw06 | [21:15] | src1 swizzle bits 0..6 |
| op2 | [14:12] | operation |
| s1n | [11:6] | src1 reg (doubled) |
| s2n | [5:0] | src2 reg (doubled) |

* Opcode V32NMAD = bits `00001` (f32), V16NMAD = `00010` (f16). Operations (op2): 0 mul, 1 add, 2 frc, 3 dsx, 4 dsy, 5 min, 6 max, 7 dp. **Used: 0 (1359), 1 (205), 5 (225), 6 (337).** frc/dsx/dsy/dp: not used
  (frc(a,b) = a - floor(b); dsx/dsy = screen derivatives of src1; dp = 4-lane dot of src1 and src2 replicated to all mask lanes).
* src1 swizzle = 12-bit value `s1sw1011:s1sw9:s1sw78:s1sw06` split into four 3-bit channel selectors, lane 0 in the lowest 3 bits: 0 x, 1 y, 2 z, 3 w, 4 const 0.0, 5 const 1.0, 6 const 2.0, 7 const 0.5.
  Used selectors (as lane0..3): xyzw 1259, xy00 451, zwxx 112, x000 112, xyz0 91, xxxx 70, xwxx 28, 01xx 2, 11xx 1 (V16NMAD: yyyy).
* src2 swizzle: 4-bit index into the 16 vec4 patterns (table S4): used 1 yyyy (1001), 0 xxxx (338), 4 xyzw (778), 15 xyz1 (7), 11 zwzw (2).
* For each lane j set in `mask`: `dst(R+j or i.j) = op( src1[ sw1[j] ] , src2[ sw2[j] ] )`; modifiers applied per source before the operation.
* Used shapes (primary): `min/max i.xyzw = i.xyzw, c1.yyyy / c0.xxxx` (clamp to [0,1], 562x), `mul i.xyzw = pa.xyzw, i.xyz1`, `mul/add i.xyzw` colour maths, `mul o.xy = ...` (vertex outputs, 15x),
  `mul pa.x / pa.y / pa.xy` scalars. Secondary: `mul sa.xy / sa.x = sa.xyzw, sa.yyyy / c1.yyyy`.
* V16NMAD: one word `1086f782602483c0`: `mul.f16 pa0.xyzw = c15.yyyy, pa0.xyz1` - f16 lanes (4 lanes = pa0,pa1), result alpha forced to 1.0.

Table S4 (src2 swizzle, also gpi swizzle for 4-lane forms, also VMOV `s0sw`): 0 xxxx, 1 yyyy, 2 zzzz, 3 wwww, 4 xyzw, 5 yzww, 6 xyzz, 7 xxyz, 8 xyxy, 9 xywz, 10 zxyw, 11 zwzw,
12 yzxz, 13 xxyy, 14 xzww, 15 xyz1. Extended 4-lane table S4x (VMAD only, with the ext bit): 0 yzxw, 1 zwxy, 2 xzwy, 3 yyww, 4 wyzw, 5 wzwz, 6 xyzx, 7 zzww, 8 xwzx, 9 yyyx, 10 yyyz,
11 xzyw, 12 xxxy, 13 zyxw, 14 yyzz, 15 zzzy.
Table S3 (3-lane): 0 xxx, 1 yyy, 2 zzz, 3 www, 4 xyz, 5 yzw, 6 xxy, 7 xyx, 8 yyx, 9 yyz, 10 zxy, 11 xzy, 12 yzx, 13 zyx, 14 zzy, 15 xy1.
Extended 3-lane S3x: 0 xyy, 1 yxy, 2 xxz, 3 yxx, 4 xy0, 5 x10, 6 000, 7 111, 8 hhh (0.5), 9 222, 10 x00, 11-15 undefined.

### 6.3 VMAD2  - "vector multiply-add, 3 independent registers"
| field | bits | meaning |
|---|---|---|
| fmt16 | [58] | 1 = f16 lanes (never set) |
| pred | [57:56] | 0 |
| skipinv | [55] | |
| s0sw2 | [53] | src0 swizzle bit 2 |
| sync | [52] | |
| s0abs | [50] | src0 absolute |
| s1bx, s2bx | [49], [48] | src1/src2 bank ext (src0 and dest have none) |
| s2sw | [47:45] | src2 swizzle (table below) |
| s1sw2 | [44] | src1 swizzle bit 2 |
| nosched | [43] | |
| mask | [42:39] | |
| s1mod, s2mod | [38:37], [36:35] | negate (bit0) / absolute (bit1) |
| s0bank | [34] | src0 bank (TEMP / PRIMATTR) |
| dbank, s1bank, s2bank | [33:32], [31:30], [29:28] | |
| dn | [27:22] | dest |
| s1sw01, s0sw01 | [21:20], [19:18] | low swizzle bits |
| s0n, s1n, s2n | [17:12], [11:6], [5:0] | registers |

`dst = src0 * src1 + src2` (fused), per lane in mask. Swizzles (3-bit index, bit2 from the separate bit): src0: xxxx yyyy zzzz wwww xyzw yzxw xyww zwxy;
src1: xxxx yyyy zzzz wwww xyzw xyyz yyww wyzw; src2: xxxx yyyy zzzz wwww xyzw xzww xxyz xyzz. Four occurrences, all f32, mask xy, all in vertex programs:
`0dd01fe4aa76a7a5`: `i0.xy = pa2.xyzw * sa22.xxxx + pa0.xyzw` (linear blend of two positions with weight `_Rate`); `37be623ed7f884f5` (three words): `pa0.xy = i0.yyyy * pa8.xyzw + pa0.xyzw`,
`pa0.xy = i0.zzzz * pa20.xyzw + pa0.xyzw`, `i1.xy = i0.wwww * pa28.xyzw + pa0.xyzw` (weights `_K` in i0 blend four position sets). Not used: f16 form, abs, negate.

### 6.4 VMAD  - "vector multiply-add with the two internal-register operands" (dest = gpi0 * src1 + gpi1)
| field | bits | meaning |
|---|---|---|
| pred | [58:56] | |
| skipinv | [55] | |
| g1swx | [54] | gpi1 swizzle extension select |
| (fixed 1) | [53] | |
| op2 | [52] | 0 = 3-lane (VMAD3), 1 = 4-lane (VMAD4) |
| dbx | [51] | dest bank ext (0) |
| end | [50] | 0 |
| s1bx | [49] | |
| rmode | [48:47] | repeat mode (3 = indexed by SMLSI; irrelevant, repeat count is 0) |
| g0abs | [46] | |
| rcount | [45:44] | repeat count (0) |
| nosched | [43] | |
| mask | [42:39] | |
| s1neg, s1abs | [38], [37] | |
| g1neg, g1abs | [36], [35] | |
| g0swx | [34] | gpi0 swizzle extension select |
| dbank, s1bank | [33:32], [31:30] | |
| g0n | [29:28] | gpi0 = internal register i0..i3 |
| dn | [27:22] | dest (doubled) |
| g0sw | [21:18] | gpi0 swizzle |
| g1sw | [17:14] | gpi1 swizzle |
| g1n | [13:12] | gpi1 internal register |
| g0neg | [11] | |
| s1swx | [10] | src1 swizzle extension select |
| s1sw | [9:6] | src1 swizzle |
| s1n | [5:0] | src1 reg (doubled) |

* `dst[lane j] = g0[ swz0[j] ] * s1[ swz1[j] ] + g1[ swz2[j] ]` (fused multiply-add), for j in mask. gpi0 and gpi1 are **internal** registers
  (i0..i2 in the dump), src1 anything in the dest/src1 bank rules (internal 175x, SA 1161x, PA 123x). The three swizzle fields index S3/S3x for VMAD3 or S4/S4x for VMAD4 depending on `op2`
  and on the ext bit. For VMAD3 the 4th lane would be padded with x (UNVERIFIED, mask bit 3 never used).
* Used: VMAD3 472x (mask 1: 329, 2: 42, 4: 84, 7: 14, 3: 3), VMAD4 987x (mask 15: 574, 7: 343, 1: 56, 3: 14 = the `o.xy` position writes). Used swizzles: g0 {111 (ext7) 175, xxx 295, xyz 2} (vec3), {xyzw 848, xxxx 126, yyyy 8, zzzz 4, wwww 1} (vec4);
  g1 {000 (ext6) 297, zzz 112, yyy 49, xyz 14} (vec3), {xyzw 868, xxxx 112, zwzw 7} (vec4); src1 {xxx 161, yyy 294, xyz 17} (vec3), {xyzw 650..., xxxx, yyyy...} (vec4).
* Repeat: rcount always 0 (no repeat). Typical uses: matrix-vector products `o0.xy = x * row + acc`, mix `a = t*b + c`.
* Abs: never set. Negate: s1neg 168x, g1neg 56x.

### 6.5 VDP  - 3-lane dot product with an internal register
Same word layout as VMAD with bit53 = 0 and: `clip[54]` (clip plane enable, 0), `op2[52]` (0 = dp3, 1 = dp4), `s1neg[38]`, `s1abs[37]`, `clipn[36:34]`, `g0n[29:28]`, `g0sw[21:18]`, `s1w[17:15]`, `s1z[14:12]`, `s1y[11:9]`, `s1x[8:6]` (3-bit channel selectors 0..7 as in 6.2), `s1n[5:0]`.
`dst = dot( src1[swz xyz], gpi0[swz] )` replicated into every lane of the mask; used only as `vdp3 i.x/pa.x = sa.xyz . i.xyz` with src1 swizzle xyzw = (0,1,2,3) and gpi0 swizzle S3 index 4 (xyz): 336x, mask always 1. dp4 and clip: not used.

### 6.6 VDUAL  - two scalar/vector operations in one word
| field | bits |
|---|---|
| cc4 | [59] component-count type |
| g1neg | [58] |
| svpred | [57:56] |
| skipinv | [55] |
| op1ext | [54] |
| f16 | [53] |
| g1swx | [52] |
| usw | [51:48] unified-store swizzle |
| uneg | [47] |
| op1 | [46:44] |
| op2ext | [43] |
| primU | [42] |
| g0sw | [41:38] |
| g1sw | [37:34] |
| pdbank | [33:32] |
| ubank | [31:30] |
| pdgpi | [29:28] |
| pdn | [27:21] |
| op2 | [20:18] |
| srccfg | [17:16] |
| g2n1 | [15] |
| g2n0_uabs | [14] |
| g1slot | [13:12] |
| g0slot | [11:10] |
| wmask3 | [9:7] |
| un | [6:0] |

The dump contains exactly one distinct word (7 copies, one per program `08dfb2bfea352e2c`-type "gray + fog" programs): `20c41004dfd60080`. Decoded (checked against the surrounding code):
**`i1.x = i0.x + i0.y`  (scalar add, op1 = FADD) together with  `i2.xyz = sa0.xyz`  (3-lane move, op2 = VMOV)**. Field values: cc4=0, op1ext=1, op1=1 -> FADD; op2ext=0, op2=5 -> VMOV; primU=0
(op1 writes the internal register `pdgpi`=1 -> i1; op2 writes the unified destination: bank 0 TEMP, number 126 (doubled 252 >= 248 -> internal i2)); srccfg=2: op1 sources = (gpi0 slot 0 swizzle xxx, gpi1 slot 0 swizzle yyy), op2 source = unified sa(n=0)
(ubank 3 = SECATTR) swizzle usw=4 = xyz; wmask3=1 (op1 mask x); op2 mask xyz because dest is internal and cc4=0. Implement as these two statements. Both read their sources before either writes.
(Other op combinations of the format, e.g. VMAD/VDP/VMUL/FRCP/FRSQ/FEXP/FLOG pairs: not used; decode and reject.)

### 6.7 VCOMP  - reciprocal / rsqrt / log2 / exp2 of one component
| field | bits | meaning |
|---|---|---|
| pred | [58:56] | 0 |
| skipinv | [55] | |
| dtype | [54:53] | dest type: 0 f32 (used), 1 f16, 2 c10 |
| sync | [52] | |
| dbx | [51] | |
| end | [50] | |
| s1bx | [49] | |
| rcount | [47:44] | 0 |
| nosched | [43] | |
| op2 | [42:41] | 0 rcp, 1 rsq, 2 log2, 3 exp2 |
| stype | [40:39] | source type (0 f32) |
| s1mod | [38:37] | |
| scomp | [36:35] | source component 0..3 (x,y used) |
| dbank | [33:32] | |
| s1bank | [31:30] | |
| dn | [27:21] | dest (doubled, 7-bit n) |
| s1n | [13:7] | src1 (doubled) |
| mask | [3:0] | dest lanes |

`result = f(src1[R + scomp])`, replicated to every lane in the mask (`mask` = 1 -> one reg R, 2 -> reg R+1). **Used: op2 = 0 (rcp = 1.0 / x) only, 896x, all in secondary programs, dest/src bank SA.** Pairs observed: scomp=0/mask=1 and scomp=1/mask=2
(448 each): `sa56.x = rcp(sa30.x)` and `sa56.y = rcp(sa30.y)` (the second writes reg 57 and reads reg 31). Others (rsq = inverseSqrt, log2, exp2 with exp2(NaN) -> 1.0 per reference): not used.

### 6.8 VMOV  - vector move
| field | bits | meaning |
|---|---|---|
| pred | [58:56] | |
| skipinv | [55] | |
| tb2 | [54] | test bit 2 (conditional forms) |
| s0csel | [53] | |
| sync | [52] | |
| dbx | [51] | |
| end_s0bx | [50] | src0 bank ext in conditional forms |
| s1bx, s2bx | [49], [48] | |
| mtype | [47:46] | 0 unconditional move, 1 conditional (VMOVC), 2 conditional on u8 (VMOVCU8) |
| rcount | [45:44] | repeat count |
| nosched | [43] | |
| dtype | [42:40] | data type: 0 i8, 1 i16, 2 i32, 3 c10, 4 f16, 5 f32, 6 u8, 7 u16 |
| tb1 | [39] | |
| s0sw | [38:35] | src swizzle index into S4 |
| s0bank | [34] | |
| dbank, s1bank, s2bank | [33:32], [31:30], [29:28] | |
| mask | [27:24] | dest lanes |
| dn, s0n, s1n, s2n | [23:18], [17:12], [11:6], [5:0] | |

Used: **mtype = 0, dtype = 5 (f32)** only (113x). `dst[lane j] = src1[ S4[s0sw][j] ]`, for j in mask. For a non-internal destination the effective mask is `mask & 3` (so the 2-lane rule of 5.4 holds);
internal destination: full mask. Observed: `i2.w = i1.wwww` (mask 8, 63x), `i2.w = pa.wwww` (21x), `pa.y = i.yyyy` (21x), `i.xy = pa.xy` (2x), `o4.xy = pa4.xyzw` with repeat (6x).
**Repeat** (rcount 1 or 2 -> 2 or 3 passes, 5 instructions): pass r (r = 0..rcount) repeats the move with dest and src1 register numbers advanced by `2 * r` (32-bit regs: one 64-bit unit per pass for f32), same mask and swizzle.
So `vmov.f32 o4.xy = pa4.xyzw rpt1` = {o4,o5 <- pa4,pa5 ; o6,o7 <- pa6,pa7}; `rpt2` adds o8,o9 <- pa8,pa9. Conditional forms and other data types: not used.

### 6.9 VPCK  - pack / convert / lane gather
| field | bits | meaning |
|---|---|---|
| pred | [58:56] | |
| skipinv | [55] | |
| nosched | [54] | |
| unk | [53] | 0 |
| sync | [52] | |
| dbx | [51] | |
| end | [50] | |
| s1bx, s2bx | [49], [48] | |
| rcount | [47:44] | 0 |
| sfmt | [43:41] | source format: 0 u8, 1 s8, 2 o8, 3 u16, 4 s16, 5 f16, 6 f32, 7 c10 |
| dfmt | [40:38] | dest format: same code |
| mask | [37:34] | dest lanes |
| dbank, s1bank, s2bank | [33:32], [31:30], [29:28] | |
| dn | [27:21] | dest reg (not doubled) |
| csel3 | [20:19] | component selector for lane 3 |
| scale | [18] | normalised conversion |
| csel1 | [17:16] | selector lane 1 |
| csel2 | [15:14] | selector lane 2 |
| s1n | [13:8] | src1 |
| c0b1 | [7] | selector lane 0 bit 1 (float source) |
| s2n | [6:1] | src2 |
| c0b0 | [0] | selector lane 0 bit 0 |

Selector for lane 0 = `c0b1<<1 | c0b0` (f32 source). Used combos (all with src format f32 = 6):

| dst fmt | scale | mask | dest | sources | selectors (lane0..3) | n | meaning |
|---|---|---|---|---|---|---|---|
| f32 | 0 | 15 | i0/i1/i2 | (pa,pa) or (sa,sa) pair | 0 1 2 3 | 653 | `i.xyzw = reg[R1+0], reg[R1+1], reg[R2+0], reg[R2+1]` where R1 = 2*s1n, R2 = 2*s2n (4 consecutive regs when R2 = R1+2) |
| f32 | 0 | 7 | i0/i1 | same | 0 1 2 (3 -> 0) | 143 | same, 3 lanes (xyz); in the vertex programs `pa0,pa2` = position xyz |
| u8 | 1 | 15 | pa0 / o0 | (i0, imm) 202 | 0 1 2 3 | 202 | pack i.xyzw -> u8x4 (saturating, x255, round) into one register |
| u8 | 1 | 15 | pa0 / o0 | (pa,pa) pair 38 | 0 1 2 3 | 38 | pack the four floats reg[R1], reg[R1+1], reg[R2], reg[R2+1] to u8x4 |
| f16 | 0 | 15 | pa0 | (sa,sa) pair | 0 1 2 3 | 1 | four f32 -> four f16 into pa0,pa1 |

Lane rule: dest lane j (for each bit j of the mask) takes the element `list[csel_j]`, where `list` = [s1.lane0, s1.lane1, s2.lane0, s2.lane1] for the pair sources (two-register
sources, "even-aligned" 64-bit pairs) or = the four lanes of the internal register when src1 is an internal register and src2 is IMMEDIATE. For float->float there is no cycling of
the selectors. For u8 destinations the 4 results are packed to bytes 0..3 of ONE dest register (dest number is not doubled; `pa0` = n 0, `o0` = n 0). Dest register index: `dn` direct. Other formats (u8/s8/o8/u16/s16/c10 sources, integer destinations, scale=0
for u8, non-contiguous masks): not used.

### 6.10 SOP2  - two-source "sum of products" colour/alpha blend (framebuffer blend)
| field | bits | meaning |
|---|---|---|
| pred | [58:57] | 0 |
| cmod1 | [56] | complement colour factor 1 |
| skipinv | [55] | |
| nosched | [54] | |
| asel1 | [53:52] | alpha selector for term 1 |
| dbx | [51] | |
| end | [50] | |
| s1bx, s2bx | [49], [48] | |
| cmod2 | [47] | complement colour factor 2 |
| count | [46:44] | repeat count (0) |
| amod1 | [43] | complement alpha factor 1 |
| asel2 | [42:41] | alpha selector for term 2 |
| csel1 | [40:38] | colour selector for term 1 |
| csel2 | [37:35] | colour selector for term 2 |
| amod2 | [34] | complement alpha factor 2 |
| dbank, s1bank, s2bank | [33:32], [31:30], [29:28] | |
| dn | [27:21] | dest (not doubled) |
| s1mod | [20] | complement src1 (colour and alpha) |
| cop | [19:18] | colour operation: 0 add, 1 subtract (term1 - term2), 2 min, 3 max |
| aop | [17:16] | alpha operation (same code) |
| as1mod | [15] | 0 |
| dmod | [14] | 0 |
| s1n, s2n | [13:7], [6:0] | |

Operands are 4 bytes (R,G,B,A) of a 32-bit register; values are byte/255. Semantics (per channel group):
```
S1 = unpack_u8(src1), S2 = unpack_u8(src2);   if s1mod: S1 = 1 - S1 (rgb and a)
sel_c(k): 0 -> 0 ; 1 -> S1.rgb ; 2 -> S2.rgb ; 3 -> S1.a (splat) ; 4 -> S2.a (splat) ; 5,6 -> not used
sel_a(k): 0 -> 0 ; 1 -> S1.a ; 2 -> S2.a ; 3 -> not used
F1c = cmod1 ? 1 - sel_c(csel1) : sel_c(csel1) ;  F2c = cmod2 ? 1 - sel_c(csel2) : sel_c(csel2)
F1a = amod1 ? 1 - sel_a(asel1) : sel_a(asel1) ;  F2a = amod2 ? 1 - sel_a(asel2) : sel_a(asel2)
rgb = op_c( F1c * S1.rgb , F2c * S2.rgb ) ;   a = op_a( F1a * S1.a , F2a * S2.a )
dst = pack_u8( clamp(rgb,0,1), clamp(a,0,1) )  (x255, round)
```
Used: dest o0, **src1 = o0 (the framebuffer colour), src2 = pa0 (the shader colour, u8x4)**, cmod1 = amod1 = 1, cmod2 = amod2 = 0, count 0, mods 0. Six variants (the six blend modes; D = framebuffer, S = shader colour):

| (cop,csel1,csel2) | aop | asel1,asel2 | n | colour result | alpha result | notes/render_cmds s4 mode |
|---|---|---|---|---|---|---|
| (add, 4, 4) | add | 2,2 | 37 | D.rgb*(1-S.a) + S.rgb*S.a | D.a*(1-S.a) + S.a*S.a | 0 normal alpha |
| (add, 0, 4) | add | 2,2 | 36 | D.rgb + S.rgb*S.a | same as above | 1 additive |
| (sub, 0, 4) | sub | 2,2 | 36 | D.rgb - S.rgb*S.a | D.a*(1-S.a) - S.a*S.a | 2 subtractive |
| (add, 3, 3) | add | 1,1 | 33 | D.rgb*(1-D.a) + S.rgb*D.a | D.a*(1-D.a) + S.a*D.a | 3 destination-alpha normal |
| (add, 0, 3) | add | 1,1 | 33 | D.rgb + S.rgb*D.a | same as above | 4 dest-alpha additive |
| (sub, 0, 3) | sub | 1,1 | 33 | D.rgb - S.rgb*D.a | D.a*(1-D.a) - S.a*D.a | 5 dest-alpha subtractive |

(Equations in `notes/map/render_cmds.md` s4 match all six rows for colour and alpha, including the alpha subtract. Mode 6 of that table = mode 0 here, no extra program.)
Translator options: (a) implement SOP2 literally with a framebuffer fetch of o0 (subpass input / `VK_EXT_rasterization_order_attachment_access`); (b) recognise the 6 variants and emit the shader colour from pa0 (as float rgba) with a fixed
blend state: mode 0 = (src SRC_ALPHA, dst ONE_MINUS_SRC_ALPHA, ADD) colour and alpha (alpha factors SRC_ALPHA/ONE_MINUS_SRC_ALPHA); mode 1 = (SRC_ALPHA, ONE, ADD), alpha as mode 0; mode 2 = REVERSE_SUBTRACT (SRC_ALPHA, ONE) colour, alpha REVERSE_SUBTRACT
(SRC_ALPHA, ONE_MINUS_SRC_ALPHA); mode 3 = ADD (DST_ALPHA, ONE_MINUS_DST_ALPHA) colour and alpha; mode 4 = ADD (DST_ALPHA, ONE), alpha as mode 3; mode 5 = REVERSE_SUBTRACT (DST_ALPHA, ONE) colour, alpha REVERSE_SUBTRACT (DST_ALPHA, ONE_MINUS_DST_ALPHA).
Results differ from the in-shader version only by 8-bit rounding (UNVERIFIED, +-1 LSB). Variants other than these six and the other selectors (5,6 for csel; 3 for asel): not used.

### 6.11 PHAS, NOP, SPEC
* PHAS: one identical word `fa44070000000000` as instruction 0 of every primary program (fields: wait cond 7, immediate flag 1, everything else 0). No effect; ignore.
* NOP: `f800094000000000` (230x, primary, bit43 = 1; sits right after PHAS in most fragment programs) and `f804014000000000` (168x, ends every secondary program, bit50 = 1). No effect.
* SPEC: one word `fb275000a0200000` (10x): the last instruction of every vertex program. No effect for translation (end-of-program marker; meaning of category 2 UNVERIFIED).

---------------------------------------------------------------------------------------------------------------------------------
## 7. Predicates and control flow

* Predicate fields exist in every class (3-bit extended form P0/P1/P2/!P0/!P1/!P2/PN, 2- or 3-bit variants in some classes) but **all 6,847 words have predicate 0**.
* No predicate-writing instruction (VTST / VTSTMSK / VBW), no branch (BR), no loop, no repeat-mode loops except the fixed VMOV repeat of 6.8, no KILL. Control flow is straight-line.
* All programs: execute instructions [0, count) once each in order. A translator may reject any instruction outside the 13 classes and any nonzero `pred`.
* Predicate field encodings of the format (for the decoder's refusal message only): 3-bit "vector" form (V32NMAD, V16NMAD, VMAD, VDP): 0 none, 1 P0, 2 P1, 3 P2, 4 !P0, 5 !P1, 6 !P2, 7 per-lane PN;
  3-bit "ext" form (VCOMP, VMOV, VPCK, tests): 0 none, 1 P0, 2 P1, 3 P2, 4 P3, 5 !P0, 6 !P1, 7 PN; 2-bit "short" form (SOP2, VMAD2): 0 none, 1 P0, 2 P1, 3 !P0. Four predicate registers p0..p3 exist; none is ever written or read here.
* **Repeat** (field `rcount`, `rmode`): classes that carry a repeat count execute 1 + rcount passes with the operand registers advanced per pass. In the dump the only non-zero repeat is the VMOV of 6.8
  (mode "indexed", default increments: unified registers advance 2 regs per pass for f32, internal registers 1 per pass - the internal case is UNVERIFIED and not exercised). VMAD/VDP carry `rmode`=3 with `rcount`=0, i.e. no repeat.
  The repeat-mode variants (external/internal/both) and the SMLSI/SMBO increment-setting instructions: not used.

---------------------------------------------------------------------------------------------------------------------------------
## 8. Worked examples

### 8.1 Simplest vertex program `923d7cc9fa68169d` (4 instructions)
Header: vertex, flags 0x90004, PA 4, SA 0, default uniforms 0, no containers. Parameters: attribute `aPosition` f32 x4 at resource 0 (pa0..pa3; only pa0,pa1 read: `attrib_pa_regs` = 0x3). vertex_outputs1 = 0x04001000, vertex_outputs2 = 0 (4 O regs = position only).

| # | word | asm | meaning |
|---|---|---|---|
| 0 | fa44070000000000 | PHAS | ignore |
| 1 | 08a5118590040001 | `mul.f32 o0.xy = pa0.xyzw, c1.yyyy` | o0 = pa0.x * 1.0 ; o1 = pa0.y * 1.0 |
| 2 | 0883118190568001 | `mul.f32 o2.xy = imm0.11xx, c1.yyyy` | o2 = 1.0 * 1.0 ; o3 = 1.0 * 1.0 (immediate operand with constant swizzle) |
| 3 | fb275000a0200000 | SPEC | end marker |

=> position = (aPosition.x, aPosition.y, 1, 1) (screen/clip-space 2-D vertex; the sibling `d88d810653fc7b4f` does the same with z=0 and copies pa4,pa5 to o4,o5 as texcoord0).

### 8.2 Typical textured fragment `4d1c200f15ddd9b3` (`_Tex`, blend mode 0 = normal alpha, 6 instructions)
Header: fragment, flags 0x838c1, PA 8, SA 0, no secondary, texunit0 flag 1. Parameter: sampler `_Tex` (resource 0). Varyings: output u8x4, descriptor count 1: attribute_info 0x0ED0A900, size 0xF0, component_info 0x30
=> **pa0..pa3 = interpolated colour0 (f32 rgba); pa4..pa7 = texture(unit 0, TEXCOORD0.xy) f32 rgba**.

| # | word | asm | meaning |
|---|---|---|---|
| 0 | fa44070000000000 | PHAS | ignore |
| 1 | f800094000000000 | NOP | ignore |
| 2 | 40c00d9caf818206 | `vpck.f32.f32 i0.xyz = pa4,pa6 sel[0120]` | i0.xyz = tex.rgb (list = pa4,pa5,pa6,pa7; selectors 0,1,2) |
| 3 | 08a4f7848f04003c | `mul.f32 i0.xyzw = pa0.xyzw, i0.xyz1` | i0 = (col.r*tex.r, col.g*tex.g, col.b*tex.b, col.a*1) |
| 4 | 40810c3e201dbc00 | `vpck.u8.f32 pa0.xyzw = i0,imm0 sel[0123] scale` | pa0 = u8x4(round(clamp(i0)*255)) |
| 5 | 81a00d2160000000 | `sop2 o0 = o0,pa0 csel=4,4 asel=2,2 cmod1=1 amod1=1 cop=aop=add` | o0 = blend mode 0 of 6.10: o0.rgb = D.rgb*(1-S.a) + S.rgb*S.a; o0.a = D.a*(1-S.a) + S.a*S.a |

The other 18 `_Tex` programs differ only in word 5 (the six blend variants x 3 copies in a family).

### 8.3 Largest fragment `1957ae878f7fd9d6` (36 primary + 19 secondary; fog + gray + RGB mix + tone curve + blend mode 4)
Header: fragment, flags 0x838c1, PA 8, SA 60, default uniforms 50 words, 1 literal, containers {14: base 0 size 50}, {19: base 50 size 1}, sampler `_Tex`; descriptor like 8.2. SA layout (uniform offset = SA index): `_Fog` 0..3, `_GrayValue` 4, `_R_Rate` 6..9,
`_G_Rate` 10..13, `_B_Rate` 14..17, `_ToneCurveSrcMin` 18..21, `SrcAnc` 22..25, `SrcMinAncDif` 26..29, `SrcAncMaxDif` 30..33, `DstMin` 34..37, `DstMinAncDif` 38..41, `DstAncMaxDif` 42..45, `Use` 46..49, literal 1/3 at sa50, scratch sa51..sa59 (sa51 unused).
Notation: C = pa0..3 (vertex colour), T = pa4..7 (texel), `X.x` = first 32-bit lane of a uniform vec4.

Secondary (runs once; 19 words):
| # | word | asm | meaning |
|---|---|---|---|
| 0-1 | 3080000283800781 / 3080000a83800782 | `vrcp sa56.x = sa30.x` ; `sa56.y = sa30.y` | sa56 = 1/SrcAncMaxDif.x, sa57 = 1/SrcAncMaxDif.y |
| 2-3 | ...a00801/...a00802 | `vrcp sa58.x = sa32.x`, `.y = sa32.y` | sa58,59 = 1/SrcAncMaxDif.z,.w |
| 4-7 | ...400681/...82, ...600701/...02 | `vrcp sa52..55 = sa26..29` | sa52..55 = 1/SrcMinAncDif.xyzw |
| 8 | 08a41186a40405d8 | `mul.f32 sa32.xy = sa46.xyzw, sa48.yyyy` | sa32 = Use.x*Use.w ; sa33 = Use.y*Use.w |
| 9 | 08c0108aa3c40618 | `mul.f32 sa30.x = sa48.xy00, sa48.yyyy` | sa30 = Use.z*Use.w |
| 10-11 | 08a441a6a344025a / 08c041aaa384029b | `mul sa26.xy = -sa18.xyzw, sa52.xyzw` ; `mul sa28.xy = -sa20.xy00, sa54.xyzw` | sa26..29 = -SrcMin * rcp(SrcMinAncDif) |
| 12-13 | 08a441a6a2c402dc / 08c041aaa304031d | `mul sa22.xy = -sa22.xyzw, sa56.xyzw` ; `sa24.xy = -sa24.xy00, sa58.xyzw` | sa22..25 = -SrcAnc * rcp(SrcAncMaxDif) |
| 14-15 | 08a41186a0040001 / 08c0108aa0440041 | `mul sa0.xy = sa0.xyzw, sa2.yyyy` ; `mul sa2.x = sa2.xy00, sa2.yyyy` | Fog.rgb *= Fog.w |
| 16-17 | 08a5118692440401 / 08c1118a929003c1 | `mul sa18.xy = sa32.xyzw, c1.yyyy` ; `mul sa20.xy = sa30.x000, c1.yyyy` | sa18 = Use.x*w, sa19 = Use.y*w, sa20 = Use.z*w, sa21 = 0 (x 1.0 constant) |
| 18 | f804014000000000 | NOP | |

Primary (36 words):
| # | word | asm | meaning |
|---|---|---|---|
| 0 | fa44070000000000 | PHAS | |
| 1 | f800094000000000 | NOP | |
| 2 | 40c00dbcaf998002 | `vpck.f32.f32 i0.xyzw = pa0,pa2` | i0 = C |
| 3 | 08a44f848f4400bc | `mul i1.xyzw = pa4.xyzw, i0.xyzw` | i1 = M = T * C (all four lanes) |
| 4 | 18a188840f9c907d | `vmad3 i2.x = i0.111 * i1.yyy + i1.zzz` | i2.x = M.g + M.b |
| 5 | 18b188808f802002 | `vmad4 i2.x = i0.xxxx * pa4.xxxx + i2.xxxx` | i2.x += C.r*T.r  (= M.r + M.g + M.b) |
| 6 | 18e18880ef818019 | `vmad3 i2.x = i2.xxx * sa50.xxx + i0.000` | i2.x *= 1/3 (literal) -> gray |
| 7 | 18b18bc08f102102 | `vmad4 i0.xyz = i0.xyzw * -pa4.xyzw + i2.xxxx` | i0.rgb = gray - M.rgb (with C*T in the product) |
| 8 | 18b18b80cf111002 | `vmad4 i0.xyz = i0.xyzw * sa4.xxxx + i1.xyzw` | i0.rgb = (gray - M.rgb)*GrayValue + M.rgb (lerp M -> gray) |
| 9 | 18818882c011a205 | `vdp3 pa0.x = sa10.xyz . i0.xyz` | pa0 = dot(G_Rate.xyz, c) |
| 10 | 18818880cf91a203 | `vdp3 i2.x = sa6.xyz . i0.xyz` | i2.x = dot(R_Rate.xyz, c) |
| 11 | 18e18880ef818044 | `vmad3 i2.x = i2.xxx * sa8.yyy + i0.000` | i2.x *= R_Rate.w (sa9) |
| 12 | 08801900bf800006 | `mul i2.y = pa0.xxxx, sa12.yyyy` | i2.y = dot(G)*G_Rate.w (sa13) |
| 13 | 18818880cf11a207 | `vdp3 i0.x = sa14.xyz . i0.xyz` | i0.x = dot(B_Rate.xyz, c) |
| 14 | 18e18a00cf818048 | `vmad3 i2.z = i0.xxx * sa16.yyy + i0.000` | i2.z = dot(B)*B_Rate.w (sa17) |
| 15 | 38800d1808f80f40 | `vmov.f32 i2.w = i1.wwww` | i2.w = M.a  -> i2 = colour-mixed rgb + alpha |
| 16 | 40c00dbcff998d1c | `vpck i0.xyzw = sa26,sa28` | i0 = -SrcMin*rcp(SrcMinAncDif) |
| 17 | 18b18f80ef11011a | `vmad4 i0 = i2 * sa52.xyzw + i0` | i0 = (x - SrcMin)/SrcMinAncDif  (x = i2) |
| 18 | 08a51f841f045f01 | `min i0 = i0, 1.0` | |
| 19 | 08a5098610046f00 | `max pa0.xy = i0.xyzw, 0.0` | pa0,pa1 = clamp01(i0.x,i0.y) |
| 20 | 08810982104d6f00 | `max pa2.xy = i0.zwxx, 0.0` | pa2,pa3 = clamp01(i0.z,i0.w)  => u = clamp((x-SrcMin)/SrcMinAncDif) in pa0..3 |
| 21 | 40c00dbcffb98b18 | `vpck i1.xyzw = sa22,sa24` | i1 = -SrcAnc*rcp(SrcAncMaxDif) |
| 22 | 18b18f80ef51111c | `vmad4 i1 = i2 * sa56.xyzw + i1` | i1 = (x - SrcAnc)/SrcAncMaxDif |
| 23-24 | ...f441 / ...f440 | `min i1 = i1, 1.0` ; `max i1 = i1, 0.0` | v = clamp01 |
| 25 | 40c00dbcff999124 | `vpck i0 = sa34,sa36` | i0 = DstMin |
| 26 | 08a44fa40f041fbc | `add i0 = -i2, i0` | i0 = DstMin - x |
| 27 | 18b18f80df110115 | `vmad4 i0 = i1 * sa42.xyzw + i0` | += v * DstAncMaxDif |
| 28 | 40c00dbcafb98002 | `vpck i1 = pa0,pa2` | i1 = u |
| 29 | 18b18f80df110113 | `vmad4 i0 = i1 * sa38.xyzw + i0` | += u * DstMinAncDif |
| 30 | 18b18f80cf112109 | `vmad4 i0 = i0 * sa18.xyzw + i2` | i0 = x + Use' * (DstMin - x + u*DstMinAncDif + v*DstAncMaxDif) : tone curve, weight Use' = (Use.xyz*Use.w, 0) so alpha is untouched |
| 31 | 40c00d9cffa18002 | `vpck i1.xyz = sa0,sa2 sel[0120]` | i1.rgb = Fog.rgb*Fog.w (from the secondary program) |
| 32 | 18b18bc0cf511041 | `vmad4 i1.xyz = i0.xyzw * -sa2.yyyy + i1.xyzw` | i1.rgb = Fog.rgb*w - c*w |
| 33 | 08c047840f041f7c | `add i0 = i1.xyz0, i0` | i0.rgb = c + w*(Fog.rgb - c) |
| 34 | 40810c3e201dbc00 | `vpck.u8.f32 pa0 = i0, imm scale` | pack to u8x4 |
| 35 | 81900a1960000000 | `sop2 ... csel=0,3 asel=1,1` | blend mode 4 (dest-alpha additive): o0.rgb = D.rgb + S.rgb*D.a, o0.a = D.a*(1-D.a) + S.a*D.a |

(`usse_sym.py <hash>` prints this program with per-lane SSA names; use it as a regression oracle for the translator.)

---------------------------------------------------------------------------------------------------------------------------------
## 9. Open questions (nothing here blocks the 252 programs)

1. **Program flag bits 2, 11, 12, 13, 19, 20 and the vertex_outputs1 bits 25..27 / top byte**: roles inferred only (texture present; O-register count). Settle by diffing against a few more GXPs from other titles or by finding the SDK's documented flags.
2. **Sampler query block** (32 bytes, first u16 0x0301/0x0302) and fragment descriptor bits attribute_info[27:25], [11]: unexplained. Not needed.
3. **Texture coordinate / sample channel order**: the GXP says "f32 rgba in pa4..pa7" but the channel order and any swizzle come from the game's texture objects (SceGxmTexture format/swizzle words); for the plain `_Tex` the programs use rgb only, so a wrong order would show immediately in a test.
4. **f16 behaviour** (VPCK f16, V16NMAD): lane order inside a register (low half = lane 0 assumed), rounding of f32->f16 and the f16 constants. Only 2 programs; verify visually.
5. **c10 / other VPCK source formats, predicated and conditional forms**: not in the dump; implement as errors.
6. **Vertex attribute defaults** for components the stream does not supply (e.g. position z of a 2-component stream while the shader's PA mask says only pa0,pa1 are read): not exercised since the programs read only what the mask lists. Check once the vertex declarations (`sceGxmVertexAttribute` componentCount/format) are available from the game.
7. **End-of-program semantics**: no `end` bit set anywhere, `SPEC cat 2` / NOP with bit50 appear at the ends; behaviour assumed to be "run exactly `count` instructions". If a program runs past (never seen), ignore.
8. **Exact SOP2 rounding** relative to a fixed-function blend; check against captured frames, then decide between the framebuffer-fetch path and the blend-state path.
9. **Two f16 constant-table entries** (n=12 and n=16, lane x) differ between the reference's f16 tables and the halfword rule of 5.5. Irrelevant here.
10. **`rcp` accuracy** (hardware reciprocal is approximate) and NaN/Inf propagation of min/max: use IEEE `1.0/x`, `min/max` of GLSL.std.450 (FMin/FMax); values stay within [0,1] after the clamps in practice.
11. **Interpolation qualifiers** of colour0 (assumed perspective-correct, non-flat) and whether the fragment colour iterator is clamped before use - confirm by comparing a gouraud-shaded draw.
