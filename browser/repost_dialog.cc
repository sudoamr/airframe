#include "airside/browser/repost_dialog.h"

#include <memory>

#include "base/memory/raw_ptr.h"
#include "components/strings/grit/components_strings.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"
#include "airside/browser/dialogs.h"
#include "airside/browser/tab.h"
#include "ui/base/l10n/l10n_util.h"

namespace airframe {

namespace {

class RepostDialog : public Dialog, public content::WebContentsObserver {
 public:
  explicit RepostDialog(Tab* tab)
      : content::WebContentsObserver(tab->contents()), tab_(tab) {}
  ~RepostDialog() override { Finish(/*resend=*/false); }

  // Dialog:
  std::string kind() const override { return "repost"; }
  std::u16string title() const override {
    return l10n_util::GetStringUTF16(IDS_HTTP_POST_WARNING_TITLE);
  }
  std::u16string message() const override {
    return l10n_util::GetStringUTF16(IDS_HTTP_POST_WARNING);
  }
  std::u16string accept_label() const override {
    return l10n_util::GetStringUTF16(IDS_HTTP_POST_WARNING_RESEND);
  }
  bool blocks_page() const override { return false; }
  void Answer(const DialogAnswer& answer) override { Finish(answer.accept); }

  // content::WebContentsObserver (TabModalConfirmDialogDelegate,
  // RepostFormWarningController):
  void DidStartLoading() override { Finish(/*resend=*/false); }
  void BeforeFormRepostWarningShow() override { Finish(/*resend=*/false); }

 private:
  void Finish(bool resend) {
    if (done_) {
      return;
    }
    done_ = true;
    content::WebContents* contents = web_contents();
    Observe(nullptr);
    tab_->RemoveDialog(this);
    if (!contents) {
      return;
    }
    if (resend) {
      contents->GetController().ContinuePendingReload();
    } else {
      contents->GetController().CancelPendingReload();
    }
  }

  const raw_ptr<Tab> tab_;
  bool done_ = false;
};

}  // namespace

void ShowRepostDialog(Tab* tab) {
  tab->QueueDialog(std::make_unique<RepostDialog>(tab));
}

}  // namespace airframe
