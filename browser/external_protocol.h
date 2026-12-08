#ifndef AIRSIDE_BROWSER_EXTERNAL_PROTOCOL_H_
#define AIRSIDE_BROWSER_EXTERNAL_PROTOCOL_H_

#include <optional>

#include "content/public/browser/web_contents.h"
#include "content/public/browser/weak_document_ptr.h"
#include "services/network/public/mojom/web_sandbox_flags.mojom-forward.h"
#include "ui/base/page_transition_types.h"
#include "url/origin.h"

class GURL;
class PrefRegistrySimple;

namespace airframe {

// Links to other apps (zoommtg:, slack:, mailto: ...) as Chrome handles them
// (ChromeContentBrowserClient::HandleExternalProtocol, LaunchURL and
// chrome/browser/external_protocol/): denied schemes are blocked, sandboxed
// frames follow Chrome's rules, one launch per user interaction, mailto opens
// at once, anything else asks "Open <app>?" (the tab's dialog, kind
// "protocol") when macOS has an app for it, and nothing happens if not.
void LaunchExternalProtocol(const GURL& url,
                            content::WebContents::Getter web_contents_getter,
                            ui::PageTransition page_transition,
                            bool is_primary_main_frame,
                            network::mojom::WebSandboxFlags sandbox_flags,
                            bool has_user_gesture,
                            const std::optional<url::Origin>& initiating_origin,
                            content::WeakDocumentPtr initiator_document);

// ExternalProtocolObserver: a person's input in a page allows the next launch.
void PermitExternalProtocolLaunch();

// The profile prefs it remembers "Always allow" in (Chrome's names).
void RegisterExternalProtocolPrefs(PrefRegistrySimple* registry);

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_EXTERNAL_PROTOCOL_H_
