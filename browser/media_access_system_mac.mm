#include "airside/browser/media_access_system.h"

#import <AVFoundation/AVFoundation.h>

#include <utility>

#include "base/functional/bind.h"
#include "base/task/sequenced_task_runner.h"
#include "airside/browser/system_permissions.h"

namespace airframe {

namespace {
AVMediaType TypeOf(SystemMediaKind kind) {
  return kind == SystemMediaKind::kAudio ? AVMediaTypeAudio : AVMediaTypeVideo;
}
}  // namespace

SystemMediaPermission CheckSystemMediaPermission(SystemMediaKind kind) {
  switch ([AVCaptureDevice authorizationStatusForMediaType:TypeOf(kind)]) {
    case AVAuthorizationStatusNotDetermined:
      return SystemMediaPermission::kNotDetermined;
    case AVAuthorizationStatusRestricted:
      return SystemMediaPermission::kRestricted;
    case AVAuthorizationStatusDenied:
      return SystemMediaPermission::kDenied;
    case AVAuthorizationStatusAuthorized:
      return SystemMediaPermission::kAllowed;
  }
  return SystemMediaPermission::kDenied;
}

void RequestSystemMediaPermission(SystemMediaKind kind, base::OnceClosure done) {
  // Once macOS has answered, the cached state (system_permissions.h) is read
  // again before `done`. Chrome's is when its window becomes active again as
  // macOS's prompt closes.
  __block base::OnceClosure block_done =
      base::BindOnce(&RefreshSystemMediaPermissions, std::move(done));
  scoped_refptr<base::SequencedTaskRunner> runner =
      base::SequencedTaskRunner::GetCurrentDefault();
  [AVCaptureDevice requestAccessForMediaType:TypeOf(kind)
                           completionHandler:^(BOOL granted) {
                             runner->PostTask(FROM_HERE, std::move(block_done));
                           }];
}

}  // namespace airframe
