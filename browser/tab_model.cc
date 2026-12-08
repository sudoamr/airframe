#include "airside/browser/tab_model.h"

#include "components/blocked_content/popup_blocker_tab_helper.h"
#include "content/public/browser/visibility.h"
#include "content/public/browser/web_contents.h"
#include "airside/browser/dialogs.h"
#include "airside/browser/tab.h"

namespace airframe {

class TabModel::ModalUI : public tabs::ScopedTabModalUI {
 public:
  explicit ModalUI(base::WeakPtr<TabModel> model) : model_(std::move(model)) {
    model_->ModalUIChanged(true);
  }
  ~ModalUI() override {
    if (model_) {
      model_->ModalUIChanged(false);
    }
  }

 private:
  base::WeakPtr<TabModel> model_;
};

TabModel::TabModel(Tab* tab) : tab_(tab) {
  tabs::TabLookupFromWebContents::CreateForWebContents(tab->contents(), this);
}

TabModel::~TabModel() {
  popup_blocker_.reset();
  tab_->contents()->RemoveUserData(tabs::TabLookupFromWebContents::UserDataKey());
}

void TabModel::CreateFeatures() {
  // tab_features.cc: PopupBlockerTabHelper.
  popup_blocker_ = std::make_unique<blocked_content::PopupBlockerTabHelper>(
      *this, tab_->contents());
}

void TabModel::VisibilityChanged(bool visible) {
  if (visible) {
    did_become_visible_.Notify(this);
  } else {
    will_become_hidden_.Notify(this);
  }
}

void TabModel::WillClose() {
  will_detach_.Notify(this, DetachReason::kDelete);
}

void TabModel::ModalUIChanged(bool showing) {
  modal_ui_showing_ = showing;
  modal_ui_changed_.Notify(this);
}

base::WeakPtr<tabs::TabInterface> TabModel::GetWeakPtr() {
  return weak_factory_.GetWeakPtr();
}

content::WebContents* TabModel::GetContents() const {
  return tab_->contents();
}

void TabModel::LoadIfNeeded() {}

std::u16string TabModel::GetTitle() const {
  return tab_->contents()->GetTitle();
}

GURL TabModel::GetURL() const {
  return tab_->contents()->GetVisibleURL();
}

base::Time TabModel::GetLastActiveTime() const {
  return tab_->contents()->GetLastActiveTime();
}

// Chrome's Profile class is not ours; features that need it are not here.
Profile* TabModel::GetProfile() const {
  return nullptr;
}

void TabModel::Close() {
  tab_->CloseByUser();
}

base::CallbackListSubscription TabModel::RegisterWillDiscardContents(
    WillDiscardContentsCallback callback) {
  return will_discard_.Add(std::move(callback));
}

// The active tab of its own window.
bool TabModel::IsActivated() const {
  return true;
}

base::CallbackListSubscription TabModel::RegisterDidActivate(
    DidActivateCallback callback) {
  return did_activate_.Add(std::move(callback));
}

base::CallbackListSubscription TabModel::RegisterWillDeactivate(
    WillDeactivateCallback callback) {
  return will_deactivate_.Add(std::move(callback));
}

bool TabModel::IsVisible() const {
  return tab_->contents()->GetVisibility() == content::Visibility::VISIBLE;
}

bool TabModel::IsSelected() const {
  return true;
}

base::CallbackListSubscription TabModel::RegisterDidBecomeVisible(
    DidBecomeVisibleCallback callback) {
  return did_become_visible_.Add(std::move(callback));
}

base::CallbackListSubscription TabModel::RegisterWillBecomeHidden(
    WillBecomeHiddenCallback callback) {
  return will_become_hidden_.Add(std::move(callback));
}

base::CallbackListSubscription TabModel::RegisterWillDetach(WillDetach callback) {
  return will_detach_.Add(std::move(callback));
}

base::CallbackListSubscription TabModel::RegisterDidInsert(
    DidInsertCallback callback) {
  return did_insert_.Add(std::move(callback));
}

base::CallbackListSubscription TabModel::RegisterPinnedStateChanged(
    PinnedStateChangedCallback callback) {
  return pinned_changed_.Add(std::move(callback));
}

base::CallbackListSubscription TabModel::RegisterGroupChanged(
    GroupChangedCallback callback) {
  return group_changed_.Add(std::move(callback));
}

base::CallbackListSubscription TabModel::RegisterBlockedStateChanged(
    BlockedStateChangedCallback callback) {
  return blocked_changed_.Add(std::move(callback));
}

// No other tab-modal UI (a dialog) is up.
bool TabModel::CanShowModalUI() const {
  return !modal_ui_showing_ && !tab_->dialog();
}

std::unique_ptr<tabs::ScopedTabModalUI> TabModel::ShowModalUI() {
  return std::make_unique<ModalUI>(weak_factory_.GetWeakPtr());
}

base::CallbackListSubscription TabModel::RegisterModalUIChanged(
    TabInterfaceCallback callback) {
  return modal_ui_changed_.Add(std::move(callback));
}

bool TabModel::IsInNormalWindow() const {
  return true;
}

BrowserWindowInterface* TabModel::GetBrowserWindowInterface() {
  return nullptr;
}

const BrowserWindowInterface* TabModel::GetBrowserWindowInterface() const {
  return nullptr;
}

tabs::TabFeatures* TabModel::GetTabFeatures() {
  return nullptr;
}

const tabs::TabFeatures* TabModel::GetTabFeatures() const {
  return nullptr;
}

bool TabModel::IsPinned() const {
  return false;
}

bool TabModel::IsBlocked() const {
  return !CanShowModalUI();
}

bool TabModel::IsSplit() const {
  return false;
}

std::optional<tab_groups::TabGroupId> TabModel::GetGroup() const {
  return std::nullopt;
}

std::optional<split_tabs::SplitTabId> TabModel::GetSplit() const {
  return std::nullopt;
}

tabs::TabCollection* TabModel::GetParentCollection(
    base::PassKey<tabs::TabCollection>) const {
  return nullptr;
}

const tabs::TabCollection* TabModel::GetParentCollection() const {
  return nullptr;
}

void TabModel::OnReparented(tabs::TabCollection* parent,
                            base::PassKey<tabs::TabCollection>) {}

void TabModel::OnAncestorChanged(base::PassKey<tabs::TabCollection>) {}

ui::UnownedUserDataHost& TabModel::GetUnownedUserDataHost() {
  return user_data_host_;
}

const ui::UnownedUserDataHost& TabModel::GetUnownedUserDataHost() const {
  return user_data_host_;
}

}  // namespace airframe
