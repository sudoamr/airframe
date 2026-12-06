#ifndef TEWAZA_BROWSER_EXIT_LOCATION_H_
#define TEWAZA_BROWSER_EXIT_LOCATION_H_

#include <optional>
#include <string>

#include "base/functional/callback.h"

namespace tewaza {

class Profile;

// Where a profile's traffic leaves for the internet (its proxy's exit, or
// this machine): what sites see and geolocate.
struct ExitLocation {
  std::string ip;
  std::string country;   // ISO 3166 alpha-2
  std::string timezone;  // IANA
};

// Asks an IP geolocation service (ipinfo.io, else ipapi.co) through the
// profile's own network context, so through its proxy like its pages.
// nullopt if neither answers.
void LookUpExitLocation(
    Profile* profile,
    base::OnceCallback<void(std::optional<ExitLocation>)> callback);

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_EXIT_LOCATION_H_
