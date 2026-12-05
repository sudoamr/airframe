#ifndef TEWAZA_BROWSER_GEOLOCATION_MAC_H_
#define TEWAZA_BROWSER_GEOLOCATION_MAC_H_

namespace tewaza {

// The OS-level location permission manager, created at startup as Chrome's
// browser_process_platform_part_mac.mm does.
void CreateSystemGeolocationPermissionManager();

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_GEOLOCATION_MAC_H_
