#include "airside/browser/media_access.h"

#include <map>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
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
#include "airside/browser/media_access_system.h"
#include "airside/browser/media_device_labels.h"
#include "airside/browser/profile.h"
#include "airside/browser/permissions.h"
#include "airside/browser/system_permissions.h"
#include "third_party/blink/public/common/permissions/permission_utils.h"
#include "third_party/blink/public/mojom/mediastream/media_stream.mojom.h"

namespace airframe {

namespace {

using blink::mojom::MediaStreamRequestResult;
using blink::mojom::MediaStreamType;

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
    if (!pending_.contains(web_contents)) {
      return;  // closed; Respond would drop it too
    }
    // The tracks' labels in the install's language, as enumerateDevices()
    // gives them (media_device_labels.h).
    blink::mojom::StreamDevicesSetPtr localized = devices.Clone();
    LocalizeStreamDevices(
        Profile::FromBrowserContext(web_contents->GetBrowserContext())
            ->install()
            .Locale(),
        *localized);
    Respond(web_contents, id, std::move(localized), result);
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

    // The OS's permission for the app comes after the site's (macOS has one;
    // media_access_system.h).
    MediaStreamRequestResult final_result = result;
    if (result == MediaStreamRequestResult::OK) {
      std::vector<SystemMediaKind> kinds;
      if (request.audio_type == MediaStreamType::DEVICE_AUDIO_CAPTURE) {
        kinds.push_back(SystemMediaKind::kAudio);
      }
      if (request.video_type == MediaStreamType::DEVICE_VIDEO_CAPTURE) {
        kinds.push_back(SystemMediaKind::kVideo);
      }
      for (SystemMediaKind kind : kinds) {
        switch (CheckSystemMediaPermission(kind)) {
          case SystemMediaPermission::kNotDetermined:
            RequestSystemMediaPermission(
                kind, base::BindOnce(&MediaAccess::Respond,
                                     weak_factory_.GetWeakPtr(), web_contents, id,
                                     devices.Clone(), result));
            return;
          case SystemMediaPermission::kRestricted:
          case SystemMediaPermission::kDenied:
            final_result = MediaStreamRequestResult::PERMISSION_DENIED_BY_SYSTEM;
            break;
          case SystemMediaPermission::kAllowed:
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
  // A person asking for a camera has Chrome's window active, which is when
  // Chrome reads macOS's permissions again (system_permissions.h).
  RefreshSystemMediaPermissions(base::DoNothing());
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

}  // namespace airframe
