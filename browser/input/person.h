#ifndef TEWAZA_BROWSER_INPUT_PERSON_H_
#define TEWAZA_BROWSER_INPUT_PERSON_H_

// The simulated person behind an agent's input. Plain C++ (no Chromium):
// turns intentions ("click this box", "type this", "scroll 600 px") into
// timed, device-level samples the way a person on a MacBook trackpad and
// keyboard produces them. Calibrated against recordings of a real person.

#include <cstdint>
#include <string>
#include <vector>

namespace tewaza::person {

struct Point {
  double x = 0;
  double y = 0;
};

struct Rect {
  double x = 0, y = 0, w = 0, h = 0;
  Point center() const { return {x + w / 2, y + h / 2}; }
};

class Rng {
 public:
  explicit Rng(uint64_t seed);
  double Uniform();                           // [0, 1)
  double Normal(double mean, double sd);
  double LogNormal(double median, double sigma);
  bool Chance(double p) { return Uniform() < p; }

 private:
  uint64_t s_[2];
};

// Stable per agent: the same name is the same person every time.
struct Traits {
  double speed = 1;          // reach speed multiplier
  double precision = 1;      // smaller = tighter aim
  double curvature = 1;      // how much paths bend
  double tremor_px = 0.12;   // hand tremor amplitude
  double iki_ms = 175;       // median time between keystrokes
  double key_hold_ms = 125;  // median key hold
  double word_pause = 0.12;  // chance of a pause after a word
  double click_hold_ms = 115;
  double settle_ms = 55;     // median stillness before pressing
  double swipe_scale = 1;    // how far a swipe throws
  double drift = 0.06;       // sideways drift of swipes (fraction of travel)
  double hesitate = 0.07;    // chance of a pause inside a word (looking, thinking)
  int shift_habit = 0;       // 0 opposite hand, +1 always right, -1 always left
  static Traits ForName(const std::string& name);
};

// ---- mouse ------------------------------------------------------------------

struct MouseSample {
  double t_ms;  // from the start of the plan
  Point p;
};

// Where a person aims inside a target (scattered around the centre).
Point AimPoint(Rng& rng, const Traits& traits, const Rect& target);

// The hand moving from `from` to `aim` (inside `target`): a primary
// submovement and a correction, superposed, with arc and tremor, sampled at
// the trackpad's rate. The last sample is where the pointer settles.
std::vector<MouseSample> PlanReach(Rng& rng,
                                   const Traits& traits,
                                   Point from,
                                   Point aim,
                                   const Rect& target);

// Stillness between arriving and pressing; how long the button stays down.
double SettleBeforePressMs(Rng& rng, const Traits& traits);
double ClickHoldMs(Rng& rng, const Traits& traits);
double DoubleClickGapMs(Rng& rng);

// ---- keyboard ---------------------------------------------------------------

struct Key {
  uint16_t code = 0;          // macOS virtual key code
  std::u16string chars;       // NSEvent characters
  std::u16string chars_ign;   // NSEvent charactersIgnoringModifiers
  bool shift = false;         // needs Shift
  int hand = 0;               // -1 left, +1 right, 0 either (space, thumbs)
  bool modifier = false;      // Shift/Command/Option/Control itself
};

// A character on a US keyboard; false if no key types it.
bool KeyForChar(char16_t c, Key* key);
// A named key: Enter, Tab, Backspace, Delete, Escape, Space, ArrowLeft/Right/
// Up/Down, Home, End, PageUp, PageDown, Shift, ShiftRight, Meta, MetaRight,
// Alt, AltRight, Control, ControlRight, or a single character.
bool KeyForName(const std::string& name, Key* key);

struct KeyStroke {
  double t_ms;
  bool down;
  Key key;
};

// Typing `text` (keys that exist on the keyboard): bursts, hand-dependent
// timing, rollover, opposite-hand Shift. Characters no key types are
// returned in `untypeable` with their position (inserted as text instead).
std::vector<KeyStroke> PlanTyping(Rng& rng,
                                  const Traits& traits,
                                  const std::u16string& text);

// A chord such as "Meta+a" or "Shift+Tab": modifiers down, key, release.
std::vector<KeyStroke> PlanChord(Rng& rng,
                                 const Traits& traits,
                                 const std::vector<Key>& modifiers,
                                 const Key& key);

// ---- trackpad scrolling ---------------------------------------------------------

// CGScrollPhase / CGMomentumScrollPhase values.
enum ScrollPhase { kNone = 0, kBegan = 1, kChanged = 2, kEnded = 4 };
enum MomentumPhase { kMomentumNone = 0, kMomentumBegin = 1, kMomentumContinue = 2,
                     kMomentumEnd = 3 };

struct ScrollSample {
  double t_ms;
  int dx;  // page pixels, positive = scroll right
  int dy;  // page pixels, positive = scroll down
  int phase;
  int momentum;
};

// Two-finger swipes (with macOS momentum) that move the page by about
// (dx, dy). Long distances take several swipes.
std::vector<ScrollSample> PlanScroll(Rng& rng,
                                     const Traits& traits,
                                     double dx,
                                     double dy);

}  // namespace tewaza::person

#endif  // TEWAZA_BROWSER_INPUT_PERSON_H_
