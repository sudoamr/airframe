// Copied from persona/mac/engine/mac_raster.cc (sync-to-chromium.sh); edit it there.
// mac_raster: glyph masks as CoreGraphics draws them for Chrome on a Mac
// (tasks 74-76). Task 76 rewrote it from reading CoreGraphics (RULES.md,
// "From the binary"): our own code, CG's algorithm and constants.
//
// The pipeline, as CoreGraphics runs it for a glyph with font smoothing:
//   glyph path (font units -> px, y up, subpixel offset added)
//   -> orientation: the whole path is reversed if its area is negative
//      (TrueType's clockwise contours end up counter-clockwise)
//   -> dilator (smoothing): each segment moved out by the corner of the
//      [-d, d]^2 square on its right, joined by straight lines, all moved
//      up by d; quads become cubics, cubics are cut at x then y extrema
//   -> autohinter (integer sizes 7-18 only): y remapped by zones
//   -> float, then flattened to 1/4096 px vertices (mac_aa.h)
//   -> mac_aa: bands, union, coverage.
#include "mac_raster.h"

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <utility>
#include <vector>

#include "mac_aa.h"

namespace {

enum Op { kMove = 0, kLine = 1, kQuad = 2, kCube = 3, kClose = 4 };

struct Elem {
  int op;
  double p[6];
};

// A stage of the pipeline: takes path elements.
struct Sink {
  virtual ~Sink() {}
  virtual void move(double x, double y) = 0;
  virtual void line(double x, double y) = 0;
  virtual void quad(double, double, double, double) {}
  virtual void cube(double x1, double y1, double x2, double y2, double x3, double y3) = 0;
  virtual void close() = 0;
  virtual void end() {}
  void elem(const Elem& e) {
    switch (e.op) {
      case kMove: move(e.p[0], e.p[1]); break;
      case kLine: line(e.p[0], e.p[1]); break;
      case kQuad: quad(e.p[0], e.p[1], e.p[2], e.p[3]); break;
      case kCube: cube(e.p[0], e.p[1], e.p[2], e.p[3], e.p[4], e.p[5]); break;
      default: close(); break;
    }
  }
};

// ---- Flattening to CG's AAVertex (1/4096 px) ----

const double kCubeTol = 0.07111111111111111;  // squared second difference, px^2
const double kClampV = 1073737729.0;
const double kClampP = 204800.0;

struct AASink : Sink {
  FILE* dump = nullptr;  // MR_DUMP: the elements CG's aa_path_iterate gets
  void log(int op, int n, const double* p) {
    if (!dump) return;
    fprintf(dump, " [%d", op);
    for (int i = 0; i < n; i++) fprintf(dump, ",%.17g", p[i]);
    fprintf(dump, "]");
  }
  std::vector<MacAAVertex> v;
  std::vector<int> starts;
  double cx = 0, cy = 0;  // current point (double of the float)

