#ifndef TEWAZA_BROWSER_TAB_WINDOW_MAC_H_
#define TEWAZA_BROWSER_TAB_WINDOW_MAC_H_

#include "base/memory/raw_ptr.h"
#include "ui/gfx/geometry/size.h"

#if defined(__OBJC__)
@class TewazaTabWindowController;
#else
class TewazaTabWindowController;
#endif

namespace tewaza {

class Tab;

// Every tab lives in a real window from the start, sized and placed the way
// Chrome sizes a new window on this screen, with Chrome's toolbar height
// above the page. Pages therefore see a normal browser window (outerWidth,
// outerHeight, screenX, screenY). The window stays off screen until Show();
// showing it changes nothing the page can measure.
class TabWindow {
 public:
  explicit TabWindow(Tab* tab);
  TabWindow(const TabWindow&) = delete;
  TabWindow& operator=(const TabWindow&) = delete;
  ~TabWindow();

  void Show();
  void Hide();
  bool visible() const;
  void UpdateTitle();
  // The page area's size in DIP.
  gfx::Size page_size() const;

 private:
  raw_ptr<Tab> tab_;
  TewazaTabWindowController* __strong controller_;
};

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_TAB_WINDOW_MAC_H_
