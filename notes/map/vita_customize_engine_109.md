# Vita 1.09: engine hook sites for Customize (textures, sprite banks, sounds, online)

Target: `update109.elf` (Thumb-2, linked at 0x81000000). It re-finds the PS4 sites that `custom_colours.cpp` and
`helmet_off.cpp` hook, by structure, strings and call patterns. Nothing was carried over by address.
Tags: **(asm)** = read in capstone, **(inferred)**, **(unverified)**. Companions: customize_online.md (PS4 chain, section 6 Vita), vita_cmds_109.md.

## 1. Summary
Rating: **careful**. All seven items were found in asm, and every PS4 site has a Vita counterpart. Four structural differences change the hook technique:
1. **Vtables use 4-byte slots and are not a uniform /2 of PS4**: body name = vt+0x560 (PS4 0xac8), MbsName vt+0x538 (0xa78),
   RefreshAppearance vt+0x458 (0x8b0), ApplyCustomSet vt+0x45c (0x8b8). Each one was checked in asm.
2. **Resource strings are std::string objects** (Dinkumware SSO: data inline at +4 when cap < 0x10, else a pointer; size +0x14, cap +0x18 from the
   object start). The cache lookup is a **linear list** (mgr+0x14, next res+0x20) with strcmp on the key. There is no hash and no strcasecmp.
   The name is normalised first (global strings, 0x813c8ee6 / 0x813c79c8).
3. **The MBS relocation runs on a worker thread** (job object, sceKernelStartThread). The job knows only the buffer, so the per-resource
   hook point is the "job finished" branch in MbsRes_OnLoaded (r5 = res), not the relocate call.
4. **The FTX texture data is memcpy'd from the file buffer into a GPU allocation in OnLoaded, then the file buffer is freed.** "Loaded, before GPU
   use" = OnLoaded entry (the buffer is still intact, GXT data in guest memory).
5. The CUSTOMSET refresh is **one call site inside a 4-slot loop**, not four unrolled calls.
6. Vita has the **same colour dedupe** with the same 5-byte table. Colour 5 reads the stack byte table+5, which is not initialised. The request
   builder and PlayerSlot_Assign **both copy hero 0x116..0x135 byte by byte**.

Stub space: the text zero tail 0x81772664..0x81773000 is already used by skip_offers (0x81772700..0x81772880) and own_camera
(0x81772880..). Only about 0x98 bytes at 0x81772668..0x81772700 are known to be free (inferred). Customize needs its own cave (open question 1).
All patch sites below are within bl/b.w range (±16 MiB) of that tail.

