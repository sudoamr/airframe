#ifndef AIRSIDE_BROWSER_HTTP_AUTH_H_
#define AIRSIDE_BROWSER_HTTP_AUTH_H_

#include <memory>

#include "base/memory/scoped_refptr.h"
#include "content/public/browser/login_delegate.h"

class GURL;

namespace content {
class NavigationThrottleRegistry;
class WebContents;
struct GlobalRequestID;
}  // namespace content

namespace net {
class AuthChallengeInfo;
class HttpResponseHeaders;
}  // namespace net

namespace airframe {

// HTTP authentication (401, and 407 from a proxy) as Chrome does it
// (chrome/browser/ui/login/): a main-frame navigation commits a blank page,
// Chrome's "Sign in" prompt shows over it, credentials go to the network
// context's auth cache and the page reloads; cancelling reloads to the
// server's own 401 page. Subresources prompt directly. The prompt is the
// tab's dialog (kind "auth"), answered with a username and password.
std::unique_ptr<content::LoginDelegate> CreateLoginDelegate(
    const net::AuthChallengeInfo& auth_info,
    content::WebContents* web_contents,
    const content::GlobalRequestID& request_id,
    bool is_request_for_primary_main_frame_navigation,
    const GURL& url,
    scoped_refptr<net::HttpResponseHeaders> response_headers,
    bool do_not_prompt_for_login,
    content::LoginDelegate::LoginAuthRequiredCallback auth_required_callback);

// Chrome's LoginNavigationThrottle, for every navigation.
void AddLoginNavigationThrottle(content::NavigationThrottleRegistry& registry);

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_HTTP_AUTH_H_
