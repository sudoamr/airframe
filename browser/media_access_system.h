#ifndef AIRSIDE_BROWSER_MEDIA_ACCESS_SYSTEM_H_
#define AIRSIDE_BROWSER_MEDIA_ACCESS_SYSTEM_H_

#include "base/functional/callback.h"

namespace airframe {

// The OS's own permission for this app to use the camera or microphone, after
// the site's (system_media_capture_permissions_mac.mm in Chrome). Linux has
// none: always allowed.
enum class SystemMediaKind { kAudio, kVideo };
enum class SystemMediaPermission { kNotDetermined, kRestricted, kDenied, kAllowed };

SystemMediaPermission CheckSystemMediaPermission(SystemMediaKind kind);
// Asks the person (macOS); `done` runs when they've answered.
void RequestSystemMediaPermission(SystemMediaKind kind, base::OnceClosure done);

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_MEDIA_ACCESS_SYSTEM_H_
