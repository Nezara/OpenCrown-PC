# Mid-quest drop, host loss, rejoin and context loss

Addresses are eboot-relative. Tags: **(asm)** = read in capstone disassembly,
**(pseudo-C)** = Ghidra output only, **(inferred)** = deduced, **(unverified)** = guess. Baseline (not repeated):
`net.md` 3.7 / 4, `online_room_attrs.md`, `town_session.md` 2-6, `lobby_protocol.md` 5.

## 1. Summary

**Rating: needs high effort** (three layers again: lobby events -> DcNet peer state -> `sys` player table / object
ownership -> Act scene modes). Static reading settles the mechanism for a clean drop; what the leaver's character
*does* afterwards (AI behaviour) and some dialog texts need a two-instance runtime test (section 7).

Answers in one paragraph each:

1. **Guest drops, host side.** The quest does **not** stop and nothing is shown. `member_left` / `signal_dead` ->
   `DcNetMatching` zeroes the member record and calls `RudpMgr_CloseSlot` -> `DcNet::OnPeerDisconnected` (all
   synchronous, no Rudp event needed). The next per-frame `Sys::PollPeerState` (`a0290`) sees the peer go
   connected -> not connected and runs `Sys::ApplyConnectedSlots` (`a06c0`) with a "lost" mask. For the leader that
   calls `29990` -> `29a70`, which sends **`DC_GAMESERVERCMD_CHANGE_HOST_CTRLID` (id 0x603)** for **every game object
   owned by the leaver (including his own character object)**, handing ownership to the leader, then the player
   table entry is cleared (`peer = 0xff`). So the departed player's **own character stays in the dungeon, now owned and
   simulated by the leader** (asm). That it then behaves as an AI is inferred (the slot has no human peer any more);
   it is **not** replaced by a generic stock NPC at that moment. A *separate* mechanism (`438510`) tops up vacant
   slots with stock NPC heroes; it ignores slots whose character object still exists (asm for the gating, details 3.3).
2. **Host drops, guest side.** There is **no scene change, no disconnect**: `owner_changed` just stores the new owner
   id (`+0x1e0`), `member_left(host)` closes that peer, `a0290`/`a06c0` mark the host's peer lost, **recompute the
   game leader** (`sys+0x168f1`, lowest surviving player-table index below me, else me, asm `a0985..a0a29`), and the
   new leader takes over the old host's objects exactly as in 1. The session continues. Caveat: the new lobby owner
   has the DcNet host bit clear, and `DcNet::RoomOpenCloseStep` (`9a8c0`, owner-only) then **closes the room**
   (no new joiners) until `Act::PublishRoomInfo` (`43bc60`) sets the host bit again (asm; when that happens after a
   migration is unverified).
3. **Join in progress works** (room open while the party is in play; confirmed live in A-host/B-guest). The joiner
   gets the host's round + stage from **P2P scene commands** (SETUP_SCENE 0x7dc etc., Accept-Connect mode `4296a0`),
   not from lobby attrs; attr 0x4d (round index) only gates discovery. **NPC-occupied slots count as free slots**
   (attr 0x4c) and a CREATE_PLAYER with the replace flag destroys the slot's current object first, so a joiner
   **replaces an NPC** in its slot (asm).
4. **Dropper's own side** (`kCtxEvStartOver` 0x6f01, room destroyed 0x1104, kicked 0x1103): `DcNetMatching` goes into
   **mode 0x15 (`b7c60`)**: leave room (`b7fb0`), show one error dialog per pending cause (StartOver first, then
   kicked, then destroyed), then `b8280` (ContextStop + DestroyContext) and back to mode 0 = offline. **No Act mode
   change and no `9d9e0` is involved**: the quest keeps running offline; every remote peer is "lost" so `a06c0`
   hands all of their objects to the local player (asm for the mechanism; consequences inferred). Going online again
   is the normal host-bit path at the next publish (section 5).
5. **Link death without the lobby:** two independent timers, both in the game: (a) **silent-peer counters** in
   `sys` (10 s, then a 20 s grace window with a dialog, then the game itself kicks the peer, `9e260`/`432000`);
   (b) Rudp-level abort (event 8) -> `OnPeerDisconnected`, which in our build comes from the carrier's 10 s idle /
   retry timeout. The game also has its own **kick packet** (DcNet type 5). The lobby is not required for any of them.

