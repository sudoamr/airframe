#include "airside/browser/webauthn.h"

#include <string>

#include "base/base64.h"
#include "components/prefs/pref_registry_simple.h"
#include "components/prefs/pref_service.h"
#include "content/public/browser/visibility.h"
#include "content/public/browser/web_contents.h"
#include "airside/browser/mocks/platform_authenticator.h"
#include "airside/browser/profile.h"
#include "build/build_config.h"

#if BUILDFLAG(IS_MAC)
#include "device/fido/mac/credential_metadata.h"
#endif

namespace airframe {

namespace {

// Chrome's pref (chrome/browser/webauthn/webauthn_pref_names.cc).
constexpr char kTouchIdMetadataSecret[] = "webauthn.touchid.metadata_secret";

#if defined(AIRFRAME_WEBAUTHN_KEYCHAIN_GROUP)
// MAC_TEAM_IDENTIFIER_STRING "." MAC_BUNDLE_IDENTIFIER_STRING ".webauthn", as
// Chrome builds it. Only in a build signed for that team.
constexpr char kKeychainAccessGroup[] = AIRFRAME_WEBAUTHN_KEYCHAIN_GROUP;
#endif

}  // namespace

WebAuthnDelegate::WebAuthnDelegate() = default;
WebAuthnDelegate::~WebAuthnDelegate() = default;

// static
void WebAuthnDelegate::RegisterProfilePrefs(PrefRegistrySimple* registry) {
  registry->RegisterStringPref(kTouchIdMetadataSecret, std::string());
}

void WebAuthnDelegate::IsUserVerifyingPlatformAuthenticatorAvailableOverride(
    content::RenderFrameHost* render_frame_host,
    base::OnceCallback<void(std::optional<bool>)> callback) {
#if BUILDFLAG(IS_MAC)
  if (mocks::UsePlatformAuthenticatorMock()) {
    std::move(callback).Run(mocks::CanVerifyPasskey());
    return;
  }
#endif
  content::WebAuthenticationDelegate::
      IsUserVerifyingPlatformAuthenticatorAvailableOverride(render_frame_host,
                                                            std::move(callback));
}

bool WebAuthnDelegate::SupportsResidentKeys(
    content::RenderFrameHost* render_frame_host) {
  return true;
}

bool WebAuthnDelegate::IsFocused(content::WebContents* web_contents) {
  return web_contents->GetVisibility() == content::Visibility::VISIBLE;
}

#if BUILDFLAG(IS_MAC)
// ChromeWebAuthenticationDelegate::TouchIdAuthenticatorConfigForProfile.
std::optional<WebAuthnDelegate::TouchIdAuthenticatorConfig>
WebAuthnDelegate::GetTouchIdAuthenticatorConfig(
    content::BrowserContext* browser_context) {
#if !defined(AIRFRAME_WEBAUTHN_KEYCHAIN_GROUP)
  return std::nullopt;
#else
  PrefService* prefs = Profile::FromBrowserContext(browser_context)->prefs();
  std::string secret = prefs->GetString(kTouchIdMetadataSecret);
  if (secret.empty() || !base::Base64Decode(secret, &secret)) {
    secret = device::fido::mac::GenerateCredentialMetadataSecret();
    prefs->SetString(kTouchIdMetadataSecret,
                     base::Base64Encode(base::as_byte_span(secret)));
  }
  return TouchIdAuthenticatorConfig{.keychain_access_group = kKeychainAccessGroup,
                                    .metadata_secret = std::move(secret)};
#endif
}
#endif  // BUILDFLAG(IS_MAC)

}  // namespace airframe