## 2. PS4 -> Vita table
| # | PS4 | Vita 1.09 | what | tag |
|---|---|---|---|---|
| 1 | 0x25370 PlayerBodyFtxName | **0x81026ed4** (leaf, no push) | (cls r0, colour r1) -> name | asm |
| 1 | 0x39f511 HeroPreview call / ret 0x39f516 | **0x812a792e** `bl 0x81026ed4` / ret **0x812a7932**, in 0x812a7856, hero = `[preview+0x78]` | preview body name | asm |
| 1 | 0x2dfc60 (7 vt) / 0x108970 (1 vt), vt+0xac8 | **0x811ecf70** (7 vt) / **0x810a6686** (1 vt), **vt+0x560** | per-player body name, r0 = player | asm |
| 1 | 0x281ae0 Player_Info `[p+0x9b8]` | **0x8119a5b2** `[p+0x7fc]` | info; class **info+0x9f**, colour **info+0xa0** (PS4 +0xcb/+0xcc) | asm |
| 1 | 0x30de00 other 0x25370 caller | 0x8120973e (call 0x812097c8, fields +0xe0/+0xe2) | other actor kind | asm |
| 1 | arms vt+0xab8 / shield vt+0xac0 | vt+0x558 (0x811ecef0 / Fighter-vt 0x810a6606) / vt+0x55c (0x811ecf30 / 0x810a6646) | 0x81026bb0 ARMS, 0x81026e5e SHIELD names | asm |
| 2 | 0x57cbb0 Resource_Request(mgr, name) | **0x813d7398** (106 callers) | find-or-create, refcount **res+0x64** | asm |
| 2 | 0x57cda4 call 0x57bed0 SetPath | **0x813d757a** `bl 0x813d6202` (other caller 0x813d6e8c) | path + key | asm |
| 2 | 0x57c9c0 Resource_Find | **0x813d718a** | lookup, no create | asm |
| 2 | 0x57d190 release | 0x813d77c0(mgr, res) | | asm |
| 2 | `[0x568800()+0x48]` resmgr | **`[0x813be24c()+0x44]`**; pending loads **mgr+0x54** (PS4 +0x78) | | asm |
| 3 | 0x5a3470 FtxBank_Update (3 vt) | **0x813bcc82 FtxRes_OnLoaded** = vt+0x64 of FTX vtables 0x81772538 / 0x816058dc (slot words **0x8177259c**, **0x81605940**) | buffer res+0xa8 -> GPU copies | asm |
| 4 | 0x572c30 MbsRes_OnLoaded, res+0x158 | **0x813ce528** (MBS vt 0x81771b84 +0x64), header ptr **res+0xcc**, buffer **res+0xa8** | | asm |
| 4 | 0x572c7b call 0x57a520 Fmbs_RelocateAndSwap | **0x814d70a0**, called from job run **0x8150048c** (worker thread); per-res point **0x813ce5fa** | | asm |
| 5 | 0x586730 / call 0x58677a Otb_FindChunk 0x56e520 | **0x813dfbb6** / call **0x813dfbea** `bl 0x813c68cc` | OTB chunk by bank key | asm |
| 5 | callers 0x52a30 / 0x53170 | 0x81049470 (call 0x810494a4) / 0x81049856 (call 0x8104a062) | key = `anim+0xbc` res key | asm |
| 6 | 0x285be0 Player::MbsName vt+0xa78 | **0x811a12d2** vt+**0x538**; FTX base vt+0x53c (0x811a12f0), MCB vt+0x540 | -> 0x811d50ae(cls=[p+0x2170], variant=[p+0x628]) | asm |
| 6 | 0x2cd810 ActorClass_Record | 0x811d50ae | record {mbs, ftx, mcb} | asm |
| 6 | 0x29ffc0 Player_BindOwnSprite | **0x8119c8f2** -> 0x8119c850 -> anim bind 0x813d282c on p+0xb0 (+ afterimages p+0xfa0/+0x1440, stride 0x250) | | asm |
| 6 | anim p+0x120, mbs res anim+0xc0 | anim **p+0xb0**, MBS res **anim+0xbc** (= p+0x16c), FTX res anim+0xcc | | asm |
| 6 | 0x2e8670 PlayerInfo_Slot, idx info+0xa70 | **0x811ee2cc**, idx **info+0x9ac**, scene = info vt+0x5c, base scene+0x5c | slot = base+0x7c+idx*0x23ac, 0 if idx not 0..3 | asm |
| 6 | res+0xa0 bit0 "loaded" | **res+0x6c bit0** | | asm (gate in 0x813d2618) |
| 6 | 0x2a0040 RefreshAppearance | 0x8119cab2 (base), override 0x810a2640 (vt 0x81607724) | handles arms +0x894, shield +0x898, **body +0x89c** | asm |
| 7 | 0x31140 RequestCreatePlayer (6 callers) | **0x81030540** (6 callers), request vtable 0x81602234 | hero = r2 (saved `[sp+0x24fc]`) | asm |
| 7 | 0x3132b/0x31334 ymm copy of hero+0x116 | byte loads 0x81030764.., **stores sp+0x186..0x1a5** ending **0x81030ba0** | request hero at sp+0x70 | asm |
| 7 | 0x26820 PlayerSlot_Assign | **0x8102866c** (one caller) | copies 0x116..0x135 byte by byte (0x81028734..0x8102882a) | asm |
| 7 | 0x436fb0 handler / call 0x4376e3 | **0x812c243a** / call **0x812c27a8** | CREATE_PLAYER handler | asm |
| 7 | 0x437614 dedupe cmp+je / 0x43765d write | **0x812c2720** `ldrb.w r1,[r1,#0x48]` + cbz 0x812c2726 / write **0x812c2740** `strb r0,[r6,#0x134]` | | asm |
| 7 | 0x42c8fc/93d/97e/9cb `call [vt+0x8b0]` | **one site 0x812ca25c/0x812ca260** in a 4-slot loop, in Act_Mode4_SetupScene **0x812c9a00** | | asm |
| 7 | resmgr idle check 0x42c8b0 | 0x812ca222..0x812ca22c (`[[0x813be24c]+0x44]+0x54 != 0` -> exit) | | asm |

