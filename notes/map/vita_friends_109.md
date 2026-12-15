# Vita 1.09: "Join Friends Room" and presence publishing (WebApi friendList / presence/gameData)
Target `update109.elf` (Thumb-2, fixed addresses). Tags: (asm) read in capstone, (inferred), (runtime) = device
probe of Mobile 0.1.8, (unverified). Pro counterpart: `friends.md`. Base: `vita_join_109.md`,
`vita_net_109.md`.

## 1. Summary
Rating: **careful** (routine HLE once the layouts below are used; the only risky part is the Json object ABI if the
guest parser is kept).

- The Vita game has the same design as Pro: friends exist only as a presence result. WebApi replaces Toolkit2.
  Two GETs per list open (runtime: same millisecond, incontext first), one PUT/DELETE per publish.
- **GET 1 (`presenceType=incontext&filter=incontext`, job flags 4) supplies the rows.** Each online friend becomes a
  0x198-byte row (NpId + the 0x78 B room blob from `presence.incontextInfoList[].gameData`, base64) and goes through the
  accept predicate 0x813a3d00 immediately. **GET 2 (`fields=...&presenceType=primary`, job flags 2) only adds extra
  rows**: online friends whose primary platform string is "PS3" and who are not already in the list, with no blob,
  flagged for an NpBasic InGameDataMessage probe (a PS3 friend answers with its room). A PS4/Vita friend never comes
  from GET 2. Names are not read from JSON `onlineId`; the row name is the first 16 bytes of the NpId parsed from the
  JSON `npId` string by `sceNpWebApiUtilityParseNpId`.
- **Presence write**: body `{"gameData":"<base64>"}` (standard alphabet, padded), PUT (method 2) to
  `/v1/users/<id>/presence/gameData?notificationWithData=true`; the base64 is the 0x78-byte wire RoomInfo (the same blob as
  bin attr 0x55/0x57). The room id is stamped into the blob by SetRoomInfo (0x8138f23e) at struct +0x70. Method 3 (no
  body) = clear.
- **Cross-build blob compatibility is fine**: same wire writer order, same version 0x22; each build's accept predicate
  tests only flag 0x400 of the flag word, the other bit set by SetRoomInfo (0x4000 Vita, 0x8000 Pro) is never tested. One
  real mismatch exists in the eligibility check (section 5, reasons 7/8, only when the "matchmaking option" is on).
- Recommended: **Option B (hook the guest parser, vtable slot 3 of handler type 1 at 0x8177166c)**, plus parse the PUT body
  in `SendRequest2`. Needs 0 Json imports beyond today's stubs. Section 8.

