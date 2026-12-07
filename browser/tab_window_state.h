#ifndef TEWAZA_BROWSER_TAB_WINDOW_STATE_H_
#define TEWAZA_BROWSER_TAB_WINDOW_STATE_H_

#include <array>

// What a tab window shows and what its page is told, as data. The window is
// a projection of the tab's state: every property of its chrome, and the
// window frame the page sees, is a field of one row below. Nothing in the
// window code decides on its own, so the person's chrome can change (a
// compact toolbar, a different height) without the page seeing a thing.

namespace tewaza {

// Chrome 158 on macOS: outerHeight - innerHeight with the tab strip and
// toolbar (no bookmarks bar). Measured with parity/collect.html.
inline constexpr int kChromeTopInset = 87;

// ---- Who has the page ---------------------------------------------------

enum class WindowControl {
  kPerson,   // no agent: the person browses
  kAgent,    // the agent has the page; the person's input is held back
  kPaused,   // the person paused the agent and has the page
  kRequest,  // the agent asked the person to do something; Done hands back
};

// The tab's inputs (Tab::control, Tab::paused, a pending request), every
// combination, and the state the window shows for each. A request wins
// (the person has the page until Done); then paused; then who has it.
struct ControlInput {
  bool request;
  bool paused;
  bool agent_has_page;
  WindowControl control;
};
inline constexpr std::array<ControlInput, 8> kControlInputs = {{
    {false, false, false, WindowControl::kPerson},
    {false, false, true, WindowControl::kAgent},
    {false, true, false, WindowControl::kPaused},
    {false, true, true, WindowControl::kPaused},
    {true, false, false, WindowControl::kRequest},
    {true, false, true, WindowControl::kRequest},
    {true, true, false, WindowControl::kRequest},
    {true, true, true, WindowControl::kRequest},
}};

constexpr WindowControl ControlFor(bool request, bool paused, bool agent_has_page) {
  for (const ControlInput& in : kControlInputs) {
    if (in.request == request && in.paused == paused &&
        in.agent_has_page == agent_has_page) {
      return in.control;
    }
  }
  return WindowControl::kPerson;  // unreachable: the table is complete
}

// The toolbar's button on the trailing edge.
enum class TrailingButton { kNone, kPause, kResume, kDone };

struct ControlRow {
  WindowControl control;
  // Back, forward and reload work (not while the agent drives).
  bool navigation;
  // The person's clicks, keys and scrolls on the page are held back.
  bool hold_input;
  // The glow around the page (windowed only, see ModeRow::overlay).
  bool glow;
  // The toolbar shows the request's message instead of the page's title.
  bool show_request;
  TrailingButton trailing;
  // Esc does what the trailing button does.
  bool escape_triggers_trailing;
};

inline constexpr std::array<ControlRow, 4> kControlRows = {{
    // control                 nav    hold   glow   request trailing            esc
    {WindowControl::kPerson, true, false, false, false, TrailingButton::kNone, false},
    {WindowControl::kAgent, false, true, true, false, TrailingButton::kPause, true},
    {WindowControl::kPaused, true, false, false, false, TrailingButton::kResume, false},
    {WindowControl::kRequest, true, false, false, true, TrailingButton::kDone, false},
}};

constexpr const ControlRow& RowFor(WindowControl control) {
  for (const ControlRow& row : kControlRows) {
    if (row.control == control) {
      return row;
    }
  }
  return kControlRows[0];  // unreachable: one row per state
}

// ---- Windowed or the whole screen ---------------------------------------

enum class WindowMode { kWindowed, kFullscreen };

struct ModeRow {
  WindowMode mode;
  // Title bar and toolbar (back, forward, reload, the site, the button).
  bool chrome;
  // The agent overlay (glow, activity line) may show.
  bool overlay;
  // What the page is told lies above it, in DIP: the window frame it sees
  // is the page's own rect on screen with this much more on top (Chrome's
  // tab strip and toolbar), whatever the person's chrome really is.
  int reported_top_inset;
};

inline constexpr std::array<ModeRow, 2> kModeRows = {{
    // Chrome windowed: tab strip + toolbar above the page.
    {WindowMode::kWindowed, true, true, kChromeTopInset},
    // Chrome's tab fullscreen: the page is the window (outer == inner).
    {WindowMode::kFullscreen, false, false, 0},
}};

constexpr const ModeRow& RowFor(WindowMode mode) {
  for (const ModeRow& row : kModeRows) {
    if (row.mode == mode) {
      return row;
    }
  }
  return kModeRows[0];  // unreachable: one row per mode
}

// Every state has its row, and the inputs table covers every combination.
static_assert(RowFor(WindowControl::kPerson).control == WindowControl::kPerson);
static_assert(RowFor(WindowControl::kAgent).control == WindowControl::kAgent);
static_assert(RowFor(WindowControl::kPaused).control == WindowControl::kPaused);
static_assert(RowFor(WindowControl::kRequest).control == WindowControl::kRequest);
static_assert(RowFor(WindowMode::kWindowed).mode == WindowMode::kWindowed);
static_assert(RowFor(WindowMode::kFullscreen).mode == WindowMode::kFullscreen);
static_assert(ControlFor(false, false, true) == WindowControl::kAgent);
static_assert(ControlFor(true, false, true) == WindowControl::kRequest);

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_TAB_WINDOW_STATE_H_