  static int32_t fix(double c) {
    double f = fma(4096.0, c, 0.5);
    if (f != f) return 0;
    if (f > kClampV) f = kClampV;
    if (f < -kClampV) f = -kClampV;
    return static_cast<int32_t>(f);
  }
  static double in(double c) {  // the iterator's clamp, then float
    if (c < -kClampP) c = -kClampP;
    if (c > kClampP) c = kClampP;
    return static_cast<double>(static_cast<float>(c));
  }
  void vertex(double x, double y) { v.push_back({fix(x), fix(y)}); }
  // CG's aa_close: appends the contour's start vertex unless its y is 0
  // (it compares with a field that stays 0). Runs at each close and before
  // each new contour.
  MacAAVertex start = {0, 0};
  void closing() {
    if (!starts.empty() && start.y != 0) v.push_back(start);
  }
  void move(double x, double y) override {
    double l[2] = {x, y};
    log(kMove, 2, l);
    x = in(x), y = in(y);
    closing();
    starts.push_back(static_cast<int>(v.size()));
    vertex(x, y);
    start = v.back();
    cx = x, cy = y;
  }
  void line(double x, double y) override {
    double l[2] = {x, y};
    log(kLine, 2, l);
    x = in(x), y = in(y);
    vertex(x, y);
    cx = x, cy = y;
  }
  void cube(double x1, double y1, double x2, double y2, double x3, double y3) override {
    double l[6] = {x1, y1, x2, y2, x3, y3};
    log(kCube, 6, l);
    x1 = in(x1), y1 = in(y1), x2 = in(x2), y2 = in(y2), x3 = in(x3), y3 = in(y3);
    struct C {
      double x0, y0, x1, y1, x2, y2, x3, y3;
    };
    C stack[24];
    int depth = 0;
    C c = {cx, cy, x1, y1, x2, y2, x3, y3};
    for (;;) {
      bool flat;
      if (depth > 22) {
        flat = true;
      } else {
        double ax = (c.x0 + c.x2) - (c.x1 + c.x1), ay = (c.y0 + c.y2) - (c.y1 + c.y1);
        double bx = (c.x1 + c.x3) - (c.x2 + c.x2), by = (c.y1 + c.y3) - (c.y2 + c.y2);
        flat = ax * ax <= kCubeTol && ay * ay <= kCubeTol && bx * bx <= kCubeTol &&
               by * by <= kCubeTol;
      }
      if (flat) {
        vertex(c.x3, c.y3);
        if (depth == 0) break;
        c = stack[--depth];
        continue;
      }
      // The midpoint, summed in CG's order.
      double mx = ((c.x2 + c.x2) + ((c.x1 + c.x1) + ((c.x0 + c.x2) + (c.x1 + c.x3)))) * 0.125;
      double my = ((c.y2 + c.y2) + ((c.y1 + c.y1) + ((c.y0 + c.y2) + (c.y1 + c.y3)))) * 0.125;
      C right = {mx, my, ((c.x2 + c.x2) + (c.x1 + c.x3)) * 0.25,
                 ((c.y2 + c.y2) + (c.y1 + c.y3)) * 0.25, (c.x2 + c.x3) * 0.5,
                 (c.y2 + c.y3) * 0.5, c.x3, c.y3};
      C left = {c.x0, c.y0, (c.x0 + c.x1) * 0.5, (c.y0 + c.y1) * 0.5,
                ((c.x1 + c.x1) + (c.x0 + c.x2)) * 0.25, ((c.y1 + c.y1) + (c.y0 + c.y2)) * 0.25,
                mx, my};
      stack[depth++] = right;
      c = left;
    }
    cx = x3, cy = y3;
  }
  void close() override {
    if (dump) fprintf(dump, " [4]");
    closing();
  }
};

// ---- Autohinter: piecewise-linear y (CGFontAutohintTransformApply) ----

struct Autohint {
  bool on = false;
  bool alt = false;  // the transform's second form (flag byte)
  double t[12];      // CG's fields 0x18 .. 0x68, by index (0x18 + 8 i)
  double apply(double y) const {
    // Zones: below a base y stays; then scaled about the base; then a line
    // to the next zone; a shift; and a final slope.
    auto T = [&](int off) { return t[(off - 0x18) / 8]; };
    if (alt) {
      if (y < T(0x20)) return y;
      if (y <= T(0x28)) return fma(y - T(0x20), T(0x58), T(0x20));
      if (y <= T(0x38)) return fma(y - T(0x28), T(0x60), T(0x30));
      if (y <= T(0x48)) return y + (T(0x40) - T(0x38));
      if (y > T(0x48)) return fma(y - T(0x48), T(0x68), T(0x50));
      return y;
    }
    if (y < T(0x18)) return y;
    if (y <= T(0x28)) return fma(y - T(0x18), T(0x58), T(0x18));
    if (y <= T(0x48)) return fma(y - T(0x28), T(0x60), T(0x30));
    if (y > T(0x48)) return fma(y - T(0x48), T(0x68), T(0x50));
    return y;
  }
};

// CGFontAutohintTransformCreate's evaluation for target pixel heights t1
// ('o') and t2 ('X'): v a font value (0 for TrueType), dl the dilation, h1
// h2 the tops of 'o' and 'X' and top the font's, in font units; k px/unit.
Autohint evaluate(int t1, int t2, double v, double dl, double h1, double h2, double k, double top) {
  Autohint a;
  auto T = [&](int off) -> double& { return a.t[(off - 0x18) / 8]; };
  if (v == 0) v = h2;
  if (v > h1 * 0.333) v = h1 * 0.333;
  if (v > (h2 - h1) * 0.5) v = (h2 - h1) * 0.5;
  double sv = k * v;
  double base = dl + sv;
  T(0x18) = -dl;
  T(0x20) = base;
  double o = fma(h1, k, dl);
  double xs = fma(h2, k, -sv) - dl;
  double xt = fma(h2, k, dl);
  double to = static_cast<double>(static_cast<float>(t1)) - dl;
  double tx = static_cast<double>(static_cast<float>(t2)) - dl;
  double tl = fma(dl, -2.0, tx - sv);
  T(0x28) = o;
  T(0x30) = to;
  T(0x48) = xt;
  T(0x50) = tx;
  T(0x38) = xs;
  T(0x40) = tl;
  T(0x58) = o == base ? 0 : (to - base) / (o - base);
  double ft = fma(top, k, dl);
  T(0x60) = xs == o ? 0 : (tl - to) / (xs - o);
  T(0x68) = ft == xt ? 0 : (ft - tx) / (ft - xt);
  if (!(T(0x60) < 0.75) && T(0x60) - T(0x58) <= 0.3) {
    a.alt = true;
    return a;
  }
  T(0x40) = fma(dl, -2.0, xt - sv);
  T(0x50) = xt;
  T(0x58) = o == base ? 0 : (to - base) / (o - base);
  T(0x60) = xs == o ? 0 : (T(0x40) - to) / (xs - o);
  T(0x68) = 1.0;
  a.alt = true;
  return a;
}

// When and how CG fits a glyph vertically (CGFontAutohintTransformCreate).
Autohint make_autohint(const MacRasterRequest* q, double dl, int upem) {
  Autohint none;
  if (!q->hint_ok) return none;
  double a = static_cast<double>(q->m[0]) * q->size, d = static_cast<double>(q->m[3]) * q->size;
  if (!(a > 0) || a != d || q->m[1] != 0 || q->m[2] != 0) return none;
  int size = static_cast<int>(a);
  if (static_cast<double>(size) != a || size < 7 || size > 18) return none;
  double h1 = q->o_top, h2 = q->x_top;
  if (h1 == h2) return none;
  double k = static_cast<double>(size) / static_cast<double>(static_cast<float>(upem));
  double d14 = size * 0.015125;
  if (d14 > 0.3) d14 = 0.3;
  int w21 = static_cast<int>(fma(h1, k, d14 + d14) + 0.5);
  int w22 = static_cast<int>(fma(h2, k, d14 + d14) + 0.5);
  int w23 = static_cast<int>(fma(h1, k, 0.5));
  double v = q->stem_h;  // CG uses it as if in font units
  int t1 = w21, t2 = w22;
  if (w23 != w21) {
    int w20 = static_cast<int>(fma(h2, k, 0.5));
    auto err = [](const Autohint& x) { return fabs(x.t[8] - 1.0) + fabs(x.t[9] - 1.0); };
    double e1 = err(evaluate(w21, w22, v, d14, h1, h2, k, q->font_top)) +
                err(evaluate(w21, w22, v, 0, h1, h2, k, q->font_top));
    double e2 = err(evaluate(w23, w20, v, d14, h1, h2, k, q->font_top)) +
                err(evaluate(w23, w20, v, 0, h1, h2, k, q->font_top));
    if (e1 > e2) t1 = w23, t2 = w20;
  }
  Autohint h = evaluate(t1, t2, v, dl, h1, h2, k, q->font_top);
  if (h1 / h2 > 0.85 && h.t[9] < 0.33) return none;
  h.on = true;
  return h;
}

struct HintSink : Sink {
  Sink* next;
  const Autohint* h;
  HintSink(Sink* n, const Autohint* a) : next(n), h(a) {}
  void move(double x, double y) override { next->move(x, h->apply(y)); }
  void line(double x, double y) override { next->line(x, h->apply(y)); }
  void cube(double x1, double y1, double x2, double y2, double x3, double y3) override {
    next->cube(x1, h->apply(y1), x2, h->apply(y2), x3, h->apply(y3));
  }
  void close() override { next->close(); }
};

// ---- Dilator (font smoothing) ----

struct Dilator : Sink {
  Sink* next;
  float dx, dy;          // dilation (px)
  float extra = 0;       // CG's extra x shift (0 for glyphs)
  float cx = 0, cy = 0;  // current point
  float sx = 0, sy = 0;  // contour start
  bool first = true;
  Dilator(Sink* n, double ddx, double ddy)
      : next(n), dx(static_cast<float>(ddx)), dy(static_cast<float>(ddy)) {}

