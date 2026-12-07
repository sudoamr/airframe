#include "tewaza/browser/geolocation.h"

namespace tewaza {

// Linux has no OS-level location permission (as Chrome on Linux).
void CreateSystemGeolocationPermissionManager() {}
void OnGeolocationGrantedOnSiteLevel() {}

}  // namespace tewaza
