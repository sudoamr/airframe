#ifndef AIRSIDE_BROWSER_TAB_MODEL_H_
#define AIRSIDE_BROWSER_TAB_MODEL_H_

#include <memory>

#include "base/callback_list.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "components/split_tabs/split_tab_id.h"
#include "components/tab_groups/tab_group_id.h"
#include "components/tabs/public/tab_interface.h"
#include "ui/base/unowned_user_data/unowned_user_data_host.h"

namespace blocked_content {
class PopupBlockerTabHelper;
}

namespace airframe {

class Tab;

// Our tab as Chrome's components see a tab (tabs::TabInterface). Chrome's
// newer per-tab features (the popup blocker, the permission request manager)
// find the tab through it. An Airframe tab is the active tab of its own window,
// with no tab strip, group, or split.
class TabModel : public tabs::TabInterface {
 public:
  explicit TabModel(Tab* tab);
  TabModel(const TabModel&) = delete;
  TabModel& operator=(const TabModel&) = delete;
  ~TabModel() override;

  // Chrome's tab features that live on the tab (tab_features.cc).
  void CreateFeatures();
  // Tells features the page became visible or hidden.
  void VisibilityChanged(bool visible);

  // tabs::TabInterface:
  base::WeakPtr<tabs::TabInterface> GetWeakPtr() override;
  content::WebContents* GetContents() const override;
  void LoadIfNeeded() override;
  std::u16string GetTitle() const override;
  GURL GetURL() const override;
  base::Time GetLastActiveTime() const override;
  Profile* GetProfile() const override;
  void Close() override;
  base::CallbackListSubscription RegisterWillDiscardContents(
      WillDiscardContentsCallback callback) override;
  bool IsActivated() const override;
  base::CallbackListSubscription RegisterDidActivate(
      DidActivateCallback callback) override;
  base::CallbackListSubscription RegisterWillDeactivate(
      WillDeactivateCallback callback) override;
  bool IsVisible() const override;
  bool IsSelected() const override;
  base::CallbackListSubscription RegisterDidBecomeVisible(
      DidBecomeVisibleCallback callback) override;
  base::CallbackListSubscription RegisterWillBecomeHidden(
      WillBecomeHiddenCallback callback) override;
  base::CallbackListSubscription RegisterWillDetach(WillDetach callback) override;
  base::CallbackListSubscription RegisterDidInsert(
      DidInsertCallback callback) override;
  base::CallbackListSubscription RegisterPinnedStateChanged(
      PinnedStateChangedCallback callback) override;
  base::CallbackListSubscription RegisterGroupChanged(
      GroupChangedCallback callback) override;
  base::CallbackListSubscription RegisterBlockedStateChanged(
      BlockedStateChangedCallback callback) override;
  bool CanShowModalUI() const override;
  std::unique_ptr<tabs::ScopedTabModalUI> ShowModalUI() override;
  base::CallbackListSubscription RegisterModalUIChanged(
      TabInterfaceCallback callback) override;
  bool IsInNormalWindow() const override;
  BrowserWindowInterface* GetBrowserWindowInterface() override;
  const BrowserWindowInterface* GetBrowserWindowInterface() const override;
  tabs::TabFeatures* GetTabFeatures() override;
  const tabs::TabFeatures* GetTabFeatures() const override;
  bool IsPinned() const override;
  bool IsBlocked() const override;
  bool IsSplit() const override;
  std::optional<tab_groups::TabGroupId> GetGroup() const override;
  std::optional<split_tabs::SplitTabId> GetSplit() const override;
  tabs::TabCollection* GetParentCollection(
      base::PassKey<tabs::TabCollection>) const override;
  const tabs::TabCollection* GetParentCollection() const override;
  void OnReparented(tabs::TabCollection* parent,
                    base::PassKey<tabs::TabCollection>) override;
  void OnAncestorChanged(base::PassKey<tabs::TabCollection>) override;
  ui::UnownedUserDataHost& GetUnownedUserDataHost() override;
  const ui::UnownedUserDataHost& GetUnownedUserDataHost() const override;

  // Called before the tab goes.
  void WillClose();

 private:
  class ModalUI;
  void ModalUIChanged(bool showing);

  const raw_ptr<Tab> tab_;
  ui::UnownedUserDataHost user_data_host_;
  bool modal_ui_showing_ = false;
  base::RepeatingCallbackList<void(tabs::TabInterface*, content::WebContents*,
                                   content::WebContents*)>
      will_discard_;
  base::RepeatingCallbackList<void(tabs::TabInterface*)> did_activate_;
  base::RepeatingCallbackList<void(tabs::TabInterface*)> will_deactivate_;
  base::RepeatingCallbackList<void(tabs::TabInterface*)> did_become_visible_;
  base::RepeatingCallbackList<void(tabs::TabInterface*)> will_become_hidden_;
  base::RepeatingCallbackList<void(tabs::TabInterface*, DetachReason)> will_detach_;
  base::RepeatingCallbackList<void(tabs::TabInterface*)> did_insert_;
  base::RepeatingCallbackList<void(tabs::TabInterface*, bool)> pinned_changed_;
  base::RepeatingCallbackList<void(tabs::TabInterface*,
                                   std::optional<tab_groups::TabGroupId>)>
      group_changed_;
  base::RepeatingCallbackList<void(tabs::TabInterface*, bool)> blocked_changed_;
  base::RepeatingCallbackList<void(tabs::TabInterface*)> modal_ui_changed_;
  std::unique_ptr<blocked_content::PopupBlockerTabHelper> popup_blocker_;
  base::WeakPtrFactory<TabModel> weak_factory_{this};
};

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_TAB_MODEL_H_