  // The corner of [-d, d]^2 on the right of a direction (y up).
  void corner(double x, double y, float* ox, float* oy) const {
    float fdx = static_cast<float>(x - static_cast<double>(cx));
    float fdy = static_cast<float>(y - static_cast<double>(cy));
    *ox = fdy < 0 ? -dx : (fdy > 0 ? dx : 0.0f);
    *oy = fdx < 0 ? dy : (fdx > 0 ? -dy : 0.0f);
  }
  void start_at(float ox, float oy) {
    double x = static_cast<double>(cx + ox + extra);
    double y = static_cast<double>(cy + oy + dy);
    if (first) {
      next->move(x, y);
      first = false;
    } else {
      next->line(x, y);
    }
  }
  void add_line(double x, double y) {
    float ox, oy;
    corner(x, y, &ox, &oy);
    start_at(ox, oy);
    next->line(x + static_cast<double>(ox) + static_cast<double>(extra),
               y + static_cast<double>(oy) + static_cast<double>(dy));
    cx = static_cast<float>(x), cy = static_cast<float>(y);
  }
  void add_monotonic(double x1, double y1, double x2, double y2, double x3, double y3) {
    float ox, oy;
    corner(x3, y3, &ox, &oy);
    start_at(ox, oy);
    double ex = static_cast<double>(extra), ey = static_cast<double>(dy);
    double o = static_cast<double>(ox), p = static_cast<double>(oy);
    next->cube(x1 + o + ex, y1 + p + ey, x2 + o + ex, y2 + p + ey, x3 + o + ex, y3 + p + ey);
    cx = static_cast<float>(x3), cy = static_cast<float>(y3);
  }

  // Where a cubic's coordinate u turns (derivative roots in (0, 1)).
  // Returns 0 (no cut), 1 (cut at *t1) or 2 (cut at *t1, then the rest at
  // *t2 measured on the rest).
  static int roots(double p0, double c1, double c2, double p3, double* t1, double* t2) {
    const double eps = 1e-10, top = 0.9999999999;
    double d6 = c1 - c2;
    double d4 = fma(c2, c2 - p0, c1 * d6);
    double disc = fma(p3, p0 - c1, d4);
    if (disc < 0) return 0;
    double a = fma(d6, 3.0, p3 - p0);
    double bh = fma(c1, -2.0, c2 + p0);
    double lo, hi;
    if (a == 0) {
      if (bh == 0) return 0;
      lo = ((p0 - c1) * 0.5) / bh;
      hi = 2.0;
    } else if (bh == 0 && disc == 0) {
      lo = hi = 0;
    } else {
      double sg = bh < 0 ? -1.0 : 1.0;
      double q = -(sg * sqrt(disc)) - bh;
      double ta = q / a, tb = (c1 - p0) / q;
      lo = ta < tb ? ta : tb;
      hi = ta > tb ? ta : tb;
    }
    double first = lo < eps ? hi : lo, second = lo < eps ? 2.0 : hi;
    if (first < eps || first > top) return 0;
    *t1 = first;
    if (!(1.0 - second < eps)) {
      *t2 = (second - first) / (1.0 - first);
      return 2;
    }
    return 1;
  }

