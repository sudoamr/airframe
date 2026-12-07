#include "tewaza/browser/dialogs.h"

#include <memory>
#include <utility>

#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "components/javascript_dialogs/app_modal_dialog_controller.h"
#include "components/javascript_dialogs/app_modal_dialog_manager.h"
#include "components/javascript_dialogs/app_modal_dialog_view.h"
#include "components/javascript_dialogs/tab_modal_dialog_manager.h"
#include "components/javascript_dialogs/tab_modal_dialog_manager_delegate.h"
#include "components/javascript_dialogs/tab_modal_dialog_view.h"
#include "content/public/browser/visibility.h"
#include "content/public/browser/web_contents.h"
#include "components/strings/grit/components_strings.h"
#include "tewaza/browser/tab.h"
#include "tewaza/browser/tab_model.h"
#include "ui/base/l10n/l10n_util.h"
#include "ui/strings/grit/ui_strings.h"

namespace tewaza {

int NextPromptId() {
  static int last = 0;
  return ++last;
}

Dialog::Dialog() : prompt_id_(NextPromptId()) {}
Dialog::~Dialog() = default;

PermissionAsk::PermissionAsk() : prompt_id_(NextPromptId()) {}
PermissionAsk::~PermissionAsk() = default;

std::u16string Dialog::default_text() const {
  return {};
}

std::string Dialog::Problem(const DialogAnswer& answer) const {
  return {};
}

bool Dialog::ShowSheet(gfx::NativeWindow window) {
  return false;
}

void Dialog::HideSheet() {}

void Dialog::AddJson(base::DictValue& json) const {}

std::u16string Dialog::accept_label() const {
  return l10n_util::GetStringUTF16(IDS_APP_OK);
}

std::u16string Dialog::cancel_label() const {
  return kind() == "alert" ? std::u16string()
                           : l10n_util::GetStringUTF16(IDS_APP_CANCEL);
}

bool Dialog::cancel_is_default() const {
  return false;
}

base::DictValue Dialog::ToJson() const {
  base::DictValue d;
  d.Set("kind", kind());
  d.Set("accept", base::UTF16ToUTF8(accept_label()));
  if (!cancel_label().empty()) {
    d.Set("cancel", base::UTF16ToUTF8(cancel_label()));
  }
  d.Set("title", base::UTF16ToUTF8(title()));
  d.Set("message", base::UTF16ToUTF8(message()));
  if (kind() == "prompt") {
    d.Set("default", base::UTF16ToUTF8(default_text()));
  }
  if (cancel_is_default()) {
    d.Set("default_button", "cancel");
  }
  AddJson(d);
  return d;
}

base::expected<DialogAnswer, std::string> DialogAnswerFromJson(
    const Dialog& dialog,
    const base::DictValue& json) {
  const std::string kind = dialog.kind();
  DialogAnswer answer;
  // A string key, if given; false if it is given and isn't one.
  auto text = [&](const char* key, std::u16string& out) {
    const base::Value* value = json.Find(key);
    if (!value) {
      return true;
    }
    if (!value->is_string()) {
      return false;
    }
    out = base::UTF8ToUTF16(value->GetString());
    return true;
  };
  auto flag = [&](const char* key, bool& out) {
    const base::Value* value = json.Find(key);
    if (!value) {
      return true;
    }
    if (!value->is_bool()) {
      return false;
    }
    out = value->GetBool();
    return true;
  };
  answer.accept = true;
  if (!flag("accept", answer.accept)) {
    return base::unexpected("accept must be true or false");
  }
  if (kind == "prompt" || kind == "passkey") {
    bool given = json.Find("text") != nullptr;
    if (!text("text", answer.text)) {
      return base::unexpected("text must be a string");
    }
    if (kind == "prompt" && !given) {
      answer.text = dialog.default_text();  // what its field holds
    }
  } else if (kind == "auth") {
    if (!text("username", answer.username) ||
        !text("password", answer.password)) {
      return base::unexpected("username and password must be strings");
    }
  } else if (kind == "protocol") {
    if (!flag("remember", answer.remember)) {
      return base::unexpected("remember must be true or false");
    }
  } else if (kind == "file") {
    if (const base::Value* files = json.Find("files")) {
      if (!files->is_list()) {
        return base::unexpected("files must be a list of absolute paths");
      }
      for (const base::Value& file : files->GetList()) {
        if (!file.is_string()) {
          return base::unexpected("files must be a list of absolute paths");
        }
        answer.files.push_back(base::FilePath::FromUTF8Unsafe(file.GetString()));
      }
    }
  }
  if (std::string problem = dialog.Problem(answer); !problem.empty()) {
    return base::unexpected(problem);
  }
  return answer;
}

namespace {

const char* KindOf(content::JavaScriptDialogType type) {
  switch (type) {
    case content::JAVASCRIPT_DIALOG_TYPE_ALERT:
      return "alert";
    case content::JAVASCRIPT_DIALOG_TYPE_CONFIRM:
      return "confirm";
    case content::JAVASCRIPT_DIALOG_TYPE_PROMPT:
      return "prompt";
  }
  return "alert";
}

// alert / confirm / prompt: the tab-modal view TabModalDialogManager asks
// its delegate for. Chrome draws it over the page; ours is the tab's dialog.
class PageDialog : public Dialog, public javascript_dialogs::TabModalDialogView {
 public:
  PageDialog(Tab* tab,
             const std::u16string& title,
             content::JavaScriptDialogType type,
             const std::u16string& message,
             const std::u16string& default_text,
             content::JavaScriptDialogManager::DialogClosedCallback answer)
      : tab_(tab),
        title_(title),
        type_(type),
        message_(message),
        default_text_(default_text),
        answer_(std::move(answer)) {}
  ~PageDialog() override = default;

