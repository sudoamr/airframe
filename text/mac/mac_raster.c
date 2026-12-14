// Copied from persona/mac/engine/mac_raster.c (sync-to-chromium.sh); edit it there.
// mac_raster: see mac_raster.h and RULES.md.
//
// Outline (FreeType loads the font units, unhinted) -> device px (double)
// -> smoothing (dilation) -> flattened lines -> exact-area coverage
// (signed area accumulation, as font-rs does it) -> floor(256 c), at most
// 255.
#include "mac_raster.h"

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H
#include FT_DRIVER_H
#include FT_MODULE_H
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static FT_Library g_lib;

// For the harness: the last glyph's exact coverage (before 8 bits).
double* mac_raster_debug_coverage;

// Experiment knobs (env), read once. Defaults are the rules found.
#ifdef MAC_RASTER_NO_KNOBS
static double knob(const char* name, double def) {
  (void)name;
  return def;
}
#else
static double knob(const char* name, double def) {
  const char* v = getenv(name);
  return v ? atof(v) : def;
}
#endif

#ifndef MAC_RASTER_NO_LOADER
static FT_Face open_face(const char* path, int index) {
  static char last[1024];
  static int last_index = -1;
  static FT_Face face;
  if (face && last_index == index && !strcmp(last, path)) return face;
  if (!g_lib && FT_Init_FreeType(&g_lib)) return NULL;
  if (face) FT_Done_Face(face);
  face = NULL;
  if (FT_New_Face(g_lib, path, index, &face)) return NULL;
  strncpy(last, path, sizeof last - 1);
  last_index = index;
  return face;
}
#endif  // MAC_RASTER_NO_LOADER

// ---- the accumulation rasterizer ----

typedef struct {
  int w, h;
  double* acc;  // (w + 1) * h
} Raster;

static void line(Raster* r, double x0, double y0, double x1, double y1) {
  if (y0 == y1) return;
  double dir = 1;
  if (y0 > y1) {
    double t;
    t = x0, x0 = x1, x1 = t;
    t = y0, y0 = y1, y1 = t;
    dir = -1;
  }
  double dxdy = (x1 - x0) / (y1 - y0);
  double x = x0;
  if (y0 < 0) {
    x -= y0 * dxdy;
    y0 = 0;
  }
  if (y1 > r->h) y1 = r->h;
  for (int y = (int)floor(y0); y < r->h && y < y1; y++) {
    double* row = r->acc + (size_t)y * (r->w + 1);
    double dy = fmin(y + 1, y1) - fmax(y, y0);
    double xnext = x + dxdy * dy;
    double d = dy * dir;
    double xa = fmin(x, xnext), xb = fmax(x, xnext);
    double x0f = floor(xa);
    int x0i = (int)x0f;
    double x1c = ceil(xb);
    int x1i = (int)x1c;
    if (x0i < 0) x0i = 0, x0f = 0;  // the box contains the glyph
    if (x1i > r->w) x1i = r->w;
    if (x1i <= x0i + 1) {
      double xmf = 0.5 * (x + xnext) - x0f;
      if (x0i < r->w + 1) row[x0i] += d - d * xmf;
      if (x0i + 1 < r->w + 1) row[x0i + 1] += d * xmf;
    } else {
      double s = 1 / (xb - xa);
      double x0g = xa - x0f;
      double a0 = 0.5 * s * (1 - x0g) * (1 - x0g);
      double x1g = xb - x1c + 1;
      double am = 0.5 * s * x1g * x1g;
      row[x0i] += d * a0;
      if (x1i == x0i + 2) {
        row[x0i + 1] += d * (1 - a0 - am);
      } else {
        double a1 = s * (1.5 - x0g);
        row[x0i + 1] += d * (a1 - a0);
        for (int xi = x0i + 2; xi < x1i - 1; xi++) row[xi] += d * s;
        double a2 = a1 + (x1i - x0i - 3) * s;
        row[x1i - 1] += d * (1 - a2 - am);
      }
      if (x1i < r->w + 1) row[x1i] += d * am;
    }
    x = xnext;
  }
}