  struct Cut {
    double l1x, l1y, l2x, l2y, mx, my, r1x, r1y, r2x, r2y;
  };
  // De Casteljau at t, in CG's arithmetic.
  static Cut cut(double p0x, double p0y, double c1x, double c1y, double c2x, double c2y,
                 double p3x, double p3y, double t) {
    Cut k;
    double ax = c1x - p0x, ay = c1y - p0y;
    double bx = c2x - c1x, by = c2y - c1y;
    double cxx = p3x - c2x, cyy = p3y - c2y;
    k.l1x = fma(ax, t, p0x);
    k.l1y = fma(ay, t, p0y);
    double ex = c2x + fma(c1x, -2.0, p0x), ey = c2y + fma(c1y, -2.0, p0y);
    k.l2x = fma(fma(ax, 2.0, ex * t), t, p0x);
    k.l2y = fma(fma(ay, 2.0, ey * t), t, p0y);
    double fx = t * fma(ex, 3.0, (fma(bx, -3.0, p3x) - p0x) * t);
    double fy = t * fma(ey, 3.0, (fma(by, -3.0, p3y) - p0y) * t);
    k.mx = fma(fma(ax, 3.0, fx), t, p0x);
    k.my = fma(fma(ay, 3.0, fy), t, p0y);
    double u = 1.0 - t;
    double hx = c1x + fma(c2x, -2.0, p3x), hy = c1y + fma(c2y, -2.0, p3y);
    k.r1x = fma(fma(cxx, -2.0, hx * u), u, p3x);
    k.r1y = fma(fma(cyy, -2.0, hy * u), u, p3y);
    k.r2x = fma(-cxx, u, p3x);
    k.r2y = fma(-cyy, u, p3y);
    return k;
  }

  // Cuts at the extrema of y (axis 1) or x (axis 0), then offsets.
  void add_cube_axis(int axis, double x1, double y1, double x2, double y2, double x3, double y3) {
    double p0x = static_cast<double>(cx), p0y = static_cast<double>(cy);
    double t1 = 0, t2 = 0;
    int n = axis ? roots(p0y, y1, y2, y3, &t1, &t2) : roots(p0x, x1, x2, x3, &t1, &t2);
    auto emit = [&](double a, double b, double c, double d, double e, double f) {
      if (axis)
        add_monotonic(a, b, c, d, e, f);
      else
        add_cube_axis(1, a, b, c, d, e, f);
    };
    if (n == 0) {
      emit(x1, y1, x2, y2, x3, y3);
      return;
    }
    Cut k = cut(p0x, p0y, x1, y1, x2, y2, x3, y3, t1);
    emit(k.l1x, k.l1y, k.l2x, k.l2y, k.mx, k.my);
    if (n == 2) {
      Cut k2 = cut(k.mx, k.my, k.r1x, k.r1y, k.r2x, k.r2y, x3, y3, t2);
      emit(k2.l1x, k2.l1y, k2.l2x, k2.l2y, k2.mx, k2.my);
      emit(k2.r1x, k2.r1y, k2.r2x, k2.r2y, x3, y3);
    } else {
      emit(k.r1x, k.r1y, k.r2x, k.r2y, x3, y3);
    }
  }