  base::WeakPtr<PageDialog> GetWeakPtr() { return weak_factory_.GetWeakPtr(); }

  // Dialog:
  std::string kind() const override { return KindOf(type_); }
  std::u16string title() const override { return title_; }
  std::u16string message() const override { return message_; }
  std::u16string default_text() const override { return default_text_; }
  bool blocks_page() const override { return true; }
  void Answer(const DialogAnswer& answer) override {
    auto callback = std::move(answer_);
    tab_->DropDialog(this);  // deleted soon, not now
    if (callback) {
      std::move(callback).Run(answer.accept, answer.text);
    }
  }

  // javascript_dialogs::TabModalDialogView:
  void CloseDialogWithoutCallback() override {
    answer_.Reset();
    tab_->DropDialog(this);
  }
  std::u16string GetUserInput() override { return default_text_; }

 private:
  const raw_ptr<Tab> tab_;
  const std::u16string title_;
  const content::JavaScriptDialogType type_;
  const std::u16string message_;
  const std::u16string default_text_;
  content::JavaScriptDialogManager::DialogClosedCallback answer_;
  base::WeakPtrFactory<PageDialog> weak_factory_{this};
};

// As JavaScriptTabModalDialogManagerDelegateDesktop
// (chrome/browser/ui/javascript_dialogs/), for a tab that is the active tab of
// its own window: it is foremost while the page is visible.
class TabDialogsDelegate
    : public javascript_dialogs::TabModalDialogManagerDelegate {
 public:
  explicit TabDialogsDelegate(Tab* tab) : tab_(tab) {}
  ~TabDialogsDelegate() override = default;

  base::WeakPtr<javascript_dialogs::TabModalDialogView> CreateNewDialog(
      content::WebContents* alerting_web_contents,
      const std::u16string& title,
      content::JavaScriptDialogType dialog_type,
      const std::u16string& message_text,
      const std::u16string& default_prompt_text,
      content::JavaScriptDialogManager::DialogClosedCallback dialog_callback,
      base::OnceClosure dialog_closed_callback) override {
    auto dialog = std::make_unique<PageDialog>(tab_, title, dialog_type,
                                               message_text, default_prompt_text,
                                               std::move(dialog_callback));
    base::WeakPtr<PageDialog> weak = dialog->GetWeakPtr();
    tab_->SetDialog(std::move(dialog));
    return weak;
  }
  void WillRunDialog() override {}
  void DidCloseDialog() override {}
  // Chrome marks the tab in the tab strip; a tab here has its own window.
  void SetTabNeedsAttention(bool attention) override {}
  bool IsWebContentsForemost() override {
    return tab_->contents()->GetVisibility() == content::Visibility::VISIBLE;
  }
  bool IsApp() override { return false; }
  // Chrome: TabInterface::CanShowModalUI(), false while another tab-modal UI
  // is up.
  bool CanShowModalUI() override { return tab_->model()->CanShowModalUI(); }

 private:
  const raw_ptr<Tab> tab_;
};

// beforeunload: the app-modal view (Chrome's is AppModalDialogViewViews). It
// owns the controller, which tells the page when it is answered or goes.
class LeaveDialog : public Dialog, public javascript_dialogs::AppModalDialogView {
 public:
  LeaveDialog(Tab* tab,
              std::unique_ptr<javascript_dialogs::AppModalDialogController> controller)
      : tab_(tab), controller_(std::move(controller)) {}
  ~LeaveDialog() override = default;

