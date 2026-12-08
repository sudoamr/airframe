// MOCK (see browser/mocks/README.md).
//
// Replaces: Chrome's Touch ID platform authenticator (device/fido/mac with
// ChromeWebAuthenticationDelegate's keychain group), which needs the app
// signed for an Apple team and a Mac with Touch ID.
// With: Chromium's own software CTAP2 authenticator (VirtualCtap2Device, the
// one DevTools' WebAuthn emulation uses), configured like Touch ID: platform,
// resident keys, user verification, ES256, "none" attestation, not synced.
// Its passkeys persist in the profile. The Touch ID moment is a tab dialog
// (kind "passkey") a person answers.
// Drop when: the build is signed for a team (gn arg airside_mac_team_id +
// script/sign); then UsePlatformAuthenticatorMock() is false and Chrome's real
// authenticator is used.

#ifndef AIRSIDE_BROWSER_MOCKS_PLATFORM_AUTHENTICATOR_H_
#define AIRSIDE_BROWSER_MOCKS_PLATFORM_AUTHENTICATOR_H_

#include <memory>

namespace content {
class AuthenticatorRequestClientDelegate;
class RenderFrameHost;
}  // namespace content

namespace airframe {
class Profile;
}

namespace airframe::mocks {

// Starts loading the profile's saved passkeys (with the profile).
void PreloadPasskeys(Profile* profile);

// Whether this build stands in for the platform authenticator.
bool UsePlatformAuthenticatorMock();

// The request delegate that offers the mock authenticator and asks a person.
std::unique_ptr<content::AuthenticatorRequestClientDelegate>
CreatePasskeyRequestDelegate(content::RenderFrameHost* render_frame_host);

}  // namespace airframe::mocks

#endif  // AIRSIDE_BROWSER_MOCKS_PLATFORM_AUTHENTICATOR_H_
