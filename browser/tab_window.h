#ifndef AIRSIDE_BROWSER_TAB_WINDOW_H_
#define AIRSIDE_BROWSER_TAB_WINDOW_H_

#include <memory>

#include "base/memory/raw_ptr.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/size.h"

namespace airframe {

class Tab;

// Every tab lives in a real window from the start, sized and placed the way
// Chrome sizes a new window on this screen, and never shown: people see the
// tab in Airside (over /stream), not here. Pages are told Chrome's
// window (Chrome's toolbar height above the page, tab_window_state.h), so
// they see a normal browser window (outerWidth, outerHeight, screenX,
// screenY). (On Linux servers the window is an off-screen aura host.)
class TabWindow {
 public:
  // `web_frame`: the window frame the page is told, in web coordinates;
  // empty: the profile's install's window, else Chrome's default.
  TabWindow(Tab* tab, const gfx::Rect& web_frame);
  TabWindow(const TabWindow&) = delete;
  TabWindow& operator=(const TabWindow&) = delete;
  ~TabWindow();

  // Tab fullscreen, as Chrome's on macOS: the window takes the whole screen
  // with no title bar or toolbar, and back.
  void SetFullscreen(bool fullscreen);
  // The page area's size in DIP.
  gfx::Size page_size() const;
  // Resizes the window so the page area is `size` DIP, its top-left corner
  // staying put, as a person dragging the window's corner.
  void SetPageSize(const gfx::Size& size);
  // The window frame the page is told (screenX, screenY, outerWidth,
  // outerHeight), and how much of it lies above the page
  // (ModeRow::reported_top_inset).
  gfx::Rect web_frame() const;
  int web_top_inset() const;
  // Moves and resizes the window so the page is told `frame`, as a person
  // dragging the window. Ignored while fullscreen.
  void SetWebFrame(const gfx::Rect& frame);

 private:
  raw_ptr<Tab> tab_;
  // The platform's window (tab_window_mac.mm, tab_window_linux.cc).
  struct Platform;
  std::unique_ptr<Platform> platform_;
};

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_TAB_WINDOW_H_
