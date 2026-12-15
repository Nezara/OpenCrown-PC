# Customised looks online: how hero data travels, per-player texture/bank binding, transition hook

Survey for Customize (colour 5, `custom_colours.cpp`, `element_swap`, `helmet_off`).
Addresses are eboot vaddrs. Tags: **(asm)** read in capstone, **(inferred)**, **(unverified)**.
Method: capstone, vtable slots through the R_X86_64_RELATIVE table of the eboot, Vita 1.09 the same way.
Companions: net.md, town_session.md, vita_cmds_109.md, colour_variants.md, edit_character_menu.md, story_progress.md.

## 1. Summary
Rating: **careful**. Every link of the chain was read in asm; the open items are runtime questions, not unknowns in the data path.

1. **The hero record travels whole and the padding 0x116..0x135 survives both ways.** Writer 0xa9a70 and reader 0xaabe0 (via 0xa9830)
   handle that range byte by byte (two 16-byte loops), and the receiving slot assignment 0x26820 copies it again with
   `vmovups [rbx+0x116]`. Colour (+0x28), class (+0x27) and +0x29 travel too. Only 0x2a,0x2b,0x136,0x137 are not carried (8652 of 8656 bytes).
2. **There is exactly one place that creates a remote player's slot record on every machine: the call at 0x4376e3** (`call 0x26820`
   inside SCENEMANCMD_CREATE_PLAYER handler 0x436fb0). It is also the right place to learn the remote choice. The only source of the
   sent record is the hero pointer given to **0x31140** (request builder), so one wrapper there injects our value.
3. **The body FTX is chosen per player object, once per scene setup:** `Player::BodyFtxName` (0x2dfc60 in 7 vtables, 0x108970 in the Fighter
   vtable; both `rdi = player`) is called by RefreshAppearance 0x2a0040, which runs **only** from `Act::Mode4_SetupScene` step
   STEP_SETUP_CUSTOMSET (0x42b470, call sites 0x42c8fc/0x42c93d/0x42c97e/0x42c9cb). The player's slot index is `info+0xa70`
   (info = `player+0x9b8`) and its slot record (with our value) is `0x2e8670(info)`. No class-global state is needed.
4. **Resources are shared by name** (0x57cbb0: case-insensitive name hash, refcount at res+0x98). Distinct names give distinct resources,
   identical names share. So name by the *choice value* ("FIGHTER05_<hex>") instead of by slot: equal looks share, different looks split, no slot bookkeeping.
5. **Safe for Vita/Mobile:** Vita 1.09's body-name function sends colour > 4 to the colour-0 name (asm), and the Vita hero serializer has the
   same two padding loops. A Vita peer shows colour 0 and never touches the padding.
6. **Hazard found:** the CREATE_PLAYER handler *re-picks the colour* of a new player when another same-class player already uses it
   (`mov byte [r12+0x28], al` at 0x43765d). Two customised same-class players would lose colour 5 on the second one. Needs a 10-byte patch (section 5, H3).
7. A port-side side channel already exists (`rudp::side_broadcast`, UDP SIDE frames); it is the fallback if the padding route fails.

## 2. Q1 - how hero data travels online