// ---- exact nonzero coverage ----
//
// The accumulation above counts overlapping areas twice inside a pixel.
// CG counts them once (rule 4), so each pixel row is cut into strips at
// every edge end and crossing; in a strip the edges don't cross, the
// winding is swept left to right, and only the outer boundaries of the
// nonzero runs are accumulated.

typedef struct {
  double x0, y0, x1, y1;  // y0 < y1
  int dir;                // +1 the outline went down (y grows), -1 up
} Edge;

typedef struct {
  Edge* e;
  int n, cap;
} Edges;

static void edge(Edges* es, double x0, double y0, double x1, double y1) {
  if (y0 == y1) return;
  if (es->n == es->cap) {
    es->cap = es->cap ? es->cap * 2 : 256;
    es->e = realloc(es->e, sizeof(Edge) * es->cap);
  }
  Edge* e = &es->e[es->n++];
  if (y0 < y1) *e = (Edge){x0, y0, x1, y1, 1};
  else *e = (Edge){x1, y1, x0, y0, -1};
}

static double x_at(const Edge* e, double y) {
  return e->x0 + (e->x1 - e->x0) * (y - e->y0) / (e->y1 - e->y0);
}

static int cmp_double(const void* a, const void* b) {
  double x = *(const double*)a, y = *(const double*)b;
  return x < y ? -1 : x > y;
}

typedef struct {
  double xm;
  int i;
} Key;

static int cmp_key(const void* a, const void* b) {
  double x = ((const Key*)a)->xm, y = ((const Key*)b)->xm;
  return x < y ? -1 : x > y;
}

static void fill_nonzero(Raster* r, const Edges* es) {
  int cap = 64;
  int* act = malloc(sizeof(int) * cap);
  double* ys = malloc(sizeof(double) * cap * 4);
  int ycap = cap * 4;
  Key* keys = malloc(sizeof(Key) * cap);
  for (int row = 0; row < r->h; row++) {
    double top = row, bot = row + 1;
    int na = 0;
    for (int i = 0; i < es->n; i++) {
      const Edge* e = &es->e[i];
      if (e->y1 <= top || e->y0 >= bot) continue;
      if (na == cap) {
        cap *= 2;
        act = realloc(act, sizeof(int) * cap);
        keys = realloc(keys, sizeof(Key) * cap);
      }
      act[na++] = i;
    }
    if (!na) continue;
    int ny = 0;
#define PUSHY(v)                                          \
  do {                                                    \
    if (ny == ycap) ycap *= 2, ys = realloc(ys, sizeof(double) * ycap); \
    ys[ny++] = (v);                                       \
  } while (0)
    PUSHY(top);
    PUSHY(bot);
    for (int a = 0; a < na; a++) {
      const Edge* e = &es->e[act[a]];
      if (e->y0 > top) PUSHY(e->y0);
      if (e->y1 < bot) PUSHY(e->y1);
    }
    for (int a = 0; a < na; a++)
      for (int b = a + 1; b < na; b++) {
        const Edge* e = &es->e[act[a]];
        const Edge* f = &es->e[act[b]];
        double lo = fmax(fmax(e->y0, f->y0), top), hi = fmin(fmin(e->y1, f->y1), bot);
        if (lo >= hi) continue;
        double da = x_at(e, lo) - x_at(f, lo), db = x_at(e, hi) - x_at(f, hi);
        if ((da < 0 && db > 0) || (da > 0 && db < 0)) PUSHY(lo + (hi - lo) * da / (da - db));
      }
#undef PUSHY
    qsort(ys, ny, sizeof(double), cmp_double);
    for (int k = 0; k + 1 < ny; k++) {
      double y0 = ys[k], y1 = ys[k + 1];
      if (y1 - y0 <= 0) continue;
      double ym = 0.5 * (y0 + y1);
      int nk = 0;
      for (int a = 0; a < na; a++) {
        const Edge* e = &es->e[act[a]];
        if (e->y0 <= y0 && e->y1 >= y1) keys[nk++] = (Key){x_at(e, ym), act[a]};
      }
      qsort(keys, nk, sizeof(Key), cmp_key);
      int w = 0;
      for (int j = 0; j < nk; j++) {
        const Edge* e = &es->e[keys[j].i];
        int before = w;
        w += e->dir;
        if (before == 0 && w != 0)  // a run starts: covered to the right
          line(r, x_at(e, y0), y0, x_at(e, y1), y1);
        else if (before != 0 && w == 0)  // a run ends
          line(r, x_at(e, y1), y1, x_at(e, y0), y0);
      }
    }
  }
  free(act);
  free(ys);
  free(keys);
}