  // Dialog:
  std::string kind() const override { return "beforeunload"; }
  std::u16string title() const override { return controller_->title(); }
  std::u16string message() const override { return controller_->message_text(); }
  std::u16string accept_label() const override {
    return l10n_util::GetStringUTF16(controller_->is_reload()
                                         ? IDS_BEFORERELOAD_MESSAGEBOX_OK_BUTTON_LABEL
                                         : IDS_BEFOREUNLOAD_MESSAGEBOX_OK_BUTTON_LABEL);
  }
  bool blocks_page() const override { return true; }
  void Answer(const DialogAnswer& answer) override {
    if (answered_) {
      return;
    }
    answered_ = true;
    tab_->DropDialog(this);
    if (answer.accept) {
      controller_->OnAccept(std::u16string(), /*suppress_js_messages=*/false);
    } else {
      controller_->OnCancel(/*suppress_js_messages=*/false);
    }
  }

  // javascript_dialogs::AppModalDialogView:
  void ShowAppModalDialog() override {}
  void ActivateAppModalDialog() override {}
  void CloseAppModalDialog() override {
    if (answered_) {
      return;
    }
    answered_ = true;
    tab_->DropDialog(this);
    controller_->OnClose();
  }
  void AcceptAppModalDialog() override { Answer({.accept = true}); }
  void CancelAppModalDialog() override { Answer({.accept = false}); }
  bool IsShowing() const override { return !answered_; }

 private:
  const raw_ptr<Tab> tab_;
  std::unique_ptr<javascript_dialogs::AppModalDialogController> controller_;
  bool answered_ = false;
};

// A dialog for a WebContents that is not one of our tabs: answered "no" at
// once, and gone.
class Unowned : public javascript_dialogs::AppModalDialogView {
 public:
  explicit Unowned(
      std::unique_ptr<javascript_dialogs::AppModalDialogController> controller)
      : controller_(std::move(controller)) {}
  ~Unowned() override = default;
  void ShowAppModalDialog() override {
    controller_->OnCancel(false);
    base::SequencedTaskRunner::GetCurrentDefault()->DeleteSoon(FROM_HERE, this);
  }
  void ActivateAppModalDialog() override {}
  void CloseAppModalDialog() override {}
  void AcceptAppModalDialog() override {}
  void CancelAppModalDialog() override {}
  bool IsShowing() const override { return false; }

 private:
  std::unique_ptr<javascript_dialogs::AppModalDialogController> controller_;
};

}  // namespace

void AttachDialogs(Tab* tab) {
  javascript_dialogs::TabModalDialogManager::CreateForWebContents(
      tab->contents(), std::make_unique<TabDialogsDelegate>(tab));
}

content::JavaScriptDialogManager* DialogManagerFor(content::WebContents* contents) {
  return javascript_dialogs::TabModalDialogManager::FromWebContents(contents);
}

void InstallAppModalDialogFactory() {
  javascript_dialogs::AppModalDialogManager::GetInstance()->SetNativeDialogFactory(
      base::BindRepeating(
          [](std::unique_ptr<javascript_dialogs::AppModalDialogController> controller)
              -> javascript_dialogs::AppModalDialogView* {
            Tab* tab = Tab::FromWebContents(controller->web_contents());
            if (!tab) {
              return new Unowned(std::move(controller));
            }
            auto dialog = std::make_unique<LeaveDialog>(tab, std::move(controller));
            LeaveDialog* view = dialog.get();
            tab->SetDialog(std::move(dialog));
            return view;
          }));
}

}  // namespace tewaza