## 2. Function table

| addr | proposed name | role | conf |
|---|---|---|---|
| 0xb5ee0 | `Matching::OnRoomEvent` | 0x1103 kicked -> flag value 4 in Matching+0x8c; 0x1104 destroyed -> 2; 0x1105 owner changed (stores owner id at +0x1e0 and copies the owner's member record to +0x1aa); 0x1106 room-data update; 0x8101 joined; **0x8102 left** (looks the slot up from the member id at event+0x38 = `(id>>4)-1`, zeroes the 0x70-byte record, `RudpMgr_CloseSlot`); the `cause` is never read | asm |
| 0xb6350 | `Matching::OnSignaling` | 0x5102 Established -> `RudpMgr_Connect`; **0x5101 Dead -> identical to member left** (record zero + CloseSlot); second delivery is a no-op because the record is already zero | asm |
| 0xb5540 | `Matching::OnContextEvent` | stores event id/type/error (+0x70/+0x72/+0x80), sets +0x84; **event 0x6f01 (StartOver) -> Matching+0x8c |= 0x10** | asm |
| 0xb64e0 | `Matching::Update(mode)` | mode jump table 0x0..0x15 (0 -> `b6680`, 0xf..0x14 -> back to mode 0, **0x15 -> `b7c60`**) | asm |
| 0xb6680 | `Matching::ModeIdle` | if Signin+0x230 has flags 2/4/8 or Matching+0x8c has any of 1,2,4,8,0x10 -> `SetMode(0x15)`; also raises 8 when byte +0x598 goes 1 -> 0 (link down, source not traced) | asm |
| 0xb7c60 | `Matching::ModeErrorTeardown` (mode 0x15) | 6 steps: 0 `b7fb0` leave (closes all Rudp slots, LeaveRoom); 1-2 wait; **3 pick the dialog kind** ([+0x554]: 2/3 from Signin flags, 3 flag 1, 4 flag 8, **5 StartOver 0x10**, 7 kicked 4, 6 destroyed 2); open it with `69630`; 4 wait `69920`, clear that flag, **step back to 3** until no flag is left; 5 `b8280` (ContextStop, DestroyContext) -> mode 0 | asm |
| 0xbd400 | `RudpMgr_CloseSlot` | sceRudpTerminate + PollControl remove + **calls `DcNet::OnPeerDisconnected` directly** | asm |
| 0x9ad10 | `DcNet::OnPeerDisconnected(slot)` | sets peer flag bit 4 (c15b30), zeroes the peer's byte counters; if the room has <= 1 member also sets DcNet+0x210 |= bit 3. After this `9b470(slot)` (peer usable) and iface 0x100 are false | asm |
| 0x9b470 | `DcNet::PeerUsable(slot)` | online && (slot is me || (no leave pending && peer flags bit 4/5 clear)) && `bc400(slot)` (Rudp slot connected) | asm |
| 0x9acf0 | iface 0x100 `DcNet::IsPeerConnected(i)` | byte DcNet+0x180+i (member present) && `9b470(i)` | asm |
| 0x9a020 | `DcNet::IsLobbyOwner` | `bc2a0` (owner slot, Matching+0x1e0) == `bc2d0` (my slot, Matching+0x170) | asm |
| 0x9a8c0 | `DcNet::RoomOpenCloseStep` | runs only for the lobby owner; host bit (DcNet+0x210 bit 4) clear and room not closed -> `bad20` (close room); host bit set -> free-slot driven close/reopen/create. See 3.2 | asm |
| 0x9b8f0 | `DcNet::KickPeer(slot, reason)` | my own slot -> leave (+0xedc=1, Matching cmd 7); otherwise records slot+reason and flags every peer (bit 3) so a type-5 control packet goes out | asm |
| 0x9baf0 | `DcNet::OnKickPacket` (type 5) | payload byte +0x10 == my slot -> leave (+0xedc=1, cmd 7); else `bc370(slot)` (drop that member locally) | asm |
| 0xa0290 | `Sys::PollPeerState` (per frame, via vtable) | latches iface 0x100(i) for i=0..3; a peer that was connected and now is not -> "lost" byte; calls `a06c0(sys, mySlot, lost[4])`; then re-derives guest bit / host bit; broadcasts cmd 0x3f1 if my own slot index changed | asm (pseudo-C cross-read) |
| 0xa06c0 | `Sys::ApplyConnectedSlots` | **leader recompute** (a0985..a0a29) when any peer was lost; per lost peer (once per frame, mask at sys+0x1690c): `29990` for its table entry, then clear entry (peer 0xff, id 0, flag 0), zero its counters (`+0x16a78+4*peer`, `+0x16a88+16*peer`); finally, if I am the leader and something was lost, broadcast cmd 0x3ef (player table) and call iface 0x1c8 | asm |
| 0x29990 | `GameServer::OnPlayerLost(playerIdx)` | only when `9ffa0` (I am leader: byte sys+0x168f0 == 0x168f1); lost player is me -> take over objects of all others, else take over the lost player's; then `289e0(1)` (connected-info broadcast, cmd 0x5e3) | asm |
| 0x29a70 | `GameServer::TakeOverObjects(ownerPeer)` | walks the object manager (0x79 direct slots + 4 x 600 pooled lists); for each object whose owner (`vtable+0x108`) is `ownerPeer` and is not me: sends **cmd 0x603** {object id, new owner = my slot} to all | asm (pseudo-C for loop shape) |
| 0x2b9d0 case 0x603 | `GameServer::Exec CHANGE_HOST_CTRLID` | `obj = ObjMgr.Find(id)`; `obj->vtable+0x100(newOwner)` (SetOwner) | asm/pseudo-C |
| 0x9e620 | `Sys::NetFrameUpdate` | per frame: for each peer k with a table entry, connected and not me: `counter[k]++` (sys+0x16a78+4k) else 0; **every 30 ticks sends cmd 0x3f7 (alive) and 0x3f8 (my counter vector)** | asm |
| 0xa1710 case 0x3f7 / 0x3f8 | `NetCtrl` alive handlers | 0x3f7: `counter[src] = 0`; 0x3f8: stores the sender's 4 counters at sys+0x16a88+16*src | asm |
| 0x9e260 | `Sys::AnyHumanPeerLost(&playerIdx)` | max over my counters and every peer's reported counters; **>= 0x258 (600 ticks) -> true** and the player table index of the culprit | asm |
| 0x428ef0 | `Act::Mode2_Play` | `9e260` true -> `SetMode(8)`; SETUP_SCENE bit -> `SetMode(4)`; all humans in state 0xd0 -> guest `9d9e0`, host fade | asm |
| 0x432000 | `Act::Mode8_PeerLost` | first frame opens window 4 (`69e30`); each frame re-tests `9e260`: still lost and mode timer > **20.0 s** (60/divisor * float 20.0 at 0x753c34) -> `a2ce0` kick; then `SetMode(2)`; not lost any more -> `SetMode(2)` | asm |
| 0xa2ce0 | `Sys::KickSlot(playerIdx)` | iface 0x118 -> `9b8f0(peer)` (kick packet), then `a06c0` with that peer marked lost | asm |
| 0x438510 | `Act::MaybeSpawnStockNpc` | in `Mode2_Play` each frame; host/offline only, rounds 0..8 or 0x11, option bit clear, stage checks, random countdown (Act+0x1288); fills a vacant slot (+0x2288 == -1, not a couch player) with a **stock hero** (30 candidates, hero records 0x10..0x2d of the save, flag 0x20 set) via `31140` | asm (gating) / pseudo-C (rest) |
| 0x436fb0 | `Act::OnCreatePlayer` (cmd 0x7d4) | cmd+0x22e4 != 0 -> destroy the slot's current object (`26f90`, `2f5620`) and clear the slot (`26fd0`) before creating the new player; flag 0 -> ignore if the object id already exists | asm |
| 0x438d00 | `Act::BuildRoomInfo` | free-slot count (attr 0x4c): a slot counts free when `+0x2288 == -1` **or its NPC flag (hi dword bit 0) is set**, unless it is a couch player slot | asm |
| 0x9da90 | `Sys::SetNetError(code)` | code <= 0x17, keeps the lowest pending code, then `Act::OnNetError` (`43f5b0`) | asm |
| 0x43f5b0 | `Act::OnNetError` | mask 0x79c000 (codes 14,15,16,19..22) -> mode 9; 0x12 -> mode 7; 0x11 -> `9d9e0` (or special in mode 2/6) | asm |
| 0x9d8a0 | `Sys::OnStreamError` | **callback registered with DcNet (iface 0x330 -> `9ce70`) for the 18 NetCtrl streams: stream overflow/underrun**; raises error 0xe/0xf and also does the iface-0x110 leave + `a06c0`. Not a peer-disconnect handler (corrects town_session 3.3) | asm |
| 0xc3010 | `Signin::OnToolkitMessage` | message id + 1 >= 0x5dd raises net error 0x10 once (-> mode 9 ErrorRecover); source of id not traced | asm (partly) |
| 0x9d9e0 | `Net::DissolveSession` | as town_session 2 | asm |

## 3. Detailed answers

### 3.1 Guest leaves, host side (question 1a)

Timeline on the host (all asm unless noted):

1. Lobby `member_left` (any cause) or `signal_dead`: `b5ee0` / `b6350` zero `matching+0x220+slot*0x70` and call
   `RudpMgr_CloseSlot(slot)` (`bd400`) which calls `DcNet::OnPeerDisconnected(slot)` itself. Cause 0/1/2 make no
   difference. Dead + member_left both arriving is harmless.
2. `OnPeerDisconnected` marks the peer (flag bit 4, zero counters). From now `9b470(slot)` and iface 0x100 are false.
   `DcNet::Update` (`99e60` -> `9a390`) later resets the peer record when the leave flags demand it.
3. `Sys::PollPeerState` (`a0290`, once per frame) compares iface 0x100(i) with last frame: connected -> not
   connected = lost. It calls `a06c0(sys, mySlot, lostMask)`.
4. `a06c0`: first, if anything was lost, the **leader** byte (sys+0x168f1) is recomputed (3.4). Then for each lost
   peer: find the player-table entry whose peer id matches (table at sys+0x16918, stride 0x1c, 4 entries; value
   0xff = unassigned), call `GameServer::OnPlayerLost(playerIdx)` (`29990`), clear the entry, zero counters.
5. `29990` (leader only): `29a70(ownerPeer)` sends **cmd 0x603 for every object owned by the leaver**, new owner =
   my slot. Receivers run `obj->SetOwner(newOwner)`. The leaver's player object is one of them.
6. If I am the leader and a peer was lost, cmd 0x3ef (player table + slot ownership) is broadcast so remaining
   guests apply the same table (asm, `a0c42..a0d08`).

What does **not** happen: no `Act::SetMode`, no `9d9e0`, no LeaveRoom, no dialog, no scene reload. The host keeps
playing. The leaver's slot object (PlayerMgr slot, stride 0x23b0 at `PlayerMgr+0xa8`, "NPC flag" in the hi dword of
`+0x2288`) is **not** cleared by this path (the only writers of `+0x2288 = -1` are the scene reset `27d20`,
`276f0` and the spawn code), so the character remains in the dungeon.