// Sub-scanline model (experiment): N rows per pixel, each sampled at its
// centre (or top: MR_SUBPOS), nonzero spans with exact horizontal coverage.
static void fill_subrows(Raster* r, const Edges* es, int N, double* cov) {
  static double pos = -1;
  if (pos < 0) pos = knob("MR_SUBPOS", 0.5);
  Key* keys = malloc(sizeof(Key) * (es->n + 1));
  for (int row = 0; row < r->h; row++) {
    for (int k = 0; k < N; k++) {
      double yc = row + (k + pos) / N;
      int nk = 0;
      for (int i = 0; i < es->n; i++) {
        const Edge* e = &es->e[i];
        if (e->y0 <= yc && e->y1 > yc) keys[nk++] = (Key){x_at(e, yc), i};
      }
      qsort(keys, nk, sizeof(Key), cmp_key);
      int w = 0;
      double xs = 0;
      for (int j = 0; j < nk; j++) {
        int before = w;
        w += es->e[keys[j].i].dir;
        if (!before && w) xs = keys[j].xm;
        if (before && !w) {
          double xe = keys[j].xm;
          for (int x = (int)floor(xs); x < r->w && x <= (int)floor(xe); x++) {
            if (x < 0) continue;
            double a = fmin(xe, x + 1) - fmax(xs, x);
            if (a > 0) cov[row * r->w + x] += a / N;
          }
        }
      }
    }
  }
  free(keys);
}

// ---- contours as polylines ----

typedef struct {
  double* x;
  double* y;
  int n, cap;
} Poly;

static void add(Poly* p, double x, double y) {
  if (p->n && p->x[p->n - 1] == x && p->y[p->n - 1] == y) return;
  if (p->n == p->cap) {
    p->cap = p->cap ? p->cap * 2 : 64;
    p->x = realloc(p->x, sizeof(double) * p->cap);
    p->y = realloc(p->y, sizeof(double) * p->cap);
  }
  p->x[p->n] = x, p->y[p->n] = y, p->n++;
}

// ---- curves ----

// Rule 2: uniform steps, a power of two, until the chord error
// |p0 - 2 p1 + p2| / (8 n^2) is at most 0.1 px.
static void quad(Poly* r, double x0, double y0, double x1, double y1, double x2, double y2) {
  static double tol = -1, norm;
  if (tol < 0) tol = knob("MR_TOL", 0.1), norm = knob("MR_NORM", 1);
  double ax = x0 - 2 * x1 + x2, ay = y0 - 2 * y1 + y2;
  double dd = norm == 1 ? fmax(fabs(ax), fabs(ay)) : norm == 2 ? fabs(ax) + fabs(ay) : hypot(ax, ay);
  int n = 1;
  while (dd / (8.0 * n * n) > tol && n < 4096) n *= 2;
  static int fixed = -1;
  if (fixed < 0) fixed = (int)knob("MR_NSEG", 0);
  if (fixed) n = fixed;
  for (int i = 1; i <= n; i++) {
    double t = (double)i / n, u = 1 - t;
    double x = u * u * x0 + 2 * u * t * x1 + t * t * x2;
    double y = u * u * y0 + 2 * u * t * y1 + t * t * y2;
    add(r, x, y);
  }
}

