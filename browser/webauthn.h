#ifndef TEWAZA_BROWSER_WEBAUTHN_H_
#define TEWAZA_BROWSER_WEBAUTHN_H_

#include "content/public/browser/web_authentication_delegate.h"
#include "build/build_config.h"

class PrefRegistrySimple;

namespace tewaza {

// WebAuthn as Chrome's ChromeWebAuthenticationDelegate: resident keys,
// focus = the tab is visible, and on macOS Chrome's Touch ID platform
// authenticator, whose passkeys live in this app's keychain access group.
// The group exists only when the app is signed with it (script/sign; the
// team comes from the gn arg tewaza_mac_team_id); otherwise there is no
// platform authenticator, as for any unsigned build of Chrome.
class WebAuthnDelegate : public content::WebAuthenticationDelegate {
 public:
  WebAuthnDelegate();
  WebAuthnDelegate(const WebAuthnDelegate&) = delete;
  WebAuthnDelegate& operator=(const WebAuthnDelegate&) = delete;
  ~WebAuthnDelegate() override;

  static void RegisterProfilePrefs(PrefRegistrySimple* registry);

  // content::WebAuthenticationDelegate:
  bool SupportsResidentKeys(content::RenderFrameHost* render_frame_host) override;
  bool IsFocused(content::WebContents* web_contents) override;
#if BUILDFLAG(IS_MAC)
  std::optional<TouchIdAuthenticatorConfig> GetTouchIdAuthenticatorConfig(
      content::BrowserContext* browser_context) override;
#endif
  // With the mock platform authenticator (mocks/), it is the one there is.
  void IsUserVerifyingPlatformAuthenticatorAvailableOverride(
      content::RenderFrameHost* render_frame_host,
      base::OnceCallback<void(std::optional<bool>)> callback) override;
};

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_WEBAUTHN_H_
