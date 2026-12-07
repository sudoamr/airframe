// TODO(step4): the server's TabWindowBridge (server/tab_window_bridge.h) on
// the lib's tab window, until Desktop's viewer shows tabs. The only code
// that sees both the lib's insides and the server; it goes with the window
// (docs/architecture.md, step 4).

#include <memory>
#include <string>
#include <utility>

#include "base/functional/bind.h"
#include "base/memory/weak_ptr.h"
#include "base/task/sequenced_task_runner.h"
#include "tewaza/browser/tab.h"
#include "tewaza/browser/tab_handle.h"
#include "tewaza/server/tab_window_bridge.h"

namespace tewaza {

namespace {

// Watches a tab's window for the server (TabWindowBridge::WatchTabWindow).
class WindowWatch : public server::TabWindowBridge::WindowWatch,
                    public Tab::Viewer {
 public:
  WindowWatch(Tab* tab, base::RepeatingClosure changed)
      : tab_(tab->GetWeakPtr()),
        changed_(std::move(changed)),
        open_(tab->window_open()) {
    tab->AddViewer(this);
  }
  ~WindowWatch() override {
    if (tab_) {
      tab_->RemoveViewer(this);
    }
  }

  // Tab::Viewer:
  void OnTabChanged() override {
    if (!tab_ || tab_->window_open() == open_) {
      return;
    }
    open_ = tab_->window_open();
    // Not from inside the window's own call.
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(FROM_HERE,
                                                             changed_);
  }

 private:
  base::WeakPtr<Tab> tab_;
  base::RepeatingClosure changed_;
  bool open_;
};

class LibTabWindowBridge : public server::TabWindowBridge {
 public:
  void SetTabWindowOpen(tewaza_tab_t* handle, bool open) override {
    if (Tab* tab = TabOf(handle)) {
      open ? tab->OpenWindow() : tab->CloseWindow();
    }
  }

  bool TabWindowOpen(tewaza_tab_t* handle) override {
    Tab* tab = TabOf(handle);
    return tab && tab->window_open();
  }

  std::unique_ptr<server::TabWindowBridge::WindowWatch> WatchTabWindow(
      tewaza_tab_t* handle,
      base::RepeatingClosure changed) override {
    Tab* tab = TabOf(handle);
    if (!tab) {
      return nullptr;
    }
    return std::make_unique<tewaza::WindowWatch>(tab, std::move(changed));
  }

  void SetTabActivity(tewaza_tab_t* handle, const std::string& text) override {
    if (Tab* tab = TabOf(handle)) {
      tab->SetActivity(text);
    }
  }

  void SetTabRequest(tewaza_tab_t* handle,
                     const std::string& message,
                     base::OnceClosure done) override {
    Tab* tab = TabOf(handle);
    if (!tab) {
      return;
    }
    if (message.empty()) {
      tab->ClearRequest();
      return;
    }
    tab->SetRequest(
        message,
        base::BindOnce(
            [](base::OnceClosure done) {
              // Not from inside the window's own call.
              base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
                  FROM_HERE, std::move(done));
            },
            std::move(done)));
  }

 private:
  static Tab* TabOf(tewaza_tab_t* handle) {
    return handle ? TabHandle::From(handle)->tab() : nullptr;
  }
};

}  // namespace

}  // namespace tewaza

namespace tewaza::server {

std::unique_ptr<TabWindowBridge> NewTabWindowBridge() {
  return std::make_unique<LibTabWindowBridge>();
}

}  // namespace tewaza::server
