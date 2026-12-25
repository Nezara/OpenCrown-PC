// Player controllers: input.ini values and the saved choices + connected controllers -> player map
// (tools/common/pad_assign.h).
#include <cstdio>
#include <string>
#include <vector>

#include "../tools/common/pad_assign.h"

using namespace dcp::padassign;

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

static Choice kind(Kind k) { Choice c; c.kind = k; return c; }
static Choice pad(const char* guid, int ordinal, uint16_t vid = 0, uint16_t pid = 0) {
    Choice c;
    c.kind = Kind::Pad, c.guid = guid, c.ordinal = ordinal, c.vid = vid, c.pid = pid, c.name = "Saved pad";
    return c;
}
static bool is(const Slots& s, int p0, int p1, int p2, int p3, int kb) {
    return s.pad[0] == p0 && s.pad[1] == p1 && s.pad[2] == p2 && s.pad[3] == p3 && s.keyboard == kb;
}

int main() {
    const Device xbox{"03000000aaaa", 0x045e, 0x02ea, "Xbox"}, ds4{"03000000bbbb", 0x054c, 0x09cc, "DS4"},
        ds4_bt{"05000000bbbb", 0x054c, 0x09cc, "DS4"}, sw{"03000000cccc", 0x057e, 0x2009, "Switch Pro"};

    // All Auto = the old rule: controller k -> player k + 1, keyboard with player 1, first four only.
    Choice a[kPlayers];
    CHECK(all_auto(a));
    CHECK(is(resolve(a, {}), -1, -1, -1, -1, 0));
    Slots s = resolve(a, {});
    CHECK(s.present(0) && !s.present(1) && !s.present(2) && !s.present(3));
    s = resolve(a, {xbox});
    CHECK(is(s, 0, -1, -1, -1, 0) && !s.present(1));
    s = resolve(a, {xbox, ds4, sw});
    CHECK(is(s, 0, 1, 2, -1, 0) && s.present(2) && !s.present(3));
    CHECK(is(resolve(a, {xbox, ds4, sw, xbox, ds4}), 0, 1, 2, 3, 0));

    // Player 1 keyboard only: the first controller is player 2 (the asked-for couch setup).
    Choice k[kPlayers];
    k[0] = kind(Kind::Keyboard);
    CHECK(!all_auto(k));
    s = resolve(k, {xbox, ds4});
    CHECK(is(s, -1, 0, 1, -1, 0) && s.present(1) && s.present(2));

    // Keyboard on player 2: player 1 keeps the first controller, player 2 has no controller and is present.
    Choice k2[kPlayers];
    k2[1] = kind(Kind::Keyboard);
    s = resolve(k2, {xbox, ds4});
    CHECK(is(s, 0, -1, 1, -1, 1) && s.present(1) && s.present(2) && !s.present(3));
    CHECK(resolve(k2, {}).present(1));

    // None skips a player; player 1 cannot be None.
    Choice n[kPlayers];
    n[0] = kind(Kind::None), n[1] = kind(Kind::None);
    s = resolve(n, {xbox, ds4});
    CHECK(is(s, 0, -1, 1, -1, 0) && !s.present(1));

    // A chosen controller keeps its player whatever the order; Auto players share the rest.
    Choice c[kPlayers];
    c[0] = pad("03000000bbbb", 1), c[2] = pad("03000000cccc", 1);
    CHECK(is(resolve(c, {xbox, ds4, sw}), 1, 0, 2, -1, 0));
    CHECK(is(resolve(c, {sw, ds4, xbox}), 1, 2, 0, -1, 0));
    // Unplugged: that player is Auto (flagged), and nobody else moves if no spare controller exists.
    s = resolve(c, {sw});
    CHECK(is(s, -1, -1, 0, -1, 0) && s.missing[0] && !s.missing[2]);
    s = resolve(c, {xbox, sw});
    CHECK(is(s, 0, -1, 1, -1, 0) && s.missing[0]);
    // Plugged back in (hot-plug re-resolve): the chosen player again.
    CHECK(is(resolve(c, {xbox, sw, ds4}), 2, 0, 1, -1, 0));

    // Two identical controllers: the position among them picks one. With one left, the player saved as the first
    // has it; a lone "second" still finds it.
    Choice t[kPlayers];
    t[0] = pad("03000000aaaa", 2), t[1] = pad("03000000aaaa", 1);
    CHECK(is(resolve(t, {xbox, ds4, xbox}), 2, 0, 1, -1, 0));
    s = resolve(t, {ds4, xbox});
    CHECK(is(s, 0, 1, -1, -1, 0) && s.missing[0] && !s.missing[1]);
    Choice t2[kPlayers];
    t2[1] = pad("03000000aaaa", 2);
    CHECK(is(resolve(t2, {xbox}), -1, 0, -1, -1, 0));
    CHECK(ordinal_of({xbox, ds4, xbox}, 2) == 2 && ordinal_of({xbox, ds4, xbox}, 1) == 1);

    // Same model over another connection (GUID differs): matched by vendor:product; an exact match wins.
    Choice b[kPlayers];
    b[1] = pad("03000000bbbb", 1, 0x054c, 0x09cc);
    CHECK(is(resolve(b, {xbox, ds4_bt}), 0, 1, -1, -1, 0));
    CHECK(is(resolve(b, {ds4_bt, ds4}), 0, 1, -1, -1, 0));
    b[1].vid = b[1].pid = 0;  // nothing to compare: not a match
    CHECK(resolve(b, {xbox, ds4_bt}).missing[1]);

    // A controller in use stays with its player (held = what each player had). Two of one model: the first drops out
    // and comes back last in the list.
    Choice w[kPlayers];
    w[0] = pad("03000000aaaa", 1), w[1] = pad("03000000aaaa", 2);
    CHECK(is(resolve(w, {xbox, xbox}), 0, 1, -1, -1, 0));
    const int second_only[kPlayers] = {-1, 0, -1, -1};
    s = resolve(w, {xbox}, second_only);
    CHECK(is(s, -1, 0, -1, -1, 0) && s.missing[0] && !s.missing[1] && s.present(1));
    CHECK(is(resolve(w, {xbox, xbox}, second_only), 1, 0, -1, -1, 0));
    // An Auto player's controller is not taken for the player whose saved one is gone, same model or not.
    Choice v[kPlayers];
    v[0] = pad("03000000bbbb", 1);
    s = resolve(v, {xbox}, second_only);
    CHECK(is(s, -1, 0, -1, -1, 0) && s.missing[0]);
    CHECK(is(resolve(v, {xbox, ds4}, second_only), 1, 0, -1, -1, 0));
    v[0] = pad("03000000aaaa", 1);
    CHECK(is(resolve(v, {xbox}, second_only), -1, 0, -1, -1, 0));
    // A stand-in is kept while the saved controller is away and given back when it returns.
    Choice u[kPlayers];
    u[0] = kind(Kind::Keyboard), u[1] = pad("03000000bbbb", 1);
    CHECK(is(resolve(u, {xbox}, second_only), -1, 0, -1, -1, 0));
    CHECK(is(resolve(u, {xbox, ds4}, second_only), -1, 1, 0, -1, 0));
    // Keyboard / None never keep one, and an index out of range is ignored.
    const int bad[kPlayers] = {0, 7, -1, -1};
    CHECK(is(resolve(u, {xbox}, bad), -1, 0, -1, -1, 0));

    // Hand-edited duplicates: the first player keeps the device.
    Choice d[kPlayers];
    d[0] = kind(Kind::Keyboard), d[1] = kind(Kind::Keyboard), d[2] = pad("03000000aaaa", 1), d[3] = pad("03000000aaaa", 1);
    s = resolve(d, {xbox, ds4});
    CHECK(is(s, -1, 1, 0, -1, 0));

    // assign: picking a device moves it.
    Choice m[kPlayers];
    assign(m, 0, kind(Kind::Keyboard));
    assign(m, 1, choice_for({xbox, ds4}, 1));
    assign(m, 2, kind(Kind::Keyboard));
    CHECK(m[0].kind == Kind::Auto && m[2].kind == Kind::Keyboard && m[1].kind == Kind::Pad);
    assign(m, 3, choice_for({xbox, ds4}, 1));
    CHECK(m[1].kind == Kind::Auto && m[3].guid == "03000000bbbb" && m[3].ordinal == 1 && m[3].vid == 0x054c);
    assign(m, 0, kind(Kind::None));
    CHECK(m[0].kind == Kind::Auto);
    assign(m, 1, kind(Kind::None)), assign(m, 2, kind(Kind::None));  // None is not a device: several players may have it
    CHECK(m[1].kind == Kind::None && m[2].kind == Kind::None);

    // input.ini values.
    CHECK(format_choice(Choice{}) == "auto" && format_choice(kind(Kind::Keyboard)) == "keyboard");
    CHECK(format_choice(kind(Kind::None)) == "none");
    Choice f = choice_for({xbox, ds4, xbox}, 2);
    f.name = "Pad #2, wired";
    const std::string text = format_choice(f);
    CHECK(text == "pad 03000000aaaa 2 045e:02ea Pad  2  wired");
    const Choice r = parse_choice(text);
    CHECK(r.kind == Kind::Pad && r.guid == f.guid && r.ordinal == 2 && r.vid == 0x045e && r.pid == 0x02ea);
    CHECK(r.name == "Pad  2  wired");
    CHECK(parse_choice("keyboard").kind == Kind::Keyboard && parse_choice("none").kind == Kind::None);
    CHECK(parse_choice("auto").kind == Kind::Auto && parse_choice("").kind == Kind::Auto);
    CHECK(parse_choice("pad").kind == Kind::Auto && parse_choice("something").kind == Kind::Auto);
    int slot = -1;
    CHECK(is_player_key("player1", &slot) && slot == 0 && is_player_key("player4", &slot) && slot == 3);
    CHECK(!is_player_key("player5") && !is_player_key("player0") && !is_player_key("player") && !is_player_key("players"));

    std::printf(g_fail ? "pad_assign: %d failed\n" : "pad_assign: ok\n", g_fail);
    return g_fail != 0;
}