## 2. Function table (1.09)
| addr | name | role | conf |
|---|---|---|---|
| 0x813ae342 | `NpWeb::Exec(mgr, job)` | per job: NpId, handler = cache `mgr+0x554`[job+0x30] (factory 0x813b34f2), vt+0x08 build request, CreateRequest+SendRequest2 (0x813ae268), ReadData loop (buffer mgr+0x504, 4 MB), Json parse (0x813ad480 -> 0x813b0220 -> Parser::parse, result ignored), vt+0x0c handler parse(handler, job, root), DeleteRequest, recursion while handler+0x6b0 (more pages) | asm |
| 0x813ae268 | `NpWeb::Send` | `CreateRequest(group=handler+0x684, path=handler+4, method=handler+0x6ac, content=handler+0x6b4 or NULL, &id=mgr+0x518)`, then `SendRequest2(id, data=handler+0x6a4, size=handler+0x6b4, &info)`; <0 -> error | asm |
| 0x813b34f2 | handler factory | job type 1 = friend list (ctor 0x813b35bc, vtable 0x81771660), 2 = block list (0x813b4170, vtable 0x8177168c), 3 = presence (0x813b47ec, vtable 0x817716cc); types 4..12 unimplemented | asm |
| 0x813b37ce | type 1 vt+0x08 | builds the friendList path from job flags (section 3) | asm |
| 0x813b3b12 | type 1 vt+0x0c `ParseFriendList` | top-level JSON parser (section 3) | asm |
| 0x813b3932 | `ParseFriendEntry(handler, elem, rec)` | one friend -> 0x140 B record | asm |
| 0x813b4da0 | `ParsePresenceObject` | dispatches the keys of `presence` | asm |
| 0x813b4cbc / 0x813b4b24 / 0x813b48bc | primaryInfo / platformInfoList / incontextInfoList parsers | fill the presence part of the record; only 0x813b48bc decodes gameData | asm |
| 0x813b4380 / 0x813b4406 | type 2 build / parse (block list) | `blockList?&limit=%d&offset=%d`; independent of friends | asm |
| 0x813b5296 | type 3 vt+0x08 | kind 0 -> 0x813b50f4 (write presence), kind 1 -> 0x813b4ffc (GET `presence?type=%s`, unused by the game) | asm |
| 0x813b50f4 | `BuildPresenceWrite` | appends `presence/gameData?...` etc., snprintf body, `handler+0x6a8` = body length, content type "application/json; charset=utf-8" via 0x813b345a | asm |
| 0x813f200a / 0x813f1e6c / 0x813f1e1c | base64 encode / encoded size ((n+2)/3*4+1) / decode | alphabet table 0x815efed8 = standard `A-Za-z0-9+/` with `=` | asm |
| 0x813b12f8 | Toolkit service 3 OnRequest | code 0xe = friend list job (type 1, mode 4 if flags 8), 0xf = block list (type 2); clears the result vector first; result vector = queue+0x40 | asm |
| 0x813b2b2e | Toolkit service 6 OnRequest | code 0x26 = SetPresence job (type 3, method 2 if gameData length or status length != 0 else 3), 0x27 = GetPresence | asm |
| 0x813a9a18 / 0x813a9aae / 0x813a9ae2 | game->Toolkit submit | friend list (3-word payload {flags, limit, offset}), flags-2 variant, block list | asm |
| 0x813a9bb8 | `SetPresence(data, wait)` | validates (status <= 0x40, data <= 0x80, kind bits `[+0xa0] & 3`), copies the 0xa8-B struct, posts code 0x26 | asm |
| 0x813a5624 | netobj mode dispatcher | modes 0 idle 0x813a5360, 1 online start 0x813a51f8, 2 sign-out 0x813a4f64, 3 **SetPresence 0x813a4eb6 -> 0x813a4ccc**, 4 **presence fetch 0x813a4a96**, 5 block list 0x813a3c80, 6.. | asm |
| 0x813a4ccc | `Mode3_PublishPresence` | gates, CRC compare, builds the data struct, `SetPresence` | asm |
| 0x813a60aa | `MarkPresenceDirty` | netobj+0x11ec = 1 (needs service state 2, inet state 3, online ready), arms timer netobj+0x11f0 | asm |
| 0x8139d6b2 | `PublishPresenceStep` | calls 0x813a60aa; callers: create 0x813a056a (0x813a0716), WaitPeers 0x8139f200 (0x8139f2da), mode 11 0x8139f888 | asm |
| 0x8138f23e | `DcNet::SetRoomInfo(info)` | stamps flag 0x4000, world, +0x66, room id; serializes to DcNet+0x1a98; length 0x78 in the 0x144 object at DcNet+0x19d8 | asm |
| 0x81076dd8 | fetch dispatcher | by per-slot byte: 0 -> 0x81076bf0, 1 -> 0x81076a18 | asm |
| 0x81076bf0 | `FetchIncontext` (GET 1 consumer) | builds the rows from queue 0x1408 result (netobj+0x1448) | asm |
| 0x81076a18 | `FetchPrimary` (GET 2 consumer) | queue 0x1470 result (netobj+0x14b0), adds PS3 rows | asm |
| 0x81076e38 | block-list fetch | queue 0x14d8, result netobj+0x1518 | asm |
| 0x813a3d00 | `Accept(netobj, row)` = Pro c1af0 | section 5 | asm |
| 0x813a3e66 | `ProbeAndFilter` = Pro c0520 | waits ~1 s, probes flagged rows via `sceNpBasicSendInGameDataMessage`, copies the row list and keeps only rows accepted by 0x813a3d00 again | asm |
| 0x81314232 | `RowReason(window, i)` = Pro 4d32f0 | section 5 | asm |
| 0x8139fd88 | DcNetMatching mode 6 (join friend room) | steps below | asm |
| 0x8139e118 | `BuildFriendJoinTarget` = Pro b9630 | row (netobj+0x58 vector, stride 0x198) -> 0x50-B target in this+0x6cc | asm |
| 0x8139e600 | JoinRoom step | `sceNpMatching2JoinRoom` with u64 room id | asm |
| 0x8138bee8 / 0x8138bf88 / 0x8138c15a | RoomInfo write / read / ctor | wire layout section 6 | asm |