// Cubics: not probed yet; the same rule on the larger second difference.
static void cubic(Poly* r, double x0, double y0, double x1, double y1, double x2, double y2,
                  double x3, double y3) {
  double dd = fmax(hypot(x0 - 2 * x1 + x2, y0 - 2 * y1 + y2),
                   hypot(x1 - 2 * x2 + x3, y1 - 2 * y2 + y3)) * 1.5;
  int n = 1;
  while (dd / (8.0 * n * n) > 0.1 && n < 4096) n *= 2;
  for (int i = 1; i <= n; i++) {
    double t = (double)i / n, u = 1 - t;
    double x = u * u * u * x0 + 3 * u * u * t * x1 + 3 * u * t * t * x2 + t * t * t * x3;
    double y = u * u * u * y0 + 3 * u * u * t * y1 + 3 * u * t * t * y2 + t * t * t * y3;
    add(r, x, y);
  }
}

// ---- segments, and smoothing on them (rule 3) ----

typedef struct {
  int n;          // points: 2 line, 3 quad, 4 cubic
  double x[4], y[4];
} Seg;

typedef struct {
  Seg* s;
  int n, cap;
} Segs;

static void seg(Segs* ss, int n, const double* x, const double* y) {
  if (ss->n == ss->cap) {
    ss->cap = ss->cap ? ss->cap * 2 : 64;
    ss->s = realloc(ss->s, sizeof(Seg) * ss->cap);
  }
  Seg* g = &ss->s[ss->n++];
  g->n = n;
  for (int i = 0; i < n; i++) g->x[i] = x[i], g->y[i] = y[i];
}

// The offset of a leg with outward normal n: the corner of [-d, d]^2 in
// n's quadrant.
static void corner(double nx, double ny, double d, double* vx, double* vy) {
  *vx = nx > 0 ? d : nx < 0 ? -d : 0;
  *vy = ny > 0 ? d : ny < 0 ? -d : 0;
}

// Rule 3: every segment moves out leg by leg (its control polygon's legs),
// a shared control point to where its two moved legs meet; consecutive
// moved segments are joined by lines (bevels). y up; the shift up by d is
// the caller's.
static void offset_seg(const Seg* in, Seg* out, int outer_cw, double d) {
  double s = outer_cw ? 1 : -1;
  int nl = in->n - 1;
  double nx[3], ny[3], vx[3], vy[3];
  int ok[3];
  for (int k = 0; k < nl; k++) {
    double ex = in->x[k + 1] - in->x[k], ey = in->y[k + 1] - in->y[k], l = hypot(ex, ey);
    ok[k] = l > 0;
    if (!ok[k]) continue;
    nx[k] = -ey / l * s, ny[k] = ex / l * s;
    corner(nx[k], ny[k], d, &vx[k], &vy[k]);
  }
  // degenerate legs take a neighbour's offset
  for (int k = 0; k < nl; k++)
    if (!ok[k]) {
      for (int j = 1; j < nl; j++) {
        int m = k - j >= 0 && ok[k - j] ? k - j : k + j < nl && ok[k + j] ? k + j : -1;
        if (m >= 0) {
          nx[k] = nx[m], ny[k] = ny[m], vx[k] = vx[m], vy[k] = vy[m];
          break;
        }
      }
      if (!ok[k] && nl == 1) nx[k] = ny[k] = vx[k] = vy[k] = 0;
    }
  out->n = in->n;
  out->x[0] = in->x[0] + vx[0], out->y[0] = in->y[0] + vy[0];
  out->x[nl] = in->x[nl] + vx[nl - 1], out->y[nl] = in->y[nl] + vy[nl - 1];
  for (int j = 1; j < nl; j++) {  // control points: the moved legs meet
    double ha = vx[j - 1] * nx[j - 1] + vy[j - 1] * ny[j - 1];
    double hb = vx[j] * nx[j] + vy[j] * ny[j];
    double det = nx[j - 1] * ny[j] - ny[j - 1] * nx[j];
    if (fabs(det) < 1e-9) {
      out->x[j] = in->x[j] + vx[j - 1], out->y[j] = in->y[j] + vy[j - 1];
    } else {
      out->x[j] = in->x[j] + (ha * ny[j] - hb * ny[j - 1]) / det;
      out->y[j] = in->y[j] + (nx[j - 1] * hb - nx[j] * ha) / det;
    }
  }
}

