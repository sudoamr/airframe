#include "airside/browser/tab_discard.h"

#include "base/time/time.h"
#include "airside/browser/network/tab_network.h"
#include "airside/browser/profile.h"
#include "airside/browser/tab.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_entry.h"
#include "content/public/browser/browser_context.h"
#include "content/public/browser/permission_controller.h"
#include "content/public/browser/permission_descriptor_util.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/render_process_host.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_capability_type.h"
#include "third_party/blink/public/common/permissions/permission_utils.h"
#include "url/gurl.h"
#include "url/url_constants.h"

namespace airframe {

namespace {

// Chrome's kTabAudioProtectionTime on desktop.
constexpr base::TimeDelta kAudioProtection = base::Minutes(1);

}  // namespace

// The checks of Chrome's DiscardEligibilityPolicy::CanDiscard for a proactive
// discard, in its order, those a page decides. The rest are the host's
// (visible, recently visible, active tab, title or favicon updated in the
// background) or don't apply here (extensions, PWAs, DevTools, pinned tabs,
// opted-out sites).
const char* CannotDiscardReason(Tab& tab) {
  content::WebContents* contents = tab.contents();
  if (!tab.loaded()) {
    return tab.discarded() ? "already discarded" : "not loaded";
  }
  content::RenderFrameHost* main_frame = contents->GetPrimaryMainFrame();
  if (!main_frame || !main_frame->IsRenderFrameLive()) {
    return "no page";  // crashed, or never loaded (kNoMainFrame)
  }
  if (contents->IsCurrentlyAudible()) {
    return "audible";
  }
  if (base::TimeTicks::Now() - tab.last_audible_change() < kAudioProtection) {
    return "recently audible";
  }
  if (contents->HasPictureInPictureVideo() ||
      contents->HasPictureInPictureDocument()) {
    return "picture-in-picture";
  }
  if (contents->GetContentsMimeType() == "application/pdf") {
    return "pdf";
  }
  const GURL& url = contents->GetLastCommittedURL();
  if (!url.is_valid() || url.is_empty()) {
    return "invalid url";
  }
  if (!url.SchemeIsHTTPOrHTTPS() && !url.SchemeIs("chrome") &&
      !url.SchemeIs(url::kDataScheme)) {
    return "not a web page";
  }
  if (contents->GetBrowserContext()
          ->GetPermissionController()
          ->GetPermissionStatusForCurrentDocument(
              content::PermissionDescriptorUtil::
                  CreatePermissionDescriptorForPermissionType(
                      blink::PermissionType::NOTIFICATIONS),
              main_frame) == blink::mojom::PermissionStatus::GRANTED) {
    return "notifications enabled";
  }
  if (tab.capturing_media()) {
    return "capturing media";  // camera, microphone, screen
  }
  if (contents->IsCapabilityActive(
          content::WebContentsCapabilityType::kBluetoothConnected)) {
    return "connected to Bluetooth";
  }
  if (contents->IsCapabilityActive(content::WebContentsCapabilityType::kUSB)) {
    return "connected to USB";
  }
  if (tab.network() && tab.network()->InUse()) {
    return "network rules";  // an agent's rules, breakpoints, held requests
  }
  // A reload must not interrupt a transfer, lose a draft, or re-submit a form.
  auto* downloads =
      Profile::FromBrowserContext(contents->GetBrowserContext())->downloads();
  if (downloads && downloads->InProgressFor(contents)) {
    return "download";
  }
  if (contents->NeedToFireBeforeUnload()) {
    return "beforeunload";
  }
  auto* entry = contents->GetController().GetLastCommittedEntry();
  if (entry && entry->GetHasPostData()) {
    return "post";
  }
  if (tab.had_user_edits()) {
    return "user edits";  // kFormInteractions, kUserEdits
  }
  return nullptr;
}

// Chrome's AttemptFastKillForDiscard (resource_coordinator/utils.cc) as
// it runs for a desktop Memory Saver discard (WebContentsDiscard off, not
// urgent): the renderer ends now if it holds only this page and nothing
// stops a fast shutdown (unload handlers run otherwise, as the old
// WebContents goes).
void AttemptFastKillForDiscard(content::WebContents* contents) {
  contents->GetPrimaryMainFrame()->GetProcess()->FastShutdownIfPossible(
      1u, /*skip_unload_handlers=*/false);
}

}  // namespace airframe
