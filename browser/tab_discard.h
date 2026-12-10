#ifndef AIRSIDE_BROWSER_TAB_DISCARD_H_
#define AIRSIDE_BROWSER_TAB_DISCARD_H_

namespace content {
class WebContents;
}

namespace airframe {

class Tab;

// Memory Saver's discard, as Chrome does it (airframe_tab_discard).
//
// Why Chrome's Memory Saver wouldn't discard `tab` now
// (DiscardEligibilityPolicy::CanDiscard for a proactive discard), or null if
// it would. Only what the page itself decides here; when a tab counts as
// unused (no viewer, no agent, how long) is the host's.
const char* CannotDiscardReason(Tab& tab);

// Ends the renderer of `contents`' page at once when it holds nothing else,
// as Chrome's AttemptFastKillForDiscard does before a discard.
void AttemptFastKillForDiscard(content::WebContents* contents);

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_TAB_DISCARD_H_
