#ifndef TEWAZA_SERVER_TAB_WINDOW_BRIDGE_H_
#define TEWAZA_SERVER_TAB_WINDOW_BRIDGE_H_

#include <memory>
#include <string>

#include "base/functional/callback.h"
#include "tewaza/public/tewaza.h"

namespace tewaza::server {

// TODO(step4): the lib's tab window, until Desktop's viewer shows tabs on
// /stream (docs/architecture.md, step 4). tab.open_window, the activity
// line over the page and tab.show's Done button still use a real window
// the lib draws on this machine, which public/tewaza.h doesn't have (window
// UI leaves the lib). This interface is the only way the server reaches it;
// window_bridge/ implements it on the lib's insides. Both go at step 4.
class TabWindowBridge {
 public:
  virtual ~TabWindowBridge() = default;

  // Shows the tab in a real window on this machine (the person's own mouse
  // and keyboard reach it), or sends it back to the background.
  virtual void SetTabWindowOpen(tewaza_tab_t* tab, bool open) = 0;
  virtual bool TabWindowOpen(tewaza_tab_t* tab) = 0;
  // Watching a tab's window: `changed` runs (soon) when it opens or closes,
  // the person's own close button included. Ends when this goes.
  class WindowWatch {
   public:
    virtual ~WindowWatch() = default;
  };
  virtual std::unique_ptr<WindowWatch> WatchTabWindow(
      tewaza_tab_t* tab,
      base::RepeatingClosure changed) = 0;
  // What the agent is doing ("Typing …"), over the page in its window;
  // empty: nothing.
  virtual void SetTabActivity(tewaza_tab_t* tab, const std::string& text) = 0;
  // While the tab is shown to the person (tab.show): `message` and a Done
  // button in its window, and the person has the page (the agent's input
  // waits). `done` runs (soon, once) when they press Done or close the
  // window. An empty message takes it away.
  virtual void SetTabRequest(tewaza_tab_t* tab,
                             const std::string& message,
                             base::OnceClosure done) = 0;
};

// The lib's, from window_bridge/ (linked into the same image).
std::unique_ptr<TabWindowBridge> NewTabWindowBridge();

}  // namespace tewaza::server

#endif  // TEWAZA_SERVER_TAB_WINDOW_BRIDGE_H_
