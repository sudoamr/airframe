#include "airside/browser/geolocation.h"

#include "services/device/public/cpp/geolocation/buildflags.h"

#if BUILDFLAG(OS_LEVEL_GEOLOCATION_PERMISSION_SUPPORTED)
#include "services/device/public/cpp/geolocation/geolocation_system_permission_manager.h"
#include "services/device/public/cpp/geolocation/system_geolocation_source_apple.h"
#endif

namespace airframe {

void CreateSystemGeolocationPermissionManager() {
#if BUILDFLAG(OS_LEVEL_GEOLOCATION_PERMISSION_SUPPORTED)
  if (!device::GeolocationSystemPermissionManager::GetInstance()) {
    device::GeolocationSystemPermissionManager::SetInstance(
        device::SystemGeolocationSourceApple::
            CreateGeolocationSystemPermissionManager());
  }
#endif
}

void OnGeolocationGrantedOnSiteLevel() {
#if BUILDFLAG(OS_LEVEL_GEOLOCATION_PERMISSION_SUPPORTED)
  auto* manager = device::GeolocationSystemPermissionManager::GetInstance();
  if (manager && manager->GetSystemPermission() ==
                     device::LocationSystemPermissionStatus::kNotDetermined) {
    manager->RequestSystemPermission();
  }
#endif
}

}  // namespace airframe
