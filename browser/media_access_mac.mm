#include "tewaza/browser/media_access.h"

#import <AVFoundation/AVFoundation.h>

#include <map>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/memory/weak_ptr.h"
#include "base/no_destructor.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "components/webrtc/media_stream_devices_controller.h"
#include "content/public/browser/browser_context.h"
#include "content/public/browser/media_stream_request.h"
#include "content/public/browser/permission_controller.h"
#include "content/public/browser/permission_descriptor_util.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/web_contents.h"
#include "tewaza/browser/permissions.h"
#include "third_party/blink/public/common/permissions/permission_utils.h"
#include "third_party/blink/public/mojom/mediastream/media_stream.mojom.h"

namespace tewaza {

namespace {

using blink::mojom::MediaStreamRequestResult;
using blink::mojom::MediaStreamType;

// system_media_capture_permissions_mac.mm: macOS's own camera/microphone
// permission for this app.
enum class SystemPermission { kNotDetermined, kRestricted, kDenied, kAllowed };

SystemPermission CheckSystemPermission(AVMediaType type) {
  switch ([AVCaptureDevice authorizationStatusForMediaType:type]) {
    case AVAuthorizationStatusNotDetermined:
      return SystemPermission::kNotDetermined;
    case AVAuthorizationStatusRestricted:
      return SystemPermission::kRestricted;
    case AVAuthorizationStatusDenied:
      return SystemPermission::kDenied;
    case AVAuthorizationStatusAuthorized:
      return SystemPermission::kAllowed;
  }
  return SystemPermission::kDenied;
}

void RequestSystemPermission(AVMediaType type, base::OnceClosure done) {
  __block base::OnceClosure block_done = std::move(done);
  scoped_refptr<base::SequencedTaskRunner> runner =
      base::SequencedTaskRunner::GetCurrentDefault();
  [AVCaptureDevice requestAccessForMediaType:type
                           completionHandler:^(BOOL granted) {
                             runner->PostTask(FROM_HERE, std::move(block_done));
                           }];
}

// PermissionBubbleMediaAccessHandler (chrome/browser/media/webrtc/): one
// request per tab at a time, through //components/webrtc's
// MediaStreamDevicesController and the permission prompt; then macOS's own
// permission; a request repeated without a gesture right after a dismissal
// gets the same answer.
class MediaAccess {
 public:
  static MediaAccess& Get() {
    static base::NoDestructor<MediaAccess> access;
    return *access;
  }

  void HandleRequest(content::WebContents* web_contents,
                     const content::MediaStreamRequest& request,
                     content::MediaResponseCallback callback) {
    if (auto it = dismissals_.find(web_contents); it != dismissals_.end()) {
      const base::TimeTicks now = base::TimeTicks::Now();
      std::erase_if(it->second, [now](const Dismissal& d) {
        return now - d.timestamp >= base::Milliseconds(500);
      });
      if (it->second.empty()) {
        dismissals_.erase(it);
      } else if (!request.user_gesture) {
        const bool audio = request.audio_type != MediaStreamType::NO_SERVICE;
        const bool video = request.video_type != MediaStreamType::NO_SERVICE;
        bool dismissed_audio = false;
        bool dismissed_video = false;
        MediaStreamRequestResult last = MediaStreamRequestResult::PERMISSION_DISMISSED;
        for (const auto& d : it->second) {
          if (d.origin == request.security_origin) {
            dismissed_audio |= d.audio;
            dismissed_video |= d.video;
            last = d.result;
          }
        }
        if ((audio || video) && (!audio || dismissed_audio) &&
            (!video || dismissed_video)) {
          std::move(callback).Run(blink::mojom::StreamDevicesSet(), last, nullptr);
          return;
        }
      }
    }
    Requests& requests = pending_[web_contents];
    requests.emplace(next_id_++, Pending{request, std::move(callback)});
    if (requests.size() == 1) {
      ProcessQueued(web_contents);
    }
  }

  void WebContentsDestroyed(content::WebContents* web_contents) {
    pending_.erase(web_contents);
    dismissals_.erase(web_contents);
  }

 private:
  friend class base::NoDestructor<MediaAccess>;
  struct Pending {
    content::MediaStreamRequest request;
    content::MediaResponseCallback callback;
  };
  using Requests = std::map<int64_t, Pending>;
  struct Dismissal {
    GURL origin;
    MediaStreamRequestResult result;
    base::TimeTicks timestamp;
    bool audio;
    bool video;
  };

  MediaAccess() = default;

  void ProcessQueued(content::WebContents* web_contents) {
    auto it = pending_.find(web_contents);
    if (it == pending_.end() || it->second.empty()) {
      return;
    }
    const int64_t id = it->second.begin()->first;
    const content::MediaStreamRequest& request = it->second.begin()->second.request;
    webrtc::MediaStreamDevicesController::RequestPermissions(
        request, CaptureDeviceEnumerator(),
        base::BindOnce(&MediaAccess::OnControllerResponse,
                       weak_factory_.GetWeakPtr(), web_contents, id));
  }

  void OnControllerResponse(content::WebContents* web_contents,
                            int64_t id,
                            const blink::mojom::StreamDevicesSet& devices,
                            MediaStreamRequestResult result,
                            bool blocked_by_permissions_policy,
                            ContentSetting audio_setting,
                            ContentSetting video_setting) {
    Respond(web_contents, id, devices.Clone(), result);
  }

