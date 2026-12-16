#ifndef AIRSIDE_SERVER_EXITS_H_
#define AIRSIDE_SERVER_EXITS_H_

#include <optional>
#include <string>

#include "base/functional/callback.h"
#include "base/types/expected.h"
#include "base/values.h"
#include "airside/public/airframe.h"
#include "airside/server/request_handler.h"

namespace airside::server {

// Where a proxy's traffic leaves for the internet (its exit), as sites see
// it, through the lib's airframe_profile_fetch (docs/api.md, "Proxies").

// The token in a proxy URL that providers keep one exit per (Apify
// "session-{session}", Bright Data "-session-{session}", Oxylabs
// "sessid-{session}").
inline constexpr char kSessionToken[] = "{session}";

// `proxy` with its {session} token filled with a fresh one.
std::string FillSessionToken(const std::string& proxy);

// Whether a connection from an exit whose device runs `os` (as
// tcpip.incolumitas.com names it) is what a browser on this machine's OS
// sends: Apple's stack (macOS and iOS share it) for a Mac.
bool ExitOsMatchesBrowser(const std::string& os);

// Whether clocks in time zones `a` and `b` (IANA ids; "" = this machine's)
// show the same time now: what a site compares with where an IP is.
bool TimeZonesMatch(const std::string& a, const std::string& b);

// One request through `profile`'s network (airframe_profile_fetch): the
// reply ({"status", "headers", "body"}) or the lib's error.
using FetchCallback =
    base::OnceCallback<void(base::expected<base::DictValue, Error>)>;
void Fetch(airframe_profile_t* profile,
           const base::DictValue& request,
           FetchCallback done);

// Where `profile`'s traffic exits (through its proxy, like its pages):
// {ip, country, timezone, os, os_matches}, from an IP geolocation service
// (ipinfo.io, else ipapi.co) and a TCP/IP fingerprint service
// (tcpip.incolumitas.com: the OS of the device that opened the
// connection). nullopt if no location service answered.
// Region-only lookups skip classification and use a short timeout.
void LocateExit(airframe_profile_t* profile, bool region_only,
                base::OnceCallback<void(std::optional<base::DictValue>)> done);

// Tries exits of a {session} proxy URL, 8 at a time and at most
// `max_attempts`, each in its own fetch through `probe` (with "proxy"),
// until one's device runs this machine's OS: sites then see the same OS in
// the connection as in the browser. That exit's URL, or nullopt. `probe`
// must stay open until `done`; fetches still running then end with it.
void ScreenExits(airframe_profile_t* probe,
                 const std::string& proxy_template,
                 int max_attempts,
                 base::OnceCallback<void(std::optional<std::string>)> done);

}  // namespace airside::server

#endif  // AIRSIDE_SERVER_EXITS_H_
