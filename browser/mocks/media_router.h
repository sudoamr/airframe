// MOCK (see browser/mocks/README.md).
//
// Replaces: Chrome's Media Router (chrome/browser/media/router: Cast and DIAL
// discovery on the local network, Cast sessions, the Cast dialog).
// With: a Media Router that finds no devices, under Chrome's own Presentation
// API delegate (//components/media_router's
// ControllerPresentationServiceDelegateImpl). Pages see what they see in a
// Chrome on a network without Cast devices: availability false, "Route not
// found" on reconnect, and start() opens the Cast dialog (a tab dialog, kind
// "cast") which, closed, fails with Chrome's "No screens found.".
// Drop when: Airframe does Cast discovery.

#ifndef AIRSIDE_BROWSER_MOCKS_MEDIA_ROUTER_H_
#define AIRSIDE_BROWSER_MOCKS_MEDIA_ROUTER_H_

namespace content {
class ControllerPresentationServiceDelegate;
class WebContents;
}  // namespace content

namespace airframe::mocks {

// Registers the Media Router's keyed-service factory. Once, at startup,
// before any profile.
void InstallMediaRouterFactory();

// The Presentation API delegate for a tab (Chrome's, over the mock router).
content::ControllerPresentationServiceDelegate* PresentationDelegateFor(
    content::WebContents* web_contents);

}  // namespace airframe::mocks

#endif  // AIRSIDE_BROWSER_MOCKS_MEDIA_ROUTER_H_
