#ifndef AIRSIDE_BROWSER_INPUT_PERSON_H_
#define AIRSIDE_BROWSER_INPUT_PERSON_H_

// The simulated person behind the input: a body with two hands on a MacBook's
// trackpad and keyboard, and eyes that see the screen a little late.
//
// Actions are carried out by that body, so their timing and shape come from
// its mechanics and limits rather than from statistics of recorded people:
//  - a reach is a series of pushes of the finger, each planned from what the
//    eyes last saw and executed with noise that grows with speed; the person
//    corrects only when the pointer is about to miss (Fitts's law, the
//    number of corrections and the speed profile follow from that);
//  - the finger pivots about the wrist (curved paths), moves on a trackpad of
//    real size (it runs out of pad and has to lift and re-place), and its
//    motion reaches the screen through the macOS acceleration curve;
//  - typing is fingers travelling between real key positions; a finger can't
//    press a key before it has released the last one and got there, hands
//    work in parallel (rollover), text is copied a few words at a time;
//  - the right hand is either on the trackpad or on the keyboard, and moving
//    it takes time;
//  - scrolling is two fingers swiped on the same trackpad, then macOS
//    momentum.
// Plain C++ (no Chromium), so it can be simulated offline.

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "airside/browser/input/keys.h"

namespace airframe::person {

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
  double Uniform();  // [0, 1)
  double Normal(double mean, double sd);
  double LogNormal(double median, double sigma);
  bool Chance(double p) { return Uniform() < p; }

 private:
  uint64_t s_[2];
};

// Who the person is: physical and skill parameters, stable per name,
// varying between people within human ranges.
struct Traits {
  // Arm and hand.
  double hand_mm = 95;        // fingertip to wrist pivot
  double motor_noise = 0.07;  // endpoint spread along a push, per distance
  double aim_noise = 0.03;    // endpoint spread across a push, per distance
  double undershoot = 0.94;   // first pushes stop short on average
  double move_ms = 260;       // duration of a 40 mm finger push
  double impulse = 0.28;      // spread of the muscles' lognormal impulse
                              // (asymmetry of a push's speed profile)
  double joint_lag = 0.12;    // timing mismatch of wrist and finger joints
  double tremor_mm = 0.02;    // physiological tremor
  // Eyes and decisions.
  double feedback_ms = 110;   // from seeing the pointer to correcting it
  double reaction_ms = 230;   // simple visual reaction time
  double press_latency_ms = 150;  // from deciding to press to the click
  double settle_ms = 35;      // a reach flowing into its click (one motor
                              // chunk), from landing to the press
  // Keyboard.
  double cadence_ms = 240;    // comfortable time between strokes (skill)
  double finger_ms = 55;      // finger travel, per bit of Fitts difficulty
  double dwell_ms = 112;      // how long a key stays down
  int memory_chars = 7;       // text held in mind while copying
  double glance_ms = 420;     // looking back at the text being copied
  int shift_side = 0;         // 0: other hand's Shift (as taught); +1/-1:
                              // always the right/left one
  double homing_ms = 380;     // a hand between trackpad and keyboard
  // Trackpad.
  double press_ms = 110;      // a click's press
  double flick = 1;           // how hard scroll swipes are thrown
  static Traits ForName(const std::string& name);
};

struct MouseSample {
  double t_ms;
  Point p;
};

// CGScrollPhase / CGMomentumScrollPhase values.
enum ScrollPhase { kNone = 0, kBegan = 1, kChanged = 2, kEnded = 4 };
enum MomentumPhase {
  kMomentumNone = 0,
  kMomentumBegin = 1,
  kMomentumContinue = 2,
  kMomentumEnd = 3
};

struct ScrollSample {
  double t_ms;
  int dx;  // page pixels, positive = scroll right
  int dy;  // page pixels, positive = scroll down
  int phase;
  int momentum;
};

// One swipe of two fingers (with its momentum), timed from its touch.
struct Swipe {
  double pause_before_ms = 0;  // the hand getting there, or since the last
                               // swipe's fingers lifted
  std::vector<ScrollSample> samples;
};

// A sample of two fingers pinching: the scale change since the last one
// (NSEvent magnification) and the gesture phase (kBegan/kChanged/kEnded).
struct PinchSample {
  double t_ms;
  double magnification;
  int phase;
};

