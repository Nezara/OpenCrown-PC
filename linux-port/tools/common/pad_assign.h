// Player controllers: which device each local player (1-4) uses. The launcher writes the choices to input.ini as
// "playerN = ..." lines (none when every player is Auto) and dcp_run resolves them against the connected controllers.
// No SDL here, so tests can use it.
//   auto | keyboard | none | pad <guid> <ordinal> <vid:pid> <name>
// ordinal = 1-based position among connected controllers with the same GUID (two identical pads).
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <string>
#include <vector>

namespace dcp::padassign {

constexpr int kPlayers = 4;

enum class Kind { Auto, Keyboard, None, Pad };

struct Choice {
    Kind kind = Kind::Auto;
    std::string guid;  // SDL GUID, 32 hex digits
    int ordinal = 1;
    uint16_t vid = 0, pid = 0;
    std::string name;  // for display while it is unplugged
    bool operator==(const Choice&) const = default;
};

struct Device {  // a connected controller, in SDL order
    std::string guid;
    uint16_t vid = 0, pid = 0;
    std::string name;
};

struct Slots {
    int pad[kPlayers] = {-1, -1, -1, -1};  // index into the device list, -1 = no controller
    int keyboard = 0;                      // the player keyboard + mouse drives
    bool missing[kPlayers] = {};           // the saved controller is not connected: treated as Auto
    bool present(int slot) const { return slot == 0 || pad[slot] >= 0 || keyboard == slot; }
};

inline bool is_player_key(const std::string& k, int* slot = nullptr) {
    if (k.size() != 7 || k.compare(0, 6, "player") != 0 || k[6] < '1' || k[6] > '0' + kPlayers) return false;
    if (slot) *slot = k[6] - '1';
    return true;
}

inline Choice parse_choice(const std::string& v) {
    std::istringstream in(v);
    std::string word, ids;
    in >> word;
    Choice c;
    if (word == "keyboard") c.kind = Kind::Keyboard;
    else if (word == "none") c.kind = Kind::None;
    else if (word == "pad" && in >> c.guid >> c.ordinal >> ids && !c.guid.empty()) {
        c.kind = Kind::Pad;
        if (c.ordinal < 1) c.ordinal = 1;
        unsigned vid = 0, pid = 0;
        if (std::sscanf(ids.c_str(), "%4x:%4x", &vid, &pid) == 2) c.vid = uint16_t(vid), c.pid = uint16_t(pid);
        std::getline(in, c.name);
        const size_t a = c.name.find_first_not_of(" \t");
        c.name = a == std::string::npos ? "" : c.name.substr(a);
    }
    return c;
}

inline std::string format_choice(const Choice& c) {
    if (c.kind == Kind::Keyboard) return "keyboard";
    if (c.kind == Kind::None) return "none";
    if (c.kind != Kind::Pad) return "auto";
    char ids[16];
    std::snprintf(ids, sizeof ids, "%04x:%04x", c.vid, c.pid);
    std::string name = c.name.empty() ? "Controller" : c.name;
    for (char& ch : name)
        if (ch == '#' || ch == ',' || ch == '=' || ch == '\n' || ch == '\r') ch = ' ';  // ini syntax
    return "pad " + c.guid + " " + std::to_string(c.ordinal) + " " + ids + " " + name;
}

// 1-based position of devices[index] among those with its GUID.
inline int ordinal_of(const std::vector<Device>& devices, int index) {
    int n = 0;
    for (int i = 0; i <= index && i < int(devices.size()); ++i) n += devices[i].guid == devices[index].guid;
    return n;
}

inline Choice choice_for(const std::vector<Device>& devices, int index) {
    const Device& d = devices[index];
    Choice c;
    c.kind = Kind::Pad, c.guid = d.guid, c.ordinal = ordinal_of(devices, index), c.vid = d.vid, c.pid = d.pid, c.name = d.name;
    return c;
}

inline bool same_device(const Choice& a, const Choice& b) {
    if (a.kind != b.kind) return false;
    if (a.kind == Kind::Keyboard) return true;
    return a.kind == Kind::Pad && a.guid == b.guid && a.ordinal == b.ordinal;
}

// Gives `v` to a player. A device has one player: whoever had it goes back to Auto. Player 1 cannot be None.
inline void assign(Choice c[kPlayers], int slot, const Choice& v) {
    if (slot < 0 || slot >= kPlayers) return;
    for (int i = 0; i < kPlayers; ++i)
        if (i != slot && same_device(c[i], v)) c[i] = Choice{};
    c[slot] = slot == 0 && v.kind == Kind::None ? Choice{} : v;
}

inline bool all_auto(const Choice c[kPlayers]) {
    for (int i = 0; i < kPlayers; ++i)
        if (c[i].kind != Kind::Auto) return false;
    return true;
}

// The saved controller, or the same model (USB / Bluetooth change the GUID).
inline bool matches(const Choice& c, const Device& d) {
    return c.kind == Kind::Pad && (d.guid == c.guid || ((c.vid || c.pid) && d.vid == c.vid && d.pid == c.pid));
}

// Saved choices + connected controllers -> who uses what. All Auto = controller k to player k + 1, keyboard on
// player 1 (the rule before this existed). Keyboard stays with player 1 unless another player was given it; a player
// set to Keyboard gets no controller. Auto players take the controllers nobody chose, in order.
// held = the controller each player has been using (index into devices, -1 = none or gone). It stays with that player:
// one controller dropping out moves nobody else's, and when it comes back it goes to the player without one.
inline Slots resolve(const Choice choices[kPlayers], const std::vector<Device>& devices, const int* held = nullptr) {
    Slots out;
    Choice c[kPlayers];
    for (int i = 0; i < kPlayers; ++i) {
        c[i] = choices[i];
        if (i == 0 && c[i].kind == Kind::None) c[i] = Choice{};
        for (int j = 0; j < i; ++j)
            if (same_device(c[j], c[i])) c[i] = Choice{};  // hand-edited file: the first player keeps it
    }
    std::vector<bool> used(devices.size(), false);
    auto take = [&](int slot, int dev) { out.pad[slot] = dev, used[dev] = true; };
    auto keep = [&](int slot) {
        const int d = held ? held[slot] : -1;
        if (out.pad[slot] < 0 && d >= 0 && d < int(devices.size()) && !used[d]) take(slot, d);
    };
    for (int i = 0; i < kPlayers; ++i)  // a stand-in for a missing controller waits: the saved one may be back
        if (c[i].kind == Kind::Auto || (held && held[i] >= 0 && held[i] < int(devices.size()) && matches(c[i], devices[held[i]])))
            keep(i);
    // 1: the same GUID and position; 2: the same GUID; 3: the same model (USB / Bluetooth change the GUID).
    for (int pass = 1; pass <= 3; ++pass)
        for (int i = 0; i < kPlayers; ++i) {
            if (c[i].kind != Kind::Pad || out.pad[i] >= 0) continue;
            for (int d = 0; d < int(devices.size()); ++d) {
                if (used[d]) continue;
                const bool guid = devices[d].guid == c[i].guid;
                const bool hit = pass == 1 ? guid && ordinal_of(devices, d) == c[i].ordinal
                               : pass == 2 ? guid
                               : (c[i].vid || c[i].pid) && devices[d].vid == c[i].vid && devices[d].pid == c[i].pid;
                if (hit) { take(i, d); break; }
            }
        }
    for (int i = 0; i < kPlayers; ++i) {
        if (c[i].kind == Kind::Keyboard) out.keyboard = i;
        out.missing[i] = c[i].kind == Kind::Pad && out.pad[i] < 0;
    }
    for (int i = 0; i < kPlayers; ++i)
        if (out.missing[i]) keep(i);
    int next = 0;
    for (int i = 0; i < kPlayers; ++i) {
        if (!(c[i].kind == Kind::Auto || out.missing[i]) || out.pad[i] >= 0) continue;
        while (next < int(devices.size()) && used[next]) ++next;
        if (next < int(devices.size())) take(i, next);
    }
    return out;
}

}  // namespace dcp::padassign
