#ifndef TEWAZA_BROWSER_DIALOGS_H_
#define TEWAZA_BROWSER_DIALOGS_H_

#include <string>

#include "base/values.h"

namespace content {
class JavaScriptDialogManager;
class WebContents;
}  // namespace content

namespace tewaza {

class Tab;

// A person's answer to a dialog.
struct DialogAnswer {
  bool accept = false;
  std::u16string text;  // prompt(): what they typed
};

// Something the page is waiting for a person to answer. A tab has at most one
// (Tab::dialog()); the CLI, the API (tab.dialog) or the user in the tab's
// window answers it. Until then it stays open, as in Chrome when nobody
// answers.
class Dialog {
 public:
  Dialog() = default;
  Dialog(const Dialog&) = delete;
  Dialog& operator=(const Dialog&) = delete;
  virtual ~Dialog();

  // "alert", "confirm", "prompt", "beforeunload".
  virtual std::string kind() const = 0;
  virtual std::u16string title() const = 0;
  virtual std::u16string message() const = 0;
  virtual std::u16string default_text() const;
  // The buttons, as Chrome labels them. No cancel label: alert has only one.
  virtual std::u16string accept_label() const;
  virtual std::u16string cancel_label() const;
  // The page's script is stopped until the dialog is answered.
  virtual bool blocks_page() const = 0;
  // Answers it. The tab drops the dialog.
  virtual void Answer(const DialogAnswer& answer) = 0;

  base::DictValue ToJson() const;
};

// Chrome's dialog managers for a tab (//components/javascript_dialogs):
// TabModalDialogManager for alert/confirm/prompt with a delegate like
// Chrome's desktop one, and the app-modal manager's view factory for
// beforeunload. Dialogs they open become the tab's dialog.
void AttachDialogs(Tab* tab);
content::JavaScriptDialogManager* DialogManagerFor(content::WebContents* contents);
// Once at startup.
void InstallAppModalDialogFactory();

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_DIALOGS_H_