struct KeyStroke {
  double t_ms;
  bool down;
  Key key;
};

class Person {
 public:
  Person(const Traits& traits, uint64_t seed);
  Person(const Person&) = delete;
  Person& operator=(const Person&) = delete;
  ~Person();

  const Traits& traits() const { return traits_; }
  // Where the pointer is (CSS px in the viewport), once it has been used.
  const std::optional<Point>& pointer() const { return cursor_; }

  // ---- reaching ----
  // One look at a time: StartReach, then Step with where the target is now
  // (it may have moved) until a step says done. Each step is the motion
  // until the eyes next check the pointer, timed from the step's start.
  struct ReachStep {
    std::vector<MouseSample> samples;
    double duration_ms = 0;
    bool done = false;
    double press_after_ms = 0;
  };
  // When done, `press_after_ms` is when a press lands after the last
  // sample: the press was set going when the eyes saw the pointer would
  // land on target, and takes its own motor time.
  void StartReach();
  ReachStep Step(const Rect& target);

  // A freehand stroke through `points` (the caller holds the button).
  std::vector<MouseSample> Trace(const std::vector<Point>& points);

  double VerifyMs();
  double ClickHoldMs();
  double DoubleClickGapMs();
  double ReactionMs();
  // Holding still with the button down before moving (a grip).
  double GripMs();

  // ---- keyboard ----
  // Typed text; characters no key types are text input (code 0xFFFF),
  // entered the slow way (the character viewer).
  std::vector<KeyStroke> Type(const std::u16string& text);
  std::vector<KeyStroke> Chord(const std::vector<Key>& modifiers, const Key& key);

  // ---- trackpad scrolling and pinching ----
  std::vector<Swipe> Scroll(double dx, double dy);
  // Zooming by `scale` (2 = twice as big, 0.5 = half): fingers spread or
  // close, as many times as their span allows. Timed from now.
  std::vector<PinchSample> Pinch(double scale);

 private:
  struct Push {
    double t0, duration;  // ms
    double dtheta, dr;    // wrist rotation (rad) and finger reach (mm)
    double lag_theta, lag_r;  // ms each joint starts late
    double end() const { return t0 + duration + std::max(lag_theta, lag_r); }
  };
  struct FingerState {
    double theta, r;
  };

  // Hands.
  double RightHandToTrackpad();
  double HandsToKeyboard(bool need_right);
  void PlaceFinger(double x_mm, double y_mm);

  // The finger on the pad at person-time t (no tremor).
  FingerState FingerAt(double t) const;
  Point PadPoint(FingerState s) const;
  FingerState Polar(Point pad) const;
  double MotionEnd() const;
  // Plays the motion from now to `until`, recording pointer samples.
  void Advance(double until, double base, std::vector<MouseSample>* out);
  // Pointer travel from the finger's motion between two times (the macOS
  // curve applied to the finger's speed along the way).
  Point Travel(double from, double to) const;
  // Where the pointer will stop if no new push starts.
  Point PredictLanding() const;
  // Plans the next push towards `target` from `land`; false if it needs the
  // finger to lift and re-place first.
  bool PlanPush(const Rect& target, Point land, double start, double* look_at);
  void Clutch(Point toward);
  // Lets any push still in flight finish (between actions).
  void Settle();

  Traits traits_;
  Rng rng_;

  std::optional<Point> cursor_;
  bool right_on_trackpad_ = true;
  Point pivot_;            // wrist, in pad mm
  FingerState rest_;       // finger state with all finished pushes folded in
  std::vector<Push> pushes_;
  double clock_ = 0;       // person time within the current reach (ms)
  double next_sample_ = 0;
  double last_t_ = 0;      // time of the last digitizer sample
  Point pending_;          // pointer travel not yet reported (under the
                           // sensor's resolution)
  Point last_finger_;
  Point reported_finger_;  // where the sensor last reported the finger
  Point tremor_;
  double delay_ = 0;       // before the reach can start (homing)
  int pushes_made_ = 0;
  bool clutch_pending_ = false;
  Point clutch_dir_;
  // The target as last seen in this reach, to judge how it moves.
  std::optional<Point> seen_target_;
  double seen_at_ = 0;
  Point target_velocity_;  // px per ms
};

}  // namespace airframe::person

#endif  // AIRSIDE_BROWSER_INPUT_PERSON_H_
