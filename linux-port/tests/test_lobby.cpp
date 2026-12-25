// Lobby protocol test (no game): the mock server (net/lobby_server.h) in-process, two raw WebSocket clients walking the
// host/join flow of notes/map/lobby_protocol.md, then the game-side LobbyClient against the same server.
// $DCP_LOBBY_TEST_URL=ws://... or wss://... runs the same checks against an external lobby instead (the Cloudflare
// Worker under `wrangler dev`, server/lobby-worker); it must have no other clients.
#include <arpa/inet.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cctype>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "net/bug_report.h"
#include "net/chat.h"
#include "net/friends.h"
#include "net/identity.h"
#include "net/json.h"
#include "net/lobby_client.h"
#include "net/lobby_server.h"
#include "net/online_check.h"
#include "net/relay.h"
#include "net/saulob_dialect.h"
#include "net/ws.h"

using namespace dcp::net;
using Clock = std::chrono::steady_clock;

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

struct TestClient {
    ws::Conn s;
    ws::Reader rd;
    std::vector<Json> inbox;
    std::vector<std::string> bins;  // binary messages (relay frames)
    int rid = 1;
    explicit TestClient(const std::string& url) {
        std::string err;
        if (!s.open(url, 5000, &err)) std::printf("connect failed: %s\n", err.c_str());
    }
    void close() { s.close(); }
    int send(const std::string& op, Json b) {
        b["op"] = op;
        b["rid"] = rid;
        s.send_all(ws::encode_frame(ws::kText, b.dump(), true));
        return rid++;
    }
    void pump(int ms) {
        auto end = Clock::now() + std::chrono::milliseconds(ms);
        while (Clock::now() < end) {
            if (!s.readable(2)) continue;
            char buf[8192];
            int n = s.recv(buf, sizeof buf);
            if (n <= 0) return;
            rd.feed(buf, size_t(n));
            ws::Opcode op;
            std::string p;
            while (rd.next(&op, &p)) {
                Json j;
                if (op == ws::kText && Json::parse(p, &j)) inbox.push_back(j);
                else if (op == ws::kBinary) bins.push_back(p);
            }
        }
    }
    // Response for rid (waits up to 2 s).
    Json reply(int r) {
        for (int i = 0; i < 200; ++i) {
            for (size_t k = 0; k < inbox.size(); ++k)
                if (inbox[k].get("rid").as_int() == r) {
                    Json j = inbox[k];
                    inbox.erase(inbox.begin() + long(k));
                    return j;
                }
            pump(10);
        }
        return Json();
    }
    Json event(const std::string& ev) {
        for (int i = 0; i < 200; ++i) {
            for (size_t k = 0; k < inbox.size(); ++k)
                if (inbox[k].get("ev").as_string() == ev) {
                    Json j = inbox[k];
                    inbox.erase(inbox.begin() + long(k));
                    return j;
                }
            pump(10);
        }
        return Json();
    }
};

static Json attr(int id, const std::string& hex) {
    Json o;
    o["id"] = id, o["data"] = hex;
    return o;
}
static Json iattr(int id, int64_t v) {
    Json o;
    o["id"] = id, o["value"] = v;
    return o;
}

// Room chat (lobby_protocol.md 4.6): verified members only, echoed to the whole room incl. the sender, cleaned and cut
// to 120 code points, 5-message burst. Then the client-side helpers of net/chat.h (text clamp, mutes file).
static void test_chat(const std::string& url) {
    std::mt19937_64 rnd(std::random_device{}() ^ uint64_t(Clock::now().time_since_epoch().count()));
    auto secret = [&] {
        std::string s;
        char t[17];
        for (int i = 0; i < 4; ++i) std::snprintf(t, sizeof t, "%016llx", (unsigned long long)rnd()), s += t;
        return s;
    };
    auto hello = [&](TestClient& t, const char* name, uint64_t acc, const std::string& sec) {
        Json h;
        h["proto"] = kLobbyProtocol, h["version"] = kGameNetVersion, h["name"] = name, h["account_id"] = u64_str(acc);
        h["udp_port"] = 40200;
        if (!sec.empty()) h["secret"] = sec;
        return t.reply(t.send("hello", h));
    };
    auto say = [](TestClient& t, const std::string& text) {
        Json b;
        b["text"] = text;
        return uint32_t(t.reply(t.send("chat", b)).get("err").as_int(-1));
    };
    const uint64_t A = rnd() | 1;
    TestClient ca(url), cb(url), cu(url);
    hello(ca, "ChatA", A, secret());
    hello(cb, "ChatB", rnd() | 1, secret());
    hello(cu, "ChatU", 0, "");
    CHECK(say(ca, "hi") == 0x80550d0f);  // not in a room
    CHECK(say(cu, "hi") == 0x80550c08);  // unverified
    Json cr;
    cr["world_id"] = 1, cr["max_slot"] = 4, cr["flag_attr"] = 0;
    cr["int_attrs"] = Json::array(), cr["bin_internal"] = Json::array(), cr["bin_external"] = Json::array();
    cr["member_bin_internal"] = Json::array();
    Json room = ca.reply(ca.send("create_room", cr)).get("room");
    Json jb;
    jb["room_id"] = room.get("room_id");
    CHECK(cb.reply(cb.send("join", jb)).get("err").as_int(-1) == 0);
    CHECK(say(ca, " \x01\n ") == 0x80550c02);
    CHECK(say(ca, "  hello\x07 there  ") == 0);
    for (TestClient* t : {&cb, &ca}) {
        Json e = t->event("chat");
        CHECK(e.get("text").as_string() == "hello there" && e.get("name").as_string() == "ChatA" &&
              e.get("account_id").as_u64() == A && e.get("member_id").as_int() == 0x10 &&
              e.get("room_id").as_string() == room.get("room_id").as_string());
    }
    std::string dragons;
    for (int i = 0; i < 200; ++i) dragons += "\xf0\x9f\x90\x89";
    CHECK(say(ca, dragons) == 0);
    CHECK(cb.event("chat").get("text").as_string().size() == 120 * 4);
    uint32_t e3 = say(ca, "m0"), e4 = say(ca, "m1"), e5 = say(ca, "m2"), e6 = say(ca, "m3");
    CHECK(e3 == 0 && e4 == 0 && e5 == 0 && e6 == 0x80550c0a);
    ca.close(), cb.close(), cu.close();

    // net/chat.h helpers.
    CHECK(chat::clamp_chars("  a\x01" "b\x7f  ", 120) == "ab");
    CHECK(chat::clamp_chars(dragons, 3) == "\xf0\x9f\x90\x89\xf0\x9f\x90\x89\xf0\x9f\x90\x89");
    CHECK(chat::code_points("h\xc3\xa9!") == 3);
    const char* tmp = std::getenv("TMPDIR");
    const std::string path = std::string(tmp && *tmp ? tmp : "/tmp") + "/dcp_test_chat_mutes_" + std::to_string(getpid()) + ".txt";
    std::remove(path.c_str());
    chat::load_mutes(path);
    chat::set_muted(77, "Pest", true);
    chat::load_mutes(path);  // read back from the file
    CHECK(chat::muted(77) && !chat::muted(78) && chat::mutes().size() == 1 && chat::mutes()[0].second == "Pest");
    chat::set_in_room(true);
    chat::received(77, "Pest", "spam", false);
    chat::received(78, "Friend", "hey", false);
    chat::Line l;
    CHECK(chat::take(&l) && l.account == 78 && l.text == "hey" && !chat::take(&l));
    chat::send("  out  ");
    std::string out;
    CHECK(chat::next_outgoing(&out) && out == "out");
    chat::send("dropped");
    chat::set_in_room(false);  // leaving the room drops the queue
    CHECK(!chat::next_outgoing(&out));
    chat::set_muted(77, "Pest", false);
    CHECK(!chat::muted(77));
    std::remove(path.c_str());
}