### 2.1 Chain (all asm)
```
local save hero (file+0xa480+k*0x21d0)
  -> 0x31140 GameServer_RequestCreatePlayer(this, hero*, ...)      builds GAMESERVERCMD_CREATEPLAYER_REQUEST (id 0x5e4) on the stack,
                                                                    copies hero: 0x31272..0x3133c (ymm from [r14+0x116] stored at 0x3132b/0x31334)
  -> (guest) wire: Serialize 0x34b20 (-> 0xa9a70);  (host) local
  -> host 0x2b9d0 (CREATEPLAYER_REQUEST case) -> 0x43e620 builds SCENEMANCMD_CREATE_PLAYER (0x7d4), copies hero again (ymm [rbx+0x116] at 0x43e7d8)
  -> wire to every member: Serialize 0x4409b0 (hero at cmd+0x110 -> 0xa9a70), Deserialize 0x440b50 (-> 0xaabe0)
  -> every machine (host included): handler 0x436fb0 -> 0x26820 PlayerSlot_Assign(slot, a, b, hero=cmd+0x110, extra=cmd+0x22f8, ...)
       slot = (scene[+0x80]) + 0xa8 + idx*0x23b0 ; slot+0x21d0 = player handle ; slot+0x21e0 = owner/peer id (-1 = empty)
```
- Callers of 0x31140: 0x36f900, 0x3a9770 (town spawn of the chosen hero, call at 0x3a9922), 0x3ac840, 0x4296a0 (AC / mid-join), 0x4320f0, 0x438510 (stock NPC allies). **Every path ends in the same copy**, so injecting at 0x31140 covers all.
- A later 0x43f720 (from 0x437b70, case in the scene-command dispatcher 0x4355f0) rebuilds CREATE_PLAYER from the *slot record* (`2e8670(info)` = `scene[+0x80] + idx*0x23b0 + 0xa8`, copy at 0x43fa08..0x43fa18, same ymm pattern incl. +0x116). The padding therefore keeps travelling when the slot is re-announced.
- EXCHANGE_BONEINFO (0x441300 / 0x441370, name fn 0x4412f0) also writes/reads the record through 0xa9a70 / 0xaabe0 (ally records, 0x7e4 exchange).
- Scene snapshot 0x43b9d0 (dump of the 4 slots, raw 0x21d0, local only, vita_cmds_109.md 3.5) copies the padding too.

### 2.2 What exactly is serialized (0xa9a70, asm)
Order: sub-struct `rec+0x2c` (0xd8 bytes, 0x25ed0: u32, u16, 66 x u8, 144 x u8), u32 x5 at 0x00..0x10, u16 x9 at 0x14..0x24, u8 at 0x26/0x27/0x28/0x29
(`mov cl,[r14+0x27]` a9fa0, `+0x28` a9ff2, `+0x29` aa040), then `0xa9600(stream, rec+0x104)`:
0xa5bb0 (8 bytes: 0x104..0x10b), u32 0x10c, u32 0x110 (uid copy), u8 0x114, u8 0x115, **loop 16 x `movzx ecx,[r14+rbx+0x12]` (0xa977e) = 0x116..0x125**,
**loop 16 x `[r14+rbx+0x22]` (0xa97de) = 0x126..0x135**. Then names (8+8 at 0x138/0x140), 0x148 block (0xa57c0), 9 equipment sets (0xa86a0 at 0x178 + n*0x354), uid 0x1f6c, messages, skills, 0x21a6..0x21cc.
Reader 0xaabe0 mirrors it (stores `mov byte [r14+0x27]` ab15b, `+0x28` ab1ad, `+0x29` ab1fb; padding via 0xa9830: `mov byte [r14+rbx+0x12]` a99ce, `[r14+rbx+0x22]` a9a2e).
Not carried: 0x2a, 0x2b, 0x136, 0x137 (4 bytes, = 8656 - 8652 of vita_cmds_109.md).

### 2.3 Receiver side is a copy, not a rebuild (asm)
0x26820 copies the hero field-wise but in big blocks: `[0..0x2a)`, `[0x2c..0xcc)`, `0xac`, `0xcc`, `0xe4`, `qword [0x104]`, `ymm [0x10c]`, **`ymm [0x116..0x136)` (0x2690a/0x26913)**, memcpy 0x2074 bytes from +0x138, then 0x21ac.. (list at 0x26921..0x2698b), extra table 0x16a bytes to slot+0x2234. The padding lands unchanged in the slot record.
The same handler copies only the 0x2a-byte header into the player info (`vmovups [rbx+0xa4]` at 0x437775/0x43777d; info+0xcb = class, +0xcc = colour) - the padding is **not** in the info, only in the slot record.

### 2.4 The colour byte and its later re-sync
- Colour travels in the record (+0x28) and again in the player-info stream: 0xcbcc0 (writer, `info+0xa4` via 0xaecf0) / 0xcbf40 (reader, 0xb0470): remote info+0xcc follows the owner every sync; `0xcc078..0xcc098` restores the machine's own value when `player vt+0xdd8` (= `[player+0x2a0c] & [0xc15b20]`, "owned by this machine", fn 0x29a910) is true. So a colour 5 stays 5 on all Pro machines.
- Today (fork): every colour-5 Fighter on a machine is drawn with *player 1's* choice (global atlas), including remote colour-5 players.