## 3. Friend read: from the menu to the rows (Q2)
Chain (asm): menu item -> list window mode 2 (row eligibility 0x81314232, row fetch via iface vt) -> netobj request
"presence" -> **mode 4 (0x813a4a96)**. Step 0 runs the fetch dispatcher 0x81076dd8 (GET 1 consumer 0x81076bf0, then
GET 2 consumer 0x81076a18); step 1 runs the probe/filter 0x813a3e66; the window then reads the rows (netobj+0x58 vector,
stride 0x198). Both consumers do: submit job to a Toolkit queue (blocking), then read the result vector. A negative
queue result -> `netobj` latch -1 -> mode returns error 2 (the Join Friends list fails). So **both GETs must succeed**
(runtime: they do today, with empty bodies).

Request path (asm, 0x813b37ce): job payload `S = {u32 flags, s32 limit, s32 offset}` (pointer at job+0x38). The game
sends flags 4 (GET 1) and flags 2 (GET 2), limit 0, offset 0 -> `limit=100&offset=0`. Flags 1 / 0x10 / 8 exist only in
unused library wrappers (8 = "answer from cache", job mode 4). Paths: flags 4 -> `friendList?friendStatus=friend&presenceType=incontext&filter=incontext&limit=%d&offset=%d`
(0x815ca84c); flags 2 -> `friendList?friendStatus=friend&fields=onlineId,region,npId,avatarUrl&presenceType=primary&limit=%d&offset=%d` (0x815ca688). Prefix `/v1/users/%s/` (0x813b31b0), api group "userProfile", method 0.

Response shape the parser 0x813b3b12 wants (asm). All keys are exact, order-insensitive except where noted:
```
{ "friendList": [ <friend>, ... ], "start": N, "size": N, "totalResults": N }
<friend> = { "npId": "<string for ParseNpId>", "avatarUrl": "..", "region": "us",
             "presence": { "onlineStatus": "online",
                           "primaryInfo": {platform,gameStatus,gameTitleInfo{npTitleId,titleName},onlineStatus},   (optional)
                           "platformInfoList": [ {same fields} ],                                                  (optional)
                           "incontextInfoList": [ { "platform":"PS4","gameStatus":"","gameData":"<base64>",
                                  "gameTitleInfo":{"npTitleId":"..","titleName":".."},"onlineStatus":"online" } ] } }
```
- Root must be a JSON object (type 7); `friendList` must be an array (type 6); anything else leaves the list empty and
  returns 0. `totalResults > start + size` makes the executor request the next page (offset = start+size) - avoid by
  sending `size` = count and `totalResults` = count (or omit all three: 0 > 0 is false).
- Per friend (0x813b3932): `avatarUrl` (string copied; missing key gives an empty string, not an error), `region`
  (first two chars), **`npId` string through `sceNpWebApiUtilityParseNpId(str, SceNpId* out)`; a negative result drops the
  friend**, `presence` must have type 7 else the presence part stays zero (row then not "online"). `onlineId` is not read.
- `presence` object (0x813b4da0): iterates members in file order: `primaryInfo` (type 1), `platformInfoList` (type 2,
  stops at the first element whose platform is "PS4"), `incontextInfoList` (type 4, 0x813b48bc), `onlineStatus` ("online" ->
  rec presence flag 1, anything else 0). **The flag is overwritten by each later key**, so put `onlineStatus:"online"` where
  the last writer also says "online" (inside the incontext element too).
