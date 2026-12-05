#include "tewaza/browser/input/person.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <numbers>

#include "base/no_destructor.h"

namespace tewaza::person {

namespace {

constexpr double kPi = std::numbers::pi;

uint64_t SplitMix(uint64_t& x) {
  uint64_t z = (x += 0x9E3779B97F4A7C15ull);
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
  return z ^ (z >> 31);
}

double Clamp(double v, double lo, double hi) {
  return std::max(lo, std::min(hi, v));
}

// Minimum-jerk position profile, 0..1 -> 0..1.
double MinJerk(double u) {
  u = Clamp(u, 0, 1);
  return u * u * u * (10 - 15 * u + 6 * u * u);
}

double Dist(Point a, Point b) {
  return std::hypot(a.x - b.x, a.y - b.y);
}

// Trackpad sampling interval (MacBook trackpad: ~8.1 ms).
double SampleMs(Rng& rng) {
  return Clamp(rng.Normal(8.1, 0.28), 7.4, 8.9);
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
  double u1 = std::max(Uniform(), 1e-12);
  double u2 = Uniform();
  return mean + sd * std::sqrt(-2 * std::log(u1)) * std::cos(2 * kPi * u2);
}

double Rng::LogNormal(double median, double sigma) {
  return median * std::exp(Normal(0, sigma));
}

// ---- traits -------------------------------------------------------------------

Traits Traits::ForName(const std::string& name) {
  uint64_t h = 1469598103934665603ull;  // FNV-1a
  for (unsigned char c : name) {
    h = (h ^ c) * 1099511628211ull;
  }
  Rng rng(h);
  Traits t;
  t.speed = Clamp(rng.Normal(1.0, 0.08), 0.8, 1.2);
  t.precision = Clamp(rng.Normal(1.0, 0.12), 0.7, 1.3);
  t.curvature = Clamp(rng.Normal(1.0, 0.25), 0.4, 1.6);
  t.tremor_px = Clamp(rng.Normal(0.12, 0.03), 0.05, 0.2);
  t.iki_ms = rng.LogNormal(185, 0.1);
  t.key_hold_ms = Clamp(rng.Normal(125, 10), 95, 155);
  t.word_pause = Clamp(rng.Normal(0.25, 0.06), 0.1, 0.4);
  t.click_hold_ms = Clamp(rng.Normal(115, 10), 85, 145);
  t.settle_ms = rng.LogNormal(55, 0.2);
  t.swipe_scale = Clamp(rng.Normal(1.0, 0.12), 0.7, 1.3);
  t.drift = Clamp(rng.Normal(0.09, 0.02), 0.04, 0.15);
  t.hesitate = Clamp(rng.Normal(0.07, 0.02), 0.02, 0.12);
  // Many people use one Shift key for everything.
  const double habit = rng.Uniform();
  t.shift_habit = habit < 0.45 ? 0 : (habit < 0.85 ? 1 : -1);
  return t;
}

// ---- mouse ----------------------------------------------------------------------

Point AimPoint(Rng& rng, const Traits& traits, const Rect& target) {
  const Point c = target.center();
  // People aim near the middle of what they see, not at exact centres, and
  // never at the very edge. Big targets don't widen the spread much.
  const double sx = traits.precision * std::min(0.25 * target.w, 90.0);
  const double sy = traits.precision * std::min(0.25 * target.h, 90.0);
  return {Clamp(rng.Normal(c.x, sx), target.x + 0.08 * target.w,
                target.x + 0.92 * target.w),
          Clamp(rng.Normal(c.y, sy), target.y + 0.08 * target.h,
                target.y + 0.92 * target.h)};
}

std::vector<MouseSample> PlanReach(Rng& rng,
                                   const Traits& traits,
                                   Point from,
                                   Point aim,
                                   const Rect& target) {
  std::vector<MouseSample> out;
  const double d = Dist(from, aim);
  if (d < 1.0) {
    return out;
  }
  const double w = std::max(4.0, std::min(target.w, target.h));
  const double id = std::log2(d / w + 1);
  // Fitts's law; per-reach variability.
  const double mt =
      std::max(90.0, (55 + 92 * id) / traits.speed * rng.LogNormal(1, 0.12));

  // Primary submovement: aimed at the target, lands a little short and off
  // to the side, peaks in speed early (long deceleration).
  const Point dir{(aim.x - from.x) / d, (aim.y - from.y) / d};
  const Point perp{-dir.y, dir.x};
  const double gain = Clamp(rng.Normal(0.975, 0.02), 0.9, 1.01);
  const double lateral = rng.Normal(0, 0.022 * d * traits.precision);
  const Point end1{from.x + dir.x * d * gain + perp.x * lateral,
                   from.y + dir.y * d * gain + perp.y * lateral};
  const double t1 = mt * Clamp(rng.Normal(0.78, 0.05), 0.65, 0.9);
  const double warp = Clamp(rng.Normal(0.82, 0.06), 0.65, 0.95);
  // Most reaches are nearly straight; some swing wide (a heavy tail).
  const double arc = rng.Normal(0, 0.035 * d * traits.curvature) *
                     (rng.Chance(0.15) ? rng.LogNormal(3.0, 0.4) : 1.0);

  // Correction: from where the primary landed to the aim point, starting
  // before the primary has fully stopped (visual feedback), with a small
  // residual error of its own.
  const Point residual{rng.Normal(0, 0.04 * w), rng.Normal(0, 0.04 * w)};
  const Point delta{aim.x - end1.x + residual.x, aim.y - end1.y + residual.y};
  const double err = std::hypot(delta.x, delta.y);
  // Small misses are absorbed by the end of the primary push; bigger ones
  // get a visible corrective movement.
  const bool corrects = err > std::max(2.0, 0.12 * w);
  const double tc = corrects ? (85 + 55 * std::log2(err / (0.2 * w) + 1)) *
                                   rng.LogNormal(1, 0.15)
                             : 0;
  const double c0 = t1 * Clamp(rng.Normal(0.8, 0.06), 0.65, 0.95);
  const double total = std::max(t1, corrects ? c0 + tc : t1);

  auto position = [&](double t) {
    const double tau = Clamp(t / t1, 0, 1);
    const double s = MinJerk(std::pow(tau, warp));
    Point p{from.x + (end1.x - from.x) * s, from.y + (end1.y - from.y) * s};
    const double bend = arc * std::sin(kPi * s);
    p.x += perp.x * bend;
    p.y += perp.y * bend;
    if (corrects && t > c0) {
      const double sc = MinJerk(std::pow(Clamp((t - c0) / tc, 0, 1), 0.85));
      p.x += delta.x * sc;
      p.y += delta.y * sc;
    } else if (!corrects) {
      // Blend the small miss into the primary's final approach.
      const double sb = MinJerk(Clamp((t - 0.6 * t1) / (0.4 * t1), 0, 1));
      p.x += delta.x * sb;
      p.y += delta.y * sb;
    }
    return p;
  };

  // Sample at the trackpad's rate; a still hand sends no events.
  double t = 0;
  Point tremor{0, 0};
  Point last = from;
  while (t < total) {
    t = std::min(total, t + SampleMs(rng));
    tremor.x = 0.85 * tremor.x + rng.Normal(0, traits.tremor_px);
    tremor.y = 0.85 * tremor.y + rng.Normal(0, traits.tremor_px);
    Point p = position(t);
    p.x += tremor.x;
    p.y += tremor.y;
    if (Dist(p, last) >= 0.08 || t >= total) {
      out.push_back({t, p});
      last = p;
    }
  }
  return out;
}

double SettleBeforePressMs(Rng& rng, const Traits& traits) {
  return Clamp(rng.LogNormal(traits.settle_ms, 0.75), 6, 900);
}

double ClickHoldMs(Rng& rng, const Traits& traits) {
  return Clamp(rng.LogNormal(traits.click_hold_ms, 0.22), 55, 260);
}

double DoubleClickGapMs(Rng& rng) {
  return Clamp(rng.LogNormal(105, 0.22), 60, 220);
}

// ---- keyboard -------------------------------------------------------------------

namespace {

struct KeyDef {
  uint16_t code;
  char16_t base;     // unshifted character
  char16_t shifted;  // with Shift
  int hand;
};

// US ANSI layout, macOS virtual key codes.
const KeyDef kKeys[] = {
    {0, u'a', u'A', -1},  {1, u's', u'S', -1},  {2, u'd', u'D', -1},
    {3, u'f', u'F', -1},  {4, u'h', u'H', 1},   {5, u'g', u'G', -1},
    {6, u'z', u'Z', -1},  {7, u'x', u'X', -1},  {8, u'c', u'C', -1},
    {9, u'v', u'V', -1},  {11, u'b', u'B', -1}, {12, u'q', u'Q', -1},
    {13, u'w', u'W', -1}, {14, u'e', u'E', -1}, {15, u'r', u'R', -1},
    {16, u'y', u'Y', 1},  {17, u't', u'T', -1}, {18, u'1', u'!', -1},
    {19, u'2', u'@', -1}, {20, u'3', u'#', -1}, {21, u'4', u'$', -1},
    {22, u'6', u'^', 1},  {23, u'5', u'%', -1}, {24, u'=', u'+', 1},
    {25, u'9', u'(', 1},  {26, u'7', u'&', 1},  {27, u'-', u'_', 1},
    {28, u'8', u'*', 1},  {29, u'0', u')', 1},  {30, u']', u'}', 1},
    {31, u'o', u'O', 1},  {32, u'u', u'U', 1},  {33, u'[', u'{', 1},
    {34, u'i', u'I', 1},  {35, u'p', u'P', 1},  {37, u'l', u'L', 1},
    {38, u'j', u'J', 1},  {39, u'\'', u'"', 1}, {40, u'k', u'K', 1},
    {41, u';', u':', 1},  {42, u'\\', u'|', 1}, {43, u',', u'<', 1},
    {44, u'/', u'?', 1},  {45, u'n', u'N', 1},  {46, u'm', u'M', 1},
    {47, u'.', u'>', 1},  {49, u' ', u' ', 0},  {50, u'`', u'~', -1},
};

// NSEvent function-key characters.
constexpr char16_t kUp = 0xF700, kDown = 0xF701, kLeft = 0xF702,
                   kRight = 0xF703, kFwdDelete = 0xF728, kHome = 0xF729,
                   kEnd = 0xF72B, kPageUp = 0xF72C, kPageDown = 0xF72D;

Key Make(uint16_t code, std::u16string chars, int hand, bool modifier = false) {
  Key k;
  k.code = code;
  k.chars = chars;
  k.chars_ign = chars;
  k.hand = hand;
  k.modifier = modifier;
  return k;
}

const char* kPunct = ",.!?;:";

}  // namespace

bool KeyForChar(char16_t c, Key* key) {
  if (c == u'\n' || c == u'\r') {
    *key = Make(36, u"\r", 1);
    return true;
  }
  if (c == u'\t') {
    *key = Make(48, u"\t", -1);
    return true;
  }
  for (const KeyDef& d : kKeys) {
    if (c == d.base || c == d.shifted) {
      Key k;
      k.code = d.code;
      k.shift = c == d.shifted && d.base != d.shifted;
      k.chars = std::u16string(1, c);
      // charactersIgnoringModifiers keeps Shift on macOS.
      k.chars_ign = k.chars;
      k.hand = d.hand;
      *key = k;
      return true;
    }
  }
  return false;
}

bool KeyForName(const std::string& name, Key* key) {
  static const base::NoDestructor<std::map<std::string, Key>> kNamed({
      {"Enter", Make(36, u"\r", 1)},
      {"Return", Make(36, u"\r", 1)},
      {"Tab", Make(48, u"\t", -1)},
      {"Space", Make(49, u" ", 0)},
      {"Backspace", Make(51, u"\x7f", 1)},
      {"Delete", Make(117, std::u16string(1, kFwdDelete), 1)},
      {"Escape", Make(53, u"\x1b", -1)},
      {"ArrowLeft", Make(123, std::u16string(1, kLeft), 1)},
      {"ArrowRight", Make(124, std::u16string(1, kRight), 1)},
      {"ArrowDown", Make(125, std::u16string(1, kDown), 1)},
      {"ArrowUp", Make(126, std::u16string(1, kUp), 1)},
      {"Home", Make(115, std::u16string(1, kHome), 1)},
      {"End", Make(119, std::u16string(1, kEnd), 1)},
      {"PageUp", Make(116, std::u16string(1, kPageUp), 1)},
      {"PageDown", Make(121, std::u16string(1, kPageDown), 1)},
      {"Shift", Make(56, u"", -1, true)},
      {"ShiftRight", Make(60, u"", 1, true)},
      {"Meta", Make(55, u"", -1, true)},
      {"MetaRight", Make(54, u"", 1, true)},
      {"Alt", Make(58, u"", -1, true)},
      {"AltRight", Make(61, u"", 1, true)},
      {"Control", Make(59, u"", -1, true)},
      {"ControlRight", Make(62, u"", 1, true)},
  });
  if (auto it = kNamed->find(name); it != kNamed->end()) {
    *key = it->second;
    return true;
  }
  if (name.size() == 1) {
    return KeyForChar(static_cast<char16_t>(name[0]), key);
  }
  return false;
}

std::vector<KeyStroke> PlanTyping(Rng& rng,
                                  const Traits& traits,
                                  const std::u16string& text) {
  std::vector<KeyStroke> out;
  Key shift_left, shift_right;
  KeyForName("Shift", &shift_left);
  KeyForName("ShiftRight", &shift_right);

  double t = 0;           // time of the previous key down
  bool first = true;
  int prev_hand = 0;
  char16_t prev_char = 0;
  int held_shift = 0;     // -1 left, +1 right, 0 none
  double shift_up_at = 0;
  size_t shift_up_index = 0;

  auto release_shift = [&](double at) {
    out.push_back({at, false, held_shift < 0 ? shift_left : shift_right});
    held_shift = 0;
  };

  for (char16_t c : text) {
    Key key;
    if (!KeyForChar(c, &key)) {
      // No key types it (emoji, accents): text input, like the emoji picker.
      Key insert;
      insert.code = 0xFFFF;
      insert.chars = std::u16string(1, c);
      double at = first ? 0 : t + rng.LogNormal(400, 0.3);
      out.push_back({at, true, insert});
      t = at;
      first = false;
      prev_hand = 0;
      prev_char = c;
      continue;
    }
    double iki = 0;
    if (!first) {
      iki = rng.LogNormal(traits.iki_ms, 0.42);
      if (c == prev_char) {
        iki *= 1.35;  // same finger again
      } else if (key.hand != 0 && key.hand == prev_hand) {
        iki *= 1.18;  // same hand
      } else if (key.hand != 0 && prev_hand != 0) {
        iki *= 0.82;  // hands alternate
      }
      if (prev_char != u' ' && c != u' ' && rng.Chance(traits.hesitate)) {
        iki += rng.LogNormal(330, 0.5);  // a glance at the source, a doubt
      }
      if (prev_char == u' ' && rng.Chance(traits.word_pause)) {
        iki += rng.LogNormal(450, 0.5);  // thinking about the next word
      }
      if (prev_char && std::char_traits<char>::find(
                           kPunct, 6, static_cast<char>(prev_char))) {
        iki += rng.LogNormal(160, 0.5);
      }
      iki = std::max(iki, 35.0);
    }
    double down = t + iki;
    const double hold =
        Clamp(rng.LogNormal(traits.key_hold_ms, 0.27), 45, 320) *
        (key.shift ? 1.08 : 1.0);

    if (key.shift) {
      // Shift with the other hand's little finger.
      const int side = traits.shift_habit != 0
                           ? traits.shift_habit
                           : (key.hand < 0 ? 1 : (key.hand > 0 ? -1 : 1));
      if (held_shift == side) {
        // Still holding it from the previous capital: keep holding.
        out.erase(out.begin() + shift_up_index);
      } else {
        if (held_shift != 0) {
          release_shift(std::min(shift_up_at, down - 30));
        }
        double shift_down = down - Clamp(rng.LogNormal(75, 0.35), 25, 250);
        if (!first) {
          shift_down = std::max(shift_down, t + 15);
          down = std::max(down, shift_down + 25);
        }
        out.push_back({shift_down, true, side < 0 ? shift_left : shift_right});
        held_shift = side;
      }
      shift_up_at = down + hold + Clamp(rng.LogNormal(40, 0.45), 8, 200);
      shift_up_index = out.size();
      out.push_back({shift_up_at, false, side < 0 ? shift_left : shift_right});
    } else if (held_shift != 0 && shift_up_at > down - 8) {
      // Let go of Shift before the next lowercase key.
      out[shift_up_index].t_ms = down - Clamp(rng.LogNormal(20, 0.3), 8, 60);
      held_shift = 0;
    } else {
      held_shift = 0;
    }
    out.push_back({down, true, key});
    out.push_back({down + hold, false, key});
    t = down;
    first = false;
    prev_hand = key.hand;
    prev_char = c;
  }
  std::stable_sort(out.begin(), out.end(),
                   [](const KeyStroke& a, const KeyStroke& b) {
                     return a.t_ms < b.t_ms;
                   });
  return out;
}

std::vector<KeyStroke> PlanChord(Rng& rng,
                                 const Traits& traits,
                                 const std::vector<Key>& modifiers,
                                 const Key& key) {
  std::vector<KeyStroke> out;
  double t = 0;
  for (const Key& m : modifiers) {
    out.push_back({t, true, m});
    t += Clamp(rng.LogNormal(90, 0.3), 40, 250);
  }
  const double hold = Clamp(rng.LogNormal(traits.key_hold_ms, 0.25), 50, 300);
  out.push_back({t, true, key});
  out.push_back({t + hold, false, key});
  t += hold;
  for (auto it = modifiers.rbegin(); it != modifiers.rend(); ++it) {
    t += Clamp(rng.LogNormal(45, 0.4), 10, 200);
    out.push_back({t, false, *it});
  }
  return out;
}

// ---- trackpad scrolling ---------------------------------------------------------

std::vector<ScrollSample> PlanScroll(Rng& rng,
                                     const Traits& traits,
                                     double dx,
                                     double dy) {
  std::vector<ScrollSample> out;
  const double total = std::hypot(dx, dy);
  if (total < 1) {
    return out;
  }
  const Point dir{dx / total, dy / total};
  const Point side{-dir.y, dir.x};
  double remaining = total;
  double t = 0;
  // Integer deltas, with the fractions carried over.
  double carry_x = 0, carry_y = 0;
  auto emit = [&](double ms, double along, double across, int phase,
                  int momentum) {
    carry_x += dir.x * along + side.x * across;
    carry_y += dir.y * along + side.y * across;
    const int ix = static_cast<int>(std::lround(carry_x));
    const int iy = static_cast<int>(std::lround(carry_y));
    carry_x -= ix;
    carry_y -= iy;
    out.push_back({ms, ix, iy, phase, momentum});
  };

  while (remaining > 3) {
    const double swipe =
        std::min(remaining,
                 Clamp(rng.LogNormal(380 * traits.swipe_scale, 0.3), 120, 900));
    const double finger = swipe * Clamp(rng.Normal(0.32, 0.06), 0.2, 0.45);
    const double momentum = swipe - finger;
    const double drift = rng.Normal(0, traits.drift);  // wrist arc
    const double tf = Clamp(rng.Normal(115, 20), 70, 180);

    // Fingers on the trackpad: a bell-shaped push.
    double moved = 0;
    double ft = 0;
    bool began = false;
    while (ft < tf) {
      const double next = std::min(tf, ft + SampleMs(rng));
      const double along = finger * (MinJerk(next / tf) - MinJerk(ft / tf));
      emit(t + next, along, along * drift + rng.Normal(0, 0.45),
           began ? kChanged : kBegan, kMomentumNone);
      began = true;
      moved += along;
      ft = next;
    }
    t += tf;
    t += Clamp(rng.Normal(8, 1.5), 4, 14);
    emit(t, 0, 0, kEnded, kMomentumNone);

    // Fingers lift while moving: macOS carries on with momentum that decays
    // exponentially (friction).
    const double tau = Clamp(rng.Normal(330, 40), 220, 450);
    const double v0 = momentum / tau;
    double mt = 0;
    bool mbegan = false;
    t += Clamp(rng.Normal(12, 3), 5, 25);
    while (true) {
      const double dt = Clamp(rng.Normal(16.7, 0.6), 15, 18.5);
      const double along = v0 * tau * (std::exp(-mt / tau) - std::exp(-(mt + dt) / tau));
      mt += dt;
      if (along < 1.0 && mbegan) {
        break;
      }
      emit(t + mt, along, along * drift * 0.5, kNone,
           mbegan ? kMomentumContinue : kMomentumBegin);
      mbegan = true;
      moved += along;
    }
    t += mt;
    emit(t, 0, 0, kNone, kMomentumEnd);
    remaining -= moved;
    t += Clamp(rng.LogNormal(160, 0.35), 60, 500);  // before the next swipe
  }
  return out;
}

}  // namespace tewaza::person
