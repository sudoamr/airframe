// Copied from persona/mac/engine/mac_emoji.cc (sync-to-chromium.sh); edit it there.
// mac_emoji: see mac_emoji.h and RULES.md ("Emoji").
#include "mac_emoji.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <vector>

namespace {

const double kHalfPi = 1.5707963267948966;

struct Taps {
  int first, n;
  std::vector<int16_t> w;
};

// CG's correction when the rounded weights don't sum to 16384: the
// difference spread over the run of largest weights, the rest to its
// middle.
void normalize(int16_t* w, int n, int diff) {
  int mx = 0, count = 0, at = 0;
  for (int i = 0; i < n; i++) {
    if (w[i] > mx) {
      mx = w[i], count = 1, at = i;
    } else if (w[i] == mx) {
      count++;
    }
  }
  if (!count) return;
  int q = diff / count;
  if (q) {
    for (int i = 0; i < count; i++) w[at + i] = static_cast<int16_t>(w[at + i] + q);
    diff -= q * count;
  }
  w[at + (count >> 1)] = static_cast<int16_t>(w[at + (count >> 1)] + diff);
}

// Lanczos-2 (sinc(x) sinc(x/2)) weights for each output pixel; source
// position of output i = start + i / scale.
std::vector<Taps> filter(int count, int max_taps, double start, double scale) {
  std::vector<Taps> out(static_cast<size_t>(count));
  double d12 = fmin(scale, 1.0);
  double s0 = sin(d12 * kHalfPi), c0 = cos(d12 * kHalfPi);
  double inv = 1.0 / scale, half = d12 * 0.5, pos = start;
  for (int o = 0; o < count; o++) {
    int fl = static_cast<int>(floor(pos));
    double d0 = (static_cast<double>(fl) - pos) * d12;
    int left = static_cast<int>((d0 + 2.0) / d12);
    d0 = fma(-static_cast<double>(left), d12, d0);
    int shift = d0 <= -2.0;
    double x = shift ? d12 + d0 : d0;
    int n = static_cast<int>((2.0 - x) / d12);
    if (fma(static_cast<double>(n), d12, x) < 2.0) n++;
    if (n > max_taps) n = max_taps;
    Taps& t = out[static_cast<size_t>(o)];
    t.first = fl - left + shift;
    t.n = n;
    t.w.assign(static_cast<size_t>(max_taps), 0);
    if (n > 0) {
      double s = sin(x * kHalfPi), c = cos(x * kHalfPi), sum = 0;
      std::vector<double> wd(static_cast<size_t>(n));
      for (int k = 0; k < n; k++) {
        double w = 1.0;
        if (!(fabs(x) < half)) w = (s * s * c) / (x * x * kHalfPi * kHalfPi);
        wd[static_cast<size_t>(k)] = w;
        sum += w;
        x = d12 + x;
        double ns = fma(s, c0, s0 * c), nc = fma(c, c0, s * -s0);
        s = ns, c = nc;
      }
      double f = 16384.0 / sum;
      int total = 0;
      for (int k = 0; k < n; k++) {
        double v = f * wd[static_cast<size_t>(k)];
        int q = static_cast<int>(v + copysign(0.5, v));
        t.w[static_cast<size_t>(k)] = static_cast<int16_t>(q);
        total += q;
      }
      if (total != 16384) normalize(t.w.data(), n, 16384 - total);
    }
    pos = inv + pos;
  }
  return out;
}

}  // namespace

extern "C" {

uint8_t mac_emoji_premultiply(uint8_t c, uint8_t a) {
  unsigned t = static_cast<unsigned>(c) * a + 0x80;
  return static_cast<uint8_t>((t + (t >> 8)) >> 8);
}

void mac_emoji_resample(const uint8_t* src, int sw, int sh, int alpha, uint8_t* dst, int dw,
                        int dh) {
  if (dw == sw && dh == sh) {
    memcpy(dst, src, static_cast<size_t>(sw) * sh * 4);
    return;
  }
  const int kTaps = 8;
  std::vector<Taps> fx = filter(dw, kTaps, 0, static_cast<double>(dw - 1) / (sw - 1));
  std::vector<Taps> fy = filter(dh, kTaps, 0, static_cast<double>(dh - 1) / (sh - 1));
  // Horizontal: source rows to int rows of dw pixels, 0..255.
  std::vector<int32_t> h(static_cast<size_t>(dw) * sh * 4);
  for (int y = 0; y < sh; y++) {
    const uint8_t* row = src + static_cast<size_t>(y) * sw * 4;
    for (int x = 0; x < dw; x++) {
      const Taps& t = fx[static_cast<size_t>(x)];
      for (int ch = 0; ch < 4; ch++) {
        int32_t acc = 0;
        for (int k = 0; k < t.n; k++) {
          int sx = t.first + k;
          sx = sx < 0 ? 0 : (sx >= sw ? sw - 1 : sx);  // edges repeat
          acc += t.w[static_cast<size_t>(k)] * row[sx * 4 + ch];
        }
        int32_t v = (acc + 8192) >> 14;
        h[(static_cast<size_t>(y) * dw + x) * 4 + ch] = v < 0 ? 0 : (v > 255 ? 255 : v);
      }
    }
  }
  // Vertical, then alpha raised to the largest channel.
  for (int y = 0; y < dh; y++) {
    const Taps& t = fy[static_cast<size_t>(y)];
    for (int x = 0; x < dw; x++) {
      int v[4];
      for (int ch = 0; ch < 4; ch++) {
        int32_t acc = 0;
        for (int k = 0; k < t.n; k++) {
          int sy = t.first + k;
          sy = sy < 0 ? 0 : (sy >= sh ? sh - 1 : sy);
          acc += t.w[static_cast<size_t>(k)] *
                 static_cast<int16_t>(h[(static_cast<size_t>(sy) * dw + x) * 4 + ch]);
        }
        int32_t r = (acc + 8192) >> 14;
        if (r > 32767) r = 32767;
        if (r < -32768) r = -32768;
        v[ch] = r < 0 ? 0 : (r > 255 ? 255 : r);
      }
      int m = v[0];
      for (int ch = 1; ch < 4; ch++) m = v[ch] > m ? v[ch] : m;
      v[alpha] = m;
      for (int ch = 0; ch < 4; ch++)
        dst[(static_cast<size_t>(y) * dw + x) * 4 + ch] = static_cast<uint8_t>(v[ch]);
    }
  }
}

int mac_emoji_box(double s, double x, int* x0, int* y0, double* draw_size) {
  double sp = s <= 16 ? s * 1.25 : (s < 24 ? 12 + s / 2 : s);
  int side = static_cast<int>(floor(sp + 0.5));
  *draw_size = sp;
  *y0 = static_cast<int>(floor(0.375 * s - sp / 2.0 + 0.5));
  // Measured at quarter-pixel pen positions: up to 24 px a quarter already
  // moves the box a pixel right, above that from a half.
  *x0 = static_cast<int>(s <= 24 ? ceil(x) : floor(x + 0.5));
  return side;
}

}  // extern "C"