- incontextInfoList element (0x813b48bc): keeps the first element that has non-empty `gameData`; for it copies `platform`,
  `gameStatus`, base64-decodes `gameData` (decoder 0x813f1e1c, fail -> returns 0x81000002 and the whole list stops), copies
  `min(strlen(base64), 0x80)` bytes of the decoded buffer (so the buffer should be >= 0x80 bytes when the base64 is shorter:
  the extra bytes come from the guest heap, not zero-filled; only the first 0x78 are used), `gameTitleInfo.npTitleId` /
  `titleName`, `onlineStatus`. An element with empty gameData after one with data is skipped.
- Json accessors used on this path (all calls the parser makes): `Value::{ctor,dtor,operator=,clear,getType,getString,
  getInteger,getObject,getArray,operator[](const char*)}`, `Object::{begin,end}`, `Object::iterator::{ne,++,->,dtor}` (->
  returns a pair: key `String` at +0, value `Value` at +8), `Array::{begin,end}`, `Array::iterator::{ne,++,*,dtor}`,
  `String::{ctor,dtor,operator=,c_str,size,length}`, `Parser::parse`, `Initializer`/`MemAllocator` ctors; plus
  `sceNpWebApiUtilityParseNpId`. By-value sizes seen on the guest stack (asm, inferred from frame layout): String 4 B,
  iterators 4 B, Value 0x18 B.

Destination record (guest vector at `[job+0x3c]`: begin +4, end +8, element copy-in via `0x814fb5e4(vec, rec)`; stride 0x140):
| off | size | meaning |
|---|---|---|
| 0x00 | 0x24 | SceNpId from `ParseNpId` (online id in the first 16 B) |
| 0x24 | 0x1c | std::string avatarUrl (buffer +4 (SSO 16 B), size +0x14, capacity +0x18 = 0xf when short) |
| 0x40 | 2 | region chars |
| 0x48 | 0xf8 | presence block: +0 u32 online flag (1/0); +4 string npTitleId; +0x20 string titleName; +0x3c string gameStatus; **+0x58 u8[0x80] gameData**; +0xd8 string platform; +0xf4 u32 info type (1 primary, 2 platform list, 4 incontext) |
Strings are 0x1c B each (empty = size 0, capacity 0xf, buffer[0] 0).

Row built by the consumer (netobj+0x58 vector, stride 0x198, asm): +0x00 NpId (0x24), +0x24 the 0x144-B "game object"
(status 0xc0 B + data), **+0xe4 gameData[0x78]**, +0x164 = length via 0x813915a4 (always set to 0x78 in GET 1 rows),
**+0x168 state (2 = online, only set if rec presence flag == 1)**, +0x16c NpId copy (used by block-list compare), +0x190
platform code (GET 1: "PS3" 1, "PSVITA" 2, "PS4" 3, none -1/0; GET 2: 1), +0x194 byte = probe flag (1 for GET 2 rows).
Count of GET 2 rows added -> netobj+0xa0.

How the two results combine (asm 0x81076bf0 / 0x81076a18 / 0x813a3e66):
1. GET 1 consumer: for each element with presence flag 1: row = NpId + gameData(0x78 from presence+0x58) + state 2;
   rejects via 0x813a3d00; accepted rows are appended to P (netobj+0x54..).
2. GET 2 consumer: for each element with flag 1 and platform string "PS3": if its NpId is not already in P
   (`sceNpCmpNpId`), append a row with length 0, state 2, +0x190 = 1, +0x194 = 1.
3. Mode 4 step 1 (0x813a3e66): ~1 s of frames; for each row with +0x194 != 0 send an InGameDataMessage (0x10c B: carries
   our own room blob) to that friend and match replies by NpId (reply queue netobj+0x94, stride 0x170); replies fill state 2 +
   blob; then rebuild P keeping only rows that pass 0x813a3d00. So a row with no blob never survives.
Consequences: names come from the NpId (both GETs); GET 2 is irrelevant for PS4/Vita hosts; an empty GET 2 answer
(`{"friendList":[]}`) is correct for our purposes. (runtime) the list opens fired both GETs; nothing needed besides them.

