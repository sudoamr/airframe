#ifndef AIRSIDE_BROWSER_GEOLOCATION_H_
#define AIRSIDE_BROWSER_GEOLOCATION_H_

namespace airframe {

// The OS-level location permission manager, created at startup as Chrome's
// browser_process_platform_part_mac.mm does.
void CreateSystemGeolocationPermissionManager();

// A person just allowed a site to know their location. If macOS hasn't been
// asked yet, ask it (shows its "would like to use your current location"
// prompt), as Chrome's location bar does
// (chrome/browser/ui/content_settings/content_setting_image_model.cc).
// Until macOS answers, position requests wait.
void OnGeolocationGrantedOnSiteLevel();

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_GEOLOCATION_H_
