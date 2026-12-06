#ifndef TEWAZA_BROWSER_REPOST_DIALOG_H_
#define TEWAZA_BROWSER_REPOST_DIALOG_H_

namespace tewaza {

class Tab;

// Reloading a page that was the result of a form POST: Chrome's "Confirm Form
// Resubmission" (RepostFormWarningController over TabModalConfirmDialog). The
// tab's dialog, kind "repost"; Continue resends, Cancel keeps the page.
void ShowRepostDialog(Tab* tab);

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_REPOST_DIALOG_H_