## 3. Details per item

### 3.1 Body name (item 1)
- 0x81026ed4: `cmp r0,#5` (`05 28`) ; `bhi.w 0x8102709a` (`00 f2 e0 80`) ; `tbh [pc,r0,lsl#1]` at 0x81026eda. Colour 5 falls to the 00 name
  (customize_online.md 6). **Relay A site:** these 6 bytes -> `b.w stub` + `nop`. The stub ends with `cmp r0,#5 ; bhi -> 0x8102709a ; b.w 0x81026eda`
  (tbh is pc-relative, so it must run in place). It is a leaf function: free r2, r3, r12; lr = the caller's return (0x812a7932 = preview). (asm)
- Wrappers (both `push {r4-r6,lr}`): `info=0x8119a5b2(p)`, `r0=sxtb info[0x9f]`, `r1=info[0xa0]`, `bl 0x81026ed4`. Slot words (each holds fn|1):
  - generic **0x811ecf71** at 0x81607c84, 0x816691b0, 0x8166c92c, 0x816748ec, 0x816d7854, 0x817066a8, 0x8172dde8 (vtable starts = slot-0x560:
    0x81607724, 0x81668c50, 0x8166c3cc, 0x8167438c, 0x816d72f4, 0x81706148, 0x8172d888)
  - **0x810a6687** at 0x81608780 (vtable 0x81608220).
  Same pairing as PS4 (asm, via prorel.pkl): PS4 vt 0x8d5830 = Vita 0x81608220 (special body wrapper, base refresh); PS4 0x8d4220 =
  Vita 0x81607724 (generic wrapper, refresh override 0x810a2640). Ordering of the other six against the PS4 list is by address (inferred).
- Vtables sit in the text segment's rodata (0x816xxxxx/0x817xxxxx < 0x81773000). Mobile writes them like code (the guest memory is host-writable).

### 3.2 Resource request / SetPath (item 2)
- 0x813d7398(mgr r0, name r1): name -> global string [0x81ce15e8] -> normalise 0x813c8ee6 -> second global [0x81ce15d4] -> 0x813c79c8.
  Walk `res=[mgr+0x14]; res=[res+0x20]`, skip `[res+0x34]==2`, `strcmp(key, normalised)` (blx 0x8150662c). Hit: if `[res+0x64]<=0 && byte[res+0x3c]==0`
  revive (`vt+0x48(res,2)`). Miss: type = 0x813d6d00(name) (3-char extension code: 'FTX' 0x585446, 'MBS' 0x53424d ...),
  res = 0x813d6b40(mgr, type) (FTX ctor 0x813ef1f8, size 0xdc; MBS ctor 0x813ce4a0, size 0xd4), **SetPath 0x813d6202(res, name)**. Then `++[res+0x64]`. (asm)
