// See saulob_dialect.h. Field names of the other server: shapes, hello, room model, address exchange and the
// attribute whitelist.
#include "net/saulob_dialect.h"

#include <cctype>
#include <cstdlib>
#include <cstring>

#include "net/crypto.h"

#ifndef OPENCROWN_VERSION
#define OPENCROWN_VERSION "dev"
#endif

namespace dcp::net {

Dialect parse_dialect(const char* s) {
    if (!s) return Dialect::OpenCrown;
    std::string v;
    for (const char* p = s; *p; ++p) v += char(std::tolower(static_cast<unsigned char>(*p)));
    return v == "saulob" ? Dialect::Saulob : Dialect::OpenCrown;
}

Dialect lobby_dialect() {
    static const Dialect d = parse_dialect(std::getenv("DCP_LOBBY_DIALECT"));
    return d;
}

const char* dialect_name(Dialect d) { return d == Dialect::Saulob ? "saulob" : "opencrown"; }

namespace saulob {
namespace {

// ---- attribute arrays ----
// ours [{id, data}] -> theirs [[id, hex]] (private ids never go out either: "publish no private attrs")
Json bin_out(const Json& ours) {
    Json a = Json::array();
    for (const Json& e : ours.elems()) {
        int64_t id = e.get("id").as_int();
        if (private_attr(id)) continue;
        Json p = Json::array();
        p.push(Json(id));
        p.push(Json(e.get("data").as_string()));
        a.push(p);
    }
    return a;
}
// ours [{id, value}] -> theirs [[id, u32]]
Json ints_out(const Json& ours) {
    Json a = Json::array();
    for (const Json& e : ours.elems()) {
        int64_t id = e.get("id").as_int();
        if (private_attr(id)) continue;
        Json p = Json::array();
        p.push(Json(id));
        p.push(Json(int64_t(uint32_t(e.get("value").as_int()))));
        a.push(p);
    }
    return a;
}
// theirs [[id, hex]] -> ours [{id, data}], whitelisted
Json bin_in(const Json& theirs) {
    Json a = Json::array();
    for (const Json& e : theirs.elems()) {
        if (!e.is_array() || e.size() < 2) continue;
        int64_t id = e.at(0).as_int();
        if (private_attr(id)) continue;
        Json o = Json::object();
        o["id"] = id;
        o["data"] = e.at(1).as_string();
        a.push(o);
    }
    return a;
}
// theirs [[id, u32]] -> ours [{id, value}], whitelisted
Json ints_in(const Json& theirs) {
    Json a = Json::array();
    for (const Json& e : theirs.elems()) {
        if (!e.is_array() || e.size() < 2) continue;
        int64_t id = e.at(0).as_int();
        if (private_attr(id)) continue;
        Json o = Json::object();
        o["id"] = id;
        o["value"] = int64_t(uint32_t(e.at(1).as_int()));
        a.push(o);
    }
    return a;
}

std::string u64_of(const Json& j) { return u64_str(j.as_u64()); }

// Member -> our Member (lobby_protocol.md 3)
Json member_in(const Json& m) {
    Json o = Json::object();
    o["member_id"] = m.get("id").as_int();
    o["account_id"] = u64_of(m.get("account"));
    o["name"] = m.get("name").as_string();
    o["join_ms"] = m.get("joined").as_int();
    o["nat"] = 2;
    o["bin_internal"] = bin_in(m.get("bin"));
    return o;
}

// FullRoom -> RoomInternal (+ "key", the room key hex, for the 'DN' peer table)
Json full_room_in(const Json& r) {
    Json o = Json::object();
    o["room_id"] = u64_of(r.get("id"));
    o["world_id"] = r.get("world").as_int(1);
    o["server_id"] = 1;
    o["max_slot"] = r.get("slots").as_int(4);
    o["flag_attr"] = int64_t(uint32_t(r.get("flags").as_int()));
    o["owner"] = r.get("owner").as_int();
    o["join_code"] = r.get("code").as_string();
    Json mem = Json::array();
    for (const Json& m : r.get("members").elems()) mem.push(member_in(m));
    o["members"] = mem;
    o["bin_internal"] = bin_in(r.get("bin_int"));
    o["bin_external"] = bin_in(r.get("bin_ext"));
    o["int_attrs"] = ints_in(r.get("ints"));
    o["key"] = r.get("key").as_string();
    return o;
}

// BriefRoom -> RoomExternal
Json brief_room_in(const Json& r) {
    Json o = Json::object();
    o["room_id"] = u64_of(r.get("id"));
    o["world_id"] = r.get("world").as_int(1);
    o["server_id"] = 1;
    o["max_slot"] = r.get("slots").as_int(4);
    o["cur_members"] = r.get("count").as_int();
    o["flag_attr"] = int64_t(uint32_t(r.get("flags").as_int()));
    o["join_code"] = r.get("code").as_string();
    o["owner_account_id"] = u64_of(r.get("owner_account"));
    o["owner_name"] = r.get("owner_name").as_string();
    o["int_attrs"] = ints_in(r.get("ints"));
    o["bin_external"] = bin_in(r.get("bin_ext"));
    return o;
}

// FriendView -> our Friend (lobby_protocol.md 4 friend_list). Room data only when the server gave it (same game).
Json friend_in(const Json& f) {
    Json o = Json::object();
    o["account_id"] = u64_of(f.get("account"));
    o["name"] = f.get("name").as_string();
    o["online"] = f.get("online").as_bool();
    if (f.has("room") && !f.get("room").is_null()) o["room_id"] = u64_of(f.get("room"));
    if (f.has("code") && !f.get("code").is_null()) o["join_code"] = f.get("code").as_string();
    if (f.has("data") && !f.get("data").is_null()) o["game_data"] = f.get("data").as_string();
    if (f.has("status") && !f.get("status").is_null()) o["status"] = f.get("status").as_string();
    return o;
}
Json request_row_in(const Json& r) {
    Json o = Json::object();
    o["account_id"] = u64_of(r.get("account"));
    o["name"] = r.get("name").as_string();
    o["ms"] = r.get("ms").as_int();
    return o;
}

// Dotted IPv4 text only (an IPv6 peer is relay-only).
bool ipv4(const std::string& s, uint8_t out[4]) {
    int parts = 0;
    size_t i = 0;
    while (parts < 4) {
        size_t j = i;
        unsigned v = 0;
        while (j < s.size() && s[j] >= '0' && s[j] <= '9' && j - i < 3) v = v * 10 + unsigned(s[j++] - '0');
        if (j == i || v > 255) return false;
        out[parts++] = uint8_t(v);
        i = j;
        if (parts < 4) {
            if (i >= s.size() || s[i] != '.') return false;
            ++i;
        }
    }
    return i == s.size();
}
bool rfc1918(const uint8_t a[4]) {
    return a[0] == 10 || (a[0] == 172 && (a[1] & 0xf0) == 16) || (a[0] == 192 && a[1] == 168);
}

void copy_if(Json& to, const char* to_key, const Json& from, const char* from_key) {
    if (from.has(from_key) && !from.get(from_key).is_null()) to[to_key] = from.get(from_key);
}

// True platform. Steam sets SteamDeck=1 on the Deck (same test as dcp_run's input).
std::string default_platform() {
    const char* d = std::getenv("SteamDeck");
    return d && std::strcmp(d, "1") == 0 ? "Steam Deck" : "Linux";
}

}  // namespace

std::string client_version() {
    std::string v = std::string("OpenCrown ") + OPENCROWN_VERSION;
    if (v.size() <= 16) return v;
    v = std::string("OC ") + OPENCROWN_VERSION;
    return v.substr(0, 16);
}

std::string url_host(const std::string& url) {
    size_t p = url.find("://");
    std::string rest = p == std::string::npos ? url : url.substr(p + 3);
    size_t end = rest.find_first_of("/?#");
    if (end != std::string::npos) rest.resize(end);
    if (size_t at = rest.rfind('@'); at != std::string::npos) rest.erase(0, at + 1);
    if (!rest.empty() && rest[0] == '[') {  // [v6]:port
        size_t close = rest.find(']');
        rest = close == std::string::npos ? rest : rest.substr(0, close + 1);
    } else if (size_t colon = rest.find(':'); colon != std::string::npos) {
        rest.resize(colon);
    }
    for (char& c : rest) c = char(std::tolower(static_cast<unsigned char>(c)));
    return rest;
}

std::string derive_secret(const std::string& host, const std::string& our_secret) {
    std::string h = host;
    for (char& c : h) c = char(std::tolower(static_cast<unsigned char>(c)));
    return ::net::sha256_hex_of("opencrown-lobby-v1\n" + h + "\n" + our_secret);
}

Json hello_body(const HelloParams& p) {
    Json h = Json::object();
    h["proto"] = 1;
    h["game"] = "DragonsCrownPro";
    h["account"] = u64_str(effective_account(p.account));
    h["secret"] = derive_secret(p.host, p.secret);
    h["name"] = p.name;
    h["presence"] = p.presence;
    h["online_protocol"] = 1;
    h["version"] = client_version();
    h["platform"] = p.platform.empty() ? default_platform() : p.platform;
    h["client"] = "OpenCrown";
    if (p.relay) h["relay"] = true;
    return h;
}

int32_t map_error(const std::string& code, const std::string& our_op) {
    if (code == "ok") return 0;
    const bool friend_op = our_op.rfind("friend_", 0) == 0;
    if (code == "not_found") return friend_op ? int32_t(0x80550c09) : int32_t(0x80550d0f);
    if (code == "closed") return int32_t(0x80550d15);
    if (code == "full") return int32_t(0x80550d19);
    if (code == "incompatible") return int32_t(0x80550d15);  // "cannot join": the game's closed-room path
    if (code == "in_room") return int32_t(0x80550c06);
    if (code == "limit") return kErrLimit;
    if (code.rfind("save_integrity", 0) == 0) return kErrSaveIntegrity;
    if (code == "unauthorized") return int32_t(0x80550c07);
    if (code == "proto") return int32_t(0x80550c04);
    if (code == "no_session") return int32_t(0x80550c03);
    if (code == "not_owner") return int32_t(0x80550c05);
    if (code == "bad_request" || code == "too_large") return int32_t(0x80550c02);
    return kErrOther;  // internal, unavailable, not_visible, ...
}

Outbound to_theirs(const std::string& op, const Json& b) {
    Outbound o;
    o.body = Json::object();
    Json& t = o.body;
    if (op == "hello") {
        o.op = "hello", t = b;
    } else if (op == "worlds") {
        o.op = "worlds";
    } else if (op == "set_user_info") {  // answered locally, never sent
        o.local = true;
    } else if (op == "create_room") {
        o.op = "room.create";
        t["world"] = b.get("world_id").as_int(1);
        t["slots"] = b.get("max_slot").as_int(4);
        t["flags"] = int64_t(uint32_t(b.get("flag_attr").as_int()));
        t["ints"] = ints_out(b.get("int_attrs"));
        t["bin_int"] = bin_out(b.get("bin_internal"));
        t["bin_ext"] = bin_out(b.get("bin_external"));
        t["member_bin"] = bin_out(b.get("member_bin_internal"));
    } else if (op == "search") {
        o.op = "room.search";
        int64_t from = b.get("start").as_int(1), count = b.get("max").as_int(20);
        t["from"] = from < 1 ? int64_t(1) : from;
        t["count"] = count < 1 ? int64_t(1) : count > 20 ? int64_t(20) : count;
        if (b.has("join_code") && !b.get("join_code").as_string().empty()) {
            t["code"] = b.get("join_code").as_string();  // code form: world / filters do not apply
        } else {
            t["world"] = b.get("world_id").as_int(0);
            t["flag_mask"] = int64_t(uint32_t(b.get("flag_filter").as_int()));
            t["flag_value"] = int64_t(uint32_t(b.get("flag_attr").as_int()));
            Json f = Json::array();
            for (const Json& e : b.get("filters").elems()) {
                Json r = Json::array();
                r.push(Json(e.get("id").as_int()));
                r.push(Json(e.get("op").as_int()));
                r.push(Json(int64_t(uint32_t(e.get("value").as_int()))));
                f.push(r);
            }
            t["filters"] = f;
        }
    } else if (op == "join") {
        o.op = "room.join";
        if (b.has("join_code") && !b.get("join_code").as_string().empty()) t["code"] = b.get("join_code").as_string();
        else t["room"] = u64_of(b.get("room_id"));
        if (b.has("member_bin_internal")) t["member_bin"] = bin_out(b.get("member_bin_internal"));
    } else if (op == "leave") {
        o.op = "room.leave";
        t["room"] = u64_of(b.get("room_id"));
    } else if (op == "resume") {
        o.op = "room.resume";
        t["room"] = u64_of(b.get("room_id"));
        t["member"] = b.get("member_id").as_int();
    } else if (op == "set_room_internal") {
        o.op = "room.set_internal";
        t["room"] = u64_of(b.get("room_id"));
        t["flag_mask"] = int64_t(uint32_t(b.get("flag_filter").as_int()));
        t["flag_value"] = int64_t(uint32_t(b.get("flag_attr").as_int()));
        t["bin_int"] = bin_out(b.get("bin_internal"));
    } else if (op == "set_room_external") {
        o.op = "room.set_external";
        t["room"] = u64_of(b.get("room_id"));
        t["ints"] = ints_out(b.get("int_attrs"));
        t["bin_ext"] = bin_out(b.get("bin_external"));
    } else if (op == "kick") {
        o.op = "room.kick";
        t["room"] = u64_of(b.get("room_id"));
        t["member"] = b.get("member_id").as_int();
    } else if (op == "endpoint") {
        // port = the local UDP port; endpoint = a STUN / UPnP result only; lan = LAN candidates.
        // matching2 adds "bound_port" (the local port) in this dialect; our "port" is the public one when "ip" is set.
        o.op = "udp";
        t["port"] = b.has("bound_port") ? b.get("bound_port").as_int() : b.get("port").as_int();
        if (b.has("ip") && !b.get("ip").as_string().empty()) {
            Json e = Json::object();
            e["ip"] = b.get("ip").as_string();
            e["port"] = b.get("port").as_int();
            t["endpoint"] = e;
        }
        if (b.has("local_ip") && !b.get("local_ip").as_string().empty()) {
            Json l = Json::array(), e = Json::object();
            e["ip"] = b.get("local_ip").as_string();
            e["port"] = b.get("local_port").as_int();
            l.push(e);
            t["lan"] = l;
        }
    } else if (op == "chat") {
        o.op = "chat";
        t["text"] = b.get("text").as_string();
    } else if (op == "set_presence") {
        o.op = "presence.set";
        t["data"] = b.get("game_data").as_string();
        t["status"] = b.get("status").as_string();
    } else if (op == "friend_list") {
        o.op = "friends.list";
    } else if (op == "friend_requests") {
        o.op = "friends.requests";
    } else if (op == "friend_request") {
        o.op = "friends.add";
        t["code"] = b.get("code").as_string();
    } else if (op == "friend_accept" || op == "friend_decline" || op == "friend_remove") {
        o.op = op == "friend_accept" ? "friends.accept" : op == "friend_decline" ? "friends.decline" : "friends.remove";
        t["account"] = u64_of(b.get("account_id"));
    } else {  // bug_report (never to this server) and anything without a counterpart
        o.local = true;
        o.local_err = int32_t(0x80550c02);
    }
    return o;
}

Json reply_to_ours(const std::string& op, const Json& r) {
    Json o = Json::object();
    copy_if(o, "code", r, "code");
    if (r.get("code").as_string() != "ok") {  // error extras (incompatible: owner's version / platform; limit: retry_ms)
        for (const char* k : {"retry_ms", "online_protocol", "version", "platform", "story_session_required",
                              "boss_battle_required", "boss_battle_only"})
            copy_if(o, k, r, k);
        return o;
    }
    if (op == "hello") {
        o["account_id"] = u64_of(r.get("account"));
        o["your_ip"] = r.get("ip").as_string();
        o["friend_code"] = r.get("friend_code").as_string();
        o["name"] = r.get("name").as_string();
        o["verified"] = true;
        o["server_id"] = 1;
        copy_if(o, "capabilities", r, "capabilities");
    } else if (op == "worlds") {
        Json w = Json::array();
        for (const Json& e : r.get("worlds").elems()) {
            Json x = Json::object();
            x["world_id"] = e.get("world").as_int(1);
            x["rooms"] = e.get("rooms").as_int();
            x["members"] = e.get("members").as_int();
            w.push(x);
        }
        o["worlds"] = w;
    } else if (op == "create_room" || op == "join" || op == "resume") {
        o["room"] = full_room_in(r.get("room"));
        o["member_id"] = r.get("me").as_int();
    } else if (op == "search") {
        Json rooms = Json::array();
        for (const Json& e : r.get("rooms").elems()) {
            if (e.has("online_protocol") && e.get("online_protocol").as_int() != 1) continue;
            rooms.push(brief_room_in(e));
        }
        o["total"] = r.get("total").as_int();
        o["start"] = r.get("from").as_int(1);
        o["rooms"] = rooms;
        copy_if(o, "incompatible", r, "incompatible");
    } else if (op == "endpoint") {
        copy_if(o, "ip", r, "ip");
        copy_if(o, "port", r, "port");
    } else if (op == "friend_list") {
        Json f = Json::array();
        for (const Json& e : r.get("friends").elems()) f.push(friend_in(e));
        o["friends"] = f;
    } else if (op == "friend_requests") {
        Json in = Json::array(), out = Json::array();
        for (const Json& e : r.get("incoming").elems()) in.push(request_row_in(e));
        for (const Json& e : r.get("outgoing").elems()) out.push(request_row_in(e));
        o["incoming"] = in, o["outgoing"] = out;
    } else if (op == "friend_request") {
        o["account_id"] = u64_of(r.get("account"));
        o["name"] = r.get("name").as_string();
        o["state"] = r.get("state").as_string();
    } else if (op == "friend_accept") {  // {friend: FriendView} -> the Friend itself
        Json f = friend_in(r.get("friend"));
        for (const auto& [k, v] : f.items()) o[k] = v;
    }
    return o;
}

std::optional<std::pair<std::string, Json>> event_to_ours(const std::string& ev, const Json& b) {
    Json o = Json::object();
    if (b.has("room")) o["room_id"] = u64_of(b.get("room"));
    if (ev == "room.member_joined") {
        o["member"] = member_in(b.get("member"));
        return std::make_pair(std::string("member_joined"), o);
    }
    if (ev == "room.member_left") {
        const std::string why = b.get("why").as_string();
        o["member_id"] = b.get("member").as_int();
        o["cause"] = why == "kicked" ? 1 : why == "disconnect" ? 2 : 0;
        return std::make_pair(std::string("member_left"), o);
    }
    if (ev == "room.owner") {
        o["prev"] = b.get("from").as_int();
        o["new"] = b.get("to").as_int();
        return std::make_pair(std::string("owner_changed"), o);
    }
    if (ev == "room.internal") {
        Json kept = bin_in(b.get("bin_int"));
        // Only private attributes changed (the other port's story / boss / combat data): nothing for the game.
        if (kept.size() == 0 && b.get("bin_int").size() > 0) return std::nullopt;
        o["flag_attr"] = int64_t(uint32_t(b.get("flags").as_int()));
        o["bin_internal"] = kept;
        return std::make_pair(std::string("room_internal_updated"), o);
    }
    if (ev == "room.kicked") return std::make_pair(std::string("kicked"), o);
    if (ev == "peer") {
        o["member_id"] = b.get("member").as_int();
        o["account_id"] = u64_of(b.get("account"));
        uint8_t a[4];
        const std::string ip = b.get("ip").as_string();
        o["ip"] = ipv4(ip, a) ? ip : std::string();  // IPv6 lobby connection: relay only
        o["port"] = b.get("port").as_int();
        Json lan = Json::array();
        bool have_local = false;
        for (const Json& e : b.get("lan").elems()) {
            const std::string lip = e.get("ip").as_string();
            if (!ipv4(lip, a)) continue;
            Json c = Json::object();
            c["ip"] = lip;
            c["port"] = e.get("port").as_int();
            lan.push(c);
            if (!have_local && rfc1918(a)) {
                o["local_ip"] = lip;
                o["local_port"] = e.get("port").as_int();
                have_local = true;
            }
        }
        o["lan"] = lan;
        return std::make_pair(std::string("signal"), o);
    }
    if (ev == "peer.gone") {
        o["member_id"] = b.get("member").as_int();
        return std::make_pair(std::string("signal_dead"), o);
    }
    if (ev == "chat") {
        o["member_id"] = b.get("member").as_int();
        o["account_id"] = u64_of(b.get("account"));
        o["name"] = b.get("name").as_string();
        o["text"] = b.get("text").as_string();
        return std::make_pair(std::string("chat"), o);
    }
    if (ev == "relay.closed") {
        o["reason"] = b.get("reason").as_string();
        return std::make_pair(std::string("relay_closed"), o);
    }
    return std::nullopt;  // room.appearance, friend.*, anything new
}

}  // namespace saulob
}  // namespace dcp::net
