// Copied from persona/mac/engine/mac_aa.cc (sync-to-chromium.sh); edit it there.
// mac_aa: see mac_aa.h and RULES.md ("From the binary").
//
// How CoreGraphics fills a glyph's polygon (task 76):
// - Points are 1/4096 px integers, widened to 64 bits as x << 32 (so a
//   point is (1/4096 px) * 2^32).
// - The bounding box is cut into bands of 16 pixel rows from floor(ymin).
//   Each contour is clipped to the band (Clipper2's RectClip64; the band is
//   unbounded in x), then the band's pieces are unioned (Clipper64, union,
//   nonzero).
// - For each pixel row of the band, every edge of the union adds signed
//   area deltas into a row of 16-bit cells (merge_edge below, all fixed
//   point), and the row is integrated: coverage = |running sum| >> 4,
//   255 at most.
#include "mac_aa.h"

#include <stdlib.h>
#include <string.h>

#include <vector>

#include "clipper2/clipper.engine.h"
#include "clipper2/clipper.rectclip.h"

namespace {

using Clipper2Lib::Path64;
using Clipper2Lib::Paths64;
using Clipper2Lib::Point64;

// 32-bit arithmetic that wraps as the machine's does.
inline int32_t mul32(int32_t a, int32_t b) {
  return static_cast<int32_t>(static_cast<uint32_t>(a) * static_cast<uint32_t>(b));
}
inline int32_t clamp32(__int128 q) {
  if (q < INT32_MIN) return INT32_MIN;
  if (q > INT32_MAX) return INT32_MAX;
  return static_cast<int32_t>(q);
}
inline int32_t hi32(int64_t v) { return static_cast<int32_t>(v >> 32); }
inline int32_t floor_shift(int64_t p, int s) { return static_cast<int32_t>(p >> s); }

struct Row {
  int16_t* c;  // cells, indexed by absolute pixel column
  void add(int col, int32_t v) {
    c[col] = static_cast<int16_t>(static_cast<uint16_t>(c[col]) + static_cast<uint16_t>(v));
  }
};

// Both ends in one pixel column.
void one_pixel(Row& r, int32_t a, int32_t ry1, int32_t b, int32_t ry2) {
  int32_t adx = b - a;
  if (adx < 0) adx = -adx;
  int32_t mx = b > a ? b : a;
  int col = static_cast<int>((static_cast<int64_t>(b) + a) >> 13);
  int32_t dy = ry2 - ry1;
  uint32_t t = static_cast<uint32_t>(adx - ((mx & 0xfff) << 1) + 0x2000);
  uint32_t v = static_cast<uint32_t>((static_cast<uint64_t>(t) * static_cast<uint32_t>(dy)) >> 13);
  r.add(col, static_cast<int32_t>(v));
  r.add(col + 1, dy - static_cast<int32_t>(v));
}

// Ends in neighbouring columns.
void two_pixels(Row& r, int32_t a, int32_t ry1, int32_t b, int32_t ry2) {
  int32_t d = b - a;
  int32_t hi = d < 0 ? a : b, lo = d < 0 ? b : a;
  int64_t adx = d > 0 ? d : (d == 0 ? 1 : -static_cast<int64_t>(d));
  int col = lo >> 12;
  int32_t dy = ry2 - ry1;
  int64_t wl = 4096 - (lo & 0xfff);
  int64_t p = wl * dy;
  uint32_t c0 = static_cast<uint32_t>(static_cast<uint64_t>((p * wl) / adx) >> 13);
  int64_t wr = hi & 0xfff;
  int64_t q = (p * wr) / adx;
  uint32_t c2 = static_cast<uint32_t>(static_cast<uint64_t>(wr * dy - q) >> 13);
  r.add(col, static_cast<int32_t>(c0));
  r.add(col + 1, dy - static_cast<int32_t>(c0) - static_cast<int32_t>(c2));
  r.add(col + 2, static_cast<int32_t>(c2));
}

// Ends two or more columns apart; sy = dy/dx in 1/4096.
void scanline(Row& r, int32_t a, int32_t ry1, int32_t b, int32_t ry2, int32_t sy) {
  bool ge = b >= a;
  int32_t lo = ge ? a : b, hi = ge ? b : a;
  int32_t s = ge ? sy : -sy;
  int lc = (ge ? a : b) >> 12, rc = (ge ? b : a) >> 12;
  int32_t wl = 4096 - (lo & 0xfff);
  int32_t dyl = mul32(wl, s) >> 12;
  int32_t a16 = mul32(dyl, wl);
  int32_t acc = dyl + (s >> 1);
  r.add(lc, a16 >> 13);
  r.add(lc + 1, acc - (a16 >> 13));
  int mid = rc - lc - 1;
  int q = lc;
  int32_t carry = 0;
  if (mid == 1) {
    carry = s;
    q = lc + 1;
  } else if (mid > 1) {
    q = lc + 1;
    uint32_t k = static_cast<uint32_t>(rc - lc);
    do {
      q++;
      r.add(q, s);
      acc += s;
      k--;
    } while (k > 2);
    carry = s;
  }
  int32_t wr = 4096 - (hi & 0xfff);
  int32_t t = mul32(mul32(wr, s) >> 12, wr);
  int32_t e = carry - (t >> 13);
  r.add(q + 1, e);
  r.add(q + 2, ry2 - (ry1 + acc) - e);
}

// One edge (p1 -> p2, 64-bit points) into pixel row `row` (row<<12 = its
// bottom in 1/4096); x clamped to [xmin, xmax] (1/4096).
void merge_edge(Row& r, Point64 p1, Point64 p2, int32_t xmin, int32_t xmax, int32_t row) {
  int64_t dx = p2.x - p1.x, dy = p2.y - p1.y;
  int32_t sx;
  if (dy == 0) {
    if (dx < 0) return;
    sx = p2.x == p1.x ? 0 : INT32_MAX;
  } else {
    sx = clamp32((static_cast<__int128>(dx) * 4096) / dy);
  }
  if (sx == INT32_MAX || sx == INT32_MIN) return;
  int32_t x1 = hi32(p1.x), x2 = hi32(p2.x);
  int32_t y1h = hi32(p1.y), y2h = hi32(p2.y);
  int32_t ry1 = static_cast<int32_t>(static_cast<uint32_t>(y1h) - static_cast<uint32_t>(row));
  int32_t ry2 = static_cast<int32_t>(static_cast<uint32_t>(y2h) - static_cast<uint32_t>(row));
  bool vertical = false;
  int32_t sy = 0;
  if (p2.x == p1.x) {
    vertical = true;
  } else {
    sy = clamp32((static_cast<__int128>(dy) * 4096) / dx);
    if (x2 == x1 || sy == INT32_MAX || sy == INT32_MIN) vertical = true;
  }
  auto clampx = [&](int32_t x) { return x < xmin ? xmin : (xmax < x ? xmax : x); };
  if (vertical) {
    int32_t x = clampx(x1);
    int32_t ya = ry1 < 0 ? 0 : (ry1 < 4095 ? ry1 : 4095);
    int32_t yb = ry2 < 0 ? 0 : (ry2 < 4095 ? ry2 : 4095);
    int32_t wr = 4096 - (x & 0xfff);
    int32_t d = yb - ya;
    int32_t v = mul32(wr, d) >> 12;
    r.add(x >> 12, v);
    r.add((x >> 12) + 1, d - v);
    return;
  }
  int32_t cx1 = x1, cx2 = x2;
  if (y2h > y1h) {
    if (ry1 < 0) {
      if (ry2 < 1) return;
      cx1 = x1 + floor_shift(static_cast<int64_t>(sx) * static_cast<uint32_t>(-ry1), 12);
      ry1 = 0;
      if (static_cast<uint32_t>(ry2) > 4096) {
        cx2 = x2 + floor_shift(static_cast<int64_t>(sx) * (4096 - ry2), 12);
        ry2 = 4096;
      }
    } else if (ry2 > 4096) {
      if (static_cast<uint32_t>(ry1) > 4095) return;
      cx2 = x2 + floor_shift(static_cast<int64_t>(sx) * (4096 - ry2), 12);
      ry2 = 4096;
    }
  } else {
    bool clip2;
    if (ry1 > 4096) {
      if (ry2 > 4095) return;
      cx1 = x1 + floor_shift(static_cast<int64_t>(sx) * (4096 - ry1), 12);
      ry1 = 4096;
      clip2 = ry2 < 0;
    } else {
      clip2 = ry2 < 0;
      if (clip2 && ry1 < 1) return;
    }
    if (clip2) {
      cx2 = x2 + floor_shift(static_cast<int64_t>(sx) * static_cast<uint32_t>(-ry2), 12);
      ry2 = 0;
    }
  }
  int32_t a = clampx(cx1), b = clampx(cx2);
  int ca = a >> 12, cb = b >> 12;
  if (ca == cb) {
    one_pixel(r, a, ry1, b, ry2);
  } else if (mul32(ca - cb, ca - cb) == 1) {
    two_pixels(r, a, ry1, b, ry2);
  } else {
    scanline(r, a, ry1, b, ry2, sy);
  }
}

}  // namespace