## 4. Presence write (Q1)
Publish chain (asm): `Mode3_PublishPresence` 0x813a4ccc. Gates: online-mode flag `[core+0x7c] == 1`, service state
`netobj+0xa4 == 2`, inet state 3 (0x813b803e), `netobj+0x1340` online ready, a player/character condition (0x812c64fa).
Source: the 0x144 object at DcNet+0x19d8 (DcNet = `[0x81017cf4()+0x70]`), data = 0x80 B copy of DcNet+0x1a98, length
= object length (**0x78**, set by SetRoomInfo). CRC of the object (0x813cdab2) is compared with the last published one
(netobj+0x1338): equal -> nothing sent. Struct passed to `SetPresence` (0xa8 B): +4 status string (empty), +0x1c data[0x80],
+0x9c length = 0x78, +0xa0 kind = 1 (gameData only). Success: CRC stored, next refresh timer ~15 s of frames
(netobj+0x11f0); failure: retry timer ~90 s units of frames (value 60/fps*90).

Toolkit side (asm 0x813b2b2e): a message code 0x26; method **2 (PUT)** when length != 0 or status length != 0, else
**method 3 (DELETE)**. Request built by 0x813b50f4: path `/v1/users/<onlineId>/presence/gameData?notificationWithData=true`
(0x815caa84); body **`{"gameData":"<base64 of the first 0x78 B>"}`** (format 0x815caab0), base64 length 160 + NUL
(buffer snprintf'd with limit 0x200000); content type `application/json; charset=utf-8`. WebApi calls:
`CreateRequest("userProfile", path, 2, &{u32 contentLength @mgr, char* contentType}, &id)` where the content parameter is
`{contentLength = strlen(body), contentType}`; `SendRequest2(id64 in r0:r1, data=body ptr r2, size=body length r3,
&info on stack)`. Method 3: `CreateRequest(.., 3, NULL, ..)` and `SendRequest2(id, NULL, 0, ..)`, no body. Return >= 0 =
success, httpStatus is never inspected by Exec (only needed for the error body path).
Triggers (asm): `MarkPresenceDirty` (0x813a60aa) after room create (0x813a0716), after join once peers are connected
(0x8139f2da) and mode 11 (0x8139f908); mode 0 idle then runs mode 3 when dirty and timer == 0. Clear: sign-out mode 2
(0x813a4f64 -> 0x810768f0 -> `SetPresence` with length 0, kind 1 = DELETE). (runtime) PUT 3.6 s after create and again a
PUT 2.8 s after DestroyContext (a re-publish because the blob changed, not the clear). Method 3 was seen in the field log
by the requester but not in this capture.
**Room id already stamped?** (asm) SetRoomInfo reads DcNetMatching+0x2c0 (u16 -> info+0x66), +0x2c4 (u32 world ->
info+0x68), +0x2d0/+0x2d4 (u64 room id -> info+0x70); those are filled by the create/join response parser 0x8139c3d8 before
mode 3 completes. Act calls BuildRoomInfo + SetRoomInfo each frame (as Pro 42ddc0, inferred), so the blob published ~1 s after
create should carry the id; whether the very first PUT does is (unverified): probe by logging the decoded body, wire +0x5e
(world u32) and +0x64 (room id u64) at the first PUT.

Compare with PC blob: same stream order in both writers (Vita 0x8138bee8 / Pro 0x99110): name 8 B, 8 member entries (48 B),
14 x u16 at struct +0x40..+0x5b, u16 +0x5c, u16 flags +0x5e, 4 bytes +0x60..+0x63, u8 +0x64, s8 +0x65, u32 world +0x68,
u16 +0x66, u64 room +0x70: 108 wire bytes inside the 0x78 length. Wire offsets: sub-id 0x54, flags 0x56, world 0x5e, 0x62,
room id 0x64. The two flag words differ only in the build bit: Vita `|= 0x4000` (0x4620), Pro `|= 0x8000` (0x8620), which
matches the `00 20 46 04` / `00 20 86 01` bytes. No predicate tests it.

## 5. Accept predicate and row eligibility (Q3)
`Accept` 0x813a3d00 (= Pro c1af0, asm, all conditions): (1) game-object length != 0; (2) read RoomInfo from row+0xe4;
(3) `u16 @+0x5e & 0x400`; (4) `u32 @+0x68 != 0` (world); (5) host name (0x8137a6d0) non-empty; (6) not (round `@+0x42 == 9`
and `@+0x5c` in {2, 8, 10}); (7) filter `netobj+0x96c` is -1 or equals `@+0x42`; (8) `s16 @+0x58 == 0x22`. **No platform,
title id, presenceType or npTitleId check anywhere**, and the JSON `gameStatus` / `platform` / `npTitleId` are not
consulted. A PC room (flags 0x8620, version 0x22, non-zero world, name, round filter ok) passes.
Filter value: (unverified) set from the refresh command; probe `0x813a3dba` r5 for the real value; -1 expected for the
standard menu.

`RowReason` 0x81314232 (= Pro 4d32f0, asm): 5 if `[sys+0xb4a8] & [0x8183e684]` (busy flag); mode 2 row: state < 2 -> 1;
`info+0x54 != [[window+0x20]+0xac]+0x64` -> 2; free slots (flag bits 0x20/0x40/0x80/0x100 = occupied slots, or bits
1/2/4/8 for non-arena) versus local player count (0x813846ba on save+0xaf1e4) -> 3; flags `& 0x20e == 0x20e` -> 3; round 9
and sub-id outside {1, 9} -> 6; `info+0x50 == 0` -> 6; **`info+0x56 != 0x8138c05e()` -> 8; `info+0x5a != 0x8138c028()` -> 7;
`info+0x58 != 0x22` -> 9**. 0 = joinable. Cross-build catch: Vita getters return {0, 2} for +0x56 and {0, 2} for +0x5a;
Pro's (98f00 / 98f60) return {0, 3} and {0, 2}. Equal in the default state (option off, both 0); with the matchmaking
option on, a Pro host (+0x56 = 3) is reason 8 on a Vita joiner and a Vita host (2) is reason 8 on a Pro joiner.
Runtime check: read the host blob struct +0x56 on both sides (the dumped Vita 0x3ed blob has 0 / 0).

## 6. Join path (Q4)
DcNetMatching mode 6 = 0x8139fd88 (asm), steps: 0 online check (0x813a34d4); 1 StartFlow (0x8139d4d4); 2 ServerFlow
without world (0x8139d7e8); 3 `BuildFriendJoinTarget` 0x8139e118: row index = this+0x7f0, reads RoomInfo from
row+0xe4, builds a 0x50-B target in this+0x6cc: **+0x24 u16 = info+0x66, +0x28 u32 = info+0x68 (world), +0x38 u64 = info+0x70
(room id)**; 5 picks the entry, **ServerFlow again with the friend's world id pointer: it must be in our
GetWorldInfoList result (else error 0x80550d11)**; 6 block-list refresh 0x8139ef68 (netobj type 5, the BLOCK list GET);
7 `JoinRoom` 0x8139e600 with `u64 roomId = target+0x38`, optData byte 0, blockedUser from the block-list vector (max 100);
8 WaitPeersConnected 0x8139f200; 9 StopFlow; 10 finish 0x8139f3fe. So: join by room id from the blob, world check
applies (HLE world id must equal the blob's +0x68; both builds use 1 today, unverified for the lobby-created room), the
block-list GET must succeed (already does).

## 7. Open questions and probes
1. First PUT: is the room id (wire 0x64) non-zero? Probe: log base64-decoded body in `SendRequest2`.
2. Round filter `netobj+0x96c` for the Vita menu: probe 0x813a3dba (r5).
3. Exact `sceNpWebApiUtilityParseNpId` string format (only our own HLE needs to agree with itself).
4. Json ABI sizes (Value 0x18, String/iterators 4) are inferred from frames; only matters for option A.
5. Whether `Cpu::call` may be issued from the hook while the guest worker thread holds the Toolkit mutexes (the hook runs on that
   thread, so a nested call should be fine; verify with one list open).

## 8. HLE recommendation (Q5)
Do **not** let the friendList answer touch the block-list path: block list is job type 2 (own handler 0x813b4406, own queue
0x14d8, result netobj+0x1518, consumed by 0x81076e38 and `JoinRoom`/search filters); keep returning an empty
`blockList` (current behaviour). Type 1 handler instance is shared by GET 1 and GET 2 (only `+0x6dc/+0x6b0/+0x6e0`
paging state and a result cache nobody reads).

**Option B (pick): replace the guest friend parser, keep everything else.**
- Keep `CreateRequest` / `SendRequest2` / `ReadData` success for friendList/blockList (empty body, HTTP 200): the executor
  then calls `vt[3]` unconditionally.
- Patch the type-1 handler vtable word at **0x8177166c (value 0x813b3b13)** to a host stub (same relay mechanism as
  `own_camera`/`skip_offers`; a one-word data patch). Host function args: r0 handler, r1 job, r2 root (ignored). Read
  `flags = *(u32*)*(u32*)(job+0x38)`, `vec = *(u32*)(job+0x3c)`; if `vec` is 0 return 0. Flags 4: for every lobby friend that
  is online with a non-empty presence blob, build a 0x140 B record in guest memory (zero it; NpId via `make_np_id`;
  strings at +0x24, +4/+0x20/+0x3c of the presence block, +0xd8 initialised to empty SSO (size 0, cap 0xf); presence
  flag +0x48 = 1; gameData at +0xa0 (0x78 B blob, rest zero); platform string "PS4" (size 3, cap 0xf) at +0x120;
  +0x13c u32 = 4; "PS4" for PC friends, "PSVITA" for Mobile friends) and call the guest push-back
  `0x814fb5e4(vec, rec)` through `Cpu::call`; return 0. Flags 2: return 0 with an empty vector (or PS3 rows if ever wanted).
  No change to the 0x813b4406 block parser.
- Outgoing: in `WebApiCreateRequest` accept `/presence/gameData?` for methods 2 and 3 (today they return offline: that is
  why Mobile publishes nothing); in `WebApiSendRequest2` take data = `arg(2)`, size = `arg(3)` (the 64-bit request id occupies
  r0:r1), parse `{"gameData":"..."}`, base64-decode the 0x78 B and send it as the presence blob of the lobby (the same
  field the PC uses); method 3 -> clear. Return 0 with `info.httpStatus` 200 (info = stack arg).
- Needs: 0 new Json imports, 1 vtable patch, 2 WebApi handler extensions, lobby `friend_list` entries carrying the blob
  (already available for PC). Risks: record/string layout mistakes (verify one row in the UI), the hook's nested guest call.
  Name shown = `make_np_id(online id)` first 16 bytes.

**Option A (not recommended):** feed the real parser. Needs a real JSON parser and the `ReadData` chunk loop, plus about 33 of
the 44 SceLibJson imports with the by-value object ABI (String 4 B, iterators 4 B, Value 0x18 B, a persistent key/value pair
arena for `iterator::operator->`, `Value::operator[]` returning a null value for missing keys), plus `sceNpWebApiUtilityParseNpId`
and base64 in the JSON body. It also runs the guest base64 decoder (guest code, fine). Higher risk, no extra benefit for joins.

## 9. Implemented (2026-11-06) and run-time results
Option B: `android-port/src/hle/np.cpp` (presence PUT/DELETE -> `presence_publish`; vtable word 0x8177166c -> `hook_friend_list`)
and `matching2.cpp` (`set_presence`, `friend_list`, blob re-sent after a reconnect). Retroid + PC on the Worker, both directions
joined through Join Friends Room (user-confirmed, Retroid log):
- Section 7 item 1: the first PUT, 1 s after create, already carries the room id (wire 0x64 = 7836, world 1, flags 0x4620).
- Section 7 item 2: a town-hosted PC room was listed, so the round filter does not reject town (value itself not probed).
- Section 7 item 5: the nested `Cpu::call` from the hook is safe on the worker thread in these runs.
- World check passes: the blob's world 1 is in GetWorldInfoList.
Not covered: both devices had one public IP (cross-NAT unproven); section 5's matchmaking option mismatch (reason 8).