### 2.5 Hazard: the game re-picks colours of same-class players (asm 0x436fb0)
After reading `class`/`colour` it marks the colours of the other slots' players of the same class (`[player+0x2980]` equal; marks `byte [rbp+colour-0x90] = 1`, 0x437511..0x437605) and, when the new colour is marked, picks the first free one of 0..4 and **overwrites the received record**: `mov byte ptr [r12+0x28], al` (0x43765d, r12 = cmd hero) before 0x26820 copies it (0x4376e3). Colour 5 indexes `rbp-0x8b` (stack cell not initialised: the table zeroing covers only -0x90..-0x8c, 0x4373xx) so for 5 the outcome is "other player has 5" or garbage.
Entry conditions (0x437368..0x43737d: `[cmd+0x22e0]`, info vt+0x158, `scene[0x16910] vt+0x250`; `[r14+0xec] & [0xc15b20+0x34]` branch) were read but not fully interpreted (unverified); the effect is the known vanilla behaviour that two Fighters get different colours.

### 2.6 Where to put the value (padding is free, but beware the default)
The record padding in saves is `cc` (story_progress.md 4) and Vita/Mobile peers send whatever they hold, so **a magic + check is required**: e.g. 4-byte magic "OCC1" + u32 choice + u32 check (xor/CRC of class, uid, choice) = 12 of the 32 bytes at +0x116; anything else = default skin. Write it only when `hero+0x28 == 5`.
Injection must not pollute the save: wrap 0x31140 (save the 32 bytes at hero+0x116, write ours, call the original, restore). The hero pointer is read synchronously (all copies happen inside; the REQUEST object owns its copy) - **unverified that nothing keeps r14 afterwards** (0x31140 body was only read to 0x313ce).

### 2.7 Port-side fallback channel (read, not tested)
`net/carrier.h`: `Carrier::send_side()` = SIDE frame (type 7 in udp_carrier.h), unreliable, <= 512 B, dropped by builds that do not know it; `rudp::side_broadcast(buf,len)` sends to all connected peers, `rudp::set_side_handler()` receives `(ctx, data, n)` where ctx = Rudp context of the sender. `hle/own_camera.cpp` already uses it (magic "OCW1" = 0x3157434f, type word at +4) and owns the **single** handler pointer (`std::atomic<SideHandler> g_side_handler`), so a customiser needs a tiny dispatcher keyed by magic. Message: {magic "OCC1", type, class, uid, choice} ~16 B, resend every ~1 s (unreliable) and on peer-connect. Needs ctx -> slot mapping (own_camera keys by ctx; slot = hero uid match `+0x1f6c`, which the message carries, so no ctx mapping is needed). Also exists in `android-port/src/net` (same files), but Vita code cannot show colour 5.

## 3. Q2 - per-player binding of textures and banks

