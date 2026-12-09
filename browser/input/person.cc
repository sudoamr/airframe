#include "airside/browser/input/person.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

#include "build/build_config.h"

namespace airframe::person {

namespace {

constexpr double kPi = std::numbers::pi;

// ---- the devices: a 16" MacBook Pro ----------------------------------------------

// Trackpad surface (mm) and how close to its edge a finger works.
constexpr double kPadW = 160, kPadH = 100, kPadMargin = 4;
// The digitizer reports at 120 Hz; the display (and so momentum) also runs
// at 120 Hz.
constexpr double kSampleMs = 8.33;
// macOS pointer acceleration: screen points per finger mm, rising with
// finger speed (default tracking speed).
constexpr double kGainSlow = 2.4, kGainFast = 15.0, kGainHalfSpeed = 110;
// Scrolling: page pixels per finger mm, also accelerated.
constexpr double kScrollSlow = 4.0, kScrollFast = 14.0, kScrollHalfSpeed = 150;
// Momentum after a swipe: velocity decays with this time constant, and only
// starts if the fingers leave the pad moving at least this fast.
constexpr double kMomentumTauMs = 240, kMomentumMinSpeed = 40;
// The longest comfortable two-finger stroke along the pad.
constexpr double kMaxStrokeMm = 60;

uint64_t SplitMix(uint64_t& x) {
  uint64_t z = (x += 0x9E3779B97F4A7C15ull);
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
  return z ^ (z >> 31);
}

double Clamp(double v, double lo, double hi) {
  return std::max(lo, std::min(hi, v));
}

// A push's progress: the lognormal impulse response of the neuromuscular
// system (Plamondon's kinematic theory), 0..1 over the push. Speed rises
// fast and falls slowly; `sigma` sets how asymmetric.
double Impulse(double u, double sigma) {
  if (u <= 0) {
    return 0;
  }
  if (u >= 1) {
    return 1;
  }
  const double z = (std::log(u) + 3 * sigma) / sigma;
  return 0.5 * std::erfc(-z / std::sqrt(2.0)) / 0.99865;
}
double ImpulseSlope(double u, double sigma) {
  if (u <= 0 || u >= 1) {
    return 0;
  }
  const double z = (std::log(u) + 3 * sigma) / sigma;
  return std::exp(-z * z / 2) / (std::sqrt(2 * kPi) * sigma * u) / 0.99865;
}

// Minimum-jerk profile (the smoothest movement), position and its slope.
double MinJerk(double u) {
  u = Clamp(u, 0, 1);
  return u * u * u * (10 - 15 * u + 6 * u * u);
}
double MinJerkSlope(double u) {
  u = Clamp(u, 0, 1);
  return 30 * u * u * (1 - u) * (1 - u);
}

double Len(Point p) {
  return std::hypot(p.x, p.y);
}
Point Add(Point a, Point b) {
  return {a.x + b.x, a.y + b.y};
}
Point Sub(Point a, Point b) {
  return {a.x - b.x, a.y - b.y};
}
Point Mul(Point a, double k) {
  return {a.x * k, a.y * k};
}

double PointerGain(double mm_per_s) {
  const double v2 = mm_per_s * mm_per_s;
  return kGainSlow + (kGainFast - kGainSlow) * v2 /
                         (v2 + kGainHalfSpeed * kGainHalfSpeed);
}

double ScrollGain(double mm_per_s) {
  const double v2 = mm_per_s * mm_per_s;
  return kScrollSlow + (kScrollFast - kScrollSlow) * v2 /
                           (v2 + kScrollHalfSpeed * kScrollHalfSpeed);
}

// Pointer travel (points) of a finger push of `mm` over `ms`.
double PointerTravel(double mm, double ms, double sigma) {
  constexpr int kSteps = 64;
  double total = 0;
  for (int i = 0; i < kSteps; ++i) {
    const double u = (i + 0.5) / kSteps;
    const double v = mm / (ms / 1000) * ImpulseSlope(u, sigma);  // mm/s
    total += PointerGain(v) * v * (ms / 1000) / kSteps;
  }
  return total;
}

// The finger push (mm) that moves the pointer `points` in `ms`.
double PushFor(double points, double ms, double sigma) {
  double lo = 0, hi = 300;
  for (int i = 0; i < 40; ++i) {
    const double mid = (lo + hi) / 2;
    (PointerTravel(mid, ms, sigma) < points ? lo : hi) = mid;
  }
  return (lo + hi) / 2;
}

// A swipe's page travel: the stroke until the fingers lift at `lift` (0..1
// of the planned stroke), then momentum.
double SwipeTravel(double mm, double ms, double lift, bool* momentum = nullptr) {
  constexpr int kSteps = 40;
  double total = 0;
  for (int i = 0; i < kSteps; ++i) {
    const double u = (i + 0.5) / kSteps * lift;
    const double v = mm / (ms / 1000) * MinJerkSlope(u);
    total += ScrollGain(v) * v * (ms / 1000) * lift / kSteps;
  }
  const double v_lift = mm / (ms / 1000) * MinJerkSlope(lift);
  const bool coasts = lift < 1 && v_lift > kMomentumMinSpeed;
  if (momentum) {
    *momentum = coasts;
  }
  if (coasts) {
    total += ScrollGain(v_lift) * v_lift * kMomentumTauMs / 1000;
  }
  return total;
}

}  // namespace

// ---- Rng ------------------------------------------------------------------------

Rng::Rng(uint64_t seed) {
  uint64_t x = seed;
  s_[0] = SplitMix(x);
  s_[1] = SplitMix(x);
}

double Rng::Uniform() {
  uint64_t s1 = s_[0];
  const uint64_t s0 = s_[1];
  const uint64_t result = s0 + s1;
  s_[0] = s0;
  s1 ^= s1 << 23;
  s_[1] = s1 ^ s0 ^ (s1 >> 18) ^ (s0 >> 5);
  return (result >> 11) * 0x1.0p-53;
}

double Rng::Normal(double mean, double sd) {
  const double u1 = std::max(Uniform(), 1e-12);
  const double u2 = Uniform();
  return mean + sd * std::sqrt(-2 * std::log(u1)) * std::cos(2 * kPi * u2);
}

double Rng::LogNormal(double median, double sigma) {
  return median * std::exp(Normal(0, sigma));
}

// ---- traits -----------------------------------------------------------------------

Traits Traits::ForName(const std::string& name) {
  uint64_t h = 1469598103934665603ull;  // FNV-1a
  for (unsigned char c : name) {
    h = (h ^ c) * 1099511628211ull;
  }
  Rng rng(h);
  Traits t;
  t.hand_mm = Clamp(rng.Normal(95, 7), 80, 110);
  t.motor_noise = Clamp(rng.LogNormal(0.07, 0.2), 0.04, 0.12);
  t.aim_noise = Clamp(rng.LogNormal(0.03, 0.2), 0.015, 0.06);
  t.undershoot = Clamp(rng.Normal(0.94, 0.02), 0.88, 0.98);
  t.move_ms = Clamp(rng.LogNormal(260, 0.15), 180, 380);
  t.impulse = Clamp(rng.Normal(0.28, 0.04), 0.18, 0.4);
  t.joint_lag = Clamp(rng.Normal(0.12, 0.03), 0.04, 0.2);
  t.tremor_mm = Clamp(rng.Normal(0.02, 0.006), 0.008, 0.04);
  t.feedback_ms = Clamp(rng.Normal(110, 15), 80, 150);
  t.reaction_ms = Clamp(rng.LogNormal(230, 0.12), 170, 320);
  t.press_latency_ms = Clamp(rng.LogNormal(150, 0.15), 100, 230);
  t.settle_ms = Clamp(rng.LogNormal(35, 0.25), 15, 80);
  // Typing speed: a fast typist's. Dhakal et al. 2018 (136M keystrokes)
  // measured a mean inter-key interval of ~240 ms (52 WPM), fast typists
  // half that; with the rest of this model these give 75-105 WPM across
  // people (median ~90), inter-key intervals of 45-265 ms.
  t.cadence_ms = Clamp(rng.LogNormal(150, 0.2), 95, 260);
  t.finger_ms = Clamp(rng.Normal(55, 8), 35, 80);
  t.dwell_ms = Clamp(rng.Normal(112, 12), 85, 145);
  // Eye-hand span: what is typed is mostly known (a query, a name), held a
  // couple of words at a time, with quick looks back.
  t.memory_chars =
      static_cast<int>(Clamp(std::round(rng.Normal(12, 2.5)), 6, 20));
  t.glance_ms = Clamp(rng.LogNormal(320, 0.2), 200, 550);
  // Plenty of people use one Shift key for everything.
  const double habit = rng.Uniform();
  t.shift_side = habit < 0.45 ? 0 : (habit < 0.85 ? 1 : -1);
  t.homing_ms = Clamp(rng.Normal(380, 40), 300, 480);
  t.press_ms = Clamp(rng.Normal(110, 12), 80, 145);
  t.flick = Clamp(rng.Normal(1.0, 0.12), 0.7, 1.3);
  return t;
}

// ---- body -------------------------------------------------------------------------

Person::Person(const Traits& traits, uint64_t seed) : traits_(traits), rng_(seed) {
  PlaceFinger(kPadW * 0.58 + rng_.Normal(0, 8), kPadH * 0.6 + rng_.Normal(0, 6));
}

Person::~Person() = default;

void Person::PlaceFinger(double x_mm, double y_mm) {
  const Point f{Clamp(x_mm, kPadMargin + 6, kPadW - kPadMargin - 6),
                Clamp(y_mm, kPadMargin + 6, kPadH - kPadMargin - 6)};
  // The wrist rests below and a little to the right of the fingertip.
  pivot_ = {f.x + 12, f.y + traits_.hand_mm * 0.82};
  rest_ = Polar(f);
  pushes_.clear();
  last_finger_ = f;
  reported_finger_ = f;
  tremor_ = {0, 0};
  last_t_ = clock_;
}

double Person::RightHandToTrackpad() {
  if (right_on_trackpad_) {
    return 0;
  }
  right_on_trackpad_ = true;
  PlaceFinger(kPadW * 0.58 + rng_.Normal(0, 8), kPadH * 0.6 + rng_.Normal(0, 6));
  return rng_.LogNormal(traits_.homing_ms, 0.15);
}

double Person::HandsToKeyboard(bool need_right) {
  if (!need_right || !right_on_trackpad_) {
    return 0;
  }
  right_on_trackpad_ = false;
  return rng_.LogNormal(traits_.homing_ms, 0.15);
}

Point Person::PadPoint(FingerState s) const {
  return {pivot_.x + s.r * std::sin(s.theta), pivot_.y - s.r * std::cos(s.theta)};
}

Person::FingerState Person::Polar(Point pad) const {
  const double dx = pad.x - pivot_.x, dy = pivot_.y - pad.y;
  return {std::atan2(dx, dy), std::hypot(dx, dy)};
}

Person::FingerState Person::FingerAt(double t) const {
  FingerState s = rest_;
  for (const Push& p : pushes_) {
    s.theta += p.dtheta * Impulse((t - p.t0 - p.lag_theta) / p.duration, traits_.impulse);
    s.r += p.dr * Impulse((t - p.t0 - p.lag_r) / p.duration, traits_.impulse);
  }
  return s;
}

double Person::MotionEnd() const {
  double end = -1;
  for (const Push& p : pushes_) {
    end = std::max(end, p.end());
  }
  return end;
}

void Person::Advance(double until, double base, std::vector<MouseSample>* out) {
  while (next_sample_ <= until) {
    const double t = next_sample_;
    const bool moving = t < MotionEnd();
    Point f = PadPoint(FingerAt(t));
    pending_ = Add(pending_, Travel(last_t_, t));
    if (moving) {
      // Tremor rides on the motion at the gain of the moment (a finger at
      // rest keeps its offset).
      const Point old_tremor = tremor_;
      tremor_ = {0.75 * tremor_.x + rng_.Normal(0, traits_.tremor_mm),
                 0.75 * tremor_.y + rng_.Normal(0, traits_.tremor_mm)};
      const double speed =
          Len(Sub(f, last_finger_)) / (std::max(t - last_t_, 1.0) / 1000);
      pending_ = Add(pending_, Mul(Sub(tremor_, old_tremor), PointerGain(speed)));
    }
    f = Add(f, tremor_);
    const double dt = Clamp(rng_.Normal(kSampleMs, 0.2), 7.6, 9.1);
    last_finger_ = f;
    last_t_ = t;
    // A finger at rest sends nothing; a moving one is reported each sample
    // it has moved past the sensor's resolution, and only then does the
    // pointer move.
    if (moving && Len(Sub(f, reported_finger_)) >= 0.008 && Len(pending_) >= 0.05) {
      *cursor_ = Add(*cursor_, pending_);
      pending_ = {0, 0};
      out->push_back({t - base, *cursor_});
      reported_finger_ = f;
    }
    // Fold finished pushes into the resting state.
    for (size_t i = 0; i < pushes_.size();) {
      if (t >= pushes_[i].end()) {
        rest_.theta += pushes_[i].dtheta;
        rest_.r += pushes_[i].dr;
        pushes_.erase(pushes_.begin() + i);
      } else {
        ++i;
      }
    }
    next_sample_ += dt;
  }
  clock_ = std::max(clock_, until);
}

Point Person::Travel(double from, double to) const {
  Point total{0, 0};
  if (to <= from) {
    return total;
  }
  const int steps = std::max(1, static_cast<int>(std::ceil((to - from) / 2)));
  const double h = (to - from) / steps;
  Point last = PadPoint(FingerAt(from));
  for (int i = 1; i <= steps; ++i) {
    const Point f = PadPoint(FingerAt(from + h * i));
    const Point d = Sub(f, last);
    total = Add(total, Mul(d, PointerGain(Len(d) / (h / 1000))));
    last = f;
  }
  return total;
}

Point Person::PredictLanding() const {
  const double end = MotionEnd();
  const Point now = Add(*cursor_, pending_);
  if (end <= last_t_) {
    return now;
  }
  return Add(now, Travel(last_t_, end));
}

namespace {

Rect Accept(const Rect& r) {
  // Nobody aims for the very edge.
  const double ix = std::min(0.15 * r.w, 6.0), iy = std::min(0.15 * r.h, 6.0);
  return {r.x + ix, r.y + iy, std::max(1.0, r.w - 2 * ix), std::max(1.0, r.h - 2 * iy)};
}

bool Inside(const Rect& r, Point p) {
  return p.x >= r.x && p.x <= r.x + r.w && p.y >= r.y && p.y <= r.y + r.h;
}

}  // namespace

bool Person::PlanPush(const Rect& target, Point land, double start_ms, double* look_at) {
  const Rect accept = Accept(target);
  // A first push goes for the middle; a correction only for getting well
  // inside (least effort), not back to the middle.
  Point aim = target.center();
  if (pushes_made_ > 0) {
    const double mx = accept.w * 0.2, my = accept.h * 0.2;
    aim = {Clamp(land.x, accept.x + mx, accept.x + accept.w - mx),
           Clamp(land.y, accept.y + my, accept.y + accept.h - my)};
  }
  const Point to = Sub(aim, land);
  const double dist = Len(to);
  const Point dir = Mul(to, 1 / std::max(dist, 1e-6));
  const Point perp{-dir.y, dir.x};

  // Speed-accuracy: a push scatters in proportion to its length and speed.
  // People use the tolerance they are given (endpoint spread ~ a quarter of
  // the target, along and across): faster for big targets, up to what the
  // arm can do; slower for small ones, partly, relying on corrections.
  const double w_along = std::abs(dir.x) * accept.w + std::abs(dir.y) * accept.h;
  const double w_across = std::abs(perp.x) * accept.w + std::abs(perp.y) * accept.h;
  double duration = 200, natural = 200;
  for (int i = 0; i < 4; ++i) {
    const double mm = PushFor(dist, duration, traits_.impulse);
    natural = std::max(70.0, traits_.move_ms * std::pow(mm / 40, 0.45));
    const double need = std::max(traits_.motor_noise * dist / (w_along / 4),
                                 traits_.aim_noise * dist / (w_across / 4));
    duration = natural * (need < 1 ? std::max(need, 0.65) : std::min(std::sqrt(need), 2.4));
  }
  const double scatter = natural / duration;
  // First pushes stop short; corrections less so.
  const bool primary = dist > 3 * std::min(w_along, w_across);
  const double reach = rng_.Normal(
      primary ? traits_.undershoot : 1 - (1 - traits_.undershoot) / 3, 0.015);
  const double along =
      dist * reach + rng_.Normal(0, traits_.motor_noise * dist * scatter);
  const double across = rng_.Normal(0, traits_.aim_noise * dist * scatter);
  const Point move = Add(Mul(dir, along), Mul(perp, across));
  const double points = Len(move);
  double mm = PushFor(points, duration, traits_.impulse);
  const Point fdir = Mul(move, 1 / std::max(points, 1e-6));

  // Where the finger is once the pushes in flight are done.
  const FingerState start = FingerAt(std::max(MotionEnd(), start_ms));
  const Point f0 = PadPoint(start);
  auto reachable = [&](Point f) {
    const FingerState s = Polar(f);
    return f.x >= kPadMargin && f.x <= kPadW - kPadMargin && f.y >= kPadMargin &&
           f.y <= kPadH - kPadMargin && s.r >= 0.55 * traits_.hand_mm &&
           s.r <= 1.1 * traits_.hand_mm && std::abs(s.theta) < 0.8;
  };
  if (!reachable(Add(f0, Mul(fdir, mm)))) {
    // The finger runs out of pad (or of reach): go as far as it can, then
    // lift and re-place it.
    double lo = 0, hi = 1;
    for (int i = 0; i < 20; ++i) {
      const double mid = (lo + hi) / 2;
      (reachable(Add(f0, Mul(fdir, mm * mid))) ? lo : hi) = mid;
    }
    clutch_pending_ = true;
    clutch_dir_ = dir;
    if (mm * lo < 3) {
      return false;
    }
    mm *= lo;
    duration = std::max(70.0, traits_.move_ms * std::pow(mm / 40, 0.45));
  }
  const FingerState end = Polar(Add(f0, Mul(fdir, mm)));
  // Wrist and finger joints don't start exactly together: paths curve.
  const double lag = rng_.Normal(0, traits_.joint_lag) * duration;
  pushes_.push_back({start_ms, duration, end.theta - start.theta, end.r - start.r,
                     std::max(0.0, lag), std::max(0.0, -lag)});
  ++pushes_made_;
  // The eyes judge where it will land while the push slows down.
  *look_at = start_ms + 0.6 * duration;
  return true;
}

void Person::Clutch(Point toward) {
  // Lift, carry the finger back through the air, touch down: no events.
  clock_ += rng_.LogNormal(150, 0.25);
  next_sample_ = std::max(next_sample_, clock_);
  last_t_ = clock_;
  const double extent =
      std::abs(toward.x) * kPadW + std::abs(toward.y) * kPadH;
  PlaceFinger(kPadW * 0.5 - toward.x * 0.3 * extent + rng_.Normal(0, 5),
              kPadH * 0.55 - toward.y * 0.3 * extent + rng_.Normal(0, 5));
}

void Person::Settle() {
  // What is left of a push is under the sensor's resolution: it stays
  // pending (reported with the next movement); the pointer doesn't move.
  if (cursor_) {
    pending_ = Sub(PredictLanding(), *cursor_);
  }
  rest_ = FingerAt(MotionEnd() + 1);
  pushes_.clear();
  last_finger_ = PadPoint(rest_);
  reported_finger_ = last_finger_;
  tremor_ = {0, 0};
}

void Person::StartReach() {
  Settle();
  clock_ = 0;
  next_sample_ = 0;
  last_t_ = 0;
  pushes_made_ = 0;
  clutch_pending_ = false;
  seen_target_.reset();
  target_velocity_ = {0, 0};
  delay_ = RightHandToTrackpad();
}

Person::ReachStep Person::Step(const Rect& target) {
  ReachStep out;
  const double base = clock_;
  if (!cursor_) {
    // The pointer comes onto the page from above (the toolbar).
    cursor_ = Point{Clamp(rng_.Normal(target.center().x, 220), 20, 1100), -30};
  }
  if (delay_ > 0) {
    clock_ += delay_;
    next_sample_ = std::max(next_sample_, clock_);
    last_t_ = clock_;
    delay_ = 0;
  }
  if (clutch_pending_) {
    Advance(std::max(MotionEnd(), clock_), base, &out.samples);
    clutch_pending_ = false;
    Clutch(clutch_dir_);
  }
  // A moving target: the eyes judge its velocity between looks (smoothly),
  // and the hand aims where it will be when the press lands.
  const Point center = target.center();
  if (seen_target_ && clock_ - seen_at_ > 20) {
    const Point v = Mul(Sub(center, *seen_target_), 1 / (clock_ - seen_at_));
    target_velocity_ = Add(Mul(target_velocity_, 0.4), Mul(v, 0.6));
  }
  seen_target_ = center;
  seen_at_ = clock_;
  auto ahead = [&](double ms) {
    Rect r = target;
    r.x += target_velocity_.x * ms;
    r.y += target_velocity_.y * ms;
    return r;
  };
  const Point land = PredictLanding();
  const Point seen{land.x + rng_.Normal(0, 0.8), land.y + rng_.Normal(0, 0.8)};
  const double to_press =
      std::max(MotionEnd() - clock_, 0.0) + traits_.settle_ms;
  if (Inside(Accept(ahead(to_press)), seen) || pushes_made_ >= 16) {
    // Moving and clicking run as one motor chunk: the press follows the
    // landing. Already on target, pressing is a fresh decision.
    const bool moved = pushes_made_ > 0;
    Advance(std::max(MotionEnd(), clock_), base, &out.samples);
    out.press_after_ms =
        moved ? Clamp(rng_.LogNormal(traits_.settle_ms, 0.7), 4, 500)
              : rng_.LogNormal(traits_.press_latency_ms, 0.3);
    Settle();
    out.done = true;
  } else {
    // The first push was decided before the reach; a correction starts one
    // visual-feedback delay after the look that called for it.
    const double start =
        clock_ + (pushes_made_ ? rng_.LogNormal(traits_.feedback_ms, 0.15) : 0);
    double look = start;
    // Lead the target by the time until this push would land and press.
    const double lead = (start - clock_) + traits_.move_ms * 0.9 + traits_.settle_ms;
    if (PlanPush(ahead(lead), land, start, &look)) {
      Advance(look, base, &out.samples);
    }
  }
  out.duration_ms = clock_ - base;
  return out;
}

double Person::VerifyMs() {
  return Clamp(rng_.LogNormal(traits_.press_latency_ms * 0.4, 0.6), 8, 600);
}

double Person::ClickHoldMs() {
  return Clamp(rng_.LogNormal(traits_.press_ms, 0.22), 55, 260);
}

double Person::DoubleClickGapMs() {
  return Clamp(rng_.LogNormal(105, 0.22), 60, 220);
}

double Person::ReactionMs() {
  return std::max(150.0, rng_.LogNormal(traits_.reaction_ms, 0.15));
}

double Person::GripMs() {
  return Clamp(rng_.LogNormal(110, 0.4), 40, 400);
}

// ---- freehand -------------------------------------------------------------------

std::vector<MouseSample> Person::Trace(const std::vector<Point>& points) {
  std::vector<MouseSample> out;
  if (points.empty()) {
    return out;
  }
  if (!cursor_) {
    cursor_ = points[0];
  }
  // A smooth curve through the points (Catmull-Rom), about 1 px apart.
  std::vector<Point> ctrl{*cursor_};
  ctrl.insert(ctrl.end(), points.begin(), points.end());
  std::vector<Point> path{ctrl[0]};
  for (size_t i = 0; i + 1 < ctrl.size(); ++i) {
    const Point p0 = ctrl[i ? i - 1 : 0], p1 = ctrl[i], p2 = ctrl[i + 1],
                p3 = ctrl[std::min(i + 2, ctrl.size() - 1)];
    const int n = std::max(2, static_cast<int>(Len(Sub(p2, p1))));
    for (int k = 1; k <= n; ++k) {
      const double u = static_cast<double>(k) / n, u2 = u * u, u3 = u2 * u;
      auto f = [&](double a, double b, double c, double d) {
        return 0.5 * (2 * b + (-a + c) * u + (2 * a - 5 * b + 4 * c - d) * u2 +
                      (-a + 3 * b - 3 * c + d) * u3);
      };
      path.push_back({f(p0.x, p1.x, p2.x, p3.x), f(p0.y, p1.y, p2.y, p3.y)});
    }
  }
  std::vector<double> at{0};
  for (size_t i = 1; i < path.size(); ++i) {
    at.push_back(at.back() + Len(Sub(path[i], path[i - 1])));
  }
  const double length = at.back();
  if (length < 1) {
    return out;
  }
  // Speed follows the two-thirds power law of drawing: slower where the
  // path bends.
  const double k = 70 * (260 / traits_.move_ms) * rng_.LogNormal(1, 0.1);
  auto curvature = [&](size_t i) {
    const size_t a = i >= 4 ? i - 4 : 0, b = std::min(i + 4, path.size() - 1);
    if (b <= a + 1) {
      return 0.0;
    }
    const Point u = Sub(path[i], path[a]), v = Sub(path[b], path[i]);
    const double turn = std::abs(std::atan2(u.x * v.y - u.y * v.x, u.x * v.x + u.y * v.y));
    return turn / std::max(1.0, at[b] - at[a]);
  };
  double s = 0, t = 0, wobble = 0;
  size_t i = 0;
  while (s < length) {
    while (i + 1 < at.size() && at[i + 1] < s) {
      ++i;
    }
    const double ramp = std::pow(Clamp(std::min(s, length - s) / 40, 0.15, 1), 0.6);
    const double v = std::max(25.0, k * std::pow(std::max(curvature(i), 0.002), -1.0 / 3) * ramp);
    const double dt = Clamp(rng_.Normal(kSampleMs, 0.2), 7.6, 9.1);
    t += dt;
    s = std::min(length, s + v * dt / 1000);
    wobble = 0.96 * wobble + rng_.Normal(0, 0.12 + v / 3000);
    while (i + 1 < at.size() && at[i + 1] < s) {
      ++i;
    }
    const size_t j = std::min(i + 1, path.size() - 1);
    const double seg = std::max(1e-6, at[j] - at[i]);
    const double u = Clamp((s - at[i]) / seg, 0, 1);
    const Point p = Add(path[i], Mul(Sub(path[j], path[i]), u));
    const Point tangent = Mul(Sub(path[j], path[i]), 1 / seg);
    const Point q{p.x - tangent.y * wobble, p.y + tangent.x * wobble};
    out.push_back({t, q});
  }
  if (!out.empty()) {
    cursor_ = out.back().p;
  }
  return out;
}

// ---- keyboard ---------------------------------------------------------------------

namespace {

double Dist(double ax, double ay, double bx, double by) {
  return std::hypot(ax - bx, ay - by);
}

}  // namespace

std::vector<KeyStroke> Person::Type(const std::u16string& text) {
  std::vector<KeyStroke> out;
  struct Press {
    Key key;
    bool word_start = false;
    int word_len = 0;
  };
  std::vector<Press> presses;
  bool need_right = false;
  for (size_t i = 0; i < text.size(); ++i) {
    const bool starts = i == 0 || text[i - 1] == u' ';
    int len = 0;
    if (starts) {
      while (i + len < text.size() && text[i + len] != u' ') {
        ++len;
      }
    }
    std::vector<Key> keys = KeysForChar(text[i]);
    if (keys.empty()) {
      Key insert;
      insert.code = 0xFFFF;
      insert.chars = std::u16string(1, text[i]);
      insert.finger = -1;
      keys.push_back(insert);
    }
    for (size_t k = 0; k < keys.size(); ++k) {
      need_right |= keys[k].finger >= 0 && keys[k].hand > 0;
      presses.push_back({keys[k], starts && k == 0, len});
    }
  }
  need_right |= traits_.shift_side > 0;
  double t = HandsToKeyboard(need_right);

  // Each finger: where its last key was and when it let go.
  std::array<double, kFingers> key_x, key_y, up_at;
  for (int f = 0; f < kFingers; ++f) {
    FingerHome(f, &key_x[f], &key_y[f]);
    up_at[f] = -1e9;
  }
  auto position = [&](int f, double when, double* x, double* y) {
    double hx, hy;
    FingerHome(f, &hx, &hy);
    const double back = Clamp((when - up_at[f]) / 150, 0, 1);  // drifts home
    *x = key_x[f] + (hx - key_x[f]) * back;
    *y = key_y[f] + (hy - key_y[f]) * back;
  };
  auto travel_ms = [&](int f, const Key& k, double when) {
    double x, y;
    position(f, when, &x, &y);
    const double d = Dist(x, y, k.x_mm, k.y_mm);
    return d < 2 ? 0.0 : 15 + traits_.finger_ms * std::log2(1 + d / 12);
  };
  std::array<double, 2> hand_down = {-1e9, -1e9};

  struct Held {
    bool down = false;
    size_t up_index = 0;
    double up_t = 0;
    int finger = -1;
    std::string name;
  };
  Held shift, option;
  double last_down = -1e9;  // the last key's down
  // Lets go of a modifier at `at` at the earliest, after the key it was for
  // went down (else that key types without it). When it goes up.
  auto release = [&](Held& h, double at) {
    double went_up = -1e9;
    if (h.down && out[h.up_index].t_ms > at) {
      at = std::max({at, out[h.up_index - 1].t_ms + 20, last_down + 10});
      out[h.up_index].t_ms = at;
      up_at[h.finger] = at;
      went_up = at;
    }
    h.down = false;
    return went_up;
  };

  double rhythm = t;
  int since_glance = 0;
  bool first = true;
  for (Press& p : presses) {
    Key& k = p.key;
    if (p.word_start && !first && since_glance + p.word_len > traits_.memory_chars) {
      // Look back at the text for the next words.
      rhythm += rng_.LogNormal(traits_.glance_ms, 0.35);
      since_glance = 0;
    }
    if (k.finger < 0) {
      // No key types it: the character viewer, searched and clicked.
      const double at = rhythm + rng_.LogNormal(1800, 0.3);
      out.push_back({at, true, k});
      rhythm = at;
      first = false;
      continue;
    }
    // Modifiers and the fingers they take.
    std::string shift_name, option_name;
    if (k.shift) {
      const int side =
          traits_.shift_side != 0 ? traits_.shift_side : (k.hand < 0 ? 1 : -1);
      shift_name = side < 0 ? "Shift" : "ShiftRight";
      const int sf = side < 0 ? kLeftPinky : kRightPinky;
      if (k.finger == sf) {
        k.finger = side < 0 ? kLeftRing : kRightRing;
      }
    }
    if (k.option) {
#if BUILDFLAG(IS_LINUX)
      // Linux's third level is AltGr, the right Alt (native_input_linux.cc).
      option_name = "AltRight";
#else
      option_name = k.finger == kLeftThumb ? "AltRight" : "Alt";
#endif
    }

    // A word is retrieved, then its letters run as one practiced motor
    // chunk, issued faster than one hand can follow: the next key's finger
    // gets ready while the other hand strikes, so alternating hands is
    // quick and the same hand is held back by its fingers.
    double interval = rng_.LogNormal(traits_.cadence_ms * 0.45, 0.35);
    if (p.word_start) {
      interval += rng_.LogNormal(traits_.cadence_ms * 0.6, 0.4);
    }
    const double intended = first ? t : rhythm + interval;
    const int f = k.finger;
    const int h = k.hand < 0 ? 0 : 1;
    // The finger has to be free and get there; one hand can't strike twice
    // faster than its fingers allow.
    double down = std::max(intended, std::max(up_at[f], t) + travel_ms(f, k, intended));
    const bool thumb = f == kLeftThumb || f == kRightThumb;
    if (!thumb) {
      down = std::max(down, hand_down[h] + 95);
    }
    down = std::max(down, last_down + 1);

    auto press_modifier = [&](Held& held, const std::string& name) {
      if (name.empty()) {
        if (held.down) {
          const double up =
              release(held, down - Clamp(rng_.LogNormal(20, 0.3), 8, 60));
          down = std::max(down, up + 8);  // this key types without it
        }
        return;
      }
      if (held.down && held.name == name && out[held.up_index].t_ms > down - 30) {
        return;  // still held from the previous key
      }
      if (held.down) {
        release(held, down - 30);
      }
      Key m;
      KeyForName(name, &m);
      const double lead = 25 + travel_ms(m.finger, m, down) +
                          Clamp(rng_.LogNormal(30, 0.5), 5, 150);
      // Not before the last key went down: that key would type with it.
      const double at = std::max(
          {down - lead, up_at[m.finger] + 10, t, last_down + 15});
      down = std::max(down, at + 20);
      out.push_back({at, true, m});
      held = {true, out.size(), 0, m.finger, name};
      out.push_back({at, false, m});  // timed below
    };
    press_modifier(shift, shift_name);
    press_modifier(option, option_name);

    const double hold = rng_.LogNormal(traits_.dwell_ms, 0.22) *
                        (f == kLeftPinky || f == kRightPinky ? 1.08 : 1.0);
    const double up = down + Clamp(hold, 45, 320);
    out.push_back({down, true, k});
    out.push_back({up, false, k});
    for (Held* held : {&shift, &option}) {
      if (held->down) {
        const double mup = up + Clamp(rng_.LogNormal(40, 0.45), 8, 200);
        out[held->up_index].t_ms = mup;
        up_at[held->finger] = mup;
      }
    }
    key_x[f] = k.x_mm;
    key_y[f] = k.y_mm;
    up_at[f] = up;
    if (!thumb) {
      hand_down[h] = down;
    }
    last_down = down;
    rhythm = down;
    first = false;
    ++since_glance;
  }
  std::stable_sort(out.begin(), out.end(),
                   [](const KeyStroke& a, const KeyStroke& b) { return a.t_ms < b.t_ms; });
  return out;
}

std::vector<KeyStroke> Person::Chord(const std::vector<Key>& modifiers, const Key& key) {
  std::vector<KeyStroke> out;
  bool need_right = key.hand > 0;
  for (const Key& m : modifiers) {
    need_right |= m.hand > 0;
  }
  double t = HandsToKeyboard(need_right);
  auto travel = [&](const Key& k) {
    double x, y;
    FingerHome(k.finger, &x, &y);
    const double d = Dist(x, y, k.x_mm, k.y_mm);
    return d < 2 ? 0.0 : 15 + traits_.finger_ms * std::log2(1 + d / 12);
  };
  for (const Key& m : modifiers) {
    t += travel(m);
    out.push_back({t, true, m});
    t += Clamp(rng_.LogNormal(60, 0.35), 25, 250);
  }
  t += travel(key);
  const double hold = Clamp(rng_.LogNormal(traits_.dwell_ms, 0.22), 50, 300);
  out.push_back({t, true, key});
  out.push_back({t + hold, false, key});
  t += hold;
  for (auto it = modifiers.rbegin(); it != modifiers.rend(); ++it) {
    t += Clamp(rng_.LogNormal(40, 0.45), 8, 200);
    out.push_back({t, false, *it});
  }
  return out;
}

// ---- trackpad scrolling ------------------------------------------------------------

std::vector<Swipe> Person::Scroll(double dx, double dy) {
  std::vector<Swipe> out;
  const double total = std::hypot(dx, dy);
  if (total < 1) {
    return out;
  }
  double pause = RightHandToTrackpad();  // before the first touch
  Point left{dx, dy};
  // Integer deltas, fractions carried over (as macOS does).
  double carry_x = 0, carry_y = 0;
  for (int n = 0; n < 24 && Len(left) > std::max(20.0, 0.05 * total); ++n) {
    const double dist = Len(left);
    const Point dir = Mul(left, 1 / dist);
    Swipe swipe;
    swipe.pause_before_ms = pause;
    // A short way: a slow drag that stops with the fingers (no momentum).
    // Further: a flick, the fingers leaving the pad while still moving.
    const bool slow = dist < 140;
    const double ms = slow ? Clamp(rng_.Normal(260, 40), 160, 400)
                           : Clamp(rng_.Normal(140, 25) / traits_.flick, 90, 220);
    const double lift = slow ? 1.0 : Clamp(rng_.Normal(0.7, 0.06), 0.55, 0.85);
    double lo = 0, hi = kMaxStrokeMm;
    for (int i = 0; i < 40; ++i) {
      const double mid = (lo + hi) / 2;
      (SwipeTravel(mid, ms, lift) < dist ? lo : hi) = mid;
    }
    const double stroke = std::min(kMaxStrokeMm, (lo + hi) / 2 * rng_.LogNormal(1, 0.12));
    // The fingers' path is a little off the page's axis (the wrist).
    const double angle = rng_.Normal(0, 0.06);
    const Point along{dir.x * std::cos(angle) - dir.y * std::sin(angle),
                      dir.x * std::sin(angle) + dir.y * std::cos(angle)};
    Point moved{0, 0};
    auto emit = [&](double at, Point d, int phase, int momentum) {
      carry_x += d.x;
      carry_y += d.y;
      const int ix = static_cast<int>(std::lround(carry_x));
      const int iy = static_cast<int>(std::lround(carry_y));
      carry_x -= ix;
      carry_y -= iy;
      moved = Add(moved, Point{static_cast<double>(ix), static_cast<double>(iy)});
      swipe.samples.push_back({at, ix, iy, phase, momentum});
    };
    // Fingers on the pad.
    double t = 0, prev = 0;
    bool began = false;
    const double lift_ms = ms * lift;
    while (t < lift_ms) {
      const double dt = Clamp(rng_.Normal(kSampleMs, 0.2), 7.6, 9.1);
      t = std::min(lift_ms, t + dt);
      const double pos = stroke * MinJerk(t / ms);
      const double mm = pos - prev;
      prev = pos;
      const double gain = ScrollGain(mm / (dt / 1000));
      const Point jitter{rng_.Normal(0, 0.015), rng_.Normal(0, 0.015)};
      emit(t, Add(Mul(along, mm * gain), Mul(jitter, gain)),
           began ? kChanged : kBegan, kMomentumNone);
      began = true;
    }
    t += Clamp(rng_.Normal(kSampleMs, 0.2), 7.6, 9.1);
    emit(t, {0, 0}, kEnded, kMomentumNone);
    // When the fingers touch again (that stops any momentum).
    const double next_touch = t + rng_.LogNormal(150, 0.35);
    bool coasts = false;
    SwipeTravel(stroke, ms, lift, &coasts);
    if (coasts) {
      const double v_lift = stroke / (ms / 1000) * MinJerkSlope(lift);
      const double v0 = ScrollGain(v_lift) * v_lift / 1000;  // px per ms
      double mt = 0;
      bool mbegan = false;
      while (true) {
        const double step = Clamp(rng_.Normal(kSampleMs, 0.15), 7.8, 8.9);
        const double d = v0 * kMomentumTauMs *
                         (std::exp(-mt / kMomentumTauMs) - std::exp(-(mt + step) / kMomentumTauMs));
        mt += step;
        if ((d < 0.5 && mbegan) || t + mt >= next_touch) {
          break;
        }
        emit(t + mt, Mul(along, d), kNone, mbegan ? kMomentumContinue : kMomentumBegin);
        mbegan = true;
      }
      if (mbegan) {
        emit(t + mt, {0, 0}, kNone, kMomentumEnd);
      }
      t += mt;
    }
    left = Sub(left, moved);
    pause = std::max(0.0, next_touch - t);
    out.push_back(std::move(swipe));
  }
  return out;
}

// ---- pinching ------------------------------------------------------------------------

std::vector<PinchSample> Person::Pinch(double scale) {
  std::vector<PinchSample> out;
  if (scale <= 0 || std::abs(std::log(scale)) < 0.01) {
    return out;
  }
  double t = RightHandToTrackpad();
  double left = std::log(scale);  // still to zoom (log scale)
  for (int n = 0; n < 12 && std::abs(left) > 0.04; ++n) {
    // Thumb and finger start some way apart and spread (or close) within
    // what the hand can span.
    const bool in = left > 0;
    const double span0 = in ? rng_.Normal(22, 4) : rng_.Normal(70, 8);
    const double limit = in ? std::log(85 / span0) : std::log(18 / span0);
    const double want = in ? std::min(left, limit) : std::max(left, limit);
    const double ms = Clamp(rng_.Normal(260, 50) * std::pow(std::abs(want) / 0.7, 0.4), 120, 600);
    const double got = want * rng_.LogNormal(1, 0.08);
    double prev = 0;
    double u = 0;
    bool began = false;
    double start = t;
    while (u < ms) {
      u = std::min(ms, u + Clamp(rng_.Normal(kSampleMs, 0.2), 7.6, 9.1));
      const double now = got * MinJerk(u / ms);
      out.push_back({start + u, std::exp(now - prev) - 1, began ? kChanged : kBegan});
      began = true;
      prev = now;
    }
    t = start + ms + Clamp(rng_.Normal(kSampleMs, 0.2), 7.6, 9.1);
    out.push_back({t, 0, kEnded});
    left -= got;
    t += rng_.LogNormal(220, 0.3);  // fingers lift and re-place
  }
  return out;
}

}  // namespace airframe::person