  void close_contour() {
    if (first) return;
    add_line(static_cast<double>(sx), static_cast<double>(sy));
    next->close();
    first = true;
  }
  void move(double x, double y) override {
    if (!first) close_contour();
    sx = cx = static_cast<float>(x);
    sy = cy = static_cast<float>(y);
  }
  void line(double x, double y) override { add_line(x, y); }
  void quad(double qx, double qy, double x, double y) override {
    float c1fx = static_cast<float>((qx + qx) / 3.0);
    float c1fy = static_cast<float>((qy + qy) / 3.0);
    double c1x = static_cast<double>(cx / 3.0f + c1fx);
    double c1y = static_cast<double>(cy / 3.0f + c1fy);
    double c2x = x / 3.0 + static_cast<double>(c1fx);
    double c2y = y / 3.0 + static_cast<double>(c1fy);
    add_cube_axis(0, c1x, c1y, c2x, c2y, x, y);
  }
  void cube(double x1, double y1, double x2, double y2, double x3, double y3) override {
    add_cube_axis(0, x1, y1, x2, y2, x3, y3);
  }
  void close() override { close_contour(); }
  void end() override { next->end(); }
};

// ---- Orientation: reverse the whole path when its area says clockwise ----

double path_area(const std::vector<Elem>& path) {
  double area = 0, x0 = 0, y0 = 0, sx = 0, sy = 0;
  bool closed = true;
  auto seg = [&](double x1, double y1) { area += (x1 - x0) * (y0 + y1) * 0.5; };
  for (const Elem& e : path) {
    switch (e.op) {
      case kMove:
        if (!closed) seg(sx, sy);
        sx = x0 = e.p[0], sy = y0 = e.p[1];
        closed = true;
        break;
      case kLine:
        seg(e.p[0], e.p[1]);
        x0 = e.p[0], y0 = e.p[1];
        closed = false;
        break;
      case kQuad:
      case kCube: {
        double c1x, c1y, c2x, c2y, x3, y3;
        if (e.op == kQuad) {
          c1x = fma(e.p[0], 2.0, x0) / 3.0, c1y = fma(e.p[1], 2.0, y0) / 3.0;
          x3 = e.p[2], y3 = e.p[3];
          c2x = fma(e.p[0], 2.0, x3) / 3.0, c2y = fma(e.p[1], 2.0, y3) / 3.0;
        } else {
          c1x = e.p[0], c1y = e.p[1], c2x = e.p[2], c2y = e.p[3], x3 = e.p[4], y3 = e.p[5];
        }
        // The area under the cubic, as CG sums it (its degenerate cases too).
        bool p0c1 = x0 == c1x && y0 == c1y;
        if (!p0c1 && c1x == x3 && c1y == y3 && c2x == x3 && c2y == y3) {
          seg(x3, y3);
        } else {
          if (p0c1 && ((x0 == c2x && y0 == c2y) || (c2x == x3 && c2y == y3))) seg(x3, y3);
          double s17 = y0 + fma(c1y, 3.0, fma(y3, 10.0, c2y * 6.0));
          double s16 = y3 + fma(c2y, 3.0, fma(y0, 10.0, c1y * 6.0));
          double v = fma(x3, s17, -(s16 * x0));
          v = fma(c1x * 3.0, fma(y0, 2.0, -c2y) - y3, v);
          v = fma(c2x * -3.0, fma(y3, 2.0, -c1y) - y0, v);
          area += v / 20.0;
        }
        x0 = x3, y0 = y3;
        closed = false;
        break;
      }
      default:
        seg(sx, sy);
        x0 = sx, y0 = sy;
        closed = true;
        break;
    }
  }
  if (!closed) seg(sx, sy);
  return area;
}

// Each contour backwards, from its last point.
void replay_reversed(const std::vector<Elem>& path, Sink* out) {
  size_t i = 0;
  while (i < path.size()) {
    if (path[i].op != kMove) {
      i++;
      continue;
    }
    size_t j = i + 1;
    while (j < path.size() && path[j].op != kMove && path[j].op != kClose) j++;
    bool closed = j < path.size() && path[j].op == kClose;
    // Points: the start of each element.
    std::vector<double> px{path[i].p[0]}, py{path[i].p[1]};
    for (size_t k = i + 1; k < j; k++) {
      const Elem& e = path[k];
      int n = e.op == kLine ? 1 : e.op == kQuad ? 2 : 3;
      px.push_back(e.p[2 * n - 2]);
      py.push_back(e.p[2 * n - 1]);
    }
    if (j > i + 1 || closed) {
      out->move(px.back(), py.back());
      for (size_t k = j - 1; k > i; k--) {
        const Elem& e = path[k];
        size_t s = k - i - 1;  // index of the element's start point
        if (e.op == kLine)
          out->line(px[s], py[s]);
        else if (e.op == kQuad)
          out->quad(e.p[0], e.p[1], px[s], py[s]);
        else
          out->cube(e.p[2], e.p[3], e.p[0], e.p[1], px[s], py[s]);
      }
      if (closed) out->close();
    }
    i = closed ? j + 1 : j;
  }
}

// ---- FontParser's path normalisation (CGPathCreateByNormalizingGlyphPath) ----
//
// For some faces (mac_stems.inc) FontParser hands CG the glyph path after
// this: each closed subpath loses degenerate elements, and subpaths whose
// direction doesn't fit their nesting (outer ones like the majority, holes
// the other way) are reversed.

struct Sub {
  std::vector<Elem> e;  // moveto, ..., close (its p[0..1] = the start)
  int depth = 0;
  int orient = -2;
};

const double* end_point(const Elem& e) {
  int n = e.op == kMove || e.op == kLine ? 1 : e.op == kQuad ? 2 : e.op == kCube ? 3 : 1;
  return e.p + 2 * (n - 1);
}
int npoints(const Elem& e) {
  return e.op == kMove || e.op == kLine ? 1 : e.op == kQuad ? 2 : e.op == kCube ? 3 : 1;
}

// Winding of a closed subpath around (x, y): curves flattened finely.
int winding(const Sub& t, double x, double y) {
  int w = 0;
  double px = t.e[0].p[0], py = t.e[0].p[1];
  auto seg = [&](double ax, double ay, double bx, double by) {
    if (ay <= y) {
      if (by > y && (bx - ax) * (y - ay) - (x - ax) * (by - ay) > 0) w++;
    } else if (by <= y && (bx - ax) * (y - ay) - (x - ax) * (by - ay) < 0) {
      w--;
    }
  };
  for (size_t i = 1; i < t.e.size(); i++) {
    const Elem& e = t.e[i];
    const double* q = end_point(e);
    if (e.op == kQuad || e.op == kCube) {
      const int N = 64;
      double lx = px, ly = py;
      for (int k = 1; k <= N; k++) {
        double u = k / static_cast<double>(N), v = 1 - u, cx, cy;
        if (e.op == kQuad) {
          cx = v * v * px + 2 * u * v * e.p[0] + u * u * q[0];
          cy = v * v * py + 2 * u * v * e.p[1] + u * u * q[1];
        } else {
          cx = v * v * v * px + 3 * u * v * v * e.p[0] + 3 * u * u * v * e.p[2] + u * u * u * q[0];
          cy = v * v * v * py + 3 * u * v * v * e.p[1] + 3 * u * u * v * e.p[3] + u * u * u * q[1];
        }
        seg(lx, ly, cx, cy);
        lx = cx, ly = cy;
      }
    } else {
      seg(px, py, q[0], q[1]);
    }
    px = q[0], py = q[1];
  }
  return w;
}

std::vector<Elem> normalize_path(const std::vector<Elem>& in) {
  if (in.size() > 1024) return in;
  std::vector<Sub> subs;
  // Split into closed subpaths (others are dropped), then clean each.
  for (size_t i = 0; i < in.size();) {
    if (in[i].op != kMove) {
      i++;
      continue;
    }
    size_t j = i + 1;
    while (j < in.size() && in[j].op != kMove && in[j].op != kClose) j++;
    if (j >= in.size() || in[j].op != kClose) {
      i = j;
      continue;
    }
    std::vector<Elem> raw(in.begin() + static_cast<long>(i), in.begin() + static_cast<long>(j) + 1);
    raw.back().p[0] = in[i].p[0];
    raw.back().p[1] = in[i].p[1];
    Sub s;
    const Elem* prev = nullptr;
    for (size_t k = 0; k < raw.size(); k++) {
      const Elem& c = raw[k];
      const Elem* next = k + 1 < raw.size() ? &raw[k + 1] : nullptr;
      bool drop = false;
      if (c.op == kLine && next && next->op == kClose && c.p[0] == next->p[0] && c.p[1] == next->p[1]) {
        drop = true;
      } else if (prev && next) {
        const double* l = end_point(*prev);
        drop = true;
        for (int m = 0; m < npoints(c); m++)
          if (c.p[2 * m] != l[0] || c.p[2 * m + 1] != l[1]) drop = false;
      }
      if (drop) {
        prev = nullptr;  // CG forgets the previous element after a drop
        continue;
      }
      s.e.push_back(c);
      prev = &s.e.back();
    }
    // (prev points into s.e; it isn't used after a push_back reallocates
    // because it's reset to the new back each time.)
    i = j + 1;
    if (s.e.size() <= 2 || (s.e.size() == 3 && s.e[1].op == kLine)) continue;
    subs.push_back(std::move(s));
  }
  // Nesting: a subpath is inside another if most of its points are.
  for (size_t a = 0; a < subs.size(); a++) {
    for (size_t b = 0; b < subs.size(); b++) {
      if (a == b || subs[b].e.size() < 2) continue;
      int inside = 0, outside = 0;
      for (size_t k = 0; k + 1 < subs[a].e.size(); k++) {
        const double* v = end_point(subs[a].e[k]);
        if (winding(subs[b], v[0], v[1]) != 0)
          inside++;
        else
          outside++;
      }
      if (inside && (!outside || inside > outside + 1)) subs[a].depth++;
    }
  }
  // Direction: the sign of the area of the points and curve midpoints.
  int n0 = 0, n1 = 0;
  for (Sub& s : subs) {
    double area = 0, px = s.e[0].p[0], py = s.e[0].p[1];
    for (size_t k = 1; k < s.e.size(); k++) {
      const Elem& e = s.e[k];
      const double* q = e.op == kClose ? s.e[0].p : end_point(e);
      if (e.op == kQuad || e.op == kCube) {
        double mx, my;
        if (e.op == kQuad) {
          mx = (q[0] + fma(2.0, e.p[0], px)) * 0.25;
          my = (q[1] + fma(2.0, e.p[1], py)) * 0.25;
        } else {
          mx = (q[0] + fma(3.0, e.p[2], fma(3.0, e.p[0], px))) * 0.125;
          my = (q[1] + fma(3.0, e.p[3], fma(3.0, e.p[1], py))) * 0.125;
        }
        area += fma(px, my, -py * mx);
        px = mx, py = my;
      }
      area += fma(px, q[1], -py * q[0]);
      px = q[0], py = q[1];
    }
    s.orient = area > 0 ? 1 : area < 0 ? 0 : -1;
    if (s.depth == 0) {
      if (s.orient == 0) n0++;
      if (s.orient == 1) n1++;
    }
  }
  int expected = n0 < n1 ? 1 : 0;
  std::vector<Elem> out;
  for (const Sub& s : subs) {
    bool keep = ((s.depth & 1) == 0) == (s.orient == expected);
    if (keep) {
      out.insert(out.end(), s.e.begin(), s.e.end());
      continue;
    }
    // Reversed: from the last element's end, each element backwards.
    std::vector<double> px{s.e[0].p[0]}, py{s.e[0].p[1]};
    for (size_t k = 1; k + 1 < s.e.size(); k++) {
      const double* q = end_point(s.e[k]);
      px.push_back(q[0]);
      py.push_back(q[1]);
    }
    out.push_back({kMove, {px.back(), py.back()}});
    for (size_t k = s.e.size() - 2; k >= 1; k--) {
      const Elem& e = s.e[k];
      double sx = px[k - 1], sy = py[k - 1];
      if (e.op == kLine)
        out.push_back({kLine, {sx, sy}});
      else if (e.op == kQuad)
        out.push_back({kQuad, {e.p[0], e.p[1], sx, sy}});
      else
        out.push_back({kCube, {e.p[2], e.p[3], e.p[0], e.p[1], sx, sy}});
    }
    out.push_back({kClose, {}});
  }
  return out;
}

// ---- The glyph path, as CoreGraphics gets it from a TrueType/CFF outline ----

std::vector<Elem> outline_path(const FT_Outline* o);
std::vector<Elem> normalize_path(const std::vector<Elem>& in);

std::vector<Elem> glyph_path(const FT_Outline* o, int upem, const MacRasterRequest* q) {
  double k = (1.0 / upem) * static_cast<double>(q->size);  // CG's order
  // Skia's matrix (y down) to CG's text matrix (y up).
  double a = q->m[0], b = -static_cast<double>(q->m[2]), c = -static_cast<double>(q->m[1]),
         d = q->m[3];
  // The glyph origin's fraction, in [0, 1) (y up); its whole part goes to
  // where the bitmap lands (origin_dy below).
  double tx = q->subx, ty = -static_cast<double>(q->suby);
  if (ty < 0) ty += 1;
  // CG concatenates the scale into the text matrix first.
  double ma = a * k, mb = b * k, mc = c * k, md = d * k;
  auto X = [&](double ux, double uy) { return ma * ux + mc * uy + tx; };
  auto Y = [&](double ux, double uy) { return mb * ux + md * uy + ty; };
  std::vector<Elem> units = outline_path(o);
  if (q->normalize) units = normalize_path(units);
  for (Elem& e : units) {
    int n = e.op == kMove || e.op == kLine ? 1 : e.op == kQuad ? 2 : e.op == kCube ? 3 : 0;
    for (int i = 0; i < n; i++) {
      double ux = e.p[2 * i], uy = e.p[2 * i + 1];
      e.p[2 * i] = X(ux, uy);
      e.p[2 * i + 1] = Y(ux, uy);
    }
  }
  return units;
}

// The glyph's path in font units, as FontParser builds it from TrueType
// (TTrueTypeQuadOutlineContext) or CFF points.
std::vector<Elem> outline_path(const FT_Outline* o) {
  std::vector<Elem> path;
  auto X = [](double ux, double) { return ux; };
  auto Y = [](double, double uy) { return uy; };
  int start = 0;
  for (int ci = 0; ci < o->n_contours; ci++) {
    int end = o->contours[ci], n = end - start + 1;
    if (n <= 0) {
      start = end + 1;
      continue;
    }
    auto ux = [&](int i) { return static_cast<double>(o->points[start + (i % n)].x); };
    auto uy = [&](int i) { return static_cast<double>(o->points[start + (i % n)].y); };
    auto tag = [&](int i) { return FT_CURVE_TAG(o->tags[start + (i % n)]); };
    // Start: the first point if on the curve, else the last if on, else
    // the midpoint of the two.
    int first;
    double sx, sy;
    if (tag(0) == FT_CURVE_TAG_ON) {
      first = 0, sx = ux(0), sy = uy(0);
    } else if (tag(n - 1) == FT_CURVE_TAG_ON) {
      first = n - 1, sx = ux(n - 1), sy = uy(n - 1);
    } else {
      first = n - 1, sx = (ux(0) + ux(n - 1)) / 2, sy = (uy(0) + uy(n - 1)) / 2;
    }
    path.push_back({kMove, {X(sx, sy), Y(sx, sy)}});
    double cxu = sx, cyu = sy;
    int i = 1;
    while (i <= n) {
      int p = first + i;
      int t = tag(p);
      if (t == FT_CURVE_TAG_ON) {
        if (i < n) path.push_back({kLine, {X(ux(p), uy(p)), Y(ux(p), uy(p))}});
        cxu = ux(p), cyu = uy(p);
        i++;
      } else if (t == FT_CURVE_TAG_CONIC) {
        double ex, ey;
        if (i == n) {
          ex = sx, ey = sy;
        } else if (tag(p + 1) == FT_CURVE_TAG_CONIC) {
          ex = (ux(p) + ux(p + 1)) / 2, ey = (uy(p) + uy(p + 1)) / 2;
        } else {
          ex = ux(p + 1), ey = uy(p + 1);
          i++;
        }
        if (i > n) ex = sx, ey = sy;
        path.push_back({kQuad, {X(ux(p), uy(p)), Y(ux(p), uy(p)), X(ex, ey), Y(ex, ey)}});
        cxu = ex, cyu = ey;
        i++;
      } else {
        int p2 = p + 1, p3 = p + 2;
        double ex = i + 2 >= n ? sx : ux(p3), ey = i + 2 >= n ? sy : uy(p3);
        path.push_back({kCube,
                        {X(ux(p), uy(p)), Y(ux(p), uy(p)), X(ux(p2), uy(p2)), Y(ux(p2), uy(p2)),
                         X(ex, ey), Y(ex, ey)}});
        cxu = ex, cyu = ey;
        i += 3;
      }
    }
    (void)cxu;
    (void)cyu;
    path.push_back({kClose, {}});
    start = end + 1;
  }
  return path;
}

FT_Library g_lib;

FT_Face open_face(const char* path, int index) {
  static char last_path[4096];
  static int last_index = -1;
  static FT_Face last;
  if (last && last_index == index && !strcmp(last_path, path)) return last;
  if (!g_lib && FT_Init_FreeType(&g_lib)) return nullptr;
  if (last) FT_Done_Face(last), last = nullptr;
  if (FT_New_Face(g_lib, path, index, &last)) return nullptr;
  strncpy(last_path, path, sizeof last_path - 1);
  last_index = index;
  return last;
}

}  // namespace

