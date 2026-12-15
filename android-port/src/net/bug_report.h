// Launcher "Report a Bug" (lobby_protocol.md 4.4): one short blocking session - connect, verified hello ("presence":
// false), bug_report with the user's note and the redacted tail of the last game log, close. Run it on a worker
// thread. `log` must already be redacted (redact_log).
// The lobby limits reports per account, per IP and in total (rolling 24 h) and says how many are left.
#pragma once
#include <string>

#include "net/identity.h"

namespace dcp::net {

constexpr size_t kBugReportTextMax = 256;      // characters (the lobby refuses longer notes)
constexpr size_t kBugReportLogMax = 128 * 1024; // bytes of the log's tail that are sent

struct BugReportResult {
    bool ok = false;
    std::string msg;  // shown under the Send button
    int left = -1;    // reports left today (-1 = unknown)
};

// Last max_bytes of a text file, made JSON/UTF-8 safe (non-ASCII bytes -> '?'); "" if unreadable.
std::string log_tail_text(const std::string& path, size_t max_bytes);

// What the report carries of a log: personal data replaced with placeholders - the identity secret and long hex runs
// (<secret>, <hex>), IPv4 addresses except loopback (<ip>), other players' account ids (<id>), the profile / home
// folder, user name and computer name (Windows: %USERPROFILE%, <user>, <pc>; Android: the app's uid name as <user>).
// The launcher shows this text before sending.
std::string redact_log(std::string log, const Identity& id);

// The one line about the machine a report carries: OS name, version and architecture ("Windows 11 24H2 (build 26100,
// x64)", "SteamOS 3.6 (Linux 6.5.0-valve, x86_64)", "Android 14 (API 34, aarch64)"); never host / user names or
// hardware ids.
std::string os_description();

// What a report carries as its log, exactly as Preview shows it: "OS: <os_description()>", a blank line and the
// redacted tail of the log file (kBugReportLogMax bytes; only the OS line when there is no log). When log_crash.txt or
// else log_prev.txt lies next to the log (platform/crash_log.h) its tail comes first, half the bytes each. `exits`: the
// launcher's line on how the app last ended, redacted and placed under the OS line ("" = none).
std::string report_log(const std::string& log_path, const Identity& id, const std::string& exits = "");

// True when the identity secret may be sent to this lobby URL: wss://, or plain ws:// to this PC / a LAN address.
bool lobby_url_safe_for_secret(const std::string& url);

// Reports always go to OpenCrown's own server in our own protocol, whichever lobby the player picked (nothing
// of this reaches another operator's server). Same URL as the launcher's
// default lobby (tools/launcher/main.cpp kDefaultLobby).
constexpr const char* kReportUrl = "wss://opencrown-lobby.networkhandler.workers.dev/";

// To kReportUrl ($DCP_LOBBY and $DCP_LOBBY_DIALECT are not read).
BugReportResult send_bug_report(const std::string& name, const Identity& id, const std::string& text,
                                const std::string& log, const std::string& version);
// To an explicit OpenCrown-protocol lobby (tests, the mock lobby).
BugReportResult send_bug_report(const std::string& lobby_url, const std::string& name, const Identity& id,
                                const std::string& text, const std::string& log, const std::string& version);

}  // namespace dcp::net
