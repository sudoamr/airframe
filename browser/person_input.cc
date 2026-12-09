#include "airside/browser/person_input.h"

#include <algorithm>
#include <array>
#include <vector>

#include "base/strings/utf_string_conversions.h"
#include "content/public/browser/web_contents.h"
#include "airside/browser/clipboard.h"
#include "airside/browser/input/keys.h"
#include "airside/browser/input/native_input.h"
#include "airside/browser/input/person.h"
#include "airside/browser/tab.h"

namespace airframe {

namespace {

// Whether `event` is one of the person's events (person_input.h).
bool Valid(const std::string& type,
           const std::string& e,
           const base::DictValue& event) {
  // Optional fields must have their type.
  for (const char* key : {"x", "y", "dx", "dy"}) {
    const base::Value* value = event.Find(key);
    if (value && !value->is_int() && !value->is_double()) {
      return false;
    }
  }
  for (const char* key : {"button", "count", "buttons"}) {
    const base::Value* value = event.Find(key);
    if (value && !value->is_int()) {
      return false;
    }
  }
  for (const char* key : {"key", "text"}) {
    const base::Value* value = event.Find(key);
    if (value && !value->is_string()) {
      return false;
    }
  }
  if (const base::Value* modifiers = event.Find("modifiers")) {
    if (!modifiers->is_list()) {
      return false;
    }
    for (const base::Value& name : modifiers->GetList()) {
      if (!name.is_string()) {
        return false;
      }
    }
  }
  const bool at = event.FindDouble("x") && event.FindDouble("y");
  if (type == "mouse") {
    return at && (e == "move" || e == "down" || e == "up");
  }
  if (type == "wheel") {
    return at;
  }
  if (type == "key") {
    return (e == "down" || e == "up") &&
           (event.FindString("key") || event.FindString("text"));
  }
  if (type == "paste") {
    return event.FindString("text") != nullptr;
  }
  return false;
}

// The modifier keys, by the names keys and "modifiers" use.
constexpr std::array<const char*, 4> kModifiers = {"Shift", "Control", "Alt",
                                                   "Meta"};

bool IsModifier(const std::string* key) {
  return key && std::ranges::any_of(kModifiers, [&](const char* name) {
           return *key == name;
         });
}

// Input that takes the page from the agent: a person acting, not passing by.
// A modifier key alone doesn't (⌘ on its way to ⌘T or ⌘-Tab).
bool TakesPage(const std::string& type,
               const std::string& e,
               const std::string* key) {
  return (type == "mouse" && e == "down") || type == "wheel" ||
         (type == "key" && e == "down" && !IsModifier(key)) ||
         type == "paste";
}

}  // namespace

PersonInput::PersonInput(Tab* tab)
    : tab_(tab->GetWeakPtr()),
      input_(std::make_unique<NativeInput>(tab->contents())) {
  input_->set_shows_hand(false);  // the person's own pointer is theirs
}

PersonInput::~PersonInput() = default;

bool PersonInput::Handle(const base::DictValue& event) {
  const std::string* type_value = event.FindString("type");
  const std::string* e_value = event.FindString("e");
  const std::string type = type_value ? *type_value : std::string();
  const std::string e = e_value ? *e_value : std::string();
  if (!tab_ || !Valid(type, e, event)) {
    return false;
  }
  // What went to taking the page doesn't reach it: its key's or button's
  // release neither.
  const std::string* key = event.FindString("key");
  if (type == "key" && e == "up" && key && swallowed_keys_.erase(*key)) {
    return true;
  }
  if (type == "mouse" && e == "up" && swallowed_button_) {
    swallowed_button_ = false;
    return true;
  }
  if (tab_->control() == Tab::Control::kAgent) {
    if (!TakesPage(type, e, key)) {
      return true;  // watching the agent: passing over the page changes nothing
    }
    // The first click or key takes the page from the agent, as Pause does,
    // and goes no further: the person acts on what they then see.
    tab_->SetPaused(true);
    if (type == "key" && key) {
      swallowed_keys_.insert(*key);
    }
    swallowed_button_ = type == "mouse";
    return true;
  }
  Deliver(type, e, event);
  return true;
}

void PersonInput::Deliver(const std::string& type,
                          const std::string& e,
                          const base::DictValue& event) {
  if (!input_->Ready()) {
    return;
  }
  SyncModifiers(type, event);
  const person::Point at{event.FindDouble("x").value_or(0),
                         event.FindDouble("y").value_or(0)};
  if (type == "mouse") {
    const NativeInput::Button button = event.FindInt("button").value_or(0) == 2
                                           ? NativeInput::Button::kRight
                                           : NativeInput::Button::kLeft;
    const int count = std::max(1, event.FindInt("count").value_or(1));
    if (e == "move") {
      input_->MouseMove(at, event.FindInt("buttons").value_or(0));
    } else if (e == "down") {
      if (!page_focused_) {
        input_->FocusPage();
        page_focused_ = true;
      }
      input_->MouseDown(at, button, count);
    } else if (e == "up") {
      input_->MouseUp(at, button, count);
    }
  } else if (type == "wheel") {
    // A wheel step: a smooth-scrolling mouse's pixel scroll, without a
    // trackpad's phases.
    input_->Scroll(
        at, person::ScrollSample{
                0, static_cast<int>(event.FindDouble("dx").value_or(0)),
                static_cast<int>(event.FindDouble("dy").value_or(0)), 0, 0});
  } else if (type == "key") {
    if (!page_focused_) {
      input_->FocusPage();
      page_focused_ = true;
    }
    const std::string* name = event.FindString("key");
    const std::string* text = event.FindString("text");
    person::Key key;
    bool known = false;
    if (name && !name->empty()) {
      std::u16string chars = base::UTF8ToUTF16(*name);
      if (chars.size() == 1) {
        std::vector<person::Key> keys = person::KeysForChar(chars[0]);
        if (keys.size() == 1) {
          key = keys[0];
          known = true;
        }
      }
      if (!known) {
        known = person::KeyForName(*name, &key);
      }
    }
    // Text no US key types (another layout, an input method): as typed.
    const bool down = e != "up";
    if (text && !text->empty() &&
        (!known || base::UTF16ToUTF8(key.chars) != *text)) {
      if (down) {
        input_->InsertText(base::UTF8ToUTF16(*text));
      }
      return;
    }
    if (known) {
      input_->Key(key, down);
      if (IsModifier(name)) {
        if (down) {
          held_modifiers_.insert(*name);
        } else {
          held_modifiers_.erase(*name);
        }
      }
    }
  } else if (type == "paste") {
    // The person pasted where they are: Chrome's Edit > Paste with it on
    // the clipboard (its session's: clipboard.h).
    WriteClipboardText(tab_->contents(),
                       base::UTF8ToUTF16(*event.FindString("text")),
                       /*copied=*/false);
    tab_->contents()->Paste();
  }
}

void PersonInput::SyncModifiers(const std::string& type,
                                const base::DictValue& event) {
  const base::ListValue* modifiers = event.FindList("modifiers");
  if (!modifiers) {
    return;
  }
  // A modifier key's own event changes its state itself.
  const std::string* own = type == "key" ? event.FindString("key") : nullptr;
  for (const char* name : kModifiers) {
    if (own && *own == name) {
      continue;
    }
    const bool want = std::ranges::any_of(*modifiers, [&](const base::Value& m) {
      return m.is_string() && m.GetString() == name;
    });
    if (want == held_modifiers_.contains(name)) {
      continue;
    }
    person::Key key;
    if (!person::KeyForName(name, &key)) {
      continue;
    }
    // As the Mac does when the key went down or up unseen (the window
    // wasn't key): flagsChanged before the event.
    input_->Key(key, want);
    if (want) {
      held_modifiers_.insert(name);
    } else {
      held_modifiers_.erase(name);
    }
  }
}

}  // namespace airframe
