#ifndef TEWAZA_BROWSER_TAB_WINDOW_MAC_H_
#define TEWAZA_BROWSER_TAB_WINDOW_MAC_H_

#include <string>

#include "base/memory/raw_ptr.h"
#include "ui/gfx/geometry/size.h"

#if defined(__OBJC__)
@class TewazaTabWindowController;
#else
class TewazaTabWindowController;
#endif

namespace tewaza {

class Dialog;
class PermissionAsk;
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
  // A request for the user while the tab is shown to them: the message and a
  // Done button in the toolbar band (the page's size doesn't change). Empty
  // message = none.
  void SetRequest(const std::string& message);
  // Shows the tab's dialog as a sheet the user answers (null: none). Only
  // while the window is visible; the tab calls it again when it opens.
  void SetDialog(Dialog* dialog);
  // Shows a permission prompt as a sheet when no dialog is up (null: none).
  void SetPermissionAsk(PermissionAsk* ask);
  // Tab fullscreen, as Chrome's on macOS: the window takes the whole screen
  // with no title bar or toolbar, and back.
  void SetFullscreen(bool fullscreen);
  // The page area's size in DIP.
  gfx::Size page_size() const;

 private:
  raw_ptr<Tab> tab_;
  TewazaTabWindowController* __strong controller_;
};

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_TAB_WINDOW_MAC_H_
