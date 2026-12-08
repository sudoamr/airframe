#include "airside/browser/popups.h"

#include <memory>

#include "components/blocked_content/popup_blocker.h"
#include "components/blocked_content/popup_blocker_tab_helper.h"
#include "components/blocked_content/popup_navigation_delegate.h"
#include "content/public/browser/global_routing_id.h"
#include "content/public/browser/page_navigator.h"
#include "content/public/browser/render_process_host.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/web_contents.h"
#include "airside/browser/profile.h"
#include "airside/browser/tab.h"
#include "third_party/blink/public/mojom/window_features/window_features.mojom.h"
#include "ui/base/page_transition_types.h"
#include "url/gurl.h"
#include "url/origin.h"

namespace airframe {

namespace {

// ChromePopupNavigationDelegate: what a blocked popup would have been, and
// how it opens when a person asks for it.
class PopupDelegate : public blocked_content::PopupNavigationDelegate {
 public:
  PopupDelegate(content::GlobalRenderFrameHostId opener,
                const GURL& url,
                const content::Referrer& referrer,
                const url::Origin& initiator,
                WindowOpenDisposition disposition,
                bool user_gesture)
      : opener_(opener),
        url_(url),
        referrer_(referrer),
        initiator_(initiator),
        disposition_(disposition),
        user_gesture_(user_gesture) {}

  content::RenderFrameHost* GetOpener() override {
    return content::RenderFrameHost::FromID(opener_);
  }
  bool GetOriginalUserGesture() override { return user_gesture_; }
  GURL GetURL() override { return url_; }

  NavigateResult NavigateWithGesture(
      const blink::mojom::WindowFeatures& window_features,
      std::optional<WindowOpenDisposition> updated_disposition) override {
    NavigateResult result;
    if (updated_disposition) {
      disposition_ = *updated_disposition;
    }
    content::RenderFrameHost* opener = GetOpener();
    Tab* tab = opener ? Tab::FromWebContents(
                            content::WebContents::FromRenderFrameHost(opener))
                      : nullptr;
    if (!tab) {
      return result;
    }
    content::OpenURLParams params(url_, referrer_, disposition_,
                                  ui::PAGE_TRANSITION_LINK,
                                  /*is_renderer_initiated=*/false);
    params.user_gesture = true;
    params.initiator_origin = initiator_;
    params.source_render_frame_id = opener->GetRoutingID();
    params.source_render_process_id = opener->GetProcess()->GetDeprecatedID();
    result.navigated_or_inserted_contents = tab->OpenFromHere(params);
    result.disposition = disposition_;
    return result;
  }

  void OnPopupBlocked(content::WebContents* web_contents,
                      int total_popups_blocked_on_page) override {
    if (Tab* tab = Tab::FromWebContents(web_contents)) {
      tab->PopupsChanged();
    }
  }

 private:
  const content::GlobalRenderFrameHostId opener_;
  const GURL url_;
  const content::Referrer referrer_;
  const url::Origin initiator_;
  WindowOpenDisposition disposition_;
  const bool user_gesture_;
};

}  // namespace

bool CanCreateWindow(content::RenderFrameHost* opener,
                     const GURL& opener_top_level_frame_url,
                     const url::Origin& source_origin,
                     const GURL& target_url,
                     const content::Referrer& referrer,
                     const std::string& frame_name,
                     WindowOpenDisposition disposition,
                     const blink::mojom::WindowFeatures& features,
                     bool user_gesture,
                     bool opener_suppressed) {
  content::WebContents* web_contents =
      content::WebContents::FromRenderFrameHost(opener);
  if (!blocked_content::ConsiderForPopupBlocking(disposition)) {
    return true;
  }
  auto delegate = std::make_unique<PopupDelegate>(
      opener->GetGlobalId(), target_url, referrer, source_origin, disposition,
      user_gesture);
  return blocked_content::MaybeBlockPopup(
             web_contents, &opener_top_level_frame_url, std::move(delegate),
             /*open_url_params=*/nullptr, features,
             Profile::FromBrowserContext(web_contents->GetBrowserContext())
                 ->settings_map()) != nullptr;
}

}  // namespace airframe