  void Respond(content::WebContents* web_contents,
               int64_t id,
               blink::mojom::StreamDevicesSetPtr devices,
               MediaStreamRequestResult result) {
    auto maps_it = pending_.find(web_contents);
    if (maps_it == pending_.end()) {
      return;
    }
    Requests& requests = maps_it->second;
    auto request_it = requests.find(id);
    if (request_it == requests.end()) {
      return;
    }
    const content::MediaStreamRequest& request = request_it->second.request;

    // Same-origin requests waiting behind this one get its answer.
    std::vector<content::MediaResponseCallback> same;
    const bool audio = request.audio_type != MediaStreamType::NO_SERVICE;
    const bool video = request.video_type != MediaStreamType::NO_SERVICE;
    for (auto it = requests.begin(); it != requests.end();) {
      if (it->first != id &&
          it->second.request.security_origin == request.security_origin) {
        const bool it_audio = it->second.request.audio_type != MediaStreamType::NO_SERVICE;
        const bool it_video = it->second.request.video_type != MediaStreamType::NO_SERVICE;
        const bool dedupe =
            result == MediaStreamRequestResult::OK
                ? it_audio == audio && it_video == video
                : (it_audio || it_video) && (!it_audio || audio) &&
                      (!it_video || video);
        if (dedupe) {
          same.push_back(std::move(it->second.callback));
          it = requests.erase(it);
          continue;
        }
      }
      ++it;
    }
    for (auto& cb : same) {
      if (result == MediaStreamRequestResult::OK) {
        std::move(cb).Run(*devices, result, nullptr);
      } else {
        std::move(cb).Run(blink::mojom::StreamDevicesSet(), result, nullptr);
      }
    }

    // macOS's permission for the app comes after the site's.
    MediaStreamRequestResult final_result = result;
    if (result == MediaStreamRequestResult::OK) {
      for (AVMediaType type :
           {request.audio_type == MediaStreamType::DEVICE_AUDIO_CAPTURE
                ? AVMediaTypeAudio
                : nil,
            request.video_type == MediaStreamType::DEVICE_VIDEO_CAPTURE
                ? AVMediaTypeVideo
                : nil}) {
        if (!type) {
          continue;
        }
        switch (CheckSystemPermission(type)) {
          case SystemPermission::kNotDetermined:
            RequestSystemPermission(
                type, base::BindOnce(&MediaAccess::Respond,
                                     weak_factory_.GetWeakPtr(), web_contents, id,
                                     devices.Clone(), result));
            return;
          case SystemPermission::kRestricted:
          case SystemPermission::kDenied:
            final_result = MediaStreamRequestResult::PERMISSION_DENIED_BY_SYSTEM;
            break;
          case SystemPermission::kAllowed:
            break;
        }
      }
    }

    if (final_result == MediaStreamRequestResult::PERMISSION_DISMISSED) {
      dismissals_[web_contents].push_back(
          {request.security_origin, final_result, base::TimeTicks::Now(),
           audio, video});
    }
    content::MediaResponseCallback callback = std::move(request_it->second.callback);
    requests.erase(request_it);
    if (!requests.empty()) {
      base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
          FROM_HERE, base::BindOnce(&MediaAccess::ProcessQueued,
                                    weak_factory_.GetWeakPtr(), web_contents));
    }
    if (final_result != MediaStreamRequestResult::OK) {
      std::move(callback).Run(blink::mojom::StreamDevicesSet(), final_result, nullptr);
      return;
    }
    std::move(callback).Run(*devices, final_result, nullptr);
  }

  std::map<content::WebContents*, Requests> pending_;
  std::map<content::WebContents*, std::vector<Dismissal>> dismissals_;
  int64_t next_id_ = 0;
  base::WeakPtrFactory<MediaAccess> weak_factory_{this};
};

}  // namespace

void RequestMediaAccess(content::WebContents* web_contents,
                        const content::MediaStreamRequest& request,
                        content::MediaResponseCallback callback) {
  // MediaCaptureDevicesDispatcher: camera and microphone go to
  // PermissionBubbleMediaAccessHandler; nothing else is handled yet (screen
  // sharing has its own picker in Chrome).
  const bool device_request =
      request.video_type == MediaStreamType::DEVICE_VIDEO_CAPTURE ||
      request.audio_type == MediaStreamType::DEVICE_AUDIO_CAPTURE;
  if (!device_request) {
    std::move(callback).Run(blink::mojom::StreamDevicesSet(),
                            MediaStreamRequestResult::NOT_SUPPORTED, nullptr);
    return;
  }
  MediaAccess::Get().HandleRequest(web_contents, request, std::move(callback));
}

bool CheckMediaAccess(content::RenderFrameHost* render_frame_host,
                      const url::Origin& security_origin,
                      blink::mojom::MediaStreamType type) {
  // PermissionBubbleMediaAccessHandler::CheckMediaAccessPermission.
  if (type != MediaStreamType::DEVICE_AUDIO_CAPTURE &&
      type != MediaStreamType::DEVICE_VIDEO_CAPTURE) {
    return false;
  }
  const blink::PermissionType permission_type =
      type == MediaStreamType::DEVICE_AUDIO_CAPTURE
          ? blink::PermissionType::AUDIO_CAPTURE
          : blink::PermissionType::VIDEO_CAPTURE;
  if (render_frame_host->GetLastCommittedOrigin() != security_origin) {
    return false;
  }
  return render_frame_host->GetBrowserContext()
             ->GetPermissionController()
             ->GetPermissionStatusForCurrentDocument(
                 content::PermissionDescriptorUtil::
                     CreatePermissionDescriptorForPermissionType(permission_type),
                 render_frame_host) == blink::mojom::PermissionStatus::GRANTED;
}

void MediaAccessWebContentsDestroyed(content::WebContents* web_contents) {
  MediaAccess::Get().WebContentsDestroyed(web_contents);
}

}  // namespace tewaza