// Rule 3, by segments: each flattened edge moves out by the corner of the
// square [-d, d]^2 in its normal's quadrant (a support distance of
// d (|nx| + |ny|)), consecutive moved edges are joined by straight lines
// (bevels), and the glyph moves up by d. y up.
// zero_close: the contour ended on its start point (a curve), so its
// closepath is a zero-length segment; it moves by nothing, and the join
// goes through the start point itself (rule 3c).
static void offset_poly(const Poly* in, Poly* out, int outer_cw, double d, int zero_close) {
  int n = in->n;
  out->n = 0;
  if (n > 1 && in->x[n - 1] == in->x[0] && in->y[n - 1] == in->y[0]) n--;
  static int zc = -1;
  if (zc < 0) zc = (int)knob("MR_ZEROCLOSE", 1);
  if (zero_close && zc) add(out, in->x[0], in->y[0] + d);
  for (int i = 0; i < n; i++) {
    int j = (i + 1) % n;
    double ex = in->x[j] - in->x[i], ey = in->y[j] - in->y[i];
    double l = hypot(ex, ey);
    if (l == 0) continue;
    double s = outer_cw ? 1 : -1;
    double nx = -ey / l * s, ny = ex / l * s;  // outward
    static int mode = -1;
    if (mode < 0) mode = (int)knob("MR_SEG_MODE", 0);
    double vx, vy;
    if (mode == 0) {  // the square's corner; on a tie, +x and -y
      // ties per edge direction (experiment): up, right, down, left
      static double tu = -2, tr, td, tl;
      if (tu < -1)
        tu = knob("MR_TIE_UP", 0), tr = knob("MR_TIE_RIGHT", 0), td = knob("MR_TIE_DOWN", 0),
        tl = knob("MR_TIE_LEFT", 0);
      double tx = 0, ty = 0;
      if (ex == 0) ty = ey > 0 ? tu : td;
      if (ey == 0) tx = ex > 0 ? tr : tl;
      // Rule 3b: an axis-aligned edge's tie is decided by its end point
      // in float32 against its start in double (glyph space).
      static int f32tie = -1;
      if (f32tie < 0) f32tie = (int)knob("MR_F32TIE", 1);
      if (f32tie) {
        static int closemode = -1;
        if (closemode < 0) closemode = (int)knob("MR_CLOSETIE", 1);
        double rx = (double)(float)in->x[j] - in->x[i], ry = (double)(float)in->y[j] - in->y[i];
        if (j == 0 && closemode == 1 && !zero_close) rx = ry = 0;  // closepath: both double
        if (j == 0 && closemode == 2)
          rx = in->x[j] - (double)(float)in->x[i], ry = in->y[j] - (double)(float)in->y[i];
        if (j == 0 && closemode == 3) rx = -rx, ry = -ry;
        if (ex == 0) ty = (rx > 0 ? 1 : rx < 0 ? -1 : 0) * s;
        if (ey == 0) tx = (ry > 0 ? -1 : ry < 0 ? 1 : 0) * s;
      }
      vx = nx > 0 ? d : nx < 0 ? -d : tx * d;
      vy = ny > 0 ? d : ny < 0 ? -d : ty * d;
    } else {  // along the normal, the same distance
      double h = d * (fabs(nx) + fabs(ny));
      vx = nx * h, vy = ny * h;
    }
    add(out, in->x[i] + vx, in->y[i] + vy + d);
    add(out, in->x[j] + vx, in->y[j] + vy + d);
  }
}