- SetPath writes **path** std::string at **res+0x70** (data +0x74, size +0x84, cap +0x88) and copies it to the **key** std::string **res+0x8c**
  (data **+0x90**, size **+0xa0**, cap **+0xa4**). Then 0x813c79c8(key) (normalise), then `vt+0x48(res,1)` (state only). (asm)
- The file is opened later in the update state machine 0x813d66aa (vt+0x28 path): `0x813c610c([res+0xc4], path data)` -> res+0xb4, size -> res+0xb0. (asm)
  So the PS4 technique (rewrite the path after SetPath returns) is valid.
- **Patch H5:** 0x813d757a `bl 0x813d6202` = `fe f7 42 fe` (4 B). r0 = res, r1 = r4 = name. After it: `adds r4,r5,#0` (r5 = res, callee-saved).
  Free after the call: r0-r3, r12. The stub calls SetPath, then rewrites the path string. Our names are >= 16 chars, so data is a heap pointer at
  [res+0x74]; shorten in place, update +0x84, write a NUL. Fallback: patch inside SetPath at 0x813d6376 `bl 0x813c79c8` (`f1 f7 27 fb`, r5 = res,
  r4 = key object), which covers both SetPath callers.
- Other fields: file buffer **res+0xa8** / size res+0xac (flag res+0x6c bit1 = "from memory"); **loaded = res+0x6c bit0** (anim gate 0x813d263e:
  both MBS and FTX `[+0x6c]&1`). Error flag 0x10 in +0x6c (MBS header check). (asm)

### 3.3 FTX "loaded, before GPU" (item 3)
0x813bcc82 (FTX vt+0x64; both FTX vtables, slot words 0x8177259c and 0x81605940 = 0x813bcc83):
`bl 0x813ef284` (clears the texture vector res+0xd0..0xd4, entries 0x58 B) ; `fp=[res+0xa8]` ; `count=u16 [buf+0xc]` ; per i: rec=0x813bde9e(buf,i),
data = rec+[rec+8], size [rec+4] ; push an entry ; **0x813bcac6(entry, gxt, size)**: checks "GXT\0" + version 0x10000003, allocates `[gxt+0x10]` bytes
(0x813b70c8) -> entry+8, **memcpy(entry+8, gxt+[gxt+0xc], [gxt+0x10])** (0x813bcb00) ; finally 0x813d63a6(res,0) **frees the file buffer**. (asm)
- **Patch H6:** 0x813bcc96 `bl 0x813ef284` = `32 f0 f5 fa` (4 B). r0 = r4 = res. Free after it: r0-r3, r12 (fp/sb/sl are set right after).
  The stub calls the original, then rewrites the pixel data inside the GXT records of `[res+0xa8]` (key res+0x8c). Same size is required: BC2 -> BC3 is 16 B/block.
  Do not replace the buffer pointer, because 0x813d63a6 frees it through the allocator. Alternative: the two vtable slot words.
- Afterwards the texture lives at `[entry+8]` (guest memory read by the GPU). A post-load write there is possible, but the renderer may cache
  textures (unverified).

### 3.4 MBS relocation (item 4)
0x813ce528: `r8=[res+0xa8]; [res+0xcc]=r8` (0x813ce546). The header (0xe4 B stack copy) must have magic "FMBS" and **version u16 +0x14 == 0x6e** (swapped first if
byte 0x17 bit0). On the first call (flag 0x813e8896) it creates a job (0x28 B, vtable 0x81771c34, buf at job+0x20) -> res+0xd0, thread start 0x813bbbe6.
It polls 0x813bbbd2 and returns 0 until done. Done: **0x813ce5fa** `ldr.w r0,[r5,#0xd0]`, job dtor (vt+4), res+0xd0=0, return 1. Job run 0x81500488:
`bl 0x814d70a0(buf)` at **0x8150048c**. 0x814d70a0 = Fmbs_RelocateAndSwap (byte 0x17 bit 0x04 = already relocated; also called from 0x812fca06). (asm)
- **Patch H8:** 0x813ce5fa `d5 f8 d0 00` (4 B) -> `bl stub`. r5 = res; r4 = 0 is live (stored to +0xd0 next); free r0-r3, r12, lr (prologue pushed lr).
  The stub may set [r5+0xcc] to a rebuilt image after relocating it with 0x814d70a0, then must return with `r0=[r5+0xd0]`. It runs on the resource update thread.
  Resource users take res+0xcc only once res+0x6c bit0 is set after OnLoaded returns 1 (inferred). 0x8150048c would see the buffer only (no res) on the worker thread.

