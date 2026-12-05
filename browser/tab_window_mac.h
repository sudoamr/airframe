#ifndef TEWAZA_BROWSER_TAB_WINDOW_MAC_H_
#define TEWAZA_BROWSER_TAB_WINDOW_MAC_H_

#include "base/memory/raw_ptr.h"

#if defined(__OBJC__)
@class NSWindow;
@class TewazaTabWindowController;
#else
class NSWindow;
class TewazaTabWindowController;
#endif

namespace tewaza {

class Tab;

// A real window showing one tab. The tab's view moves into it; the user's own
// input goes straight to the page. Closing the window puts the tab back.
class TabWindow {
 public:
  explicit TabWindow(Tab* tab);
  TabWindow(const TabWindow&) = delete;
  TabWindow& operator=(const TabWindow&) = delete;
  ~TabWindow();

  void Show();
  void UpdateTitle();

 private:
  raw_ptr<Tab> tab_;
  TewazaTabWindowController* __strong controller_;
};

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_TAB_WINDOW_MAC_H_