Who plays that character afterwards is the open point. Evidence for "own character, AI-driven by the leader":
objects (including the player object) are re-owned, not deleted; the table entry is cleared (so `a3240` /
iface lookups return "no peer"); `438510` does not fire for a non-vacant slot. Evidence not read: the Player
class' input source switch (what makes an owner-less player object run an AI). Treat "AI" as **inferred**.
`438510` is the separate generic NPC source: stock heroes 0x10..0x2d of the host's save, spawned after a random delay
into slots that are **vacant**, in rounds 0..8 / 0x11 only, host or offline only. That is what produced the NPC in
`Instance Run Online.log` when nobody joined; it applies after a drop only if the slot really became vacant
(e.g. after the quest restarts / SetupScene resets the slots).

### 3.2 Host leaves, guest side (question 1b)

- No `room_destroyed` is sent while members remain; the game gets `0x1105` (new owner) then `0x8102` (old owner)
  and `0x5101`. `0x1105` handler (`b5fc9`): `matching+0x1e0 = new owner id`, owner record copied to `+0x1aa`.
  **No dialog, no teardown.** Only if the *last* member leaves, or the socket drops, do 0x1104 / StartOver apply.
- Game leader: `a06c0` leader recompute (a0985..a0a29): candidates are the surviving table entries (me always
  alive, others only if not lost); the new leader is the lowest surviving **player-table index** that is lower than my
  own, otherwise me (asm; the pairing of conditions was read, not re-derived symbolically - **confidence medium**).
  The leader also changes through `DC_GAMESERVERCMD_UPDATE_LEADER_PLAYER` (`347c0`, not traced). Because table order
  is normally join order and the lobby picks the lowest member id, both usually agree (unverified).