// Relay op (lobby_protocol.md 4.7, net/relay.h): offered in the hello reply and marked in signals only for clients that
// asked; frames go between relay-capable seats of one room, stamped with the sending seat. An old client (no "relay")
// sees byte-for-byte the replies it always got and never a frame. has_relay = false: an older lobby (offers nothing).
static void test_relay(const std::string& url, bool has_relay) {
    auto hello = [&](TestClient& t, const char* name, uint16_t port, bool asks) {
        Json h;
        h["proto"] = kLobbyProtocol, h["version"] = kGameNetVersion, h["name"] = name, h["account_id"] = "0";
        h["udp_port"] = port;
        if (asks) h["relay"] = 1;
        return t.reply(t.send("hello", h));
    };
    TestClient ca(url), cb(url), cc(url);
    Json ra = hello(ca, "RelayA", 40301, true), rb = hello(cb, "RelayB", 40302, true), rc = hello(cc, "RelayOld", 40303, false);
    CHECK(ra.get("err").as_int(-1) == 0 && rc.get("err").as_int(-1) == 0);
    const Json& caps = ra.get("relay");
    if (has_relay)
        CHECK(caps.get("v").as_int() == 1 && caps.get("batch_ms").as_int() == 33 &&
              caps.get("bytes_per_s").as_int() == 131072 && caps.get("max_frame").as_int() == 16384);
    else
        CHECK(!ra.has("relay"));
    CHECK(!rc.has("relay"));
    Json cr;
    cr["world_id"] = 1, cr["max_slot"] = 4, cr["flag_attr"] = 0;
    cr["int_attrs"] = Json::array(), cr["bin_internal"] = Json::array(), cr["bin_external"] = Json::array();
    cr["member_bin_internal"] = Json::array();
    Json room = ca.reply(ca.send("create_room", cr)).get("room");
    Json jr;
    jr["room_id"] = room.get("room_id");
    CHECK(cb.reply(cb.send("join", jr)).get("member_id").as_int() == 0x20);
    CHECK(cc.reply(cc.send("join", jr)).get("member_id").as_int() == 0x30);
    std::map<int, Json> sig_a, sig_b, sig_c;  // member -> signal seen by that client
    for (int i = 0; i < 2; ++i) {
        Json e = ca.event("signal");
        sig_a[int(e.get("member_id").as_int())] = e;
        e = cb.event("signal");
        sig_b[int(e.get("member_id").as_int())] = e;
        e = cc.event("signal");
        sig_c[int(e.get("member_id").as_int())] = e;
    }
    CHECK(sig_a.count(0x20) && sig_a.count(0x30) && sig_b.count(0x10) && sig_c.count(0x10) && sig_c.count(0x20));
    CHECK(sig_a[0x20].get("relay").as_int(0) == (has_relay ? 1 : 0) && sig_b[0x10].get("relay").as_int(0) == (has_relay ? 1 : 0));
    CHECK(!sig_a[0x30].has("relay") && !sig_c[0x10].has("relay") && !sig_c[0x20].has("relay"));
    // a -> b (and to the old client, to itself, to an empty seat: all dropped by the lobby)
    std::vector<uint8_t> f;
    relay::begin_frame(&f);
    const uint8_t d1[5] = {'D', 'C', 1, 3, 9}, d2[2] = {7, 7};
    relay::add_record(&f, 0x20, d1, 5);
    relay::add_record(&f, 0x30, d1, 5);
    relay::add_record(&f, 0x10, d1, 5);
    relay::add_record(&f, 0x40, d1, 5);
    relay::add_record(&f, 0x20, d2, 2);
    ca.s.send_all(ws::encode_frame(ws::kBinary, std::string(f.begin(), f.end()), true));
    std::vector<uint8_t> bad = f;
    bad.pop_back();
    ca.s.send_all(ws::encode_frame(ws::kBinary, std::string(bad.begin(), bad.end()), true));
    cc.s.send_all(ws::encode_frame(ws::kBinary, std::string(f.begin(), f.end()), true));  // old client: dropped
    ca.pump(150), cb.pump(150), cc.pump(150);
    if (has_relay) {
        CHECK(cb.bins.size() == 1);
        std::vector<std::pair<uint16_t, std::vector<uint8_t>>> got;
        if (!cb.bins.empty())
            CHECK(relay::parse_frame(reinterpret_cast<const uint8_t*>(cb.bins[0].data()), cb.bins[0].size(),
                                     [&](uint16_t m, const uint8_t* d, size_t n) { got.push_back({m, {d, d + n}}); }));
        CHECK(got.size() == 2 && got[0].first == 0x10 && got[0].second.size() == 5 && got[1].first == 0x10 &&
              got[1].second == std::vector<uint8_t>(d2, d2 + 2));
    } else {
        CHECK(cb.bins.empty());
    }
    CHECK(ca.bins.empty() && cc.bins.empty());
    // The game's LobbyClient (our dialect) sends and receives relay frames too.
    if (has_relay) {
        LobbyClient lc(url, Dialect::OpenCrown);
        std::mutex mu;
        std::vector<std::string> got;
        lc.set_binary_handler([&](const uint8_t* p, size_t n) {
            std::lock_guard<std::mutex> l(mu);
            got.emplace_back(reinterpret_cast<const char*>(p), n);
        });
        Json h;
        h["proto"] = kLobbyProtocol, h["version"] = kGameNetVersion, h["name"] = "RelayLC", h["account_id"] = "0";
        h["udp_port"] = 40304, h["relay"] = 1;
        uint32_t rh = lc.request("hello", h), rj = 0;
        bool joined = false;
        LobbyMessage m;
        for (int i = 0; i < 300 && !joined; ++i) {
            while (lc.poll(&m))
                if (m.kind == LobbyMessage::Response && m.rid == rh) rj = lc.request("join", jr);
                else if (m.kind == LobbyMessage::Response && m.rid == rj && rj) joined = m.err == 0;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(joined);
        cb.inbox.clear(), cb.bins.clear();
        std::vector<uint8_t> g;
        relay::begin_frame(&g);
        relay::add_record(&g, 0x40, d2, 2);
        cb.s.send_all(ws::encode_frame(ws::kBinary, std::string(g.begin(), g.end()), true));
        CHECK(lc.send_binary(g.data(), g.size()) == true);  // 0x40 -> 0x40: itself, dropped
        std::vector<uint8_t> to_b;
        relay::begin_frame(&to_b);
        relay::add_record(&to_b, 0x20, d1, 5);
        CHECK(lc.send_binary(to_b.data(), to_b.size()));
        cb.pump(300);
        for (int i = 0; i < 100; ++i) {
            {
                std::lock_guard<std::mutex> l(mu);
                if (!got.empty()) break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        std::lock_guard<std::mutex> l(mu);
        CHECK(got.size() == 1 && got[0].size() == 4 + 4 + 2 && uint8_t(got[0][4]) == 0x20);
        CHECK(cb.bins.size() == 1 && cb.bins[0].size() == 4 + 4 + 5 && uint8_t(cb.bins[0][4]) == 0x40);
    }
    ca.close(), cb.close(), cc.close();
}

// Friends (lobby_protocol.md 4.1 / 4.2) between three verified accounts. Ids and secrets are random per run, so reruns
// against the Worker (whose accounts persist) start from scratch.
static void test_friends(const std::string& url) {
    std::mt19937_64 rnd(std::random_device{}() ^ uint64_t(Clock::now().time_since_epoch().count()));
    auto secret = [&] {
        std::string s;
        char t[17];
        for (int i = 0; i < 4; ++i) std::snprintf(t, sizeof t, "%016llx", (unsigned long long)rnd()), s += t;
        return s;
    };
    Identity ia, ib, ic;
    for (Identity* p : {&ia, &ib, &ic}) p->ok = true, p->account_id = rnd() | 1, p->secret = secret();
    const std::string A = u64_str(ia.account_id), B = u64_str(ib.account_id), C = u64_str(ic.account_id);
    auto hello = [&](TestClient& t, const char* name, uint64_t acc, const std::string& sec) {
        Json h;
        h["proto"] = kLobbyProtocol, h["version"] = kGameNetVersion, h["name"] = name, h["account_id"] = u64_str(acc);
        h["udp_port"] = 40100;
        if (!sec.empty()) h["secret"] = sec;
        return t.reply(t.send("hello", h));
    };
    auto req = [](TestClient& t, const std::string& op, const char* k = nullptr, const std::string& v = "") {
        Json b = Json::object();
        if (k) b[k] = v;
        return t.reply(t.send(op, b));
    };
    auto err = [](const Json& r) { return uint32_t(r.get("err").as_int(-1)); };

    TestClient fa(url), fb(url), fc(url), fx(url);
    Json r = hello(fa, "FrA", ia.account_id, ia.secret);  // first verified hello registers the account
    const std::string code_a = r.get("friend_code").as_string();
    CHECK(err(r) == 0 && r.get("verified").as_bool() && code_a.size() == 9 && code_a[4] == '-');
    CHECK(friend_code_normalize(code_a).size() == 8);
    std::string code_b = hello(fb, "FrB", ib.account_id, ib.secret).get("friend_code").as_string();
    std::string code_c = hello(fc, "FrC", ic.account_id, ic.secret).get("friend_code").as_string();
    CHECK(code_b.size() == 9 && code_c.size() == 9 && code_b != code_a && code_c != code_b);
    CHECK(req(fa, "friend_code").get("friend_code").as_string() == code_a);

    // Known account + wrong secret: hello refused (and no hello state); a malformed secret is a bad request.
    CHECK(err(hello(fx, "Evil", ia.account_id, secret())) == 0x80550c07);
    CHECK(err(req(fx, "worlds")) == 0x80550c03);
    CHECK(err(hello(fx, "Evil", ia.account_id, "abc")) == 0x80550c02);
    // No secret: a registered account id is refused (nobody can pose as an account); an unknown one (old builds) works,
    // unverified, friend ops refused; a second hello on the same connection is a bad request.
    CHECK(err(hello(fx, "Evil", ib.account_id, "")) == 0x80550c07);
    r = hello(fx, "Old", rnd() | 1, "");
    CHECK(err(r) == 0 && !r.get("verified").as_bool() && !r.has("friend_code"));
    CHECK(err(hello(fx, "Old", rnd() | 1, "")) == 0x80550c02);
    CHECK(err(req(fx, "friend_list")) == 0x80550c08 && err(req(fx, "friend_request", "code", code_a)) == 0x80550c08);

    // Codes: malformed / own -> bad request, unknown -> not found.
    CHECK(err(req(fa, "friend_request", "code", "K7QF-2M9")) == 0x80550c02);
    CHECK(err(req(fa, "friend_request", "code", "O0O0-1I1I")) == 0x80550c02);
    CHECK(err(req(fa, "friend_request", "code", code_a)) == 0x80550c02);
    std::string unused = code_a == "ZZZZ-ZZZZ" ? "YYYY-YYYY" : "ZZZZ-ZZZZ";
    CHECK(err(req(fa, "friend_request", "code", unused)) == 0x80550c09);

    // A -> B (code in lower case without the dash): pending, B is told; repeating it changes nothing.
    std::string lc;
    for (char ch : code_b)
        if (ch != '-') lc += char(std::tolower(static_cast<unsigned char>(ch)));
    r = req(fa, "friend_request", "code", lc);
    CHECK(err(r) == 0 && r.get("state").as_string() == "pending" && r.get("account_id").as_string() == B &&
          r.get("name").as_string() == "FrB");
    Json ev = fb.event("friend_request");
    CHECK(ev.get("account_id").as_string() == A && ev.get("name").as_string() == "FrA");
    CHECK(req(fa, "friend_request", "code", code_b).get("state").as_string() == "pending");
    r = req(fa, "friend_requests");
    CHECK(r.get("incoming").size() == 0 && r.get("outgoing").size() == 1 &&
          r.get("outgoing").at(0).get("account_id").as_string() == B);
    r = req(fb, "friend_requests");
    CHECK(r.get("incoming").size() == 1 && r.get("incoming").at(0).get("name").as_string() == "FrA" &&
          r.get("incoming").at(0).get("ms").as_int() > 0);
    CHECK(req(fa, "friend_list").get("friends").size() == 0 && req(fb, "friend_list").get("friends").size() == 0);

    // B accepts: A is told, both list each other (online), the request is gone.
    r = req(fb, "friend_accept", "account_id", A);
    CHECK(err(r) == 0 && r.get("account_id").as_string() == A && r.get("online").as_bool());
    CHECK(fa.event("friend_added").get("account_id").as_string() == B);
    CHECK(err(req(fb, "friend_accept", "account_id", A)) == 0x80550c09);
    CHECK(req(fb, "friend_requests").get("incoming").size() == 0);
    r = req(fa, "friend_list");
    CHECK(r.get("friends").size() == 1 && r.get("friends").at(0).get("account_id").as_string() == B &&
          r.get("friends").at(0).get("name").as_string() == "FrB" && r.get("friends").at(0).get("online").as_bool() &&
          !r.get("friends").at(0).has("room_id"));
    CHECK(req(fb, "friend_list").get("friends").at(0).get("account_id").as_string() == A);
    CHECK(req(fa, "friend_request", "code", code_b).get("state").as_string() == "friends");

    // A friend's room shows up in the list (room_id + join_code).
    Json cr;
    cr["world_id"] = 1, cr["max_slot"] = 4, cr["flag_attr"] = int64_t(0x86000000u);
    r = fa.reply(fa.send("create_room", cr));
    const std::string room_code = r.get("room").get("join_code").as_string(), room = r.get("room").get("room_id").as_string();
    r = req(fb, "friend_list");
    CHECK(!room_code.empty() && r.get("friends").at(0).get("join_code").as_string() == room_code &&
          r.get("friends").at(0).get("room_id").as_string() == room);
    // Presence blob (4.3): A publishes its game data; B's list carries it (lower-case hex); bad hex / oversize /
    // unverified refused; "" clears it.
    const std::string blob(0xf0, 'a'), status = "4564";
    auto presence = [](TestClient& t, const std::string& gd, const std::string& st) {
        Json b;
        b["game_data"] = gd;
        if (!st.empty()) b["status"] = st;
        return t.reply(t.send("set_presence", b));
    };
    CHECK(err(presence(fx, blob, "")) == 0x80550c08);
    CHECK(err(presence(fa, "abc", "")) == 0x80550c02 && err(presence(fa, "zz", "")) == 0x80550c02);
    CHECK(err(presence(fa, std::string(0x102, '0'), "")) == 0x80550c02);
    CHECK(err(presence(fa, blob, std::string(0x182, '0'))) == 0x80550c02);
    CHECK(!req(fb, "friend_list").get("friends").at(0).has("game_data"));
    CHECK(err(presence(fa, std::string(0xf0, 'A'), status)) == 0);
    r = req(fb, "friend_list").get("friends").at(0);
    CHECK(r.get("game_data").as_string() == blob && r.get("status").as_string() == status &&
          r.get("room_id").as_string() == room);
    CHECK(err(presence(fa, "", "")) == 0);
    r = req(fb, "friend_list").get("friends").at(0);
    CHECK(!r.has("game_data") && !r.has("status"));
    CHECK(err(req(fa, "leave")) == 0);

    // C -> A, A declines (C's outgoing list empties; declining again: not found).
    CHECK(req(fc, "friend_request", "code", code_a).get("state").as_string() == "pending");
    CHECK(fa.event("friend_request").get("account_id").as_string() == C);
    CHECK(err(req(fa, "friend_decline", "account_id", C)) == 0);
    CHECK(req(fc, "friend_requests").get("outgoing").size() == 0 && req(fa, "friend_requests").get("incoming").size() == 0);
    CHECK(err(req(fa, "friend_decline", "account_id", C)) == 0x80550c09);
    // C -> A again, and A -> C by code before accepting: crossing requests make them friends at once.
    CHECK(req(fc, "friend_request", "code", code_a).get("state").as_string() == "pending");
    CHECK(fa.event("friend_request").get("account_id").as_string() == C);
    CHECK(req(fa, "friend_request", "code", code_c).get("state").as_string() == "friends");
    CHECK(fc.event("friend_added").get("account_id").as_string() == A);
    CHECK(req(fc, "friend_list").get("friends").size() == 1);

    // A removes B: both directions, B is told.
    CHECK(err(req(fa, "friend_remove", "account_id", B)) == 0);
    CHECK(fb.event("friend_removed").get("account_id").as_string() == A);
    CHECK(req(fb, "friend_list").get("friends").size() == 0 && req(fa, "friend_list").get("friends").size() == 1);
    CHECK(err(req(fa, "friend_remove", "account_id", B)) == 0);  // idempotent

    // Presence: C going away -> A gets friend_offline, the list keeps C (offline, last name), its blob is gone.
    CHECK(err(presence(fc, blob, "")) == 0);
    CHECK(req(fa, "friend_list").get("friends").at(0).get("game_data").as_string() == blob);
    fc.close();
    CHECK(fa.event("friend_offline").get("account_id").as_string() == C);
    r = req(fa, "friend_list");
    CHECK(r.get("friends").size() == 1 && !r.get("friends").at(0).get("online").as_bool() &&
          r.get("friends").at(0).get("name").as_string() == "FrC" && !r.get("friends").at(0).has("game_data"));

    // Launcher sessions (net/friends.h): B requests A by code, then A accepts in a second session. The sessions say
    // "presence": false, so they do not announce anyone online.
    FriendsState s = run_friends_session(url, "FrB", ib, {FriendsAction::Request, code_a});
    CHECK(s.ok && s.action_ok && s.code == code_b && s.outgoing.size() == 1 && s.friends.empty());
    CHECK(s.action_msg.find("FrA") != std::string::npos);
    CHECK(fa.event("friend_request").get("account_id").as_string() == B);
    s = run_friends_session(url, "FrA", ia, {FriendsAction::Accept, B});
    CHECK(s.ok && s.action_ok && s.code == code_a && s.incoming.empty() && s.friends.size() == 2);
    bool b_online = false;
    for (const FriendInfo& f : s.friends) b_online |= f.account_id == B && f.online && f.name == "FrB";
    CHECK(b_online);
    s = run_friends_session(url, "FrA", ia, {FriendsAction::Request, unused});
    CHECK(s.ok && !s.action_ok && s.action_msg.find("not found") != std::string::npos);
    Identity wrong = ia;
    wrong.secret = secret();
    s = run_friends_session(url, "FrA", wrong, {});
    CHECK(!s.ok && s.error.find("different secret") != std::string::npos);
    s = run_friends_session("ws://127.0.0.1:1/", "FrA", ia, {});
    CHECK(!s.ok && s.error.find("cannot connect") != std::string::npos);
    fa.close(), fb.close(), fx.close();
}

// Launcher bug reports (net/bug_report.h, lobby_protocol.md 4.4): verified only, 256-char cap, 5 per account a day.
static void test_bug_report(const std::string& url) {
    std::mt19937_64 rnd{uint64_t(std::chrono::steady_clock::now().time_since_epoch().count())};
    Identity id;
    id.ok = true, id.account_id = rnd() | 1;
    for (int i = 0; i < 4; ++i) {
        char h[17];
        std::snprintf(h, sizeof h, "%016llx", (unsigned long long)rnd());
        id.secret += h;
    }
    BugReportResult r = send_bug_report(url, "Rep", id, std::string(257, 'x'), "", "test");
    CHECK(!r.ok && r.msg.find("too long") != std::string::npos);
    for (int i = 0; i < 5; ++i) {
        r = send_bug_report(url, "Rep", id, "bug " + std::to_string(i), "log line\n", "test");
        CHECK(r.ok && r.left == 4 - i);
    }
    r = send_bug_report(url, "Rep", id, "sixth", "", "test");
    CHECK(!r.ok && r.left == 0 && r.msg.find("limit") != std::string::npos);
    Identity none;
    none.error = "x";
    CHECK(!send_bug_report(url, "Rep", none, "t", "", "test").ok);
    const char* tmp = std::getenv("TMPDIR");
    std::string p = std::string(tmp && *tmp ? tmp : "/tmp") + "/dcp_test_bug_" + std::to_string(getpid()) + ".log";
    if (std::FILE* f = std::fopen(p.c_str(), "wb")) {
        std::fputs("first line\nsecond \xc3\xa9 line\nthird line\n", f);
        std::fclose(f);
    }
    CHECK(log_tail_text(p, 1000) == "first line\nsecond ?? line\nthird line\n");
    CHECK(log_tail_text(p, 14) == "third line\n");  // starts on a whole line
    ::unlink(p.c_str());

    // Redaction: secret, long hex, IPv4 (not loopback), others' account ids; ours and short numbers stay.
    Identity me;
    me.account_id = 1234567890123456789ull, me.secret = std::string(64, 'a');
    std::string red = redact_log("hello secret=" + me.secret + " peer 203.0.113.7:3658 lan 192.168.1.20 local "
                                 "127.0.0.1:8787 friend 9876543210987654321 me 1234567890123456789 v2.75.05 "
                                 "hash 0123456789abcdef0123456789abcdef frame 5600\n", me);
    CHECK(red == "hello secret=<secret> peer <ip> lan <ip> local 127.0.0.1:8787 friend <id> me 1234567890123456789 "
                 "v2.75.05 hash <hex> frame 5600\n");
    CHECK(lobby_url_safe_for_secret("wss://lobby.example/") && lobby_url_safe_for_secret("ws://127.0.0.1:8787/") &&
          lobby_url_safe_for_secret("ws://192.168.1.5:8787/") && !lobby_url_safe_for_secret("ws://lobby.example/") &&
          !lobby_url_safe_for_secret("ws://8.8.8.8/"));
}

// identity.ini: created once, read back unchanged, a malformed file is reported and left alone.
static void test_identity() {
    const char* tmp = std::getenv("TMPDIR");
    std::string dir = std::string(tmp && *tmp ? tmp : "/tmp") + "/dcp_test_identity_" + std::to_string(getpid()) + "/sub";
    Identity a = load_identity(dir);
    CHECK(a.ok && (a.account_id & 1) && a.secret.size() == 64);
    Identity b = load_identity(dir);
    CHECK(b.ok && b.account_id == a.account_id && b.secret == a.secret);
    {
        std::FILE* f = std::fopen(a.path.c_str(), "wb");
        std::fputs("account_id = 12\nsecret = xyz\n", f);
        std::fclose(f);
    }
    Identity c = load_identity(dir);
    CHECK(!c.ok && !c.error.empty());
    std::FILE* f = std::fopen(a.path.c_str(), "rb");
    char buf[64] = {};
    size_t n = f ? std::fread(buf, 1, sizeof buf - 1, f) : 0;
    if (f) std::fclose(f);
    CHECK(std::string(buf, n) == "account_id = 12\nsecret = xyz\n");  // not overwritten
    ::unlink(a.path.c_str());
    ::rmdir(dir.c_str());
    ::rmdir(dir.substr(0, dir.size() - 4).c_str());
    CHECK(sha256_hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(friend_code_normalize(" k7qf-2m9x ") == "K7QF2M9X" && friend_code_display("K7QF2M9X") == "K7QF-2M9X");
}

// Seat grace (lobby_protocol.md 1.1): a verified member's closed socket keeps its seat, events are held for it, and
// `resume` on a new socket retakes it. expiry_url: a local lobby with a short grace, for the grace-over half.
static void test_seat_grace(const std::string& url, const std::string& expiry_url) {
    std::mt19937_64 rnd(std::random_device{}() ^ uint64_t(Clock::now().time_since_epoch().count()));
    auto secret = [&] {
        std::string s;
        char t[17];
        for (int i = 0; i < 4; ++i) std::snprintf(t, sizeof t, "%016llx", (unsigned long long)rnd()), s += t;
        return s;
    };
    auto hello = [](TestClient& t, const char* name, uint64_t acc, const std::string& sec, int port) {
        Json h;
        h["proto"] = kLobbyProtocol, h["version"] = kGameNetVersion, h["name"] = name, h["account_id"] = u64_str(acc);
        h["udp_port"] = port;
        if (!sec.empty()) h["secret"] = sec;
        return t.reply(t.send("hello", h)).get("err").as_int();
    };
    auto create = [](TestClient& t) {
        Json cr;
        cr["world_id"] = 1, cr["max_slot"] = 3, cr["flag_attr"] = int64_t(0x86000000u);
        cr["int_attrs"] = Json::array(), cr["bin_internal"] = Json::array(), cr["bin_external"] = Json::array();
        return t.reply(t.send("create_room", cr)).get("room").get("room_id").as_string();
    };
    auto join = [](TestClient& t, const std::string& room) {
        Json j;
        j["room_id"] = room;
        return t.reply(t.send("join", j)).get("member_id").as_int();
    };
    auto resume = [](TestClient& t, const std::string& room, int mid) {
        Json j;
        j["room_id"] = room, j["member_id"] = mid;
        return t.reply(t.send("resume", j));
    };
    const uint64_t A = rnd() | 1, B = rnd() | 1, C = rnd() | 1;
    const std::string sa = secret(), sb = secret();
    {
        TestClient a(url), b(url);
        CHECK(hello(a, "GraceHost", A, sa, 41001) == 0 && hello(b, "GraceGuest", B, sb, 41002) == 0);
        std::string room = create(a);
        CHECK(!room.empty() && join(b, room) == 0x20);
        a.event("member_joined");
        b.close();
        a.pump(300);  // nobody is told
        bool told = false;
        for (const Json& m : a.inbox) told |= m.get("ev").as_string() == "member_left" || m.get("ev").as_string() == "signal_dead";
        CHECK(!told);
        TestClient c(url);
        CHECK(hello(c, "GraceThird", C, secret(), 41003) == 0 && join(c, room) == 0x30);  // the held seat still counts
        TestClient x(url), u(url);
        CHECK(hello(x, "Imposter", rnd() | 1, secret(), 1) == 0);
        CHECK(resume(x, room, 0x20).get("err").as_int() == int32_t(0x80550d0f));
        CHECK(hello(u, "Unverified", 0, "", 1) == 0);
        CHECK(resume(u, room, 0x20).get("err").as_int() == int32_t(0x80550c08));
        TestClient b2(url);
        CHECK(hello(b2, "GraceGuest", B, sb, 41012) == 0);
        Json rs = resume(b2, room, 0x20);
        CHECK(rs.get("err").as_int() == 0 && rs.get("member_id").as_int() == 0x20 && rs.get("room").get("members").size() == 3);
        CHECK(b2.event("member_joined").get("member").get("member_id").as_int() == 0x30);  // held, after the reply
        CHECK(resume(b2, room, 0x20).get("err").as_int() == int32_t(0x80550c06));
        a.inbox.clear();
        Json e;
        e["port"] = 41012;
        b2.reply(b2.send("endpoint", e));
        bool sig = false;
        for (int i = 0; i < 50 && !sig; ++i) {
            a.pump(10);
            for (const Json& m : a.inbox)
                sig |= m.get("ev").as_string() == "signal" && m.get("member_id").as_int() == 0x20 && m.get("port").as_int() == 41012;
        }
        CHECK(sig);
        b2.reply(b2.send("leave", Json::object()));  // an ordinary leave after a resume
        CHECK(a.event("member_left").get("member_id").as_int() == 0x20);
    }
    if (expiry_url.empty()) return;
    TestClient a(expiry_url), b(expiry_url);
    CHECK(hello(a, "GraceHost", A, sa, 41001) == 0 && hello(b, "GraceGuest", B, sb, 41002) == 0);
    std::string room = create(a);
    CHECK(join(b, room) == 0x20);
    a.event("member_joined");
    b.close();
    Json left = a.event("member_left");  // grace (300 ms here) over: a disconnect after all
    CHECK(left.get("member_id").as_int() == 0x20 && left.get("cause").as_int() == 2);
    TestClient b3(expiry_url);
    CHECK(hello(b3, "GraceGuest", B, sb, 41022) == 0 && resume(b3, room, 0x20).get("err").as_int() == int32_t(0x80550d0f));
}

// ---- Shared DCP PC lobby (saulob dialect) ----
// $DCP_SAULOB_TEST_URL=ws://127.0.0.1:8790/ runs this walk against that server's own code run locally
// (`node local/server.js` in its server/lobby). Our ops go out through saulob::to_theirs and come back through
// reply_to_ours / event_to_ours, so the checks read our shapes - exactly what matching2 sees.
namespace sd = dcp::net::saulob;

struct SaulobClient {
    ws::Conn s;
    ws::Reader rd;
    std::vector<Json> inbox;                   // raw text frames
    std::vector<std::string> bins;             // binary frames
    int pongs = 0;
    int seq = 1;
    std::map<int, std::string> ops;            // seq -> our op
    explicit SaulobClient(const std::string& url) {
        std::string err;
        if (!s.open(url, 5000, &err)) std::printf("connect failed: %s\n", err.c_str());
    }
    void close() { s.close(); }
    int send(const std::string& our_op, const Json& ours) {
        sd::Outbound o = sd::to_theirs(our_op, ours);
        Json b = o.body;
        b["op"] = o.op, b["seq"] = seq, ops[seq] = our_op;
        s.send_all(ws::encode_frame(ws::kText, b.dump(), true));
        return seq++;
    }
    int send_raw(Json theirs) {  // already theirs (hello)
        ops[seq] = theirs.get("op").as_string();
        theirs["seq"] = seq;
        s.send_all(ws::encode_frame(ws::kText, theirs.dump(), true));
        return seq++;
    }
    void pump(int ms) {
        auto end = Clock::now() + std::chrono::milliseconds(ms);
        while (Clock::now() < end) {
            if (!s.readable(2)) continue;
            char buf[16384];
            int n = s.recv(buf, sizeof buf);
            if (n <= 0) return;
            rd.feed(buf, size_t(n));
            ws::Opcode op;
            std::string p;
            while (rd.next(&op, &p)) {
                Json j;
                if (op == ws::kBinary) bins.push_back(p);
                else if (op == ws::kText && p == "pong") ++pongs;
                else if (op == ws::kText && Json::parse(p, &j)) inbox.push_back(j);
            }
        }
    }
    // Our reply for seq r (with "err" = the mapped code); null after 2 s.
    Json reply(int r) {
        for (int i = 0; i < 200; ++i) {
            for (size_t k = 0; k < inbox.size(); ++k)
                if (inbox[k].get("re").is_number() && inbox[k].get("re").as_int() == r) {
                    Json raw = inbox[k];
                    inbox.erase(inbox.begin() + long(k));
                    const std::string op = ops[r];
                    Json o = sd::reply_to_ours(op, raw);
                    o["err"] = int64_t(sd::map_error(raw.get("code").as_string(), op));
                    return o;
                }
            pump(10);
        }
        return Json();
    }
    // Next translated event called `ev` (ours); dropped / other events stay or are skipped. Null after 2 s.
    Json event(const std::string& ev) {
        for (int i = 0; i < 200; ++i) {
            for (size_t k = 0; k < inbox.size(); ++k) {
                if (!inbox[k].has("ev")) continue;
                auto t = sd::event_to_ours(inbox[k].get("ev").as_string(), inbox[k]);
                if (t && t->first == ev) {
                    inbox.erase(inbox.begin() + long(k));
                    return t->second;
                }
            }
            pump(10);
        }
        return Json();
    }
};

static std::string dr_frame(const std::string& key_hex, uint16_t member, const std::string& payload) {
    std::vector<uint8_t> key;
    hex_decode(key_hex, &key);
    std::string f = "DR";
    f += char(1), f += char(1);
    for (int i = 0; i < 4; ++i) f += char(key.size() == 16 ? key[size_t(i)] : 0);  // token: key bytes 0..3 (BE u32)
    f += char(member >> 8), f += char(member & 0xff);
    f += std::string("\0\0\0\1", 4);                                               // sequence
    f += char(payload.size() >> 8), f += char(payload.size() & 0xff);
    return f + payload;
}

static void test_saulob(const std::string& url) {
    std::printf("test_lobby: shared lobby walk against %s\n", url.c_str());
    std::mt19937_64 rnd(std::random_device{}() ^ uint64_t(Clock::now().time_since_epoch().count()));
    auto secret = [&] {
        std::string s;
        char t[17];
        for (int i = 0; i < 4; ++i) std::snprintf(t, sizeof t, "%016llx", (unsigned long long)rnd()), s += t;
        return s;
    };
    const std::string host = sd::url_host(url);
    auto hello_of = [&](const char* name, uint64_t acc, const std::string& sec) {
        sd::HelloParams p;
        p.name = name, p.account = acc, p.secret = sec, p.host = host;
        Json h = sd::hello_body(p);
        h["op"] = "hello";
        return h;
    };
    // A uses bit 63 (the shared server knows it without); B and C are below 2^63 like that server's own ids.
    const uint64_t A = rnd() | 0x8000000000000001ull, B = sd::effective_account(rnd() | 1),
                   C = sd::effective_account(rnd() | 1);
    const std::string sa = secret(), sb = secret(), sc = secret();

    SaulobClient a(url), b(url);
    Json r = a.reply(a.send_raw(hello_of("SHost", A, sa)));
    CHECK(r.get("err").as_int() == 0 && r.get("verified").as_bool());
    CHECK(r.get("account_id").as_u64() == sd::effective_account(A) && r.get("friend_code").as_string().size() == 9);
    CHECK(!r.get("your_ip").as_string().empty());
    CHECK(r.get("capabilities").get("relay_supported").as_bool() &&
          r.get("capabilities").get("relay_max_payload").as_int() >= 1200);
    const std::string my_ip = r.get("your_ip").as_string();
    CHECK(b.reply(b.send_raw(hello_of("SGuest", B, sb))).get("err").as_int() == 0);
    {  // the same account with another secret is refused, and a second hello on a socket too
        SaulobClient x(url);
        CHECK(uint32_t(x.reply(x.send_raw(hello_of("SHost", A, secret()))).get("err").as_int()) == 0x80550c07);
        CHECK(a.reply(a.send_raw(hello_of("SHost", A, sa))).get("err").as_int() != 0);
    }
    a.s.send_all(ws::encode_frame(ws::kText, "ping", true));  // text keepalive
    for (int i = 0; i < 100 && !a.pongs; ++i) a.pump(10);
    CHECK(a.pongs == 1);

    // Host creates a room like the game (ours: create_room), with a private attr that must not go out.
    int64_t packed = (34 << 7) | (3 << 5);
    Json cr;
    cr["world_id"] = 1, cr["max_slot"] = 4, cr["flag_attr"] = int64_t(0x86000000u);
    Json ia = Json::array();
    for (int i = 0; i < 7; ++i) ia.push(iattr(0x4c + i, i == 0 ? 5 : 0));
    ia.push(iattr(0x53, packed));
    ia.push(iattr(0x7f01, 1));
    cr["int_attrs"] = ia;
    Json bi = Json::array(), be = Json::array();
    bi.push(attr(0x57, std::string(0x78 * 2, 'a')));
    be.push(attr(0x55, "c0ffee"));
    cr["bin_internal"] = bi, cr["bin_external"] = be, cr["member_bin_internal"] = Json::array();
    r = a.reply(a.send("create_room", cr));
    CHECK(r.get("err").as_int() == 0 && r.get("member_id").as_int() == 0x10);
    Json room = r.get("room");
    const std::string room_id = room.get("room_id").as_string(), code = room.get("join_code").as_string();
    const std::string key = room.get("key").as_string();
    CHECK(!room_id.empty() && code.size() == 6 && key.size() == 32 && room.get("owner").as_int() == 0x10);
    CHECK(room.get("members").size() == 1 && room.get("members").at(0).get("account_id").as_u64() == sd::effective_account(A));
    CHECK(room.get("bin_internal").at(0).get("data").as_string().size() == 0xf0);
    bool priv = false;
    for (const Json& e : room.get("int_attrs").elems()) priv |= e.get("id").as_int() >= 0x7f00;
    CHECK(!priv && room.get("int_attrs").size() == 8);

    // Search: by the game's filter, and by code (the launcher's join code).
    Json s;
    s["world_id"] = 1, s["start"] = 1, s["max"] = 20, s["flag_filter"] = 0, s["flag_attr"] = int64_t(0x64000000);
    Json f = Json::array(), fo;
    fo["id"] = 0x53, fo["op"] = 1, fo["value"] = packed;
    f.push(fo);
    s["filters"] = f;
    r = b.reply(b.send("search", s));
    CHECK(r.get("err").as_int() == 0 && r.get("rooms").size() >= 1);
    bool found = false;
    for (const Json& e : r.get("rooms").elems())
        found |= e.get("room_id").as_string() == room_id && e.get("owner_name").as_string() == "SHost" &&
                 e.get("bin_external").at(0).get("data").as_string() == "c0ffee" && e.get("cur_members").as_int() == 1;
    CHECK(found);
    Json sc2;
    sc2["join_code"] = code;
    r = b.reply(b.send("search", sc2));
    CHECK(r.get("rooms").size() == 1 && r.get("rooms").at(0).get("owner_account_id").as_u64() == sd::effective_account(A));

    // Join by code: member 0x20; the host is told with the guest's account.
    Json jc;
    jc["join_code"] = code;
    r = b.reply(b.send("join", jc));
    CHECK(r.get("err").as_int() == 0 && r.get("member_id").as_int() == 0x20 && r.get("room").get("members").size() == 2);
    CHECK(r.get("room").get("key").as_string() == key);
    Json ev = a.event("member_joined");
    CHECK(ev.get("member").get("member_id").as_int() == 0x20 && ev.get("member").get("account_id").as_u64() == B);
    CHECK(uint32_t(b.reply(b.send("join", jc)).get("err").as_int()) == 0x80550c06);  // already in a room

    // udp: both report a port (+ a LAN candidate from B); each gets the other as a translated `signal` with account.
    Json ea, eb;
    ea["port"] = 40001, ea["bound_port"] = 40001;
    eb["port"] = 40002, eb["bound_port"] = 40002, eb["local_ip"] = "192.168.1.20", eb["local_port"] = 40002;
    CHECK(a.reply(a.send("endpoint", ea)).get("port").as_int() == 40001);
    CHECK(b.reply(b.send("endpoint", eb)).get("port").as_int() == 40002);
    Json sig_a = a.event("signal");
    for (int i = 0; i < 5 && sig_a.get("port").as_int() != 40002; ++i) sig_a = a.event("signal");
    CHECK(sig_a.get("member_id").as_int() == 0x20 && sig_a.get("account_id").as_u64() == B);
    CHECK(sig_a.get("ip").as_string() == my_ip && sig_a.get("port").as_int() == 40002);
    CHECK(sig_a.get("local_ip").as_string() == "192.168.1.20" && sig_a.get("local_port").as_int() == 40002);  // same NAT
    Json sig_b = b.event("signal");
    CHECK(sig_b.get("member_id").as_int() == 0x10 && sig_b.get("account_id").as_u64() == sd::effective_account(A) &&
          sig_b.get("port").as_int() == 40001);

    // Room data: external answers ok, internal fans out to the guest as room_internal_updated.
    Json sx;
    sx["room_id"] = room_id;
    Json ia2 = Json::array();
    ia2.push(iattr(0x4c, 9));
    sx["int_attrs"] = ia2, sx["bin_external"] = Json::array();
    CHECK(a.reply(a.send("set_room_external", sx)).get("err").as_int() == 0);
    Json si;
    si["room_id"] = room_id, si["flag_filter"] = 0, si["flag_attr"] = 0;
    Json bi2 = Json::array();
    bi2.push(attr(0x57, std::string(0x78 * 2, 'b')));
    si["bin_internal"] = bi2;
    CHECK(a.reply(a.send("set_room_internal", si)).get("err").as_int() == 0);
    ev = b.event("room_internal_updated");
    CHECK(ev.get("room_id").as_string() == room_id && ev.get("bin_internal").at(0).get("data").as_string() == std::string(0xf0, 'b'));
    CHECK(uint32_t(b.reply(b.send("set_room_internal", si)).get("err").as_int()) == 0x80550c05);  // not the owner

    // Chat: echoed to the whole room including the sender (our UI shows the echo, so it stays).
    Json ch;
    ch["room_id"] = room_id, ch["text"] = "  hello\x01 room  ";
    CHECK(a.reply(a.send("chat", ch)).get("err").as_int() == 0);
    ev = b.event("chat");
    CHECK(ev.get("member_id").as_int() == 0x10 && ev.get("account_id").as_u64() == sd::effective_account(A) &&
          ev.get("name").as_string() == "SHost" && ev.get("text").as_string().find("hello") != std::string::npos);
    CHECK(a.event("chat").get("member_id").as_int() == 0x10);
    // Presence (friends' "join" data) and friends: accepted by the shared server's own friend list.
    Json pr;
    pr["game_data"] = "aabb", pr["status"] = "cc";
    CHECK(a.reply(a.send("set_presence", pr)).get("err").as_int() == 0);
    Json pc;
    pc["game_data"] = "";  // Toolkit2 "clear presence"
    CHECK(b.reply(b.send("set_presence", pc)).get("err").as_int() == 0);
    CHECK(b.reply(b.send("friend_list", Json::object())).get("err").as_int() == 0);
    CHECK(b.reply(b.send("worlds", Json::object())).get("worlds").at(0).get("world_id").as_int() == 1);

    // A LobbyClient in the saulob dialect joins as a third member: envelope, binary frames both ways.
    LobbyClient lc(url, Dialect::Saulob);
    std::vector<std::string> lc_bins;
    std::mutex lc_mu;
    lc.set_binary_handler([&](const uint8_t* p, size_t n) {
        std::lock_guard<std::mutex> lk(lc_mu);
        lc_bins.emplace_back(reinterpret_cast<const char*>(p), n);
    });
    auto lc_wait = [&](uint32_t rid, const std::string& our_op) {
        LobbyMessage m;
        for (int i = 0; i < 300; ++i) {
            while (lc.poll(&m))
                if (m.kind == LobbyMessage::Response && m.rid == rid) {
                    Json o = sd::reply_to_ours(our_op, m.body);
                    o["err"] = int64_t(m.err);
                    return o;
                }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return Json();
    };
    Json lh = hello_of("SThird", C, sc);  // already theirs
    Json lr = lc_wait(lc.request("hello", lh), "hello");
    CHECK(lr.get("err").as_int() == 0 && lr.get("code").as_string() == "ok" && lr.get("account_id").as_u64() == C);
    sd::Outbound jo = sd::to_theirs("join", jc);
    lr = lc_wait(lc.request(jo.op, jo.body), "join");
    CHECK(lr.get("err").as_int() == 0 && lr.get("member_id").as_int() == 0x30);
    sd::Outbound eo = sd::to_theirs("endpoint", ea);
    eo.body["port"] = 40003;
    CHECK(lc_wait(lc.request(eo.op, eo.body), "endpoint").get("err").as_int() == 0);
    const std::string payload = std::string("DN\x01\x05", 4) + std::string(12, '\x11');  // a PING-sized 'DN' datagram
    a.s.send_all(ws::encode_frame(ws::kBinary, dr_frame(key, 0x30, payload), true));  // host -> third via relay
    bool got_bin = false;
    for (int i = 0; i < 200 && !got_bin; ++i) {
        {
            std::lock_guard<std::mutex> lk(lc_mu);
            for (const std::string& fb : lc_bins)
                got_bin |= fb.size() == 16 + payload.size() && fb.substr(0, 4) == std::string("DR\x01\x01", 4) &&
                           uint8_t(fb[8]) == 0 && uint8_t(fb[9]) == 0x10 && fb.substr(16) == payload;  // sender 0x10
        }
        LobbyMessage m;
        while (lc.poll(&m)) {}
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(got_bin);
    const std::string fr = dr_frame(key, 0x10, payload);
    CHECK(lc.send_binary(reinterpret_cast<const uint8_t*>(fr.data()), fr.size()));  // third -> host
    for (int i = 0; i < 200 && a.bins.empty(); ++i) a.pump(10);
    CHECK(a.bins.size() == 1 && a.bins[0].size() == fr.size() && uint8_t(a.bins[0][9]) == 0x30 &&
          a.bins[0].substr(16) == payload);
    lc.check_link();  // text "ping" probe: the "pong" must count as traffic (no drop after 5 s)
    std::this_thread::sleep_for(std::chrono::milliseconds(5600));
    CHECK(lc.connected());
    {
        LobbyMessage m;
        bool lost = false;
        while (lc.poll(&m)) lost |= m.kind == LobbyMessage::Lost || m.kind == LobbyMessage::Down;
        CHECK(!lost);
    }

    // Owner leaves: B becomes owner; owner change comes before the peer going and the member leaving.
    a.pump(100), b.pump(100);
    a.inbox.clear(), b.inbox.clear();
    Json lv;
    lv["room_id"] = room_id;
    CHECK(a.reply(a.send("leave", lv)).get("err").as_int() == 0);
    b.pump(200);
    std::vector<std::string> order;
    for (const Json& m : b.inbox)
        if (m.has("ev")) order.push_back(m.get("ev").as_string());
    ev = b.event("owner_changed");
    CHECK(ev.get("prev").as_int() == 0x10 && ev.get("new").as_int() == 0x20);
    CHECK(b.event("signal_dead").get("member_id").as_int() == 0x10);
    ev = b.event("member_left");
    CHECK(ev.get("member_id").as_int() == 0x10 && ev.get("cause").as_int() == 0);
    auto at = [&](const char* e) { return std::find(order.begin(), order.end(), e) - order.begin(); };
    CHECK(at("room.owner") < at("peer.gone") && at("peer.gone") < at("room.member_left") &&
          at("room.member_left") < long(order.size()));

    // Reconnect + room.resume: B's socket drops without a leave; a new socket says hello and retakes seat 0x20.
    b.close();
    SaulobClient b2(url);
    CHECK(b2.reply(b2.send_raw(hello_of("SGuest", B, sb))).get("err").as_int() == 0);
    Json rs;
    rs["room_id"] = room_id, rs["member_id"] = 0x20;
    r = b2.reply(b2.send("resume", rs));
    CHECK(r.get("err").as_int() == 0 && r.get("member_id").as_int() == 0x20 && r.get("room").get("key").as_string() == key);
    CHECK(r.get("room").get("owner").as_int() == 0x20 && r.get("room").get("members").size() == 2);
    Json sg = b2.event("signal");  // a fresh peer event for the third member
    CHECK(sg.get("member_id").as_int() == 0x30 && sg.get("account_id").as_u64() == C && sg.get("port").as_int() == 40003);
    CHECK(uint32_t(b2.reply(b2.send("resume", rs)).get("err").as_int()) == 0x80550c06);  // in_room
    {
        SaulobClient x(url);
        CHECK(x.reply(x.send_raw(hello_of("SOther", rnd() | 1, secret()))).get("err").as_int() == 0);
        CHECK(uint32_t(x.reply(x.send("resume", rs)).get("err").as_int()) == 0x80550d0f);  // not its seat
    }
    CHECK(b2.reply(b2.send("leave", lv)).get("err").as_int() == 0);
    sd::Outbound lo = sd::to_theirs("leave", lv);
    CHECK(lc_wait(lc.request(lo.op, lo.body), "leave").get("err").as_int() == 0);
    CHECK(b2.reply(b2.send("join", jc)).get("err").as_int() == int32_t(0x80550d0f));  // room ended with its last member

    // Launcher tools in this dialect: friends session (request by code, accept) and the connection test.
    Identity ida, idb;
    ida.ok = idb.ok = true;
    ida.account_id = A, ida.secret = sa, idb.account_id = B, idb.secret = sb;
    FriendsState fa = run_friends_session(url, "SHost", ida, {}, Dialect::Saulob);
    CHECK(fa.ok && fa.code.size() == 9);
    FriendsState fb = run_friends_session(url, "SGuest", idb, {FriendsAction::Request, fa.code}, Dialect::Saulob);
    CHECK(fb.ok && fb.action_ok && fb.outgoing.size() == 1);
    fa = run_friends_session(url, "SHost", ida, {FriendsAction::Accept, u64_str(B)}, Dialect::Saulob);
    CHECK(fa.ok && fa.action_ok && fa.friends.size() == 1 && fa.friends[0].account_id == u64_str(B));
    fa = run_friends_session(url, "SHost", ida, {FriendsAction::Request, "ZZZZ-ZZZZ"}, Dialect::Saulob);
    CHECK(fa.ok && !fa.action_ok);
    fb = run_friends_session(url, "SGuest", idb, {FriendsAction::Remove, u64_str(sd::effective_account(A))}, Dialect::Saulob);
    CHECK(fb.ok && fb.action_ok && fb.friends.empty());
    setenv("DCP_STUN", "0", 1);
    OnlineCheck oc = run_online_check(url, "SHost", false, 40050, Dialect::Saulob, ida);
    CHECK(oc.lobby_ok && !oc.your_ip.empty() && oc.relay_supported && !oc.clean_online_required);
    Identity none;
    CHECK(!run_online_check(url, "SHost", false, 40050, Dialect::Saulob, none).lobby_ok);

    lc.set_binary_handler(nullptr);  // the handler points at this frame's locals
    lc.shut_down();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
}

int main() {
    if (const char* su = std::getenv("DCP_SAULOB_TEST_URL"); su && *su) {
        test_saulob(su);
        std::printf(g_fail ? "test_lobby (shared lobby): %d failure(s)\n" : "test_lobby (shared lobby): all passed\n", g_fail);
        if (g_fail) return 1;
    } else {
        std::printf("test_lobby: shared lobby walk skipped (DCP_SAULOB_TEST_URL not set)\n");
    }
    const char* ext_url = std::getenv("DCP_LOBBY_TEST_URL");
    std::unique_ptr<LobbyServer> srv;
    std::atomic<bool> stop{false};
    std::thread th;
    std::string url;
    if (ext_url && *ext_url) {
        url = ext_url;
        std::printf("test_lobby: external lobby %s\n", url.c_str());
    } else {
        LobbyServerOptions o;
        o.port = 0;
        o.verbose = std::getenv("LOBBY_VERBOSE") != nullptr;
        srv.reset(new LobbyServer(o));
        CHECK(srv->listening());
        th = std::thread([&] { srv->run(&stop); });
        url = "ws://127.0.0.1:" + std::to_string(srv->port()) + "/";
    }

    TestClient a(url), b(url);
    Json h;
    h["proto"] = kLobbyProtocol, h["version"] = kGameNetVersion, h["name"] = "Host", h["account_id"] = "1001";
    h["udp_port"] = 40001;
    Json r = a.reply(a.send("hello", h));
    CHECK(r.get("err").as_int() == 0 && r.get("account_id").as_string() == "1001");
    CHECK(r.get("worlds").size() == 1 && r.get("worlds").at(0).get("world_id").as_int() == 1);
    h["name"] = "Guest", h["account_id"] = "1002", h["udp_port"] = 40002;
    r = b.reply(b.send("hello", h));
    // Locally the lobby sees loopback; a deployed one sees our public address, so take what it reports.
    const std::string my_ip = srv ? std::string("127.0.0.1") : r.get("your_ip").as_string();
    CHECK(r.get("err").as_int() == 0 && !my_ip.empty() && r.get("your_ip").as_string() == my_ip);
    Json bad;
    bad["proto"] = 99;
    TestClient c(url);
    CHECK(c.reply(c.send("hello", bad)).get("err").as_int() != 0);
    CHECK(c.reply(c.send("worlds", Json::object())).get("err").as_int() != 0);  // no hello

    // Host creates a room like the game (net.md 3.2): 8 int attrs, 0x53 packed with version 34 in bits 13:7.
    int64_t packed = (34 << 7) | (3 << 5);
    Json cr;
    cr["world_id"] = 1, cr["max_slot"] = 4, cr["flag_attr"] = int64_t(0x86000000u);
    Json ia = Json::array();
    for (int i = 0; i < 7; ++i) ia.push(iattr(0x4c + i, i == 0 ? 5 : 0));
    ia.push(iattr(0x53, packed));
    cr["int_attrs"] = ia;
    Json bi = Json::array(), be = Json::array();
    bi.push(attr(0x57, std::string(0x78 * 2, 'a')));
    be.push(attr(0x55, "c0ffee"));
    cr["bin_internal"] = bi, cr["bin_external"] = be;
    r = a.reply(a.send("create_room", cr));
    CHECK(r.get("err").as_int() == 0 && r.get("member_id").as_int() == 0x10);
    Json room = r.get("room");
    std::string room_id = room.get("room_id").as_string(), code = room.get("join_code").as_string();
    CHECK(!room_id.empty() && code.size() == 6 && room.get("owner").as_int() == 0x10);
    CHECK(room.get("members").size() == 1 && room.get("bin_internal").at(0).get("data").as_string().size() == 0xf0);

    // Search: version filter matches, a wrong one does not; join code finds it too.
    Json s;
    s["world_id"] = 1, s["start"] = 1, s["max"] = 20, s["flag_filter"] = 0, s["flag_attr"] = int64_t(0x64000000);
    Json f = Json::array(), fo;
    fo["id"] = 0x53, fo["op"] = 1, fo["value"] = packed;
    f.push(fo);
    s["filters"] = f;
    r = b.reply(b.send("search", s));
    CHECK(r.get("err").as_int() == 0 && r.get("rooms").size() == 1);
    Json ext = r.get("rooms").at(0);
    CHECK(ext.get("room_id").as_string() == room_id && ext.get("owner_name").as_string() == "Host");
    CHECK(ext.get("bin_external").at(0).get("data").as_string() == "c0ffee" && ext.get("cur_members").as_int() == 1);
    Json f2 = Json::array(), fo2 = fo;
    fo2["value"] = packed + (1 << 7);
    f2.push(fo2);
    s["filters"] = f2;
    CHECK(b.reply(b.send("search", s)).get("rooms").size() == 0);
    Json fl = Json::array(), lo;
    lo["id"] = 0x4c, lo["op"] = 6, lo["value"] = 5;  // GE
    fl.push(lo);
    s["filters"] = fl;
    CHECK(b.reply(b.send("search", s)).get("rooms").size() == 1);
    lo["op"] = 5;  // GT
    fl = Json::array();
    fl.push(lo);
    s["filters"] = fl;
    CHECK(b.reply(b.send("search", s)).get("rooms").size() == 0);
    Json sc;
    sc["join_code"] = code;
    CHECK(b.reply(b.send("search", sc)).get("rooms").size() == 1);

    // Join by id: member 0x20, host sees member_joined, both get each other's endpoint.
    Json j;
    j["room_id"] = room_id;
    r = b.reply(b.send("join", j));
    CHECK(r.get("err").as_int() == 0 && r.get("member_id").as_int() == 0x20 && r.get("room").get("members").size() == 2);
    Json ev = a.event("member_joined");
    CHECK(ev.get("member").get("member_id").as_int() == 0x20 && ev.get("member").get("name").as_string() == "Guest");
    Json sa = a.event("signal"), sb = b.event("signal");
    CHECK(sa.get("member_id").as_int() == 0x20 && sa.get("port").as_int() == 40002 && sa.get("ip").as_string() == my_ip);
    CHECK(sb.get("member_id").as_int() == 0x10 && sb.get("port").as_int() == 40001);
    Json ep;
    ep["port"] = 40011;  // endpoint update (real bound port) re-signals the room
    CHECK(a.reply(a.send("endpoint", ep)).get("port").as_int() == 40011);
    CHECK(b.event("signal").get("port").as_int() == 40011);
    CHECK(b.reply(b.send("join", j)).get("err").as_int() != 0);  // already in a room

    // Room data internal fans out to the other members.
    Json si;
    si["room_id"] = room_id, si["flag_filter"] = 0, si["flag_attr"] = 0;
    Json bi2 = Json::array();
    bi2.push(attr(0x57, std::string(0x78 * 2, 'b')));
    si["bin_internal"] = bi2;
    CHECK(a.reply(a.send("set_room_internal", si)).get("err").as_int() == 0);
    ev = b.event("room_internal_updated");
    CHECK(ev.get("bin_internal").at(0).get("data").as_string() == std::string(0xf0, 'b'));
    Json sx;
    sx["room_id"] = room_id;
    Json ia2 = Json::array();
    ia2.push(iattr(0x4c, 9));
    sx["int_attrs"] = ia2;
    CHECK(a.reply(a.send("set_room_external", sx)).get("err").as_int() == 0);
    Json sc2;
    sc2["join_code"] = code;
    r = c.reply(c.send("search", sc2));  // c never said hello: refused
    CHECK(r.get("err").as_int() != 0);

    // Friend ops need a verified account (hello with a secret, see the friends block below).
    CHECK(uint32_t(b.reply(b.send("friend_list", Json::object())).get("err").as_int()) == 0x80550c08);

    // Owner leaves: B becomes owner (0x20) and sees owner_changed + member_left; then B leaves and the room is gone.
    CHECK(a.reply(a.send("leave", j)).get("err").as_int() == 0);
    ev = b.event("owner_changed");
    CHECK(ev.get("prev").as_int() == 0x10 && ev.get("new").as_int() == 0x20);
    CHECK(b.event("member_left").get("member_id").as_int() == 0x10);
    CHECK(b.reply(b.send("leave", j)).get("err").as_int() == 0);
    sc["join_code"] = code;
    CHECK(a.reply(a.send("search", sc)).get("rooms").size() == 0);
    r = a.reply(a.send("join", j));
    CHECK(uint32_t(r.get("err").as_int()) == 0x80550d0f);

    // Disconnect while in a room = leave.
    r = a.reply(a.send("create_room", cr));
    std::string room2 = r.get("room").get("room_id").as_string();
    j["room_id"] = room2;
    CHECK(b.reply(b.send("join", j)).get("err").as_int() == 0);
    a.close();
    ev = b.event("owner_changed");
    CHECK(ev.get("new").as_int() == 0x20);

    // Game-side client (singleton; URL from DCP_LOBBY).
    setenv("DCP_LOBBY", url.c_str(), 1);
    LobbyClient& lc = LobbyClient::instance();
    Json lh;
    lh["proto"] = kLobbyProtocol, lh["name"] = "Third", lh["account_id"] = "1003";
    uint32_t rid = lc.request("hello", lh);
    uint32_t rid2 = lc.request("worlds", Json::object());
    LobbyMessage m;
    bool got1 = false, got2 = false;
    for (int i = 0; i < 300 && !(got1 && got2); ++i) {
        while (lc.poll(&m))
            if (m.kind == LobbyMessage::Response) {
                if (m.rid == rid) got1 = m.err == 0 && m.body.get("account_id").as_string() == "1003";
                if (m.rid == rid2) got2 = m.err == 0 && m.body.get("worlds").at(0).get("rooms").as_int() == 1;
            }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(got1 && got2 && lc.connected());

    // Launcher "Test connection" against the same lobby (STUN/UPnP off: no real network in this test).
    setenv("DCP_STUN", "0", 1);
    OnlineCheck oc = run_online_check(url, "Checker", false, 40050);
    CHECK(oc.lobby_ok && !oc.your_ip.empty() && !oc.stun_ok && !oc.upnp_tried);
    OnlineCheck down = run_online_check("ws://127.0.0.1:1/", "Checker", false, 40050);
    CHECK(!down.lobby_ok && down.verdict.find("unreachable") != std::string::npos);

    test_friends(url);
    test_chat(url);
    test_relay(url, !std::getenv("DCP_LOBBY_TEST_NO_RELAY"));
    if (srv) {  // an older lobby: no relay op at all
        LobbyServerOptions o;
        o.port = 0, o.relay = false, o.verbose = std::getenv("LOBBY_VERBOSE") != nullptr;
        LobbyServer old(o);
        std::atomic<bool> stop3{false};
        std::thread th3([&] { old.run(&stop3); });
        test_relay("ws://127.0.0.1:" + std::to_string(old.port()) + "/", false);
        stop3 = true;
        th3.join();
    }
    test_bug_report(url);
    test_identity();
    {
        std::unique_ptr<LobbyServer> short_grace;
        std::atomic<bool> stop2{false};
        std::thread th2;
        std::string url2;
        if (srv) {
            LobbyServerOptions o;
            o.port = 0, o.grace_ms = 300, o.verbose = std::getenv("LOBBY_VERBOSE") != nullptr;
            short_grace.reset(new LobbyServer(o));
            th2 = std::thread([&] { short_grace->run(&stop2); });
            url2 = "ws://127.0.0.1:" + std::to_string(short_grace->port()) + "/";
        }
        test_seat_grace(url, url2);
        stop2 = true;
        if (th2.joinable()) th2.join();
    }
    if (srv) {
        // LobbyClient reconnect: the lobby goes away and comes back on the same port. Lost, then Back; a request made
        // meanwhile waits until resume_traffic() and is answered on the new socket.
        uint16_t port = srv->port();
        stop = true;
        th.join();
        srv.reset();
        auto lost = Clock::now();
        bool got_lost = false;
        for (int i = 0; i < 300 && !got_lost; ++i) {
            while (lc.poll(&m)) got_lost |= m.kind == LobbyMessage::Lost;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(got_lost);
        uint32_t waiting = lc.request("worlds", Json::object());
        LobbyServerOptions o;
        o.port = port, o.verbose = std::getenv("LOBBY_VERBOSE") != nullptr;
        for (int i = 0; i < 50 && (!srv || !srv->listening()); ++i) {
            srv.reset(new LobbyServer(o));
            if (!srv->listening()) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        CHECK(srv->listening());
        stop = false;
        th = std::thread([&] { srv->run(&stop); });
        bool back = false, early = false, answered = false;
        uint32_t rh = 0;
        for (int i = 0; i < 1500 && !answered; ++i) {
            while (lc.poll(&m)) {
                if (m.kind == LobbyMessage::Back) {
                    back = true;
                    rh = lc.request("hello", lh, true);
                } else if (m.kind == LobbyMessage::Response && m.rid == rh && rh) {
                    CHECK(m.err == 0);
                    lc.resume_traffic();
                } else if (m.kind == LobbyMessage::Response && m.rid == waiting) {
                    early |= !back || !rh;
                    answered = m.err == 0;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(back && answered && !early && lc.connected());
        CHECK(Clock::now() - lost < std::chrono::seconds(15));
    }

    // JSON round trip details used by the protocol (u64 ids as strings, escapes).
    Json x;
    CHECK(Json::parse("{\"a\":\"18446744073709551615\",\"b\":[1,-2,3.5],\"c\":\"q\\\"\\u00e9\"}", &x));
    CHECK(x.get("a").as_u64() == 18446744073709551615ull && x.get("b").at(1).as_int() == -2);
    CHECK(x.get("c").as_string() == "q\"\xc3\xa9");
    CHECK(!Json::parse("{\"a\":}", &x));

    stop = true;
    if (th.joinable()) th.join();
    std::printf(g_fail ? "test_lobby: %d failure(s)\n" : "test_lobby: all passed\n", g_fail);
    return g_fail ? 1 : 0;
}
