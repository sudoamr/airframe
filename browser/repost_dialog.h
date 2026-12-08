#ifndef AIRSIDE_BROWSER_REPOST_DIALOG_H_
#define AIRSIDE_BROWSER_REPOST_DIALOG_H_

namespace airframe {

class Tab;

// Reloading a page that was the result of a form POST: Chrome's "Confirm Form
// Resubmission" (RepostFormWarningController over TabModalConfirmDialog). The
// tab's dialog, kind "repost"; Continue resends, Cancel keeps the page.
void ShowRepostDialog(Tab* tab);

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_REPOST_DIALOG_H_
