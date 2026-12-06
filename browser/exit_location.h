#ifndef TEWAZA_BROWSER_EXIT_LOCATION_H_
#define TEWAZA_BROWSER_EXIT_LOCATION_H_

#include <optional>
#include <string>

#include "base/functional/callback.h"

namespace tewaza {

class Profile;

// Where a profile's traffic leaves for the internet (its proxy's exit, or
// this machine), as sites see it.
struct ExitLocation {
  std::string ip;
  std::string country;   // ISO 3166 alpha-2
  std::string timezone;  // IANA
  // The OS whose TCP/IP stack opens the exit's connections, as sites read
  // it from the TCP SYN (passive OS fingerprinting): "Mac OS", "iOS",
  // "Linux", "Windows", or empty if unknown. With an HTTP or SOCKS proxy the
  // exit device opens the connection, so this is its OS, not this Mac's;
  // fingerprinting services flag a browser whose OS differs (os_mismatch).
  std::string os;
};

// Whether a connection from an exit with `os` (ExitLocation::os) is what a
// browser on this machine's OS sends: Apple's stack (macOS and iOS share
// it) for a Mac.
bool ExitOsMatchesBrowser(const std::string& os);

// Asks an IP geolocation service (ipinfo.io, else ipapi.co) and a TCP/IP
// fingerprint service (tcpip.incolumitas.com) through the profile's own
// network context, so through its proxy like its pages, each over fresh
// connections (a transient network partition), so a pooled connection from
// an earlier exit isn't reused. nullopt if no location service answers.
void LookUpExitLocation(
    Profile* profile,
    base::OnceCallback<void(std::optional<ExitLocation>)> callback);

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_EXIT_LOCATION_H_