extern "C" int mac_aa_render(const MacAAVertex* v, const int* starts, int n_contours, int mono,
                             int* ox, int* oy, int* ow, int* oh, uint8_t** out) {
  *out = nullptr;
  *ox = *oy = *ow = *oh = 0;
  int32_t bx0 = INT32_MAX, by0 = INT32_MAX, bx1 = INT32_MIN, by1 = INT32_MIN;
  Paths64 contours;
  for (int i = 0; i < n_contours; i++) {
    Path64 p;
    for (int k = starts[i]; k < starts[i + 1]; k++) {
      bx0 = v[k].x < bx0 ? v[k].x : bx0;
      by0 = v[k].y < by0 ? v[k].y : by0;
      bx1 = v[k].x > bx1 ? v[k].x : bx1;
      by1 = v[k].y > by1 ? v[k].y : by1;
      p.emplace_back(static_cast<int64_t>(v[k].x) << 32, static_cast<int64_t>(v[k].y) << 32);
    }
    contours.push_back(std::move(p));
  }
  if (n_contours == 0 || bx1 - bx0 < 31 || by1 - by0 < 31) return 0;
  int xmin_px = bx0 >> 12, ymin_px = by0 >> 12;
  int width = ((bx1 + 0xfff) >> 12) - xmin_px;
  int rows = ((by1 + 0xfff) >> 12) - ymin_px;
  uint8_t* bm = static_cast<uint8_t*>(calloc(static_cast<size_t>(width) * rows, 1));
  std::vector<int16_t> cells(static_cast<size_t>(width) + 8, 0);
  Row r{cells.data() - xmin_px};
  int32_t xmin = xmin_px * 4096, xmax = (xmin_px + width) * 4096;
  int32_t limit = mono ? 0 : 255;
  for (int band = 0; band * 16 < rows; band++) {
    int r0 = band * 16, r1 = r0 + 16 < rows ? r0 + 16 : rows;
    Clipper2Lib::Rect64 rect(-(int64_t{1} << 62), static_cast<int64_t>(ymin_px + r0) << 44,
                             (int64_t{1} << 62) - 1, static_cast<int64_t>(ymin_px + r1) << 44);
    Clipper2Lib::RectClip64 rc(rect);
    Paths64 pieces = rc.Execute(contours);
    Clipper2Lib::Clipper64 c;
    c.AddSubject(pieces);
    Paths64 sol;
    c.Execute(Clipper2Lib::ClipType::Union, Clipper2Lib::FillRule::NonZero, sol);
    for (int rr = r0; rr < r1; rr++) {
      int row = ymin_px + rr;
      int64_t ytop = static_cast<int64_t>(row) << 44;
      int64_t ybot = (static_cast<int64_t>(row) << 44) | (int64_t{0xfff} << 32);
      auto side = [&](int64_t y) { return y < ytop ? -1 : (y > ybot ? 1 : 0); };
      for (const Path64& p : sol) {
        size_t n = p.size();
        if (n == 0) continue;
        for (size_t i = 0; i < n; i++) {
          const Point64& q0 = i == 0 ? p[n - 1] : p[i - 1];
          const Point64& q1 = p[i];
          // CG walks edges 0-1, 1-2, ..., then the closing one; the order
          // doesn't change the 16-bit sums.
          if (((q0.y ^ q1.y) >> 32) == 0 || side(q0.y) * side(q1.y) > 0) continue;
          merge_edge(r, q0, q1, xmin, xmax, row * 4096);
        }
      }
      uint8_t* o = bm + static_cast<size_t>(rows - 1 - rr) * width;
      int32_t acc = 0;
      for (int x = 0; x < width; x++) {
        acc += r.c[xmin_px + x];
        r.c[xmin_px + x] = 0;
        uint32_t m = static_cast<uint32_t>(acc < 0 ? -acc : acc) >> 4;
        o[x] = static_cast<int32_t>(m) > limit ? 255 : static_cast<uint8_t>(m);
      }
    }
  }
  *ox = xmin_px;
  *oy = ymin_px;
  *ow = width;
  *oh = rows;
  *out = bm;
  return 1;
}
