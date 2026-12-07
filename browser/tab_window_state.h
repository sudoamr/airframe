#ifndef TEWAZA_BROWSER_TAB_WINDOW_STATE_H_
#define TEWAZA_BROWSER_TAB_WINDOW_STATE_H_

#include <array>

// The window frame a tab's page is told, as data. A tab's window is never
// on screen (people see tabs in Tewaza Desktop, over /stream): what the
// page measures (outerWidth, outerHeight, screenX, screenY) is a row below,
// the page's own rect with Chrome's chrome above it. How Desktop draws a tab
// (its bar, Pause, Done, the glow) is Desktop's own table
// (app/Sources/TewazaDesktop/TabWindowState.swift), and nothing of it
// reaches the page.

namespace tewaza {

// Chrome 158 on macOS: outerHeight - innerHeight with the tab strip and
// toolbar (no bookmarks bar). Measured with parity/collect.html.
inline constexpr int kChromeTopInset = 87;

// ---- Windowed or the whole screen ---------------------------------------

enum class WindowMode { kWindowed, kFullscreen };

struct ModeRow {
  WindowMode mode;
  // What the page is told lies above it, in DIP: the window frame it sees
  // is the page's own rect on screen with this much more on top (Chrome's
  // tab strip and toolbar).
  int reported_top_inset;
};

inline constexpr std::array<ModeRow, 2> kModeRows = {{
    // Chrome windowed: tab strip + toolbar above the page.
    {WindowMode::kWindowed, kChromeTopInset},
    // Chrome's tab fullscreen: the page is the window (outer == inner).
    {WindowMode::kFullscreen, 0},
}};

constexpr const ModeRow& RowFor(WindowMode mode) {
  for (const ModeRow& row : kModeRows) {
    if (row.mode == mode) {
      return row;
    }
  }
  return kModeRows[0];  // unreachable: one row per mode
}

// Every mode has its row.
static_assert(RowFor(WindowMode::kWindowed).mode == WindowMode::kWindowed);
static_assert(RowFor(WindowMode::kFullscreen).mode == WindowMode::kFullscreen);

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_TAB_WINDOW_STATE_H_