static void flatten(const Seg* g, Poly* p) {
  if (!p->n) add(p, g->x[0], g->y[0]);
  else if (p->x[p->n - 1] != g->x[0] || p->y[p->n - 1] != g->y[0]) add(p, g->x[0], g->y[0]);
  if (g->n == 2) add(p, g->x[1], g->y[1]);
  else if (g->n == 3) quad(p, g->x[0], g->y[0], g->x[1], g->y[1], g->x[2], g->y[2]);
  else cubic(p, g->x[0], g->y[0], g->x[1], g->y[1], g->x[2], g->y[2], g->x[3], g->y[3]);
}

static int raster_outline(const FT_Outline* o, int upem, const double* hy, int hinted,
                          const MacRasterRequest* q, uint8_t* out);

#ifndef MAC_RASTER_NO_LOADER
int mac_raster_glyph(const MacRasterRequest* q, uint8_t* out) {
  FT_Face face = open_face(q->path, q->face);
  if (!face) return -1;
  // Experiment: MR_HINT=35|40 takes FreeType's hinted outline.
  static int hint = -1;
  if (hint < 0) hint = (int)knob("MR_HINT", 0);
  if (hint) {
    FT_UInt iv = (FT_UInt)hint;
    FT_Property_Set(g_lib, "truetype", "interpreter-version", &iv);
    FT_Set_Char_Size(face, 0, (FT_F26Dot6)lround(q->size * 64), 72, 72);
  }
  // MR_YHINT=35|40: y from FreeType's hinted outline (that interpreter
  // version), x unhinted; for ppem in [MR_YHINT_MIN, MR_YHINT_MAX].
  static int yhint = -1, ymin, ymax;
  if (yhint < 0)
    yhint = (int)knob("MR_YHINT", 0), ymin = (int)knob("MR_YHINT_MIN", 9),
    ymax = (int)knob("MR_YHINT_MAX", 18);
  double* hy = NULL;
  double ppem = q->size;
  if (yhint && ppem >= ymin && ppem <= ymax + 0.999) {
    FT_UInt iv = (FT_UInt)yhint;
    FT_Property_Set(g_lib, "truetype", "interpreter-version", &iv);
    FT_Set_Char_Size(face, 0, (FT_F26Dot6)lround(q->size * 64), 72, 72);
    int lf = yhint == 1 ? FT_LOAD_NO_BITMAP | FT_LOAD_FORCE_AUTOHINT | FT_LOAD_TARGET_LIGHT
                        : FT_LOAD_NO_BITMAP | FT_LOAD_NO_AUTOHINT;
    if (!FT_Load_Glyph(face, (FT_UInt)q->glyph, lf)) {
      FT_Outline* ho = &face->glyph->outline;
      hy = malloc(sizeof(double) * ho->n_points);
      for (int i = 0; i < ho->n_points; i++) hy[i] = ho->points[i].y / 64.0;
    }
  }
  if (FT_Load_Glyph(face, (FT_UInt)q->glyph,
                    hint ? FT_LOAD_NO_BITMAP
                         : FT_LOAD_NO_SCALE | FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP))
    return -1;
  if (face->glyph->format != FT_GLYPH_FORMAT_OUTLINE) return -1;
  int ret = raster_outline(&face->glyph->outline, face->units_per_EM, hy, hint, q, out);
  free(hy);
  return ret;
}
#endif  // MAC_RASTER_NO_LOADER

int mac_raster_outline(const FT_Outline* o, int upem, const MacRasterRequest* q, uint8_t* out) {
  return raster_outline(o, upem, NULL, 0, q, out);
}