### 3.1 Body FTX (asm)
- `0x2a0040` Player_RefreshAppearance (`rbx = player`, `r14 = player+0x9b8`): calls vt+0xab8 (arms name), +0xac0 (shield), **+0xac8 (body name)** at 0x2a0163/0x2a0172/0x2a0181, binds them with 0x29d450 + 0x29d530, releases the old handles in `player+0xad0..0xaf8` (0x57d190) and requests the new ones with 0x57cbb0 (body -> `player+0xaf8`, 0x2a036b..0x2a037c). The name pointer is held in r13 across ~60 instructions and is used twice (0x2a0216 bind, 0x2a0374 request).
- Slot +0xac8 targets: **0x2dfc60** (vtables 0x8d4ce8, 0x995170, 0x9a01f8, 0x9ae9a0, 0xa79e38, 0xae9888, 0xb70d58) and **0x108970** (vtable 0x8d62f8, Fighter). Both: `info = [rdi+0x9b8]; edi = (s8)info[0xcb]; esi = info[0xcc]; jmp 0x25370`. So **`rdi` = the player at entry**, and 0x25370 only sees (class, colour) - the fork hook A (entry of 0x25370) cannot tell players apart; hooking the two wrappers can.
- Other 0x25370 callers: 0x39f3a0 HeroPreview (hero known: preview+0xa8), 0x30de00 (other actor kind, fields +0x38e6/+0x38e8). Clones/afterimages (0x1084d0, 0x14d590 ...) call vt+0xac8 on their *owner* (`[r13+0x20]-0xa8`), so they follow the owner's name automatically.
- Player identity at the hook: `info = [player+0x9b8]` (0x281ae0), slot index `[info+0xa70]` (written 0x437736 from cmd+0x108), slot record `0x2e8670(info)` (calls `info vt+0xd0` = scene, then `+0x80`, `idx*0x23b0+0xa8`; returns 0 for idx > 3). Our value: `slot+0x116 ..` (magic check). Colour: `slot+0x28` / `info+0xcc`.
- Giving a player its own resource: return a private name per *choice* ("PLAYER/FIGHTER05_<hex>.FTX"). `0x57cbb0` hashes the name (sum of lower-cased bytes, 32-byte buckets at `mgr+0x88/0x90`, strcasecmp on `res+0xd8`), refcount `res+0x98`, creates new resources via 0x57c850/0x57c360/**0x57bed0 SetPath (call site 0x57cda4, the fork's hook B)**. Changes versus the fork: (a) on_set_path must map `..._<hex>.FTX` -> base file by pattern, not "05" at `n-6`; (b) `key_class()` match by prefix; (c) `ftx_update` must write the plan into the tag instead of the fixed `kCustomTag` (use the 4 bytes after "F05" for a plan id or the packed choice) so `element_swap_apply` rebuilds each tagged texture from *its own* choice (no `element_swap_set_custom` generation); (d) the returned `const char*` must stay valid across RefreshAppearance: intern strings in a never-freed table (a single static buffer breaks, four players refresh back to back).
- Memory: one atlas per distinct choice (4096x4096 BC7 = 16 MiB; Fighter/Dwarf have two more sheets). Worst case 4 x ~24 MiB.

### 3.2 Sprite bank (.mbs): shared per class AND per variant, not per player
- Names come from a class table: `0x285be0` (vt+0xa78, MBS path) / `0x285c10` (vt+0xa80, FTX base) -> `0x2cd810(class=[obj+0x2980], variant=[obj+0x7b8])`: table 0xc03aa0 (0x85 entries x 0x20, class id u32 at +0, ptr to variant array at +0x10, stride 0x48, `{mbs name, ftx name}`). 0x285be0 sits in 100+ vtables. Users: sub-actor factories (0x11a430: `90df0(actor, mbs, ftx)`), clone setups. The player's own anim bind site was not isolated (unverified).
- The resource is shared by every player of that class (`0x57cbb0` by name); `helmet_off` swaps `res+0x158` (header pointer) of every live bank of the class, which is why headgear is global per class.
- To make headgear per player: two names per class (default and "headgear off"/"on" alias, e.g. `player/Fighter00_nh.mbs`), chosen in a hook on vt+0xa78 (`rdi` = the player; slot record via `0x2e8670(info)`); SetPath hook 0x57cda4 strips the alias for the file read; `on_relocate` (0x572c7b relay) then decides **per resource by its alias** instead of the global `g_on[kind]`. Only 2 variants per class are needed (no per-slot names). Costs one extra MBS parse (ms) and the sprite re-init happens at the next RefreshAppearance/Anim load, i.e. at a transition - consistent with the user's rule.
- Caveats: arms/shield MBS and clones/familiars keep the class default (sub-actors use the class table, not the owner's flag) (inferred); how the player object picks up a changed MBS name after creation was not read (unverified).

## 4. Q3 - scene / level transition hook

### 4.1 Where the players' bodies are (re)requested (asm)
`Act::Mode4_SetupScene` 0x42b470 (Act+0x5b == 4, step byte Act+0x5c, mode table in town_session.md). Steps (strings): WAIT_START_CMD, SETUP_SYNC_STEP0, CLEANUP, ROUND, STAGE, SYNC_STEP_RESPAWN, RESPAWN, SYNC_STEP1, **CUSTOMSET (0x42c0a1)**, SCENE_END, CHECK_HOSTCTRLID, SYNC_STEP2, OBJ_SCENE_START, CAM_SCENE_START, SYNC_STEP3, ACTIVE_STAGE, WAIT_READY, FADEIN (0x42c6a6), LOGO, END (0x42c820).
STEP_SETUP_CUSTOMSET, two parts:
1. **First frame** (`0x58dbe0(act,1)` true, 0x42c0a1..0x42c1dc): for each of the 4 slots (`scene[+0x80]+0xa8 + n*0x23b0`, handle via `0x26f70/0x26f90`), if `0xcb9c0(info,5)` is false calls **player vt+0x8b8** (ApplyCustomSet, Fighter 0x104ac0 -> 0x2a0b20). This is *not* the resource request.
2. **Later frames** (`je 0x42c87c` at 0x42c0b5): wait `Act+0x64 >= 10 / frame_divisor`, then `call 0x568800; mov rax,[rax+0x48]; cmp dword [rax+0x78],0; jne -> exit` (0x42c8a7..0x42c8b4: **resource manager idle** = no pending loads), then call **vt+0x8b0 = RefreshAppearance** on each slot (0x42c8fc, 0x42c93d, 0x42c97e, 0x42c9cb; Fighter override 0x104b10 -> 0x2a0040 + its two sub-objects, base 0x2a0040), then `0x42d3b9` advances the step.
- All four sites are the only callers of slot 0x8b0 anywhere in the image (operand scan of the full disassembly). The body FTX handle (`player+0xaf8`) is stored only by 0x2a0040. => **bodies are re-requested at every SetupScene** (town entry, quest start, every stage change, return to town; the `0x43b9d0` snapshot and CLEANUP/RESPAWN steps precede it). Old handles are released first; a zero-ref resource is revived by 0x57cbb0 (`57cd44..57cd6d`), so unchanged names do not reload.
- By STEP_SETUP_CUSTOMSET every CREATE_PLAYER of this scene has been handled (RESPAWN + the SYNC_STEP1 barrier 0x42c04c precede it) => all slot records, including our padding values, are present.
- "Loading now" flag: `Act+0x5b == 4` (mode byte) and `Act+0x5c` = step; `resmgr+0x78` (pending loads, `[[0x568800]+0x48]+0x78`) is the game's own busy counter. Screen state: the fade-in is the late step FADEIN; the earlier steps run behind the transition screen (inferred from step names, not seen on screen).
- **Not covered:** a player who joins an already running scene (AC / mode 3, 0x4296a0) gets CREATE_PLAYER but no RefreshAppearance was found for him (only SetupScene calls it); how his body is bound on the other machines is **unverified** (probably his own child scene runs SetupScene, existing members keep an old state until their next SetupScene). This matches the user's rule (default skin, custom at next transition).

### 4.2 What to do at that point
- Learn (per player): hook the call at **0x4376e3** (`call 0x26820`, the single assign site, 5-byte `e8`): after the original returns, `rdi` (slot) and `rcx` (hero src) give slot index, uid (`+0x1f6c`), class, colour and the magic block; start a worker build. This runs inside the SetupScene RESPAWN window (loading), long before CUSTOMSET.
- Gate the swap: the body-name hook returns the custom name only when the build for that choice is *ready*, else the default name; the swap then happens at the next RefreshAppearance. If the build finished before CUSTOMSET the custom look appears in the same transition (hidden); otherwise at the next one - exactly the requested rule, no extra state.
- Optional (hide the first-load cost when not prebuilt): preload at the CUSTOMSET first frame (hook one of the 0x42c0ff-style `call 0xcb9c0` sites or the step entry) with the game's own request `0x57cbb0(mgr=[[0x568800]+0x48], name)` for each distinct custom name, keep the handles until the next transition. The idle check at 0x42c8b0 then waits for their load automatically. A stronger gate: replace the 4-byte `cmp dword [rax+0x78],0` (0x42c8b0, bytes `83 78 78 00`, followed by `jne rel32` at 0x42c8b4) with a relay (e.g. patch the `jne` and test there) that also reports "busy" while our builds run, with a hard cap (~1.5 s); note SYNC_STEP2/OBJ_SCENE_START ("Time out" string 0x42c3f1) wait for slower peers, so keep it short.
- Where the 0.5 s goes: `element_swap_apply` (render thread, at texture upload) and the MBS rebuild in `image_for` (inside `on_relocate`, resource thread). Both are pure functions of the choice and the CPK: build them on a worker thread keyed by choice as soon as it is known and let the upload/relocate hooks take the finished buffer.

## 5. Recommended design and hooks
**Value:** 12-byte record in the hero padding at `+0x116` ("OCC1", u32 choice = `pack()`, u32 check), written only for colour-5 heroes, validated on read. Fallback if ever needed: side message with the same fields, keyed by hero uid.
**Names:** body `PLAYER/<CLASS>05_<choice hex>.FTX` (identical looks share one resource); MBS `player/<Class>00.mbs` unchanged for headgear on, one alias per class for headgear off; both aliases read the base file via the SetPath hook. Default skin = plain colour-0 name (what a Vita peer or a not-yet-built choice gets).
**Deferred swap:** build when the choice is learned (0x26820 site); the name hooks answer "default" until the build is ready; RefreshAppearance at the next STEP_SETUP_CUSTOMSET picks the custom names up.

| # | hook | address / bytes | purpose |
|---|---|---|---|
| H1 | wrapper (detour) around `GameServer_RequestCreatePlayer` | 0x31140, first 6 bytes `55 48 89 e5 41 57`; rsi = hero | inject/restore the record at hero+0x116 |
| H2 | call-site patch | 0x4376e3 (`e8` to 0x26820), also rdi=slot r14, rcx=cmd hero | learn (slot, uid, choice); start build; verify the magic |
| H3 | dedupe patch | 0x437614 `80 bc 05 70 ff ff ff 00` + `74 35` (cmp+je, 10 bytes); also writer 0x437605 | treat colour >= 5 as never conflicting; keep colour 5 |
| H4 | vtable slot +0xac8 | slots at 0x8d4ce8, 0x995170, 0x9a01f8, 0x9ae9a0, 0xa79e38, 0xae9888, 0xb70d58 (-> 0x2dfc60) and 0x8d62f8 (-> 0x108970) | per-player body name (rdi = player); same technique as the fork's FTX vtable patch |
| H5 | SetPath relay (exists) | 0x57cda4 | generalise the "05" rewrite to `_<hex>` names, mbs alias |
| H6 | FtxBank_Update vtable slots (exist) | 0x8c8200 / 0xbc03d0 / 0xbc0c40 slot = 0x5a3470 | write the plan into the tag |
| H7 | MBS name | vt+0xa78 = 0x285be0 (100+ vtable slots) or call-site patch where the player's bank is requested (not isolated) | headgear alias per player |
| H8 | `on_relocate` relay (exists) | 0x572c7b | per-resource headgear decision |
| H9 | (optional) idle gate | 0x42c8b0 (`83 78 78 00`) + `0f 85` jne at 0x42c8b4 | keep the loading step until builds are ready |
| H10 | (optional) preload | CUSTOMSET first frame 0x42c0a1 area | request custom FTX early |
Port side: side-handler dispatcher (only if the fallback is used). Worker/lobby: no change.

## 6. Q4 - Mobile (Vita 1.09 under Dynarmic)
- **Same hero record:** cross-play was verified wire-identical (vita_cmds_109.md 1.1: 136/136 serializers). The 1.09 hero serializer 0x813981f8 calls 0x81397dbe for `rec+0x104` (call at 0x813982da) which contains the same two 16-byte loops (`adds r4,r6,#0x12` at 0x81397e1c and `adds r6,#0x22` at 0x81397e3a); its twin 0x81397e5c (called from the second function in hero109.asm, 0x813987e6) has the same loops at 0x81397ef0..0x81397f0a. **So a Vita/Mobile peer carries our padding block through unchanged but will have `cc`/zero there for its own heroes** -> the PC must treat a missing magic as "no custom".
- **Colour 5 does not crash the body-name function (asm):** the Vita PlayerBodyFtxName (class switch `cmp r0,#5; tbh` at 0x81026ed4, colour ladder `cmp r1,#2 / #0 / #1 ... #4`) sends `colour <= 0` and `colour > 4` to the same fall-through `0x81026f00` = `PLAYER/FIGHTER00.FTX` (string at 0x815c07bc / table 0x81581044). Same pattern repeated for the next class blocks (0x81026f32 ...); verified structurally for two classes, not each of the six.
- Not checked on Vita (**unverified**): other readers of the colour byte (HUD, dedupe table indexed by colour - stack cell write beyond the 5-entry table like on Pro), the Vita CREATE_PLAYER handler's own colour re-pick, whether its slot assignment copies the padding. None of them runs custom code; worst case a Mobile player sees colour 0 or a re-picked colour 0..4.
- Mobile's own Edit screen cannot choose 5 (wrap at 4), so Vita never produces a 5 itself.

## 7. Function table
| addr | proposed name | role | conf |
|---|---|---|---|
| 0x31140 | GameServer_RequestCreatePlayer | builds REQUEST (0x5e4) with the hero copy; 6 callers | high |
| 0x2b9d0 | GameServer_Dispatch | big switch (`SETUPSCENE_REQUEST` ...); CREATEPLAYER_REQUEST case calls 0x43e620 | high |
| 0x43e620 | Scene_SendCreatePlayer(from request) | CREATE_PLAYER cmd from the request's hero | high |
| 0x43f720 | Scene_SendCreatePlayer(from slot) | same from the slot record (`2e8670`) | high |
| 0x440820 | CreatePlayerCmd_ctor | id 0x7d4 at +0x10 | high |
| 0x4409b0 / 0x440b50 | CreatePlayerCmd_Serialize / Deserialize | hero at cmd+0x110, extra 0x22f8, 0x2462.. | high |
| 0x34b20 / 0x34d10 | CreatePlayerRequest_Serialize / Deserialize | via 0xa9a70 / 0xaabe0 | med |
| 0xa9a70 / 0xaabe0 | HeroRecord_Write / Read | field-wise 8652 B, padding 0x116..0x135 included | high |
| 0xa9600 / 0xa9830 | HeroTail_Write / Read | 0x104..0x137 | high |
| 0x436fb0 | Scene_OnCreatePlayer | handler; colour dedupe 0x43765d; assign call 0x4376e3 | high |
| 0x26820 | PlayerSlot_Assign | copies hero + extra table into the slot (incl. +0x116) | high |
| 0x2e8670 | PlayerInfo_Slot | slot record of an info (`info+0xa70`) | high |
| 0x281ae0 | Player_Info | `[player+0x9b8]` | high |
| 0x2a0040 | Player_RefreshAppearance | body/arms/shield names -> handles `player+0xaf8/0xaf0/0xae8` | high |
| 0x104b10 | Fighter_RefreshAppearance | vt+0x8b0 override | high |
| 0x2dfc60 / 0x108970 | Player_BodyFtxName | vt+0xac8, tail-jump to 0x25370 | high |
| 0x42b470 | Act_Mode4_SetupScene | steps; CUSTOMSET 0x42c0a1, refresh 0x42c87c.. | high |
| 0x2a0b20 / 0x104ac0 | Player_ApplyCustomSet | vt+0x8b8 | med |
| 0xcb9c0 | PlayerInfo_HasFlag | bit test in `info+0x768` (flag 5 skips refresh; meaning unverified) | med |
| 0x285be0 / 0x285c10 | Player_MbsName / FtxBaseName | vt+0xa78 / 0xa80 -> `0x2cd810(class, variant)` | high |
| 0x2cd810 | ActorClass_Record | table 0xc03aa0 | high |
| 0x57cbb0 | Resource_Request | name hash, refcount, SetPath | high |
| 0xcbcc0 / 0xcbf40 | PlayerInfo_Write / Read | periodic sync; colour restore for local | high |
| 0x29a910 | Player_IsLocal | `[obj+0x2a0c] & [0xc15b20]` | med |

## 8. Open questions
1. Interpretation of the dedupe entry conditions at 0x437368..0x43737d (which creations trigger the colour re-pick); needs a runtime trace of 0x43765d.
2. Body binding for a player that joins a running scene (mode 3): no RefreshAppearance call found; check with a 2-instance run (`DCP_CUSTOMIZE_LOG` shows the 0x25370 return address).
3. Whether 0x31140 keeps the hero pointer after returning (decides wrapper vs. permanent write); whether any game path writes slot records back into the save file (padding persistence).
4. Where the player's own anim requests its MBS (vt+0xa78 callers found are sub-actor / clone factories).
5. Cost split: is the 0.5 s in the render thread upload or elsewhere? Measure before choosing preload vs. idle gate.
6. Vita: the remaining colour readers and its CREATE_PLAYER handler (section 6).
