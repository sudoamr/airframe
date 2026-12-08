#ifndef AIRSIDE_BROWSER_SYSTEM_PERMISSIONS_H_
#define AIRSIDE_BROWSER_SYSTEM_PERMISSIONS_H_

#include "base/functional/callback_forward.h"
#include "components/content_settings/core/common/content_settings_types.h"

namespace airframe {

// What the OS lets this app do, as Chrome's
// chrome/browser/permissions/system/system_permission_settings*.cc answers
// it: the camera, microphone, location and clipboard. //components/permissions
// asks through PermissionsClient (HasDevicePermission and the rest), and pages
// see it in device-aware statuses: a <usermedia> or <geolocation> element is
// "granted" only when the site and the OS both allow it.
//
// macOS: the camera and microphone come from a cache read off the UI thread
// (Chrome's system_media_permission_cache.cc), "not determined" until the
// first read. Linux has no such permission: allowed, nothing to ask (Chrome's
// system_permission_settings_default.cc).
bool CanPromptSystemPermission(ContentSettingsType type);
bool IsSystemPermissionDenied(ContentSettingsType type);
bool IsSystemPermissionAllowed(ContentSettingsType type);

// Reads the camera and microphone permissions again; `done` runs after. Chrome
// does it at startup and whenever one of its windows becomes active. We have
// no windows: at startup, when a page asks for a camera or microphone, and
// after macOS has asked the person.
void RefreshSystemMediaPermissions(base::OnceClosure done);

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_SYSTEM_PERMISSIONS_H_
