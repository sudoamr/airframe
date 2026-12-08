#ifndef AIRSIDE_BROWSER_INPUT_KEYS_H_
#define AIRSIDE_BROWSER_INPUT_KEYS_H_

// The keyboard under the person's hands: a MacBook's US layout with where
// each key physically is and which finger presses it (as taught for touch
// typing). Plain C++.

#include <cstdint>
#include <string>
#include <vector>

namespace airframe::person {

// Fingers: 0..3 left pinky..index, 4 left thumb, 5 right thumb, 6..9 right
// index..pinky.
enum Finger {
  kLeftPinky = 0, kLeftRing, kLeftMiddle, kLeftIndex, kLeftThumb,
  kRightThumb, kRightIndex, kRightMiddle, kRightRing, kRightPinky,
  kFingers
};
inline int HandOf(int finger) { return finger <= kLeftThumb ? -1 : 1; }

// Key pitch on a MacBook keyboard (mm).
inline constexpr double kKeyPitchMm = 18.0;

struct Key {
  uint16_t code = 0;          // macOS virtual key code; 0xFFFF = text input
  std::u16string chars;       // NSEvent characters
  std::u16string chars_ign;   // NSEvent charactersIgnoringModifiers
  bool shift = false;         // needs Shift
  bool option = false;        // needs Option
  bool dead = false;          // a dead key (starts an accent)
  bool modifier = false;      // Shift/Command/Option/Control itself
  int finger = kRightIndex;   // who presses it
  int hand = 1;               // -1 left, +1 right
  double x_mm = 0, y_mm = 0;  // centre, from the top-left of the ` key
};

// The key presses that type `c` on a US layout: one key, or a dead key and
// a letter for accents (Option+u, u -> ü), as a person on a US Mac types
// them. Empty if no keys type it (emoji, scripts the layout lacks).
std::vector<Key> KeysForChar(char16_t c);

// A named key: Enter, Tab, Backspace, Delete, Escape, Space, ArrowLeft/
// Right/Up/Down, Home, End, PageUp, PageDown, Shift, ShiftRight, Meta,
// MetaRight, Alt, AltRight, Control, ControlRight, F1-F12, Insert, or a
// single character.
bool KeyForName(const std::string& name, Key* key);

// Where a finger rests when the hands are on the home row.
void FingerHome(int finger, double* x_mm, double* y_mm);

}  // namespace airframe::person

#endif  // AIRSIDE_BROWSER_INPUT_KEYS_H_
