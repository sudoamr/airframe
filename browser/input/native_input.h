#ifndef AIRSIDE_BROWSER_INPUT_NATIVE_INPUT_H_
#define AIRSIDE_BROWSER_INPUT_NATIVE_INPUT_H_

#include <cstdint>
#include <string>

#include "base/memory/raw_ptr.h"
#include "airside/browser/input/person.h"

namespace content {
class WebContents;
}

namespace airframe {

// Delivers device events to a tab the way AppKit delivers the Mac's own:
// real NSEvents (mouse, keys, modifier flags, trackpad scroll with phases)
// sent to the page's RenderWidgetHostViewCocoa. Chromium then does exactly
// what it does for a person: hit testing (also into other-site frames),
// WebInputEvent building, IME/edit commands, wheel phase handling. No
// DevTools, nothing a page can tell apart by its path.
//
// Coordinates are CSS pixels in the tab's viewport.
class NativeInput {
 public:
  enum class Button { kLeft, kRight };

  explicit NativeInput(content::WebContents* contents);
  NativeInput(const NativeInput&) = delete;
  NativeInput& operator=(const NativeInput&) = delete;
  ~NativeInput();

  bool Ready() const;
  // Seconds since boot (NSEvent's clock).
  static double Uptime();
  // The hardware time of the next event (the planned sample time), like a
  // trackpad's timestamp. Used once, then events use "now" again.
  void SetNextEventTime(double uptime) { next_time_ = uptime; }
  // Makes the page the keyboard's target, like clicking into the window.
  void FocusPage();

  // `buttons`: bit 0 = left, bit 1 = right is down (moves become drags).
  void MouseMove(person::Point p, int buttons);
  void MouseDown(person::Point p, Button button, int click_count);
  void MouseUp(person::Point p, Button button, int click_count);
  void Key(const person::Key& key, bool down);
  void InsertText(const std::u16string& text);
  void Scroll(person::Point at, const person::ScrollSample& sample);
  // A trackpad pinch (magnify gesture) over `at`.
  void Pinch(person::Point at, const person::PinchSample& sample);
  // Chrome screen coordinates (DIP, origin top-left) of a viewport point.
  person::Point ScreenPoint(person::Point p) const;
  // After a drag session the button-up never reaches the view (as with a
  // real AppKit drag); forget it was down.
  void ForgetButtons() { buttons_ = 0; }
  // Whether moves show as the agent's hand over the page (Tab::HandMoved).
  // Off for a person's own input (a terminal view).
  void set_shows_hand(bool shows) { shows_hand_ = shows; }

 private:
  // Reports the hand's position to the tab (its cursor over the page).
  void ShowHand(person::Point p);

 public:

 private:
  uint64_t modifier_flags() const;

  raw_ptr<content::WebContents> contents_;
  // Modifiers currently held, as NSEventModifierFlags plus device bits.
  uint64_t modifiers_ = 0;
  int event_number_ = 0;
  // Our mouse buttons held: bit 0 left, bit 1 right.
  int buttons_ = 0;
  bool shows_hand_ = true;
  double next_time_ = -1;
  double EventTime();
};

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_INPUT_NATIVE_INPUT_H_
