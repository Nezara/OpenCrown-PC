// Shared-lobby dialect (net/saulob_dialect.h): one golden JSON pair per op and per event of the
// translation tables, the error table, the attribute whitelist, hello / derived secret / account, and the crypto
// vectors (FIPS 180-2 "abc", RFC 4231 cases 1 and 2). No network.
#include <cstdio>
#include <cstring>
#include <string>

#include "net/crypto.h"
#include "net/json.h"
#include "net/saulob_dialect.h"

using namespace dcp::net;
namespace sd = dcp::net::saulob;

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

static Json J(const char* text) {
    Json j;
    if (!Json::parse(text, &j)) std::printf("bad test JSON: %s\n", text);
    return j;
}
// Same JSON (key order does not matter: both sides go through the same sorted dump).
static bool same(const Json& got, const char* want, int line) {
    std::string g = got.dump(), w = J(want).dump();
    if (g == w) return true;
    std::printf("line %d:\n  got  %s\n  want %s\n", line, g.c_str(), w.c_str());
    return false;
}
#define SAME(got, want) CHECK(same(got, want, __LINE__))

static void out(const char* our_op, const char* ours, const char* their_op, const char* theirs, int line) {
    sd::Outbound o = sd::to_theirs(our_op, J(ours));
    if (o.local || o.op != their_op) {
        std::printf("line %d: %s -> op '%s' (local %d), want '%s'\n", line, our_op, o.op.c_str(), o.local, their_op);
        ++g_fail;
        return;
    }
    if (!same(o.body, theirs, line)) ++g_fail;
}
#define OUT(a, b, c, d) out(a, b, c, d, __LINE__)

static void reply(const char* our_op, const char* theirs, const char* ours, int line) {
    if (!same(sd::reply_to_ours(our_op, J(theirs)), ours, line)) ++g_fail;
}
#define REPLY(a, b, c) reply(a, b, c, __LINE__)

static void event(const char* their_ev, const char* theirs, const char* our_ev, const char* ours, int line) {
    auto t = sd::event_to_ours(their_ev, J(theirs));
    if (!t || t->first != our_ev) {
        std::printf("line %d: %s -> %s, want %s\n", line, their_ev, t ? t->first.c_str() : "(dropped)", our_ev);
        ++g_fail;
        return;
    }
    if (!same(t->second, ours, line)) ++g_fail;
}
#define EVENT(a, b, c, d) event(a, b, c, d, __LINE__)

static std::string hex(const ::net::Sha256Digest& d) { return ::net::to_hex(d.data(), d.size()); }

