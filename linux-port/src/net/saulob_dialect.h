// The second lobby dialect: the shared DCP PC lobby. matching2 keeps speaking our op names and shapes
// (notes/map/lobby_protocol.md); these pure functions turn them into the other server's and back. No I/O here, apart
// from reading $DCP_LOBBY_DIALECT once.
#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <utility>

#include "net/json.h"

namespace dcp::net {

// Which lobby protocol the game speaks. $DCP_LOBBY_DIALECT = "saulob" or "opencrown" (default; also for any other
// value). Read once per process.
enum class Dialect { OpenCrown, Saulob };
Dialect lobby_dialect();
Dialect parse_dialect(const char* s);  // nullptr / unknown -> OpenCrown
const char* dialect_name(Dialect d);

namespace saulob {

// Codes ours only (lobby_protocol.md 6 has the 0x80550c01..0a family): 0b = the server needs a save check this
// client cannot give; 0c = any other refusal of the shared server.
constexpr int32_t kErrSaveIntegrity = int32_t(0x80550c0b);
constexpr int32_t kErrOther = int32_t(0x80550c0c);
constexpr int32_t kErrLimit = int32_t(0x80550c0a);

// One result of to_theirs: either a request for the other server, or an answer given here (never sent).
struct Outbound {
    bool local = false;     // answered locally (set_user_info: ok; bug_report and unknown ops: refused)
    int32_t local_err = 0;  // the local answer's error (0 = ok)
    std::string op;         // their op name
    Json body;              // their fields (no "op"/"seq": the lobby client adds the envelope)
};

// Our request -> theirs (op table of plan "Op translation"). The `hello` body must already be theirs (hello_body()).
Outbound to_theirs(const std::string& our_op, const Json& our_body);

// Their reply body (with "re"/"code") -> ours for `our_op` (the op we asked with). Keeps "code" in the result.
Json reply_to_ours(const std::string& our_op, const Json& their_reply);

// Their event -> ours. nullopt = drop it (appearance, friend events, unknown, or an internal update that held only
// private attributes). `relay.closed` comes back as our "relay_closed" for matching2 to handle.
std::optional<std::pair<std::string, Json>> event_to_ours(const std::string& their_ev, const Json& body);

// Their error code string -> our Matching2-style error. our_op gives context ("not_found" on a friend op is our
// "no such friend" 0x80550c09). "ok" -> 0.
int32_t map_error(const std::string& code, const std::string& our_op = "");

// Attribute whitelist: ids >= 0x7f00 are the other port's private ones and never reach the game.
inline bool private_attr(int64_t id) { return id >= 0x7f00; }

struct HelloParams {
    std::string name;        // online id (the game's charset)
    uint64_t account = 0;    // OUR account id (effective_account() is applied here)
    std::string secret;      // OUR 64-hex secret (derive_secret() is applied here with `host`)
    std::string host;        // lobby host name as in the URL (lower-cased here)
    bool presence = true;    // false: launcher tools (friends refresh, connection test)
    bool relay = true;       // only the game declares the relay
    std::string platform;    // "" = this build's platform (Linux, or Steam Deck when SteamDeck=1)
};
// Hello: proto 1, game DragonsCrownPro, online_protocol 1, version "OpenCrown <ver>" (<= 16 chars), platform,
// client "OpenCrown", relay. No story/boss/appearance/combat/lobby/leaderboard flags, no integrity_flags.
Json hello_body(const HelloParams& p);

// Secret: lower-case hex SHA-256("opencrown-lobby-v1\n" + lower(host) + "\n" + our secret).
std::string derive_secret(const std::string& host, const std::string& our_secret);
// Account: our id with bit 63 cleared.
inline uint64_t effective_account(uint64_t id) { return id & 0x7fffffffffffffffull; }
// "OpenCrown 1.3" (or "OC <ver>" when that is over 16 characters).
std::string client_version();
// Host part of a ws:// / wss:// URL, lower case ("" when it does not parse).
std::string url_host(const std::string& url);

}  // namespace saulob
}  // namespace dcp::net
