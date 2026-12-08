#ifndef AIRSIDE_BROWSER_POPUPS_H_
#define AIRSIDE_BROWSER_POPUPS_H_

#include <string>

#include "content/public/common/referrer.h"
#include "third_party/blink/public/mojom/window_features/window_features.mojom-forward.h"
#include "ui/base/window_open_disposition.h"

class GURL;

namespace content {
class RenderFrameHost;
}

namespace url {
class Origin;
}

namespace airframe {

class Tab;

// Chrome's popup blocker (//components/blocked_content, as
// ChromeContentBrowserClient::CanCreateWindow uses it): window.open() and
// target=_blank without a user gesture return null unless the site may show
// pop-ups (content setting POPUPS). Blocked popups are listed on the tab
// (blocked_popups) like Chrome's "Pop-ups blocked" bubble, and a person can
// open one from there.
bool CanCreateWindow(content::RenderFrameHost* opener,
                     const GURL& opener_top_level_frame_url,
                     const url::Origin& source_origin,
                     const GURL& target_url,
                     const content::Referrer& referrer,
                     const std::string& frame_name,
                     WindowOpenDisposition disposition,
                     const blink::mojom::WindowFeatures& features,
                     bool user_gesture,
                     bool opener_suppressed);

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_POPUPS_H_