static void test_crypto() {
    CHECK(hex(::net::sha256("abc", 3)) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(::net::sha256_hex_of("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    uint8_t k1[20];
    std::memset(k1, 0x0b, sizeof k1);
    CHECK(hex(::net::hmac_sha256(k1, sizeof k1, "Hi There", 8)) ==
          "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
    const char* d2 = "what do ya want for nothing?";
    CHECK(hex(::net::hmac_sha256("Jefe", 4, d2, std::strlen(d2))) ==
          "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
}

static void test_identity() {
    const std::string ours = "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff";
    std::string a = sd::derive_secret("dcp-lobby.example.dev", ours);
    CHECK(a.size() == 64 && a.find_first_not_of("0123456789abcdef") == std::string::npos);
    CHECK(a == sd::derive_secret("DCP-Lobby.Example.DEV", ours));  // host case does not matter
    CHECK(a == ::net::sha256_hex_of("opencrown-lobby-v1\ndcp-lobby.example.dev\n" + ours));
    CHECK(a != sd::derive_secret("127.0.0.1", ours) && a != ours);
    CHECK(sd::effective_account(0xffffffffffffffffull) == 0x7fffffffffffffffull);
    CHECK(sd::effective_account(0x8000000000000001ull) == 1 && sd::effective_account(12345) == 12345);
    CHECK(sd::url_host("wss://Dcp-Lobby.Example.dev/") == "dcp-lobby.example.dev");
    CHECK(sd::url_host("ws://127.0.0.1:8790/") == "127.0.0.1" && sd::url_host("ws://[::1]:80/x") == "[::1]");
    const std::string v = sd::client_version();
    CHECK(v.size() <= 16 && (v.rfind("OpenCrown ", 0) == 0 || v.rfind("OC ", 0) == 0));

    sd::HelloParams p;
    p.name = "Hero", p.account = 0x8000000000000003ull, p.secret = ours, p.host = "127.0.0.1";
    Json h = sd::hello_body(p);
    CHECK(h.get("account").as_string() == "3" && h.get("secret").as_string() == sd::derive_secret("127.0.0.1", ours));
    CHECK(h.get("proto").as_int() == 1 && h.get("game").as_string() == "DragonsCrownPro");
    CHECK(h.get("online_protocol").as_int() == 1 && h.get("version").as_string() == v);
    CHECK((h.get("platform").as_string() == "Linux" || h.get("platform").as_string() == "Steam Deck") &&
          h.get("client").as_string() == "OpenCrown");
    CHECK(h.get("relay").as_bool() && h.get("presence").as_bool() && h.get("name").as_string() == "Hero");
    for (const char* k : {"story_session", "boss_battle_session", "appearance", "combat_room", "lobby",
                          "leaderboard_participation", "integrity_flags"})
        CHECK(!h.has(k));  // nothing we do not implement
    p.presence = false, p.relay = false, p.platform = "Steam Deck";
    h = sd::hello_body(p);
    CHECK(!h.get("presence").as_bool(true) && !h.has("relay") && h.get("platform").as_string() == "Steam Deck");

    CHECK(parse_dialect("saulob") == Dialect::Saulob && parse_dialect("SAULOB") == Dialect::Saulob);
    CHECK(parse_dialect(nullptr) == Dialect::OpenCrown && parse_dialect("opencrown") == Dialect::OpenCrown &&
          parse_dialect("x") == Dialect::OpenCrown);
}

static void test_errors() {
    struct Row { const char* code; const char* op; uint32_t want; };
    const Row rows[] = {
        {"ok", "", 0},
        {"not_found", "join", 0x80550d0f},
        {"not_found", "friend_accept", 0x80550c09},
        {"not_found", "friend_request", 0x80550c09},
        {"closed", "join", 0x80550d15},
        {"full", "join", 0x80550d19},
        {"incompatible", "join", 0x80550d15},
        {"in_room", "create_room", 0x80550c06},
        {"limit", "set_room_external", 0x80550c0a},
        {"save_integrity_unknown", "create_room", 0x80550c0b},
        {"save_integrity_marked", "join", 0x80550c0b},
        {"unauthorized", "hello", 0x80550c07},
        {"proto", "hello", 0x80550c04},
        {"no_session", "worlds", 0x80550c03},
        {"not_owner", "set_room_internal", 0x80550c05},
        {"bad_request", "", 0x80550c02},
        {"too_large", "", 0x80550c02},
        {"internal", "", 0x80550c0c},
        {"something_new", "", 0x80550c0c},
    };
    for (const Row& r : rows)
        if (uint32_t(sd::map_error(r.code, r.op)) != r.want) {
            std::printf("map_error(%s, %s) = 0x%08x, want 0x%08x\n", r.code, r.op, uint32_t(sd::map_error(r.code, r.op)),
                        r.want);
            ++g_fail;
        }
}

static void test_ops() {
    // hello: the body is already theirs (hello_body), passed through.
    OUT("hello", R"({"proto":1,"game":"DragonsCrownPro"})", "hello", R"({"proto":1,"game":"DragonsCrownPro"})");
    REPLY("hello",
          R"({"re":1,"code":"ok","account":"77","name":"Hero","friend_code":"ABCD-EFGH","ip":"203.0.113.5","time":5,
              "capabilities":{"relay_supported":true,"relay_max_payload":1200,"clean_online_required":false}})",
          R"({"code":"ok","account_id":"77","name":"Hero","friend_code":"ABCD-EFGH","your_ip":"203.0.113.5",
              "verified":true,"server_id":1,
              "capabilities":{"relay_supported":true,"relay_max_payload":1200,"clean_online_required":false}})");
    OUT("worlds", "{}", "worlds", "{}");
    REPLY("worlds", R"({"re":2,"code":"ok","worlds":[{"world":1,"rooms":3,"members":5}]})",
          R"({"code":"ok","worlds":[{"world_id":1,"rooms":3,"members":5}]})");
    sd::Outbound u = sd::to_theirs("set_user_info", J(R"({"bin_attrs":[{"id":95,"data":"00"}]})"));
    CHECK(u.local && u.local_err == 0);
    sd::Outbound br = sd::to_theirs("bug_report", J(R"({"text":"x"})"));
    CHECK(br.local && br.local_err != 0);  // never to that server
    CHECK(sd::to_theirs("no_such_op", Json::object()).local);

    OUT("create_room",
        R"({"world_id":1,"max_slot":4,"flag_attr":2248146944,
            "int_attrs":[{"id":76,"value":5},{"id":83,"value":4352},{"id":32513,"value":9}],
            "bin_internal":[{"id":87,"data":"aa"}],"bin_external":[{"id":85,"data":"c0ffee"}],
            "member_bin_internal":[]})",
        "room.create",
        R"({"world":1,"slots":4,"flags":2248146944,"ints":[[76,5],[83,4352]],"bin_int":[[87,"aa"]],
            "bin_ext":[[85,"c0ffee"]],"member_bin":[]})");
    const char* full_room =
        R"({"re":4,"code":"ok","me":16,"room":{"id":"4096","world":1,"slots":4,"flags":2248146944,"owner":16,
            "code":"ABC234","key":"00112233445566778899aabbccddeeff",
            "members":[{"id":16,"account":"9223372036854775807","name":"Host","joined":1700,"bin":[[95,"00"]],
                        "version":"","platform":"Windows"}],
            "ints":[[76,5],[32513,1]],"bin_int":[[87,"aa"],[32517,"ff"]],"bin_ext":[[85,"c0ffee"]],
            "online_protocol":1}})";
    const char* room_internal =
        R"({"code":"ok","member_id":16,"room":{"room_id":"4096","world_id":1,"server_id":1,"max_slot":4,
            "flag_attr":2248146944,"owner":16,"join_code":"ABC234","key":"00112233445566778899aabbccddeeff",
            "members":[{"member_id":16,"account_id":"9223372036854775807","name":"Host","join_ms":1700,"nat":2,
                        "bin_internal":[{"id":95,"data":"00"}]}],
            "bin_internal":[{"id":87,"data":"aa"}],"bin_external":[{"id":85,"data":"c0ffee"}],
            "int_attrs":[{"id":76,"value":5}]}})";
    REPLY("create_room", full_room, room_internal);  // 0x7f01 / 0x7f05 whitelisted away
    REPLY("join", full_room, room_internal);
    REPLY("resume", full_room, room_internal);

    OUT("search",
        R"({"world_id":1,"start":1,"max":20,"flag_filter":0,"flag_attr":1677721600,
            "filters":[{"id":83,"op":1,"value":4352}],"attr_ids":[76,84,85]})",
        "room.search",
        R"({"world":1,"from":1,"count":20,"flag_mask":0,"flag_value":1677721600,"filters":[[83,1,4352]]})");
    OUT("search", R"({"join_code":"ABC234","filters":[],"flag_filter":0,"world_id":1,"start":1,"max":20})",
        "room.search", R"({"code":"ABC234","from":1,"count":20})");
    OUT("search", R"({"join_code":"ABC234"})", "room.search", R"({"code":"ABC234","from":1,"count":20})");
    REPLY("search",
          R"({"re":5,"code":"ok","total":2,"from":1,"incompatible":1,"rooms":[
              {"id":"4096","world":1,"slots":4,"count":1,"flags":2248146944,"code":"ABC234","owner_account":"77",
               "owner_name":"Host","ints":[[76,5],[32515,1]],"bin_ext":[[85,"c0ffee"]],"online_protocol":1,
               "version":"2.0.0","platform":"Windows"},
              {"id":"4097","world":1,"slots":4,"count":1,"flags":0,"code":"XYZ234","owner_account":"78",
               "owner_name":"Other","ints":[],"bin_ext":[],"online_protocol":2}]})",
          R"({"code":"ok","total":2,"start":1,"incompatible":1,"rooms":[
              {"room_id":"4096","world_id":1,"server_id":1,"max_slot":4,"cur_members":1,"flag_attr":2248146944,
               "join_code":"ABC234","owner_account_id":"77","owner_name":"Host","int_attrs":[{"id":76,"value":5}],
               "bin_external":[{"id":85,"data":"c0ffee"}]}]})");

    OUT("join", R"({"room_id":"4096"})", "room.join", R"({"room":"4096"})");
    OUT("join", R"({"join_code":"ABC234","member_bin_internal":[{"id":95,"data":"01"}]})", "room.join",
        R"({"code":"ABC234","member_bin":[[95,"01"]]})");
    OUT("leave", R"({"room_id":"4096"})", "room.leave", R"({"room":"4096"})");
    REPLY("leave", R"({"re":7,"code":"ok"})", R"({"code":"ok"})");
    OUT("resume", R"({"room_id":"4096","member_id":32})", "room.resume", R"({"room":"4096","member":32})");
    OUT("set_room_internal",
        R"({"room_id":"4096","flag_filter":1073741824,"flag_attr":1073741824,"bin_internal":[{"id":87,"data":"bb"}]})",
        "room.set_internal",
        R"({"room":"4096","flag_mask":1073741824,"flag_value":1073741824,"bin_int":[[87,"bb"]]})");
    OUT("set_room_external", R"({"room_id":"4096","int_attrs":[{"id":76,"value":9}],"bin_external":[]})",
        "room.set_external", R"({"room":"4096","ints":[[76,9]],"bin_ext":[]})");
    OUT("kick", R"({"room_id":"4096","member_id":32})", "room.kick", R"({"room":"4096","member":32})");
    // endpoint: local port only / STUN result with a LAN candidate
    OUT("endpoint", R"({"port":40001,"bound_port":40001})", "udp", R"({"port":40001})");
    OUT("endpoint",
        R"({"port":61000,"ip":"203.0.113.5","local_ip":"192.168.1.20","local_port":40001,"bound_port":40001})", "udp",
        R"({"port":40001,"endpoint":{"ip":"203.0.113.5","port":61000},"lan":[{"ip":"192.168.1.20","port":40001}]})");
    REPLY("endpoint", R"({"re":9,"code":"ok","ip":"203.0.113.5","port":61000})",
          R"({"code":"ok","ip":"203.0.113.5","port":61000})");
    OUT("chat", R"({"room_id":"4096","text":"hello"})", "chat", R"({"text":"hello"})");
    OUT("set_presence", R"({"game_data":"aabb","status":"cc"})", "presence.set", R"({"data":"aabb","status":"cc"})");
    OUT("set_presence", R"({"game_data":""})", "presence.set", R"({"data":"","status":""})");

    OUT("friend_list", "{}", "friends.list", "{}");
    REPLY("friend_list",
          R"({"re":3,"code":"ok","friends":[
              {"account":"88","name":"Pal","online":true,"game":"DragonsCrownPro","online_protocol":1,"version":"",
               "platform":"","room":"4096","code":"ABC234","data":"aa","status":"bb"},
              {"account":"89","name":"Away","online":false,"game":"Other","online_protocol":1}]})",
          R"({"code":"ok","friends":[
              {"account_id":"88","name":"Pal","online":true,"room_id":"4096","join_code":"ABC234","game_data":"aa",
               "status":"bb"},
              {"account_id":"89","name":"Away","online":false}]})");
    OUT("friend_requests", "{}", "friends.requests", "{}");
    REPLY("friend_requests",
          R"({"re":3,"code":"ok","incoming":[{"account":"88","name":"Pal","ms":5}],"outgoing":[]})",
          R"({"code":"ok","incoming":[{"account_id":"88","name":"Pal","ms":5}],"outgoing":[]})");
    OUT("friend_request", R"({"code":"ABCD-EFGH"})", "friends.add", R"({"code":"ABCD-EFGH"})");
    REPLY("friend_request", R"({"re":2,"code":"ok","account":"88","name":"Pal","state":"pending"})",
          R"({"code":"ok","account_id":"88","name":"Pal","state":"pending"})");
    OUT("friend_accept", R"({"account_id":"88"})", "friends.accept", R"({"account":"88"})");
    REPLY("friend_accept", R"({"re":2,"code":"ok","friend":{"account":"88","name":"Pal","online":true}})",
          R"({"code":"ok","account_id":"88","name":"Pal","online":true})");
    OUT("friend_decline", R"({"account_id":"88"})", "friends.decline", R"({"account":"88"})");
    OUT("friend_remove", R"({"account_id":"88"})", "friends.remove", R"({"account":"88"})");

    // Error replies keep the code and the extras the UI may want.
    REPLY("join", R"({"re":6,"code":"incompatible","online_protocol":2,"version":"2.1.0","platform":"Linux"})",
          R"({"code":"incompatible","online_protocol":2,"version":"2.1.0","platform":"Linux"})");
    REPLY("set_room_external", R"({"re":6,"code":"limit","retry_ms":1500})", R"({"code":"limit","retry_ms":1500})");
}

