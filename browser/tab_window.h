#ifndef TEWAZA_BROWSER_TAB_WINDOW_H_
#define TEWAZA_BROWSER_TAB_WINDOW_H_

#include <memory>
#include <string>

#include "base/memory/raw_ptr.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/size.h"

namespace tewaza {

class Dialog;
class PermissionAsk;
class Tab;

// Every tab lives in a real window from the start, sized and placed the way
// Chrome sizes a new window on this screen. Pages are told Chrome's window
// (Chrome's toolbar height above the page, tab_window_state.h), whatever
// chrome the person sees around it. (On Linux servers the window is an
// off-screen aura host: nobody watches there.) Pages therefore see a normal
// browser window (outerWidth, outerHeight, screenX, screenY). The window stays off screen until Show();
// showing it changes nothing the page can measure.
class TabWindow {
 public:
  // `web_frame`: the window frame the page is told, in web coordinates;
  // empty: the profile's install's window, else Chrome's default.
  TabWindow(Tab* tab, const gfx::Rect& web_frame);
  TabWindow(const TabWindow&) = delete;
  TabWindow& operator=(const TabWindow&) = delete;
  ~TabWindow();

  void Show();
  void Hide();
  bool visible() const;
  // The page's title, address, color, and back / forward / loading.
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
  // Who has the page (Tab::control): while the agent has it, a glow lies
  // around the page and only the agent's hand reaches it (the person's
  // clicks, keys and scrolls on the page are held back); Pause (or Esc)
  // hands it to the person, Resume back.
  void SetControl(bool agent_has_page, bool paused);
  // What the agent is doing, shown over the page; empty: nothing.
  void SetActivity(const std::string& text);
  // The agent's hand at (x, y) CSS px in the viewport: its cursor.
  void MoveHand(double x, double y, bool pressed);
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

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_TAB_WINDOW_H_