static int raster_outline(const FT_Outline* o, int upem, const double* hy, int hint,
                          const MacRasterRequest* q, uint8_t* out) {
  int np = o->n_points;
  if (np == 0) return 0;

  // Font units -> device px, y up (origin at the glyph origin).
  double s = hint ? 1.0 / 64 : (double)q->size / upem;
  double* x = malloc(sizeof(double) * np * 2);
  double* y = x + np;
  for (int i = 0; i < np; i++) {
    static double ysc = -1;
    if (ysc < 0) ysc = knob("MR_YSCALE", 1);
    double fx = o->points[i].x * s, fy = hy ? hy[i] : o->points[i].y * s * ysc;
    // Skia's sA is y down: device (X, Y) = (a fx - b fy, c fx - d fy), y up = -Y.
    x[i] = q->m[0] * fx - q->m[1] * fy;
    y[i] = -(q->m[2] * fx - q->m[3] * fy);
  }
  static double k = -1, cap, off;
  if (k < 0)
    k = knob("MR_DIL_K", 0.0058), cap = knob("MR_DIL_CAP", 0.3),
    off = knob("MR_DIL_OFF", 0);
  double d = q->smooth ? fmin(q->size * k - off, cap) : 0;
  int outer_cw = FT_Outline_Get_Orientation(o) == FT_ORIENTATION_TRUETYPE;
  double bx = q->subx - q->left, by = q->suby - q->top;  // y up -> box (y down)
  static double grid = -1;
  if (grid < 0) grid = knob("MR_GRID", 4096);

  Raster r = {q->width, q->height, calloc((size_t)(q->width + 1) * q->height, sizeof(double))};
  Poly poly = {0}, moved = {0};
  Segs segs = {0};
  Edges edges = {0};
  int start = 0;
  for (int c = 0; c < o->n_contours; c++) {
    int end = o->contours[c], n = end - start + 1;
    poly.n = 0;
    segs.n = 0;
    // TrueType/CFF decomposition: on, conic (implied on between conics),
    // cubic. The start (rule 3c matters here): the first point if it's on
    // the curve, else the last if that one is, else their midpoint.
    int first;
    double sx, sy;
    if (FT_CURVE_TAG(o->tags[start]) == FT_CURVE_TAG_ON) {
      first = 0;
      sx = x[start], sy = y[start];
    } else if (FT_CURVE_TAG(o->tags[end]) == FT_CURVE_TAG_ON) {
      first = n - 1;
      sx = x[end], sy = y[end];
    } else {
      first = n - 1;  // a virtual on point between the last and the first
      sx = (x[start] + x[end]) / 2, sy = (y[start] + y[end]) / 2;
    }
    double cx = sx, cy = sy;
    int i = 1, last_line = 0;
    while (i <= n) {
      int p = start + (first + i) % n;
      int tag = FT_CURVE_TAG(o->tags[p]);
      if (tag == FT_CURVE_TAG_ON) {
        double gx[2] = {cx, x[p]}, gy[2] = {cy, y[p]};
        if (cx != x[p] || cy != y[p]) seg(&segs, 2, gx, gy), last_line = 1;
        cx = x[p], cy = y[p];
        i++;
      } else if (tag == FT_CURVE_TAG_CONIC) {
        int p2 = start + (first + i + 1) % n;
        double ex, ey;
        if (i == n) {  // the contour started at a computed midpoint
          ex = sx, ey = sy;
        } else if (FT_CURVE_TAG(o->tags[p2]) == FT_CURVE_TAG_CONIC) {
          ex = (x[p] + x[p2]) / 2, ey = (y[p] + y[p2]) / 2;
        } else {
          ex = x[p2], ey = y[p2];
          i++;
        }
        if (i > n) ex = sx, ey = sy;
        double gx[3] = {cx, x[p], ex}, gy[3] = {cy, y[p], ey};
        seg(&segs, 3, gx, gy), last_line = 0;
        cx = ex, cy = ey;
        i++;
      } else {  // cubic: two controls, then an on point
        int p2 = start + (first + i + 1) % n, p3 = start + (first + i + 2) % n;
        double gx[4] = {cx, x[p], x[p2], x[p3]}, gy[4] = {cy, y[p], y[p2], y[p3]};
        seg(&segs, 4, gx, gy), last_line = 0;
        cx = x[p3], cy = y[p3];
        i += 3;
      }
    }
    int zero_close = cx == sx && cy == sy && !last_line;
    if (!zero_close) {
      double gx[2] = {cx, sx}, gy[2] = {cy, sy};
      seg(&segs, 2, gx, gy);
    }
    static int segoff = -1;
    if (segoff < 0) segoff = (int)knob("MR_SEGOFF", 0);
    const Poly* pl = &poly;
    if (d > 0 && segoff) {
      for (int k = 0; k < segs.n; k++) {
        Seg g = segs.s[k];
        offset_seg(&segs.s[k], &g, outer_cw, d);
        for (int j = 0; j < g.n; j++) g.y[j] += d;  // and up by d
        flatten(&g, &poly);
      }
    } else {
      for (int k = 0; k < segs.n; k++) flatten(&segs.s[k], &poly);
      if (d > 0) {
        offset_poly(&poly, &moved, outer_cw, d, zero_close);
        pl = &moved;
      }
    }
    if (getenv("MR_DUMP"))
      for (int j = 0; j < pl->n; j++) fprintf(stderr, "c%d %.4f %.4f\n", c, pl->x[j], pl->y[j]);
    for (int j = 0; j < pl->n; j++) {
      int k2 = (j + 1) % pl->n;
      // Rule 1b: CG's device coordinates (y up from the bitmap's bottom)
      // are rounded to 1/4096 px, halves up.
      double ax = pl->x[j] + bx, ay = -pl->y[j] + by, cx2 = pl->x[k2] + bx, cy2 = -pl->y[k2] + by;
      if (grid) {
        ax = floor(ax * grid + 0.5) / grid, cx2 = floor(cx2 * grid + 0.5) / grid;
        ay = r.h - floor((r.h - ay) * grid + 0.5) / grid;
        cy2 = r.h - floor((r.h - cy2) * grid + 0.5) / grid;
      }
      edge(&edges, ax, ay, cx2, cy2);
    }
    start = end + 1;
  }
  free(x);
  free(poly.x), free(poly.y), free(moved.x), free(moved.y), free(segs.s);
  static int exact = -1;
  if (exact < 0) exact = (int)knob("MR_EXACT", 1);
  static int sub = -1;
  if (sub < 0) sub = (int)knob("MR_SUB", 0);
  double* subcov = NULL;
  if (sub) {
    subcov = calloc((size_t)r.w * r.h, sizeof(double));
    fill_subrows(&r, &edges, sub, subcov);
  } else if (exact) {
    fill_nonzero(&r, &edges);
  } else {
    for (int j = 0; j < edges.n; j++) {
      const Edge* e = &edges.e[j];
      if (e->dir > 0) line(&r, e->x0, e->y0, e->x1, e->y1);
      else line(&r, e->x1, e->y1, e->x0, e->y0);
    }
  }
  free(edges.e);

  for (int yy = 0; yy < r.h; yy++) {
    double acc = 0;
    const double* row = r.acc + (size_t)yy * (r.w + 1);
    for (int xx = 0; xx < r.w; xx++) {
      acc += row[xx];
      if (subcov) acc = subcov[yy * r.w + xx];
      static int fill = -1;
      if (fill < 0) fill = (int)knob("MR_FILL", 0);
      double c = fabs(acc);  // nonzero winding
      if (fill == 1) {  // even-odd
        c = fmod(c, 2);
        if (c > 1) c = 2 - c;
      } else if (fill == 2) {  // signed, no abs
        c = acc < 0 ? 0 : acc;
      } else if (fill == 3) {
        c = acc > 0 ? 0 : -acc;
      }
      if (c > 1) c = 1;
      // Rule 1: area in 1/4096 px, rounded up, then the top 8 bits.
      static int cov_mode = -1;
      if (cov_mode < 0) cov_mode = (int)knob("MR_COVMODE", 0);
      double v;
      if (cov_mode == 0) v = floor(ceil(c * 4096 - 1e-7) / 16);
      else if (cov_mode == 1) v = floor(c * 256 + 1.0 / 32);
      else v = floor(round(c * 4096) / 16);
      out[yy * r.w + xx] = (uint8_t)(v > 255 ? 255 : v);
      if (mac_raster_debug_coverage) mac_raster_debug_coverage[yy * r.w + xx] = c;
    }
  }
  free(r.acc);
  free(subcov);
  return 0;
}