- The new leader runs `29990`/`29a70` for the old host's objects, so the old host's character and **all host-owned
  objects (enemies, drops, stage objects) change owner** and the quest goes on. The DcNet host bit (`DcNet+0x210`
  bit 4, iface 0xf0/0x158/0x160) is **not** transferred: it is set only by `Act::PublishRoomInfo` (`43bc60`). The
  new lobby owner with the bit clear is closed by `9a8c0` (`bad20`) -> expect a `set_room_internal` with the CLOSED
  flag from the migrated owner. Our lobby must accept that from the new owner (it does, owner-only check follows
  `owner_changed`). Whether the room later reopens depends on `43bc60` running again (asm says yes on the next
  publish with host bit on; timing unverified).
- The `net.md` open question "does a migrated session keep playing" is therefore **yes by design**; the two-instance
  log in `online_room_attrs.md` 9.2 only showed the ownership message.

### 3.3 Joining a quest in progress (question 2)

- **Can a player join a mid-quest party?** Yes. Room info says "open" (`info+0x50 == 2`, packed attr 0x53 bits 1:0)
  in Act play mode when `scene+0x5b != 5`; closed (0) during round-end (mode 5) or while a player is in the
  blocking state (online_room_attrs 4). Runtime-proven: B joined A mid-Catacomb (9.2).
