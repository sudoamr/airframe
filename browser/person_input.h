#ifndef AIRSIDE_BROWSER_PERSON_INPUT_H_
#define AIRSIDE_BROWSER_PERSON_INPUT_H_

#include <memory>
#include <set>
#include <string>

#include "base/memory/weak_ptr.h"
#include "base/values.h"

namespace airframe {

class NativeInput;
class Tab;

// A real person's input from a viewer (a streamed tab), reaching the page
// as a person's: the same native events a Mac's own mouse and keyboard
// make (native_input.h). Events, as public/airframe.h's
// airframe_tab_person_input takes them (x, y in CSS px in the viewport):
//   {"type": "mouse", "e": "move" | "down" | "up", "x", "y",
//    "button": 0 | 2, "count": 1, "buttons": 0}
//   {"type": "wheel", "x", "y", "dx", "dy"}      page px
//   {"type": "key", "e": "down" | "up", "key", "text"}
//   {"type": "paste", "text"}
// Mouse, wheel and key events may say which modifier keys are down
// ("modifiers": ["Shift", "Control", "Alt", "Meta"]), as every Mac event
// does: the page's state follows them first, so a key whose release was
// never seen (⌘-Tab away) doesn't stay down.
//
// Who has the page: while the agent has it, the person's input is held
// back, except that their first click, key (not a modifier key alone),
// wheel or paste pauses the agent (Tab::SetPaused) and goes no further
// (nor does its release), as Pause does; moves alone change nothing.
class PersonInput {
 public:
  explicit PersonInput(Tab* tab);
  PersonInput(const PersonInput&) = delete;
  PersonInput& operator=(const PersonInput&) = delete;
  ~PersonInput();

  // False if `event` isn't one of the above, or the tab went.
  bool Handle(const base::DictValue& event);

 private:
  void Deliver(const std::string& type,
               const std::string& e,
               const base::DictValue& event);
  // Presses or releases modifier keys so the held ones are the event's
  // "modifiers" (if it has them).
  void SyncModifiers(const std::string& type, const base::DictValue& event);

  base::WeakPtr<Tab> tab_;
  std::unique_ptr<NativeInput> input_;
  // What went to taking the page: their releases don't reach it either.
  std::set<std::string> swallowed_keys_;
  bool swallowed_button_ = false;
  bool page_focused_ = false;
  // The modifier keys the page has been told are down (kModifiers' names).
  std::set<std::string> held_modifiers_;
};

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_PERSON_INPUT_H_