### 3.5 OTB lookup (item 5)
0x813dfbb6(emitter r0, otbName r1, key r2): `res=0x813d718a([0x813be24c()+0x44], otbName)`, needs `[res+0x6c]&1`,
**0x813dfbea `bl 0x813c68cc`** (`e6 f7 6f fe`) with r0 = `[res+0xcc]`, r1 = key ; then `str r0,[r6,#0x14]`. 0x813c68cc has only this caller.
Callers 0x81049470 / 0x81049856: key = string of `[anim+0xbc]` key (res+0x90 data) through `anim vt+0x38`, otbName = `[0x817d8a6c]` = "OTHER/DRACRO.OTB",
emitter = anim+0x200. **Patch P4:** the 4-byte bl. r6 live; free r0-r3, r12; lr is pushed by the function. (asm)

### 3.6 Player bank (item 6)
- MbsName slot words (value 0x811a12d3, vt+0x538) in the 8 player vtables: **0x81608758, 0x81607c5c, 0x81669188, 0x8166c904, 0x816748c4,
  0x816d782c, 0x81706680, 0x8172ddc0**. The same function sits in many more actor vtables (ldr.w #0x538 users: 70+ sites) (asm/inferred).
- 0x8119c8f2 BindOwnSprite: names from vt+0x538/0x53c/0x540. 0x8119c850 calls 0x813d282c(anim, mbs, ftx) on p+0xb0 and on 2x2 afterimage anims.
  0x813d253a compares the anim's current keys (res+0x90 of anim+0xbc / anim+0xcc) with the normalised names, else releases and **requests both itself**
  (0x813d7398). So unlike the PS4 note in custom_colours.cpp, Vita's bind does not need the bank already loaded. Readiness = 0x813d2618 (both `+0x6c&1`). Callers: 0x81089c16, 0x81089ece (0x81087cb2), 0x811b6b4a. (asm)
- Player class = **p+0x2170** (PS4 +0x2980), variant p+0x628 (PS4 +0x7b8). (asm)

### 3.7 Online (item 7)
- **H1 inject**, 0x81030540: `fp=r2` (hero), `[sp+0x24fc]=hero` (0x810305f6). memcpy(sp+0x70, hero, 0x2a) at 0x81030728. Bytes 0x104..0x135 are loaded
  into scratch slots and stored one by one into `sp+0x70+off`. The last padding store is **0x81030ba0 `strb.w r7,[sp,#0x1a5]` = `8d f8 a5 71`**.
  fp is overwritten at 0x8103099e, so read the hero from [sp+0x24fc]. Site: replace those 4 bytes with `bl stub`. The stub executes the strb with the caller's sp (bl does not move sp),
  writes our 16 B at **sp+0x186** (= request hero+0x116), and preserves r0-r12 (r2-r7 hold live values). lr is dead (next write 0x81030c2a), and no flags are live. (asm)
  Alternative: wrap the entry (`push.w {r4-fp,lr}` = `2d e9 f0 4f`), write and restore the hero.
- **H2 learn**, handler 0x812c243a: slot r4 = `scene_base+0x7c+idx*0x23ac` (0 when idx = `[sp+0x98]` is not 0..3), cmd hero = r5 = `[sp+0xa4]`.
  `bl 0x8102866c` at 0x812c27a8 (`65 f5 60 ff`) takes stack args at [sp]..[sp+8], so do not wrap it. Patch the next 4 bytes, **0x812c27ac
  `adds r0,r4,#0 ; mov r1,sl` = `20 1c 51 46`** -> `bl stub` (stub: learn(r4, [sp+0x98]) then r0=r4, r1=sl). Free: r2, r3, r12, lr (the next bl
  0x8137cdfe at 0x812c27b2 sets r2 itself). Preserve r3 to be safe. (asm)
- **Dedupe (H3)**: cmd object r6 = [sp+0x8c], its hero at cmd+0x10c (Vita = Pro-4), colour cmd+0x134. Table = 5 bytes at **sp+0x48..0x4c**, zeroed
  at 0x812c2664..0x812c2674. Marks from member records (r5+0x280.., stride 0x23c0, colour at +0x28) and from the slot players of the same class
  (`[p+0x2170] == [sb+0x70]`, colour info+0xa0), `byte[sp+0x48+colour]=1`. Check:
  `0x812c2718 ldr r0,[sp,#0x90]` (colour) ; `add.w r1,sp,r0` ; `ldr r5,[sp,#0x88]` ; **`0x812c2720 ldrb.w r1,[r1,#0x48]` = `91 f8 48 10`** ; `ldr r6,[sp,#0x8c]` ;
  `cbz r1,0x812c2740`. On conflict it picks the first free 0..4. **0x812c2740 `strb.w r0,[r6,#0x134]`** writes the colour back on every path.
  **Colour 5 reads sp+0x4d, which is not zeroed; marking a colour-5 player writes there.** This is the PS4 hazard: a Vita/Mobile machine may re-pick a remote colour 5 to
  0..4 in its own slot record. Patch: the 4-byte ldrb -> `bl stub` with `cmp r0,#5 ; bhs -> movs r1,#0 ; else ldrb r1,[r1,#0x48] ; bx lr`.
  lr is dead (rewritten at 0x812c2728 / 0x812c278c). (asm)
- **Slot copy:** 0x8102866c(slot r0, r1, r2, hero r3, stack...) copies 0x00..0x29 (memcpy 0x2a), 0x2c..0x103 (27 x 8 B loop), 0x104..0x113, and **0x114..0x135
  byte by byte** (0x81028724..0x8102882a). So **the padding reaches the Vita slot record**. (asm)
- **CUSTOMSET:** SetupScene 0x812c9a00, string ref 0x812ca1a6. First frame: loop 4 x `slot=0x8146fbe8([sp+0x170],i)`, `p=0x81028ca6(slot)`,
  `info=0x81028cba(slot)`, `0x810776f6(info,5)` false -> `vt+0x45c` (0x812ca1e0/0x812ca1e4). Later frames: wait `[fp+0x44] >= 10/0x81019018()`, idle check
  0x812ca222 `bl 0x813be24c` ; `ldr r0,[r0,#0x44]` ; **`ldr r1,[r0,#0x54]` ; `cmp r1,#0` (0x812ca22a, `00 29`)** ; `bne.w 0x812cb13e` (`40 f0 87 87`). Then
  the loop with **0x812ca25c `ldr.w r1,[r1,#0x458]` (`d1 f8 58 14`) + 0x812ca260 `blx r1` (`88 47`)**, r0 = r6 = player. **Patch P3:** these 6 B -> `bl stub ; nop`
  (`00 bf`). r4 (index), r5 (slot), r6 (player) live; free r0-r3, r12, lr. The step advances via 0x814ca2b4 at 0x812ca26a. (asm)

## 4. Function table (Vita 1.09)
| addr | name | role | conf |
|---|---|---|---|
| 0x81026ed4 | PlayerBodyFtxName | (cls, colour) -> name; colour 5 -> 00 | high |
| 0x81026bb0 / 0x81026e5e | PlayerArmsFtxName / PlayerShieldFtxName | equipment names | high |
| 0x811ecf70 / 0x810a6686 | Player::BodyFtxName (vt+0x560) | wrappers | high |
| 0x811ecf30 / 0x811ecef0 | Player::ShieldName / ArmsName (vt+0x55c / +0x558) | wrappers | med |
| 0x8119a5b2 | Player_Info | `[p+0x7fc]` | high |
| 0x8119cab2 / 0x810a2640 | Player_RefreshAppearance (vt+0x458) / override | requests body/arms/shield | high |
| 0x812a7856 | HeroPreview_Refresh | arms + body names for the preview hero | high |
| 0x813be24c | App_Get (resmgr at +0x44) | | high |
| 0x813d7398 / 0x813d718a / 0x813d77c0 | Resource_Request / Find / Release | | high |
| 0x813d6202 | Resource_SetPath | path +0x70, key +0x8c | high |
| 0x813d6d00 / 0x813d6b40 | Resource_TypeOf / Resource_Create | | high |
| 0x813d66aa | Resource_UpdateLoad | opens the path through CPK | med |
| 0x813bcc82 / 0x813bcac6 | FtxRes_OnLoaded / FtxTex_Create | GXT -> GPU copy | high |
| 0x813ce528 | MbsRes_OnLoaded | header +0xcc, job +0xd0 | high |
| 0x814d70a0 | Fmbs_RelocateAndSwap | | high |
| 0x81500488 | MbsRelocJob_Run | worker thread | high |
| 0x813dfbb6 / 0x813c68cc | SoundEmitter_BindOtb / Otb_FindChunk | | high |
| 0x811a12d2 / 0x811a12f0 / 0x811a130e | Actor::MbsName / FtxName / McbName | vt+0x538/0x53c/0x540 | high |
| 0x811d50ae | ActorClass_Record | | high |
| 0x8119c8f2 / 0x8119c850 / 0x813d282c | Player_BindOwnSprite / _BindAll / Anim_Bind | | high |
| 0x811ee2cc | PlayerInfo_Slot | | high |
| 0x8146fbe8 | Scene_Slot(base, idx) | +0x7c + idx*0x23ac | high |
| 0x81028ca6 / 0x81028cba | Slot_Player / Slot_Info | via slot+0x21d0/0x21d4 | med |
| 0x810776f6 | PlayerInfo_HasFlag | | med |
| 0x81030540 | GameServer_RequestCreatePlayer | | high |
| 0x812c243a | Scene_OnCreatePlayer | dedupe + assign | high |
| 0x8102866c | PlayerSlot_Assign | | high |
| 0x812c9a00 | Act_Mode4_SetupScene | CUSTOMSET 0x812ca19a.. | high |

## 5. Not found / open
1. **Stub cave:** the known zero tail is used up (skip_offers + own_camera). Free space was not measured beyond 0x81772664..0x81772700, and own_camera's real end is unknown.
   Options: the end of own_camera's range, or a new guest allocation (Mobile can map extra memory). Tried: reading both .cpp files only.
2. The "loaded" bit res+0x6c bit0 is read in asm (anim gate). The writer of the bit was not isolated (the state machine sits in the generic task base, 0x813e8550 and its neighbours).
3. The order of the six generic body vtables against PS4's list is by address only. It does not matter for patching, because all seven hold the same value.
4. Does the Vita renderer (Mobile's GXM path) cache textures, so that a post-OnLoaded write to [entry+8] would not show? Unverified. Use the pre-copy hook H6.
5. Dedupe entry conditions (0x812c2610..0x812c264a, `[sp+0xa0]`, `[sp+0xac]`, `[0x8183e684+0x34] & [r5+0xb0]`) were not interpreted (same open point as PS4).
6. Other Vita readers of colour > 4 (HUD, name plates) were not checked. Vita Edit still wraps at 4.
