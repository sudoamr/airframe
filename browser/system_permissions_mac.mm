#include "airside/browser/system_permissions.h"

#import <AppKit/AppKit.h>

#include <utility>

#include "base/functional/bind.h"
#include "base/functional/callback.h"
#include "base/task/thread_pool.h"
#include "services/device/public/cpp/geolocation/buildflags.h"
#include "airside/browser/media_access_system.h"

#if BUILDFLAG(OS_LEVEL_GEOLOCATION_PERMISSION_SUPPORTED)
#include "services/device/public/cpp/geolocation/geolocation_system_permission_manager.h"
#endif

namespace airframe {

namespace {

using Type = ContentSettingsType;

// Chrome's SystemMediaPermissionCache: macOS's answer for the camera and the
// microphone, read on a worker (it can block), kept for the UI thread.
struct MediaCache {
  SystemMediaPermission camera = SystemMediaPermission::kNotDetermined;
  SystemMediaPermission mic = SystemMediaPermission::kNotDetermined;
};

MediaCache& Media() {
  static MediaCache cache;
  return cache;
}

bool IsMedia(Type type) {
  return type == Type::MEDIASTREAM_CAMERA ||
         type == Type::CAMERA_PAN_TILT_ZOOM || type == Type::MEDIASTREAM_MIC;
}

// The rest as system_permission_settings_mac.cc and
// system_media_capture_permissions_mac.mm read them.
SystemMediaPermission Status(Type type) {
  if (IsMedia(type)) {
    return type == Type::MEDIASTREAM_MIC ? Media().mic : Media().camera;
  }
  if (type == Type::GEOLOCATION) {
#if BUILDFLAG(OS_LEVEL_GEOLOCATION_PERMISSION_SUPPORTED)
    if (auto* manager = device::GeolocationSystemPermissionManager::GetInstance()) {
      switch (manager->GetSystemPermission()) {
        case device::LocationSystemPermissionStatus::kNotDetermined:
          return SystemMediaPermission::kNotDetermined;
        case device::LocationSystemPermissionStatus::kDenied:
          return SystemMediaPermission::kDenied;
        case device::LocationSystemPermissionStatus::kAllowed:
          return SystemMediaPermission::kAllowed;
      }
    }
#endif
    return SystemMediaPermission::kNotDetermined;
  }
  if (type == Type::CLIPBOARD_READ_WRITE) {
    // Programmatic pasteboard access (macOS 15.4+); ⌘V always works.
    if (@available(macOS 15.4, *)) {
      switch ([NSPasteboard generalPasteboard].accessBehavior) {
        case NSPasteboardAccessBehaviorAlwaysAllow:
          return SystemMediaPermission::kAllowed;
        case NSPasteboardAccessBehaviorAlwaysDeny:
          return SystemMediaPermission::kDenied;
        case NSPasteboardAccessBehaviorAsk:
        case NSPasteboardAccessBehaviorDefault:
          return SystemMediaPermission::kNotDetermined;
      }
    }
    return SystemMediaPermission::kAllowed;
  }
  return SystemMediaPermission::kAllowed;
}

bool Known(Type type) {
  return IsMedia(type) || type == Type::GEOLOCATION ||
         type == Type::CLIPBOARD_READ_WRITE;
}

}  // namespace

bool CanPromptSystemPermission(ContentSettingsType type) {
  return Known(type) && Status(type) == SystemMediaPermission::kNotDetermined;
}

bool IsSystemPermissionDenied(ContentSettingsType type) {
  const SystemMediaPermission status = Status(type);
  return Known(type) && (status == SystemMediaPermission::kDenied ||
                         status == SystemMediaPermission::kRestricted);
}

bool IsSystemPermissionAllowed(ContentSettingsType type) {
  return Status(type) == SystemMediaPermission::kAllowed;
}

void RefreshSystemMediaPermissions(base::OnceClosure done) {
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::BEST_EFFORT},
      base::BindOnce([] {
        return MediaCache{CheckSystemMediaPermission(SystemMediaKind::kVideo),
                          CheckSystemMediaPermission(SystemMediaKind::kAudio)};
      }),
      base::BindOnce(
          [](base::OnceClosure done, MediaCache read) {
            Media() = read;
            std::move(done).Run();
          },
          std::move(done)));
}

}  // namespace airframe