extern "C" {

MacRasterDebug* mac_raster_debug;
double* mac_raster_debug_coverage;  // glyph-score's old dump hook (unused)

int mac_raster_outline(const FT_Outline* o, int upem, const MacRasterRequest* q, uint8_t* out) {
  if (o->n_points == 0) return 0;
  std::vector<Elem> path = glyph_path(o, upem, q);
  static int dump = -1;
  if (dump < 0) dump = getenv("MR_DUMP") ? 1 : 0;
  if (dump) {
    fprintf(stderr, "PATH");
    for (const Elem& e : path) {
      int n = e.op == kMove || e.op == kLine ? 2 : e.op == kQuad ? 4 : e.op == kCube ? 6 : 0;
      fprintf(stderr, " [%d", e.op);
      for (int i = 0; i < n; i++) fprintf(stderr, ",%.17g", e.p[i]);
      fprintf(stderr, "]");
    }
    fprintf(stderr, "\n");
  }
  if (mac_raster_debug && mac_raster_debug->path) {
    for (const Elem& e : path) mac_raster_debug->path(mac_raster_debug->ctx, e.op, e.p);
  }
  AASink aa;
  if (dump) {
    aa.dump = stderr;
    fprintf(stderr, "AAIN");
  }
  Sink* head = &aa;
  // Dilation: 0.0058 px per px of size (sqrt of the matrix' |ad + bc|),
  // at most 0.3 (float).
  double det = fabs(fma(static_cast<double>(q->m[0]) * q->size, static_cast<double>(q->m[3]) * q->size,
                        (static_cast<double>(q->m[1]) * q->size) * (static_cast<double>(q->m[2]) * q->size)));
  double dil = 0.0058 * sqrt(det);
  const double cap = static_cast<double>(0.3f);
  if (dil > cap) dil = cap;
  Autohint hint = make_autohint(q, q->smooth ? dil : 0, upem);
  HintSink hs(&aa, &hint);
  if (hint.on) head = &hs;
  Dilator dl(head, dil, dil);
  Sink* first = q->smooth ? static_cast<Sink*>(&dl) : head;
  if (path_area(path) > 0) {
    replay_reversed(path, first);
  } else {
    for (const Elem& e : path) first->elem(e);
  }
  if (q->smooth) dl.close_contour();
  if (dump) fprintf(stderr, "\n");
  aa.starts.push_back(static_cast<int>(aa.v.size()));
  if (dump) {
    fprintf(stderr, "VERTS");
    for (size_t ci = 0; ci + 1 < aa.starts.size(); ci++) {
      fprintf(stderr, " [");
      for (int i = aa.starts[ci]; i < aa.starts[ci + 1]; i++)
        fprintf(stderr, "%s[%d,%d]", i > aa.starts[ci] ? "," : "", aa.v[i].x, aa.v[i].y);
      fprintf(stderr, "]");
    }
    fprintf(stderr, "\n");
  }
  if (mac_raster_debug && mac_raster_debug->contours)
    mac_raster_debug->contours(mac_raster_debug->ctx, aa.v.data(), aa.starts.data(),
                               static_cast<int>(aa.starts.size()) - 1);
  int x0, y0, w, h;
  uint8_t* bm;
  if (!mac_aa_render(aa.v.data(), aa.starts.data(), static_cast<int>(aa.starts.size()) - 1, 0, &x0,
                     &y0, &w, &h, &bm))
    return 0;
  // CG's bitmap: columns from x0, rows from y0 (y up), top row first.
  for (int r = 0; r < h; r++) {
    int origin_dy = q->suby > 0 ? -1 : 0;  // the origin's whole y part (y up)
    int dev_row = -(y0 + origin_dy + h - 1 - r) - 1;  // y down
    int br = dev_row - q->top;
    if (br < 0 || br >= q->height) continue;
    for (int c = 0; c < w; c++) {
      int bc = x0 + c - q->left;
      if (bc < 0 || bc >= q->width) continue;
      out[br * q->width + bc] = bm[r * w + c];
    }
  }
  free(bm);
  return 0;
}

int mac_raster_glyph(const MacRasterRequest* q, uint8_t* out) {
  FT_Face face = open_face(q->path, q->face);
  if (!face) return -1;
  MacRasterRequest qq = *q;
  mac_raster_find_o(face, &qq);
  q = &qq;
  if (FT_Load_Glyph(face, static_cast<FT_UInt>(q->glyph),
                    FT_LOAD_NO_SCALE | FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP))
    return -1;
  if (face->glyph->format != FT_GLYPH_FORMAT_OUTLINE) return -1;
  return mac_raster_outline(&face->glyph->outline, face->units_per_EM, q, out);
}

void mac_raster_find_o(FT_Face face, MacRasterRequest* q) {
  // Cached per face (it loads glyphs); the key also checks the face is
  // still the same font.
  struct Entry {
    FT_Face face;
    long glyphs;
    int upem;
    char ps[64];
    int hint_ok, normalize;
    double o_top, x_top, font_top, stem_h;
  };
  static Entry cache[16];
  static int next;
  const char* ps = FT_Get_Postscript_Name(face);
  for (const Entry& e : cache) {
    if (e.face == face && e.glyphs == face->num_glyphs && e.upem == face->units_per_EM &&
        !strncmp(e.ps, ps ? ps : "", sizeof e.ps)) {
      q->hint_ok = e.hint_ok, q->normalize = e.normalize;
      q->o_top = e.o_top, q->x_top = e.x_top, q->font_top = e.font_top, q->stem_h = e.stem_h;
      return;
    }
  }
  q->hint_ok = 0;
  q->stem_h = 0;
  q->normalize = 0;
  static const struct {
    const char* name;
    double stem;
    int normalize;
  } kFaces[] = {
#include "mac_stems.inc"
  };
  if (ps) {
    for (const auto& e : kFaces)
      if (!strcmp(e.name, ps)) q->stem_h = e.stem, q->normalize = e.normalize;
  }
  q->font_top = face->bbox.yMax;
  double top[2] = {0, 0};
  const char want[2] = {'o', 'X'};
  bool ok = true;
  for (int i = 0; i < 2 && ok; i++) {
    FT_UInt gid = FT_Get_Char_Index(face, static_cast<FT_ULong>(want[i]));
    if (!gid || FT_Load_Glyph(face, gid, FT_LOAD_NO_SCALE | FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP) ||
        face->glyph->format != FT_GLYPH_FORMAT_OUTLINE || face->glyph->outline.n_points == 0) {
      ok = false;
      break;
    }
    FT_BBox b;
    FT_Outline_Get_CBox(&face->glyph->outline, &b);
    top[i] = b.yMax;
  }
  if (ok) {
    q->o_top = top[0];
    q->x_top = top[1];
    q->hint_ok = 1;
  }
  Entry& e = cache[next++ % 16];
  e.face = face;
  e.glyphs = face->num_glyphs;
  e.upem = face->units_per_EM;
  snprintf(e.ps, sizeof e.ps, "%s", ps ? ps : "");
  e.hint_ok = q->hint_ok, e.normalize = q->normalize;
  e.o_top = q->o_top, e.x_top = q->x_top, e.font_top = q->font_top, e.stem_h = q->stem_h;
}

}  // extern "C"
