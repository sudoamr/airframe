#ifndef TEWAZA_BROWSER_DIALOGS_H_
#define TEWAZA_BROWSER_DIALOGS_H_

#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "base/memory/weak_ptr.h"
#include "base/types/expected.h"
#include "base/values.h"
#include "ui/gfx/native_ui_types.h"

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
  std::vector<base::FilePath> files;  // file chooser: what they picked
  std::u16string username;            // sign in (HTTP auth)
  std::u16string password;
  bool remember = false;  // "Always allow ..." (external protocols)
};

// A new prompt id (public/tewaza.h, "Prompts"): unique in the app, never
// reused while it runs.
int NextPromptId();

// Something the page is waiting for a person to answer. A tab has at most one
// (Tab::dialog()); the CLI, the API (tab.dialog) or the user in the tab's
// window answers it. Until then it stays open, as in Chrome when nobody
// answers.
class Dialog {
 public:
  Dialog();
  Dialog(const Dialog&) = delete;
  Dialog& operator=(const Dialog&) = delete;
  virtual ~Dialog();

  // Its id as a prompt (Tab::Prompts).
  int prompt_id() const { return prompt_id_; }

  // "alert", "confirm", "prompt", "beforeunload", "file", "upload", "auth",
  // "protocol", "repost".
  virtual std::string kind() const = 0;
  virtual std::u16string title() const = 0;
  virtual std::u16string message() const = 0;
  virtual std::u16string default_text() const;
  // The buttons, as Chrome labels them. No cancel label: alert has only one.
  virtual std::u16string accept_label() const;
  virtual std::u16string cancel_label() const;
  // Chrome makes Cancel the default button (Return) for some dialogs.
  virtual bool cancel_is_default() const;
  // The page's script is stopped until the dialog is answered.
  virtual bool blocks_page() const = 0;
  // Why `answer` can't be given (a person couldn't pick that file), or "".
  virtual std::string Problem(const DialogAnswer& answer) const;
  // Answers it. The tab drops the dialog.
  virtual void Answer(const DialogAnswer& answer) = 0;
  // Shows its own sheet on `window` (Chrome's panel) instead of an alert;
  // false: use an alert sheet.
  virtual bool ShowSheet(gfx::NativeWindow window);
  // The window closes its sheet; the dialog stays open, unanswered.
  virtual void HideSheet();

  base::DictValue ToJson() const;
  base::WeakPtr<Dialog> AsWeakPtr() { return dialog_weak_factory_.GetWeakPtr(); }

 protected:
  // Fields beyond kind, title, message, buttons.
  virtual void AddJson(base::DictValue& json) const;

 private:
  const int prompt_id_;
  base::WeakPtrFactory<Dialog> dialog_weak_factory_{this};
};

// The answer to `dialog` from its JSON (public/tewaza.h, "Prompts"), or
// what's wrong with it. Keys other kinds take are ignored. A prompt()
// accepted without "text" gives what its field holds (the default).
base::expected<DialogAnswer, std::string> DialogAnswerFromJson(
    const Dialog& dialog,
    const base::DictValue& json);

// A permission prompt waiting for a person (Chrome's bubble: "<site> wants
// to ..."). Not modal: the page keeps working and dialogs can still show, so
// it is separate from the tab's dialog (Tab::permission_prompt()).
class PermissionAsk {
 public:
  PermissionAsk();
  virtual ~PermissionAsk();
  // Its id as a prompt (Tab::Prompts).
  int prompt_id() const { return prompt_id_; }
  virtual base::DictValue ToJson() const = 0;
  // "allow", "allow_once" (when offered), "block", or "dismiss" (closing the
  // bubble). Returns false for a decision the prompt doesn't offer.
  virtual bool Answer(const std::string& decision) = 0;

 private:
  const int prompt_id_;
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