- **Placement / stage.** The lobby gives nothing but the room. After Rudp connects, the joiner's `9f550` sends 0x3e9
  with its scene tag; the host's `28330` (per joining peer) sends SETUP_SCENE 0x7dc (round name, next stage index,
  stage data) + 0x7df / 0x7e0; the joiner's Act enters mode 3 (`4296a0`): FADEOUT .. REQUEST_SCENE, SETUP_ROUND,
  SETUP_STAGE, SHARE_ROUND_STAGE, OBJ_SHARE_WAIT, START (bones 0x7e4) .. END (town_session 5.3, 6.2). The host's
  *current* round/stage is therefore carried by **P2P commands**, not by room attrs. Attrs only decide discovery:
  attr 0x4d = round index (`Act+0x108`), info `+0x5c` = sub-id (`Act+0xf0`).
- **Slot of the joiner / NPC replacement.** `BuildRoomInfo` (`4390ea..4391a7`, asm) counts a slot as free when
  `+0x2288 == -1` **or** the NPC flag (hi dword bit 0) is set, except couch-player slots. So a room with 3 NPCs and one
  human advertises `0x4c = 3`, and the joiner is accepted. The host announces the new player with CREATE_PLAYER
  (0x7d4, `436fb0`); with cmd+0x22e4 set (asm `4370b5`) the slot's current object is destroyed and the slot cleared
  before the new character is built. So **the joiner replaces an NPC in its slot**. (What decides the joiner's slot
  number and sets 0x22e4 was not traced - unverified; the join-gate on the joiner's side is `b9a8f`: local couch
  count > room's 0x4c = leave.)
- NPCs are never removed by a count check on join; the slot swap is the mechanism.

### 3.4 Dropper's own side (question 3)

The sequence for room destroyed / StartOver / kicked (asm, `b5ee0`, `b5540`, `b6680`, `b7c60`):

1. Event sets a flag in `Matching+0x8c` (kicked 4, destroyed 2, StartOver 0x10; `b6630` sets 8 when link byte +0x598
   falls).
2. The mode update (`b6680`) sees the flag and goes to mode 0x15.
3. Step 0 `b7fb0`: closes all four Rudp slots (-> `OnPeerDisconnected` for each), `LeaveRoom`.
4. Step 3 picks dialog kinds in this priority: Signin flags -> 2 / 3 / 4, Matching flag 1 -> 3, flag 8 -> 4,
   **StartOver -> 5, kicked -> 7, destroyed -> 6**. After each dialog the matching flag is cleared and the machine
   returns to step 3, so several causes give **several dialogs one after the other**. With our HLE sending StartOver
   and then room destroyed this matches the observed pair of messages ("unstable" then "Disconnected"; mapping of
   text to kind unverified - text is external).
5. Step 5 `b8280`: ContextStop + DestroyContext, back to mode 0. Matching is offline, no room.

**Quest continues offline?** Yes as far as the asm shows: nothing in this chain touches `Act` mode. Every remote peer
becomes "lost" through step 3's slot closing, so `a0290` -> `a06c0` hands all remote players' objects to the local
player (leader recompute picks me). So: **quest goes on, alone, with the other party members' characters as
local objects (AI behaviour inferred)**. There is no jump back to town. Mode 8 (`432000`) is not involved
(`9e260` needs a *connected* silent peer). The stage-end path later calls the usual `9d9e0` leave (harmless
offline) and stage load re-publishes room info.

**Going online again.** `Act::PublishRoomInfo` (`43bc60`, on stage loads) re-asserts the host bit (iface 0x158);
`9a8c0` with host bit set, signed in (`b5520`) and not in a room queues Matching cmd 3 (create room), which needs a
fresh context (ContextStart) - this is the "ContextStart again at next stage load" in the logs. The exact trigger
that restarts the context after `b8280` (cmd 2 / sign-in machine) was not traced (unverified).

### 3.5 Link death without the lobby (question 4)

| layer | mechanism | where | timing |
|---|---|---|---|
| game alive counters | per peer counter incremented every logic tick while the peer is connected, reset by cmd 0x3f7 (sent every 30 ticks by every machine); each machine also sends its own counter vector (0x3f8) so a third party's view counts | `9e620`, `a1710` cases 0x3f7/0x3f8, `9e260` | **>= 600 ticks (~10 s at 60 Hz) -> Act mode 8**; window 4 shown; **> 20 s in mode 8 -> `a2ce0` kick** (kick packet + `a06c0`); counter reset (traffic resumed) -> back to mode 2 |
| DcNet ping | alive request (type 4) every 60 ticks, reply type 1; the pending-request byte (peer+0x4f8) is incremented and reset on receive but **never read** by any DcNet code (grep) | `9a0b0`, `9be24` | no timeout |
| Rudp | event 8 (abort) -> `bdae0` terminates the context and calls `OnPeerDisconnected`; the real library raises it on its own timeouts, ours on `idle_timeout_ms` 10 s / retry limit (`udp_carrier.cpp:473,481`) | `bdae0`, `bd400` | 10 s (our carrier) |
| NetCtrl stream | overflow/underrun -> `9d8a0` -> net error 0xe/0xf -> Act mode 9 | `a4240` family | immediate |
| game kick packet | DcNet type 5 {slot}: target leaves, others drop the member | `9b8f0`, `9baf0` | on demand |
| connect-check tasks | codes 1..13 (town_session 3.3), only during join | `9f550`/`9f1e0` | join only |

So the game does not depend on the signaling Dead event: a peer whose datagrams stop gets a frozen-game dialog at
10 s and is kicked at ~30 s even if the lobby still lists it. The lobby events just make removal immediate.

## 4. Data structures (offsets as used)

- `sys` (`FUN_0007cf50(0)->+0x78`): `+0x16908` flag word (bit 0 = I am a guest, bit 11 = leader changed);
  `+0x1690c` per-frame "lost already handled" peer mask; `+0x16910` DcNetIf; `+0x168f0` my player slot,
  `+0x168f1` leader (game host) player slot; `+0x16904` id generator; `+0x16918 + 0x1c*i` player table
  (`+0` peer slot or 0xff, `+4` id, `+8` flag byte, `+0xc..0x1b` copy); `+0x16a38` net error; `+0x16a3c` previous
  slot; `+0x16a44..4b` previous/current connected bytes; `+0x16a4c` tick counter; `+0x16a78 + 4k` silence counter of
  peer k; `+0x16a88 + 16k` the 4 counters peer k reported.
- DcNet (platform `+0xb0`): `+0x180 + i` member present; `+0x210` flags (bit 2 host-related, bit 3, bit 4 host
  bit); `+0x214` my slot; `+0x4fc + 0x2d8*i` peer flags (bit 4 gone, bit 5 closing); `+0xedc` leave pending;
  `+0xd90` callback (slot-changed, `9dac0`).
- DcNetMatching: `+0x88` state bits (bit 4 = online), `+0x8c` pending-event bits (1 ?, 2 destroyed, 4 kicked, 8 link
  down, 0x10 StartOver), `+0x170` my member id, `+0x1e0` owner member id, `+0x220 + 0x70*slot` member records,
  `+0x554` dialog kind, `+0x5c` step.
- Bit table `0xc15b20`: entry n = `1 << n` (4-byte entries; `+0xc`=8, `+0x10`=0x10, `+0x14`=0x20).
- PlayerMgr slot (stride 0x23b0, base `+0xa8`): `+0x2284` controller/peer id, `+0x2288` low dword -1 = vacant,
  `+0x228c` high dword bit 0 = NPC.

## 5. Dependencies

Matching2 events (0x1103..0x1105, 0x8101, 0x8102, context 0x6f01, signaling 0x5101/0x5102), sceRudp (terminate /
poll event 8), Signin flags (+0x230), the window manager (error dialogs `69630` / `69920`, window 4 `69e30`).

## 6. HLE / lobby implications (no code changed)

- Clean drop of a guest: `signal_dead` then `member_left` as now is correct. Nothing else is needed on the host.
- Host loss with guests remaining: `owner_changed` -> `member_left` + `signal_dead` as now; the quest continues. Make
  sure the lobby accepts the new owner's `set_room_internal` (CLOSED flag) and consider that the migrated room is
  closed until the new owner's `43bc60` runs.
- Last member / lobby socket loss: StartOver then room destroyed (two dialogs, as seen), then the game goes offline
  by itself (`b8280`); there is no need to emulate more.
- A peer that stops talking but stays in the lobby is removed by the game itself after ~30 s; no lobby action needed.

## 7. Open questions / needs a two-instance runtime test

1. **What drives the leaver's character after a drop?** Expect: character stays, host-owned, moves like an ally AI.
   Test: A host, B guest, B alt-F4 (or kill the process) mid-fight; watch B's hero on A and check
   `DCP_NET_TRACE` for cmd 0x603 frames sent by A (one per object owned by B) and a cmd 0x3ef afterwards.
2. After B leaves and the quest continues, does a stock NPC (`438510`) ever appear in B's slot, and does a new joiner
   C take that slot (CREATE_PLAYER with 0x22e4 != 0)? What sets 0x22e4 and picks the slot index is untraced.
3. Host (A) killed with B and C connected: confirm the new leader (compare `sys+0x168f1` on B and C), that both keep
   playing, that the migrated room is closed (look for a `set_room_internal` with the CLOSED bit from the new owner)
   and whether it reopens.
4. Dropper dialogs: which text belongs to kinds 5 / 6 / 7, and whether a third dialog appears. Expect StartOver (5)
   then destroyed (6).
5. After mode 0x15 completes, confirm no Act mode change (Act+0x5b stays 2) and that the quest can be finished and
   the party room re-created at the next stage load. What restarts the context after `b8280` (cmd 2 vs sign-in
   state machine) is untraced.
6. `9ad10`'s "<= 1 member -> DcNet+0x210 |= bit 3" has no traced reader; may be the "alone" signal to the town/host
   logic.
7. Leader-selection details in `a06c0` (a0985..a0a29) should be confirmed with a 3-player run (host dies; does the
   lowest player index or the lowest lobby member id win when they differ?).
8. Tick rate behind the 600-tick / 20 s windows (`FUN_00018240` divisor) assumed 60 Hz.
9. `c3010` error 0x10 (message id >= 0x5dc from the Toolkit2 layer) and byte `Matching+0x598` (link down, kind 4)
   producers were not traced; they may be the PSN-side drop signals.
