// Launcher "Server" choice: which lobby the game uses and in which dialect
// (net/saulob_dialect.h). Pure, header-only, the same rules as port/tools/common/lobby_server.h. The Android
// launcher is Java: LauncherActivity.java (Server* constants, serverChoice() / effectiveLobby()) mirrors these
// functions, online.ini keys as launcher.ini's; tests/test_lobby_server.cpp checks the rules here.
#pragma once
#include <string>

namespace dcp::lobby_server {

constexpr const char* kSharedUrl = "wss://dcp-lobby.saulobenigno.workers.dev";
constexpr const char* kOpenCrownUrl = "wss://opencrown-lobby.networkhandler.workers.dev/";

enum class Server { Shared, OpenCrown, Custom };

inline const char* server_name(Server s) {
    return s == Server::Shared ? "shared" : s == Server::OpenCrown ? "opencrown" : "custom";
}
// launcher.ini `server`; false for anything else (then migrate()).
inline bool parse_server(const std::string& v, Server& out) {
    if (v == "shared") out = Server::Shared;
    else if (v == "opencrown") out = Server::OpenCrown;
    else if (v == "custom") out = Server::Custom;
    else return false;
    return true;
}
// launcher.ini `lobby_dialect` (custom only): "saulob" or "opencrown" (anything else).
inline std::string parse_dialect(const std::string& v) { return v == "saulob" ? "saulob" : "opencrown"; }

inline std::string trim_url(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

// An ini written before the Server choice (no `server` key): the old lobby field empty or the old default (with or
// without the trailing slash) -> Shared; any other URL -> Custom, keeping that URL, dialect opencrown.
struct Migrated {
    Server server;
    std::string dialect;
};
inline Migrated migrate(const std::string& old_lobby) {
    std::string u = trim_url(old_lobby);
    std::string d = kOpenCrownUrl;
    if (u.empty() || u == d || u + "/" == d) return {Server::Shared, "opencrown"};
    return {Server::Custom, "opencrown"};
}

// What the game is given (DCP_LOBBY / DCP_LOBBY_DIALECT) for a choice.
struct Effective {
    std::string url;
    std::string dialect;  // "opencrown" | "saulob"
};
inline Effective effective(Server s, const std::string& custom_url, const std::string& custom_dialect) {
    if (s == Server::Shared) return {kSharedUrl, "saulob"};
    if (s == Server::OpenCrown) return {kOpenCrownUrl, "opencrown"};
    return {trim_url(custom_url), parse_dialect(custom_dialect)};
}

}  // namespace dcp::lobby_server
