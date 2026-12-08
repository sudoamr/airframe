#ifndef AIRSIDE_BROWSER_MEDIA_ACCESS_H_
#define AIRSIDE_BROWSER_MEDIA_ACCESS_H_

#include "content/public/browser/media_stream_request.h"
#include "third_party/blink/public/mojom/mediastream/media_stream.mojom-forward.h"

namespace content {
class RenderFrameHost;
class WebContents;
}  // namespace content

namespace url {
class Origin;
}

namespace airframe {

// getUserMedia() camera and microphone, as Chrome answers it
// (PermissionBubbleMediaAccessHandler over //components/webrtc's
// MediaStreamDevicesController): the site's permission prompt, then macOS's.
// Until someone answers the prompt the request waits, as in Chrome.
void RequestMediaAccess(content::WebContents* web_contents,
                        const content::MediaStreamRequest& request,
                        content::MediaResponseCallback callback);
bool CheckMediaAccess(content::RenderFrameHost* render_frame_host,
                      const url::Origin& security_origin,
                      blink::mojom::MediaStreamType type);
void MediaAccessWebContentsDestroyed(content::WebContents* web_contents);

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_MEDIA_ACCESS_H_
