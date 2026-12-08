#include "airside/browser/geolocation.h"

namespace airframe {

// Linux has no OS-level location permission (as Chrome on Linux).
void CreateSystemGeolocationPermissionManager() {}
void OnGeolocationGrantedOnSiteLevel() {}

}  // namespace airframe