static void test_events() {
    EVENT("room.member_joined",
          R"({"room":"4096","member":{"id":32,"account":"78","name":"Guest","joined":1800,"bin":[],"version":"",
              "platform":""}})",
          "member_joined",
          R"({"room_id":"4096","member":{"member_id":32,"account_id":"78","name":"Guest","join_ms":1800,"nat":2,
              "bin_internal":[]}})");
    EVENT("room.member_left", R"({"room":"4096","member":32,"why":"left"})", "member_left",
          R"({"room_id":"4096","member_id":32,"cause":0})");
    EVENT("room.member_left", R"({"room":"4096","member":32,"why":"kicked"})", "member_left",
          R"({"room_id":"4096","member_id":32,"cause":1})");
    EVENT("room.member_left", R"({"room":"4096","member":32,"why":"disconnect"})", "member_left",
          R"({"room_id":"4096","member_id":32,"cause":2})");
    EVENT("room.owner", R"({"room":"4096","from":16,"to":32})", "owner_changed",
          R"({"room_id":"4096","prev":16,"new":32})");
    EVENT("room.internal", R"({"room":"4096","flags":1073741824,"bin_int":[[87,"bb"],[32514,"0001"]]})",
          "room_internal_updated", R"({"room_id":"4096","flag_attr":1073741824,"bin_internal":[{"id":87,"data":"bb"}]})");
    EVENT("room.internal", R"({"room":"4096","flags":0,"bin_int":[]})", "room_internal_updated",
          R"({"room_id":"4096","flag_attr":0,"bin_internal":[]})");  // flags only: still an update
    CHECK(!sd::event_to_ours("room.internal", J(R"({"room":"4096","flags":0,"bin_int":[[32517,"ff"]]})")));
    EVENT("room.kicked", R"({"room":"4096"})", "kicked", R"({"room_id":"4096"})");
    EVENT("peer",
          R"({"room":"4096","member":32,"account":"78","ip":"203.0.113.9","port":3658,
              "lan":[{"ip":"127.0.0.1","port":3658},{"ip":"192.168.1.21","port":3658},{"ip":"10.0.0.2","port":3658}]})",
          "signal",
          R"({"room_id":"4096","member_id":32,"account_id":"78","ip":"203.0.113.9","port":3658,
              "local_ip":"192.168.1.21","local_port":3658,
              "lan":[{"ip":"127.0.0.1","port":3658},{"ip":"192.168.1.21","port":3658},{"ip":"10.0.0.2","port":3658}]})");
    EVENT("peer", R"({"room":"4096","member":48,"account":"79","ip":"2001:db8::1","port":3658})", "signal",
          R"({"room_id":"4096","member_id":48,"account_id":"79","ip":"","port":3658,"lan":[]})");  // IPv6: relay only
    EVENT("peer.gone", R"({"room":"4096","member":32})", "signal_dead", R"({"room_id":"4096","member_id":32})");
    EVENT("chat", R"({"room":"4096","member":16,"account":"77","name":"Host","text":"hi"})", "chat",
          R"({"room_id":"4096","member_id":16,"account_id":"77","name":"Host","text":"hi"})");
    EVENT("relay.closed", R"({"reason":"rate_limit"})", "relay_closed", R"({"reason":"rate_limit"})");
    for (const char* ev : {"room.appearance", "friend.online", "friend.offline", "friend.request", "friend.added",
                           "friend.removed", "room.gone", "whatever"})
        CHECK(!sd::event_to_ours(ev, J(R"({"room":"4096"})")));
}

static void test_whitelist() {
    CHECK(!sd::private_attr(0x57) && !sd::private_attr(0x7eff) && sd::private_attr(0x7f00) && sd::private_attr(0x7f05));
    // Outbound too: a private id never leaves.
    sd::Outbound o = sd::to_theirs("set_room_external",
                                   J(R"({"room_id":"1","int_attrs":[{"id":32513,"value":1}],"bin_external":[{"id":32514,"data":"00"}]})"));
    SAME(o.body, R"({"room":"1","ints":[],"bin_ext":[]})");
}

int main() {
    test_crypto();
    test_identity();
    test_errors();
    test_ops();
    test_events();
    test_whitelist();
    std::printf(g_fail ? "test_saulob_dialect: %d failure(s)\n" : "test_saulob_dialect: all passed\n", g_fail);
    return g_fail ? 1 : 0;
}
