// airside_win_text (Linux, private experiment): gpu_path_blend.h.
//
// What Chrome on Windows' GPU canvas does with an anti-aliased path fill that
// isn't convex (task 71, worked out from Windows' own pixels: Mille's
// edges.win.png, two stars, 0-1 px left per star): Ganesh's atlas path
// renderer (AtlasPathRenderer) stencils the path into an A8 atlas with 8x
// MSAA, then draws the path's bounds sampling that atlas as coverage.
//
// * The atlas: Direct3D 11's standard 8-sample pattern, vertices snapped to
//   1/256 px, a sample on an edge in the triangle the edge is a left edge
//   of. A path is stored transposed when AtlasPathRenderer::addPathToAtlas
//   says so (both sides in one power-of-two band: wider than tall;
//   otherwise taller than wide), so its samples are at the pattern's (y, x).
//   Curves are what the tessellation shader draws: Wang's formula picks
//   2^n segments (at most 32, else the curve is chopped), the points
//   evaluated at T = i/32 by De Casteljau's.
// * The resolve: k of 8 samples is coverage k/8, stored with NVIDIA's
//   float-to-8-bit rule (4 of 8 is 127).
// * The draw: the paint's colour is a float uniform (not 8-bit, unlike
//   text's vertex colour), times the coverage, stored with the same rule,
//   then blended src-over in whole numbers as text is (gpu_text_blend.cc);
//   multiply in the shader, as circles are.
//
// Task 73: Chrome 158 and later draw with Graphite (gpu_text_blend.cc), the
// default here now (AIRSIDE_PERSONA_OFF=graphite: Ganesh's model above).
// Graphite has no atlas for these: it fills every anti-aliased path, convex
// or not, with tessellated wedges into a 4x MSAA target (Device::
// chooseMSAARenderer; Direct3D's standard 4-sample pattern, not
// transposed). Each covered sample gets the pixel's blended colour (one
// shader run per pixel, coverage 1), the others keep the destination, and
// the resolve averages the four bytes, stored with NVIDIA's rule. Fitted to
// a Chrome 155 + RTX 5060 Ti render of FingerprintJS' geometry canvas: its
// even-odd ring is exact.

#include "airside/text/gpu_path_blend.h"

#include "airside/text/buildflags.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <vector>

#include "airside/persona/ablate.h"
#include "airside/text/gpu_text_blend.h"
#include "airside/text/gpu_text_flag.h"
#include "include/core/SkBlendMode.h"
#include "include/core/SkColor.h"
#include "include/core/SkColorSpace.h"
#include "include/core/SkMatrix.h"
#include "include/core/SkPaint.h"
#include "include/core/SkPath.h"
#include "include/core/SkPathUtils.h"
#include "include/core/SkPixmap.h"
#include "include/core/SkRect.h"
#include "include/core/SkSurfaceProps.h"
#include "src/core/SkColorPriv.h"
#include "src/core/SkGeometry.h"
#include "src/core/SkPathPriv.h"
#include "src/core/SkRasterClip.h"
#include "src/gpu/tessellate/Tessellation.h"
#include "src/shaders/SkLocalMatrixShader.h"
#include "src/shaders/SkShaderBase.h"
#include "src/shaders/gradients/SkConicalGradient.h"
#include "src/shaders/gradients/SkGradientBaseShader.h"
#include "src/shaders/gradients/SkLinearGradient.h"
#include "src/shaders/gradients/SkRadialGradient.h"

namespace airside::text {

namespace {

// NVIDIA's float-to-unorm8 (Mille), as gpu_text_blend.cc.
uint8_t GpuByte(float v) {
  if (!(v > 0)) {
    return 0;
  }
  if (v >= 1) {
    return 255;
  }
#if BUILDFLAG(AIRSIDE_PERSONA_MAC)
  // The Mac persona's Apple GPU: Metal's float-to-unorm8, round to nearest
  // (task 75).
  return static_cast<uint8_t>(std::lrint(v * 255.0f));
#endif
  const int q = static_cast<int>(std::floor(4096.0f * v));
  return static_cast<uint8_t>((255 * q + 2047) >> 12);
}

// Direct3D 11's standard 8x pattern, in 1/16 px from the pixel's centre.
constexpr std::array<std::array<int, 2>, 8> kSamples = {{
    {1, -3}, {-1, 3}, {5, 1}, {-3, -5}, {-5, 5}, {-7, -1}, {3, 7}, {7, -7}}};
// And its 4x pattern (Graphite's MSAA target).
constexpr std::array<std::array<int, 2>, 4> kSamples4 = {{
    {-2, -6}, {6, -2}, {-6, 2}, {2, 6}}};

// Graphite's maths (Chrome 158 and later on Windows), unless
// AIRSIDE_PERSONA_OFF=graphite asks for Ganesh's (task 73).
bool Graphite() {
  return !airside::persona::Off("graphite");
}

// Graphite's own bound on what it tessellates here, a sanity cap.
constexpr int kGraphiteMaxPathSide = 16384;

// The atlas' sizes (AtlasPathRenderer.cpp).
constexpr int kAtlasMaxPathHeight = 256;
constexpr int kAtlasMaxPathWidth = 1024;
// The tessellation shader's (Tessellation.h).
constexpr float kPrecision = 4;
constexpr int kMaxResolveLevel = 5;
constexpr int kMaxSegments = 1 << kMaxResolveLevel;

struct Point {
  float x;
  float y;
};

float Mix(float a, float b, float t) {
  return a + (b - a) * t;
}

int NextPow2(int v) {
  int p = 1;
  while (p < v) {
    p <<= 1;
  }
  return p;
}

// GrTessellationShader's wangs_formula_cubic_log2 and _conic_log2.
float CubicLog2(const std::array<Point, 4>& p) {
  const float d0x = -2 * p[1].x + p[2].x + p[0].x;
  const float d0y = -2 * p[1].y + p[2].y + p[0].y;
  const float d1x = -2 * p[2].x + p[3].x + p[1].x;
  const float d1y = -2 * p[2].y + p[3].y + p[1].y;
  const float m = std::max(d0x * d0x + d0y * d0y, d1x * d1x + d1y * d1y);
  return std::ceil(
      std::log2(std::max(0.5625f * kPrecision * kPrecision * m, 1.0f)) * .25f);
}

float ConicLog2(Point p0, Point p1, Point p2, float w) {
  const float cx = (std::min({p0.x, p1.x, p2.x}) + std::max({p0.x, p1.x, p2.x})) * .5f;
  const float cy = (std::min({p0.y, p1.y, p2.y}) + std::max({p0.y, p1.y, p2.y})) * .5f;
  p0 = {p0.x - cx, p0.y - cy};
  p1 = {p1.x - cx, p1.y - cy};
  p2 = {p2.x - cx, p2.y - cy};
  const float m = std::sqrt(std::max({p0.x * p0.x + p0.y * p0.y,
                                      p1.x * p1.x + p1.y * p1.y,
                                      p2.x * p2.x + p2.y * p2.y}));
  const float dpx = -2.0f * w * p1.x + p0.x + p2.x;
  const float dpy = -2.0f * w * p1.y + p0.y + p2.y;
  const float dw = std::abs(-2.0f * w + 2.0f);
  const float rp_minus_1 = std::max(0.0f, m * kPrecision - 1.0f);
  const float numer = std::sqrt(dpx * dpx + dpy * dpy) * kPrecision + rp_minus_1 * dw;
  const float denom = 4 * std::min(w, 1.0f);
  const float n2 = numer / denom;
  return std::ceil(std::log2(std::max(n2, 1.0f)) * .5f);
}

// The tessellation shader's points of a cubic (w < 0) or conic patch, after
// p0, at its resolve level.
void AppendPatch(std::array<Point, 4> p, float w, std::vector<Point>* out) {
  float level;
  if (w >= 0) {
    level = ConicLog2(p[0], p[1], p[2], w);
    p[1] = {p[1].x * w, p[1].y * w};
    p[3] = p[2];
  } else {
    level = CubicLog2(p);
  }
  level = std::clamp(level, 0.0f, static_cast<float>(kMaxResolveLevel));
  const int segments = 1 << static_cast<int>(level);
  const int step = kMaxSegments / segments;
  for (int id = step; id < kMaxSegments; id += step) {
    const float t = static_cast<float>(id) * (1.0f / kMaxSegments);
    const Point ab{Mix(p[0].x, p[1].x, t), Mix(p[0].y, p[1].y, t)};
    const Point bc{Mix(p[1].x, p[2].x, t), Mix(p[1].y, p[2].y, t)};
    const Point cd{Mix(p[2].x, p[3].x, t), Mix(p[2].y, p[3].y, t)};
    const Point abc{Mix(ab.x, bc.x, t), Mix(ab.y, bc.y, t)};
    if (w >= 0) {
      const float u = Mix(1.0f, w, t);
      const float v = w + 1 - u;
      const float uv = Mix(u, v, t);
      out->push_back({abc.x / uv, abc.y / uv});
    } else {
      const Point bcd{Mix(bc.x, cd.x, t), Mix(bc.y, cd.y, t)};
      out->push_back({Mix(abc.x, bcd.x, t), Mix(abc.y, bcd.y, t)});
    }
  }
  out->push_back(p[3]);
}

// Splits a cubic or conic whose Wang's formula asks for more than the
// shader's 32 segments into equal parametric parts (PatchWriter's chopping),
// then appends each.
void AppendCurve(const std::array<Point, 4>& p, float w, std::vector<Point>* out) {
  float level = w >= 0 ? ConicLog2(p[0], p[1], p[2], w) : CubicLog2(p);
  if (level <= kMaxResolveLevel) {
    AppendPatch(p, w, out);
    return;
  }
  // Rare at canvas sizes: halve until each part fits.
  if (w >= 0) {
    // Chop the conic at T = 0.5 in homogeneous space.
    const float x0 = p[0].x, y0 = p[0].y;
    const float x1 = p[1].x * w, y1 = p[1].y * w;
    const float x2 = p[2].x, y2 = p[2].y;
    const float mx = (x0 + 2 * x1 + x2) * .25f, my = (y0 + 2 * y1 + y2) * .25f;
    const float mw = (1 + 2 * w + 1) * .25f;
    const float ax = (x0 + x1) * .5f, ay = (y0 + y1) * .5f, aw = (1 + w) * .5f;
    const float bx = (x1 + x2) * .5f, by = (y1 + y2) * .5f;
    const Point mid{mx / mw, my / mw};
    const float nw = aw / std::sqrt(mw);
    AppendCurve({p[0], Point{ax / aw, ay / aw}, mid, mid}, nw, out);
    AppendCurve({mid, Point{bx / aw, by / aw}, p[2], p[2]}, nw, out);
    return;
  }
  const Point ab{(p[0].x + p[1].x) * .5f, (p[0].y + p[1].y) * .5f};
  const Point bc{(p[1].x + p[2].x) * .5f, (p[1].y + p[2].y) * .5f};
  const Point cd{(p[2].x + p[3].x) * .5f, (p[2].y + p[3].y) * .5f};
  const Point abc{(ab.x + bc.x) * .5f, (ab.y + bc.y) * .5f};
  const Point bcd{(bc.x + cd.x) * .5f, (bc.y + cd.y) * .5f};
  const Point m{(abc.x + bcd.x) * .5f, (abc.y + bcd.y) * .5f};
  AppendCurve({p[0], ab, abc, m}, -1, out);
  AppendCurve({m, bcd, cd, p[3]}, -1, out);
}

// The path in device space as closed polygons, as the atlas' stencil draws
// them (a wedge per segment and curve; the winding of a sample is the
// polygon's).
std::vector<std::vector<Point>> Flatten(const SkPath& path, const SkMatrix& ctm) {
  std::vector<std::vector<Point>> contours;
  SkPath::Iter iter(path, /*forceClose=*/true);
  SkPoint pts[4];
  auto map = [&ctm](SkPoint p) {
    const SkPoint d = ctm.mapPoint(p);
    return Point{d.fX, d.fY};
  };
  for (SkPath::Verb verb = iter.next(pts); verb != SkPath::kDone_Verb;
       verb = iter.next(pts)) {
    switch (verb) {
      case SkPath::kMove_Verb:
        contours.emplace_back();
        contours.back().push_back(map(pts[0]));
        break;
      case SkPath::kLine_Verb:
        contours.back().push_back(map(pts[1]));
        break;
      case SkPath::kQuad_Verb: {
        // PatchWriter's quad as a cubic.
        const Point p0 = map(pts[0]), p1 = map(pts[1]), p2 = map(pts[2]);
        const Point c1{p0.x + (p1.x - p0.x) * (2 / 3.f), p0.y + (p1.y - p0.y) * (2 / 3.f)};
        const Point c2{p2.x + (p1.x - p2.x) * (2 / 3.f), p2.y + (p1.y - p2.y) * (2 / 3.f)};
        AppendCurve({p0, c1, c2, p2}, -1, &contours.back());
        break;
      }
      case SkPath::kConic_Verb:
        AppendCurve({map(pts[0]), map(pts[1]), map(pts[2]), map(pts[2])},
                    iter.conicWeight(), &contours.back());
        break;
      case SkPath::kCubic_Verb:
        AppendCurve({map(pts[0]), map(pts[1]), map(pts[2]), map(pts[3])}, -1,
                    &contours.back());
        break;
      case SkPath::kClose_Verb:
      case SkPath::kDone_Verb:
        break;
    }
  }
  return contours;
}

// An edge in 1/256 px (the rasterizer's snapped vertices).
struct Edge {
  int64_t x0, y0, x1, y1;
};

int64_t Snap(float v) {
  return static_cast<int64_t>(std::nearbyint(static_cast<double>(v) * 256.0));
}

bool Supported(const SkPixmap& dst,
               const SkRasterClip& clip,
               const SkSurfaceProps* props,
               const SkMatrix& ctm,
               const SkPath& path,
               const SkPaint& paint) {
  if (!props || !(props->flags() & kGpuTextSurfaceFlag)) {
    return false;
  }
  if (dst.colorType() != kN32_SkColorType ||
      dst.alphaType() != kPremul_SkAlphaType ||
      (dst.colorSpace() && !dst.colorSpace()->isSRGB())) {
    return false;
  }
  if (!clip.isBW() || !clip.isRect() || clip.clipShader()) {
    return false;
  }
  const SkBlendMode mode = paint.asBlendMode().value_or(SkBlendMode::kClear);
  if (paint.getShader() || paint.getColorFilter() || paint.getMaskFilter() ||
      paint.getImageFilter() || paint.getPathEffect() || !paint.isAntiAlias() ||
      (mode != SkBlendMode::kSrcOver && mode != SkBlendMode::kMultiply)) {
    return false;
  }
  // Strokes (task 79): Graphite tessellates a stroked path and draws it with
  // the same 4x MSAA as fills (a Tesla T4's bezier strokes: 4x levels only),
  // but strokes rects and round rects analytically, and arcs too (conics).
  if (paint.getStyle() != SkPaint::kFill_Style) {
    if (!Graphite() || paint.getStyle() != SkPaint::kStroke_Style ||
        paint.getStrokeWidth() <= 0 ||
        (path.getSegmentMasks() & SkPath::kConic_SegmentMask) ||
        airside::persona::Off("strokes")) {
      return false;
    }
  }
  if (ctm.hasPerspective() || path.isInverseFillType() || path.isEmpty()) {
    return false;
  }
  // What Ganesh gives other ops or renderers: rects, ovals, round rects
  // (GrStyledShape), convex paths (AAConvexPathRenderer). Graphite draws
  // the first three analytically too, but convex paths with the MSAA
  // wedges as the rest.
  if (path.isRect(nullptr) || path.isOval(nullptr) || path.isRRect(nullptr) ||
      (path.isConvex() && !Graphite())) {
    return false;
  }
  return true;
}

// Graphite's tessellated strokes (task 79): TessellateStrokesRenderStep's
// patches (PatchWriter with TrackJoinControlPoints) and its vertex shader,
// tessellate_stroked_curve (sksl_graphite_vert.sksl), each instance a
// triangle strip drawn into the 4x MSAA target with a depth test that lets
// each sample be shaded once. persona/tools/diag/stroke.py is the same in
// Python, exact against a Tesla T4's bezier stroke.
namespace graphite_stroke {

constexpr float kPi = 3.141592653589793238f;
constexpr float kMaxEdges = 16383;  // the shader's (FixedCountStrokes)

struct V2 {
  float x = 0;
  float y = 0;
};

bool operator==(V2 a, V2 b) {
  return a.x == b.x && a.y == b.y;
}
V2 operator+(V2 a, V2 b) {
  return {a.x + b.x, a.y + b.y};
}
V2 operator-(V2 a, V2 b) {
  return {a.x - b.x, a.y - b.y};
}
V2 operator*(V2 a, float k) {
  return {a.x * k, a.y * k};
}
float Dot(V2 a, V2 b) {
  return a.x * b.x + a.y * b.y;
}
float Cross(V2 a, V2 b) {
  return a.x * b.y - a.y * b.x;
}
V2 Normalize(V2 a) {
  const float l = std::sqrt(Dot(a, a));
  return {a.x / l, a.y / l};
}
V2 RobustNormalizeDiff(V2 a, V2 b) {
  const V2 d = a - b;
  if (d == V2{}) {
    return {};
  }
  const float inv = 1.0f / std::max(std::abs(d.x), std::abs(d.y));
  return Normalize(d * inv);
}
V2 UncheckedMix(V2 a, V2 b, float t) {
  return {std::fma(b.x - a.x, t, a.x), std::fma(b.y - a.y, t, a.y)};
}
float Sign(float v) {
  return v > 0 ? 1.0f : (v < 0 ? -1.0f : 0.0f);
}

struct Patch {
  V2 p[4];
  V2 join;  // the join control point (prevPoint)
  float curve_type = 0;  // 0 cubic, 1 conic (p[3].x the weight)
};

struct Params {
  float half_width = 0;
  float join = -1;  // < 0 round, 0 bevel, > 0 the miter limit
  // The 2x2 part of the transform (column-major: a, b, c, d maps
  // (x, y) to (a x + c y, b x + d y)) and its translate.
  float a = 1, b = 0, c = 0, d = 1, tx = 0, ty = 0;
  float max_scale = 1;
};

V2 Xform(const Params& m, V2 v) {
  return {m.a * v.x + m.c * v.y, m.b * v.x + m.d * v.y};
}

float WangsCubic(const Params& m, V2 p0, V2 p1, V2 p2, V2 p3) {
  const V2 d0 = Xform(m, V2{std::fma(-2.0f, p1.x, p2.x), std::fma(-2.0f, p1.y, p2.y)} + p0);
  const V2 d1 = Xform(m, V2{std::fma(-2.0f, p2.x, p3.x), std::fma(-2.0f, p2.y, p3.y)} + p1);
  const float mm = std::max(Dot(d0, d0), Dot(d1, d1));
  constexpr float kLengthTerm = (3 * 2 / 8.0f) * 4;  // degree 3, precision 4
  return std::max(std::ceil(std::sqrt(kLengthTerm * std::sqrt(mm))), 1.0f);
}

float NumRadialSegmentsPerRadian(float radius) {
  return .5f / std::acos(std::max(1.0f - (1.0f / 4) / radius, -1.0f));
}

float MiterExtent(float cos_theta, float limit) {
  const float x = std::fma(cos_theta, .5f, .5f);
  return (x * limit * limit >= 1.0f) ? 1.0f / std::sqrt(x) : std::sqrt(x);
}

// tessellate_stroked_curve for a cubic patch (Graphite gives conics, the
// square caps, as conics with equal points; those are handled as the
// shader does). Returns the device position; `dropped` says the edge is
// past the stroke's last.
V2 Vertex(float edge_id, const Patch& patch, const Params& m, bool* dropped) {
  V2 p0 = patch.p[0], p1 = patch.p[1], p2 = patch.p[2], p3 = patch.p[3];
  V2 last = patch.join;
  float w = -1;
  if (patch.curve_type != 0) {
    w = p3.x;
    p3 = p2;
  }
  float nps;
  if (w < 0) {
    nps = (p0 == p1 && p2 == p3) ? 1.0f : WangsCubic(m, p0, p1, p2, p3);
  } else {
    // Only the square caps' conics (equal points) reach here.
    nps = 1;
  }
  const float radius = m.half_width;
  float join_type = m.join;
  const float nrspr = NumRadialSegmentsPerRadian(m.max_scale * radius);
  V2 tan0 = RobustNormalizeDiff((p0 == p1) ? ((p1 == p2) ? p3 : p2) : p1, p0);
  V2 tan1 = RobustNormalizeDiff(p3, (p3 == p2) ? ((p2 == p1) ? p0 : p1) : p2);
  V2 prev_tan = RobustNormalizeDiff(p0, last);
  if (tan0 == V2{}) {
    join_type = 0;
    if (w < 0) {
      tan0 = {1, 0};
      tan1 = {-1, 0};
    } else {
      w = -1;
      tan0 = prev_tan;
      tan1 = prev_tan;
      if (prev_tan == V2{}) {
        p2 = p3 = p0 + V2{1, 0} * radius;
        p0 = p1 = p0 - V2{1, 0} * radius;
        prev_tan = tan0 = tan1 = {1, 0};
      } else {
        p2 = p3 = p0 + prev_tan * radius;
      }
    }
  }
  float edges_in_join;
  if (join_type >= 0) {
    edges_in_join = Sign(join_type) + (1 + 2);
  } else {
    const float join_rads = std::acos(std::clamp(Dot(prev_tan, tan0), -1.0f, 1.0f));
    const float radial_in_join = std::max(std::ceil(join_rads * nrspr), 1.0f);
    edges_in_join = std::min(radial_in_join + 2, kMaxEdges - 2);
  }
  float turn = Cross(p2 - p0, p3 - p1);
  float combined = std::abs(edge_id) - edges_in_join;
  if (combined < 0) {
    tan1 = tan0;
    if (!(last == p0)) {
      tan0 = prev_tan;
    }
    turn = Cross(tan0, tan1);
  }
  const float cos_theta = std::clamp(Dot(tan0, tan1), -1.0f, 1.0f);
  float rotation = std::acos(cos_theta);
  if (turn < 0) {
    rotation = -rotation;
  }
  float nrs;
  float outset = Sign(edge_id);
  bool in_join = combined < 0;
  if (in_join) {
    nrs = edges_in_join - 2;
    nps = 1;
    p3 = p2 = p1 = p0;
    combined += nrs + 1;
    if (combined < 0) {
      combined = 0;
    } else {
      constexpr float kSinEpsilon = 1e-2f;
      const bool parallel =
          (std::abs(turn) * (1.0f / std::sqrt(Dot(tan0, tan0) * Dot(tan1, tan1)))) <
          kSinEpsilon;
      if (!parallel || Dot(tan0, tan1) < 0) {
        outset = (turn < 0) ? std::min(outset, 0.0f) : std::max(outset, 0.0f);
      }
    }
  } else {
    const float max_combined = kMaxEdges - edges_in_join - 1;
    nrs = std::max(std::ceil(std::abs(rotation) * nrspr), 1.0f);
    nrs = std::min(nrs, max_combined);
    nps = std::min(nps, max_combined - nrs + 1);
  }
  const float rads_per_segment = rotation / nrs;
  const float ncs = nps + nrs - 1;
  const bool final_edge = combined >= ncs;
  *dropped = !in_join && combined > ncs;
  if (combined > ncs) {
    outset = 0;
  }
  if (std::abs(edge_id) == 2 && join_type > 0) {
    outset *= MiterExtent(cos_theta, join_type);
  }
  V2 tangent, coord;
  if (combined != 0 && !final_edge) {
    V2 A, B, C = p1 - p0;
    const V2 D = p3 - p0;
    if (w >= 0) {
      C = C * w;
      B = D * .5f - C;
      A = D * (w - 1.0f);
      p1 = p1 * w;
    } else {
      const V2 E = p2 - p1;
      B = E - C;
      A = V2{std::fma(-3.0f, E.x, D.x), std::fma(-3.0f, E.y, D.y)};
    }
    const V2 B_ = B * (nps * 2.0f);
    const V2 C_ = C * (nps * nps);
    float last_parametric = 0;
    const float max_parametric = std::min(nps - 1.0f, combined);
    const float neg_abs_rads = -std::abs(rads_per_segment);
    const float max_rotation0 = (1.0f + combined) * std::abs(rads_per_segment);
    for (float e = 32.0f; e >= 1.0f; e *= 0.5f) {
      const float test = last_parametric + e;
      if (test <= max_parametric) {
        V2 tt{std::fma(test, A.x, B_.x), std::fma(test, A.y, B_.y)};
        tt = V2{std::fma(test, tt.x, C_.x), std::fma(test, tt.y, C_.y)};
        const float cos_rotation = Dot(Normalize(tt), tan0);
        float max_rotation = std::fma(test, neg_abs_rads, max_rotation0);
        max_rotation = std::min(max_rotation, kPi);
        if (cos_rotation >= std::cos(max_rotation)) {
          last_parametric = test;
        }
      }
    }
    const float parametric_t = last_parametric / nps;
    const float last_radial = combined - last_parametric;
    float angle0 = std::acos(std::clamp(tan0.x, -1.0f, 1.0f));
    angle0 = tan0.y >= 0.0f ? angle0 : -angle0;
    const float radial_angle = std::fma(last_radial, rads_per_segment, angle0);
    tangent = {std::cos(radial_angle), std::sin(radial_angle)};
    const V2 norm{-tangent.y, tangent.x};
    const float qa = Dot(norm, A), b_over_2 = Dot(norm, B), qc = Dot(norm, C);
    const float discr_over_4 = std::max(b_over_2 * b_over_2 - qa * qc, 0.0f);
    float q = std::sqrt(discr_over_4);
    if (b_over_2 > 0.0f) {
      q = -q;
    }
    q -= b_over_2;
    const float _5qa = -.5f * q * qa;
    const bool first = std::abs(std::fma(q, q, _5qa)) < std::abs(std::fma(qa, qc, _5qa));
    const float rs = first ? q : qc;
    const float rt = first ? qa : q;
    const float radial_t =
        (last_radial != 0.0f && rt != 0.0f) ? std::clamp(rs / rt, 0.0f, 1.0f) : 0.0f;
    const float t = std::max(parametric_t, radial_t);
    const V2 ab = UncheckedMix(p0, p1, t);
    const V2 bc = UncheckedMix(p1, p2, t);
    const V2 cd = UncheckedMix(p2, p3, t);
    const V2 abc = UncheckedMix(ab, bc, t);
    const V2 bcd = UncheckedMix(bc, cd, t);
    const V2 abcd = UncheckedMix(abc, bcd, t);
    const float u = std::fma(w - 1.0f, t, 1.0f);
    const float v = w + 1 - u;
    const float uv = std::fma(v - u, t, u);
    if (t != radial_t) {
      tangent = w >= 0.0f ? RobustNormalizeDiff(bc * u, ab * v)
                          : RobustNormalizeDiff(bcd, abc);
    }
    coord = (w >= 0.0f) ? V2{abc.x / uv, abc.y / uv} : abcd;
  } else {
    tangent = (combined == 0) ? tan0 : tan1;
    coord = (combined == 0) ? p0 : p3;
  }
  const V2 ortho{tangent.y, -tangent.x};
  coord = coord + ortho * (radius * outset);
  const V2 dev = Xform(m, coord);
  return {dev.x + m.tx, dev.y + m.ty};
}

// PatchWriter's stroke patches for `path` (lines, quads and cubics; caps
// and joins as Graphite writes them). False if it would chop a curve for
// length (more than 32 parametric segments), which these don't model.
bool Patches(const SkPath& path, const Params& m, SkPaint::Cap cap,
             std::vector<Patch>* out) {
  bool has_join = false;
  V2 join;
  struct Deferred {
    V2 first, last;
    float curve_type = -1;
    bool pending = false;
    bool must_defer = true;
    Patch patch;
  } deferred;
  bool ok = true;
  auto write_patch = [&](V2 p0, V2 p1, V2 p2, V2 p3, float curve_type) {
    deferred.curve_type = curve_type;
    const V2 last = curve_type == 0 ? p3 : p2;
    if (p0 == p1 && p1 == p2 && p2 == last) {
      return;
    }
    Patch patch{{p0, p1, p2, p3}, join, curve_type};
    if (deferred.must_defer) {
      deferred.patch = patch;
      deferred.pending = true;
      deferred.must_defer = false;
    } else {
      out->push_back(patch);
    }
    deferred.last = last;
    // TangentPoint(last, p2, p1, p0).
    join = !(last == p2) ? p2 : (!(p2 == p1) ? p1 : p0);
    has_join = true;
  };
  auto n4_ok = [&](V2 p0, V2 p1, V2 p2, V2 p3) {
    // wangs_formula::cubic_p4 against kMaxParametricSegments^4.
    const V2 d0 = Xform(m, p0 - p1 * 2 + p2);
    const V2 d1 = Xform(m, p1 - p2 * 2 + p3);
    const float n4 = 9.0f * std::max(Dot(d0, d0), Dot(d1, d1));
    return n4 <= 32.0f * 32 * 32 * 32;
  };
  auto write_cubic = [&](V2 p0, V2 p1, V2 p2, V2 p3) {
    if (!n4_ok(p0, p1, p2, p3)) {
      ok = false;
      return;
    }
    write_patch(p0, p1, p2, p3, 0);
  };
  auto write_line = [&](V2 p0, V2 p1) { write_patch(p0, p0, p1, p1, 0); };
  auto write_circle = [&](V2 p) { out->push_back(Patch{{p, p, p, p}, p, 0}); };
  auto write_square = [&](V2 p, std::optional<V2> join_to) {
    out->push_back(Patch{{p, p, p, V2{1, std::numeric_limits<float>::infinity()}},
                         join_to.value_or(p), 1});
  };
  auto end_contour = [&](V2 move_to, std::optional<SkPaint::Cap> c) {
    if (deferred.pending) {
      V2 j;
      if (!c.has_value()) {
        j = join;
      } else {
        j = deferred.first;
        if (*c == SkPaint::kRound_Cap) {
          write_circle(deferred.last);
          write_circle(deferred.first);
        } else if (*c == SkPaint::kSquare_Cap) {
          write_square(deferred.last, join);
          const Patch& d = deferred.patch;
          const V2 lastp = d.curve_type == 0 ? d.p[3] : d.p[2];
          // TangentPoint(p0, p1, p2, last).
          const V2 cap_pt = !(d.p[0] == d.p[1]) ? d.p[1]
                                                 : (!(d.p[2] == d.p[1]) ? d.p[2] : lastp);
          write_square(d.p[0], cap_pt);
        }
      }
      deferred.patch.join = j;
      out->push_back(deferred.patch);
    } else if (c.has_value() && deferred.curve_type >= 0) {
      if (*c == SkPaint::kRound_Cap) {
        write_circle(deferred.first);
      } else if (*c == SkPaint::kSquare_Cap) {
        write_square(deferred.first, std::nullopt);
      }
    }
    deferred = Deferred{};
    deferred.first = deferred.last = move_to;
    has_join = false;
  };
  for (auto [verb, pts, wt] : SkPathPriv::Iterate(path)) {
    auto at = [&](int i) { return V2{pts[i].fX, pts[i].fY}; };
    switch (verb) {
      case SkPathVerb::kMove:
        end_contour(at(0), cap);
        break;
      case SkPathVerb::kClose:
        write_line(deferred.last, deferred.first);
        if (deferred.pending) {
          end_contour(deferred.first, std::nullopt);
        } else {
          end_contour(deferred.first, cap);
        }
        break;
      case SkPathVerb::kLine:
        write_line(at(0), at(1));
        break;
      case SkPathVerb::kQuad: {
        if (skgpu::tess::ConicHasCusp(pts)) {
          return false;
        }
        const V2 p0 = at(0), p1 = at(1), p2 = at(2);
        // mix(float4(p0, p2), p1.xyxy, 2/3): (b - a) * t + a.
        const V2 c1{(p1.x - p0.x) * (2 / 3.f) + p0.x, (p1.y - p0.y) * (2 / 3.f) + p0.y};
        const V2 c2{(p1.x - p2.x) * (2 / 3.f) + p2.x, (p1.y - p2.y) * (2 / 3.f) + p2.y};
        write_cubic(p0, c1, c2, p2);
        break;
      }
      case SkPathVerb::kConic:
        return false;
      case SkPathVerb::kCubic: {
        SkPoint chops[10];
        float t[2];
        bool cusps;
        const int n = skgpu::tess::FindCubicConvex180Chops(pts, t, &cusps);
        if (cusps) {
          return false;
        }
        auto cubic = [&](const SkPoint* c) {
          write_cubic({c[0].fX, c[0].fY}, {c[1].fX, c[1].fY}, {c[2].fX, c[2].fY},
                      {c[3].fX, c[3].fY});
        };
        if (n == 0) {
          cubic(pts);
        } else if (n == 1) {
          SkChopCubicAt(pts, chops, t[0]);
          cubic(chops);
          cubic(chops + 3);
        } else {
          SkChopCubicAt(pts, chops, t[0], t[1]);
          cubic(chops);
          cubic(chops + 3);
          cubic(chops + 6);
        }
        break;
      }
    }
    if (!ok) {
      return false;
    }
  }
  end_contour({0, 0}, cap);
  (void)has_join;
  return ok;
}

// Each covered pixel's 4x sample mask (bit i: kSamples4[i]) over the
// device-space triangle strips of `path` stroked, in `bounds`.
bool Coverage(const SkPath& path, const SkMatrix& ctm, const SkPaint& paint,
              const SkIRect& bounds, std::vector<uint8_t>* masks) {
  Params m;
  m.half_width = paint.getStrokeWidth() / 2;
  switch (paint.getStrokeJoin()) {
    case SkPaint::kRound_Join:
      m.join = -1;
      break;
    case SkPaint::kBevel_Join:
      m.join = 0;
      break;
    default:
      m.join = paint.getStrokeMiter() <= 1 ? 0 : paint.getStrokeMiter();
      break;
  }
  m.a = ctm.getScaleX();
  m.b = ctm.getSkewY();
  m.c = ctm.getSkewX();
  m.d = ctm.getScaleY();
  m.tx = ctm.getTranslateX();
  m.ty = ctm.getTranslateY();
  m.max_scale = std::abs(ctm.getMaxScale());
  std::vector<Patch> patches;
  if (!Patches(path, m, paint.getStrokeCap(), &patches)) {
    return false;
  }
  masks->assign(static_cast<size_t>(bounds.width()) * bounds.height(), 0);
  std::vector<std::array<int64_t, 2>> strip;
  for (const Patch& patch : patches) {
    strip.clear();
    for (int vid = 0;; vid++) {
      float e = static_cast<float>(vid >> 1);
      if (vid & 1) {
        e = -e;
      }
      bool dropped = false;
      const V2 v = Vertex(e, patch, m, &dropped);
      if (dropped || vid > 2 * 4096) {
        break;
      }
      if (!std::isfinite(v.x) || !std::isfinite(v.y)) {
        return false;
      }
      strip.push_back({Snap(v.x), Snap(v.y)});
    }
    for (size_t i = 0; i + 2 < strip.size(); i++) {
      const std::array<int64_t, 3> sx = {strip[i][0], strip[i + 1][0], strip[i + 2][0]};
      const std::array<int64_t, 3> sy = {strip[i][1], strip[i + 1][1], strip[i + 2][1]};
      const int64_t area = (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sx[2] - sx[0]) * (sy[1] - sy[0]);
      if (area == 0) {
        continue;
      }
      const int64_t sign = area > 0 ? 1 : -1;
      const int x0 = std::max(static_cast<int>(*std::min_element(sx.begin(), sx.end()) >> 8),
                              bounds.fLeft);
      const int x1 = std::min(static_cast<int>(*std::max_element(sx.begin(), sx.end()) >> 8) + 1,
                              bounds.fRight - 1);
      const int y0 = std::max(static_cast<int>(*std::min_element(sy.begin(), sy.end()) >> 8),
                              bounds.fTop);
      const int y1 = std::min(static_cast<int>(*std::max_element(sy.begin(), sy.end()) >> 8) + 1,
                              bounds.fBottom - 1);
      for (int y = y0; y <= y1; y++) {
        for (int x = x0; x <= x1; x++) {
          uint8_t& mask = (*masks)[static_cast<size_t>(y - bounds.fTop) * bounds.width() +
                                   (x - bounds.fLeft)];
          for (int si = 0; si < 4; si++) {
            const int64_t px = static_cast<int64_t>(x) * 256 + 128 + kSamples4[si][0] * 16;
            const int64_t py = static_cast<int64_t>(y) * 256 + 128 + kSamples4[si][1] * 16;
            if (InsideTriangleD3D(sx, sy, sign, px, py)) {
              mask |= static_cast<uint8_t>(1u << si);
            }
          }
        }
      }
    }
  }
  return true;
}

}  // namespace graphite_stroke

// The draw: the paint's colour (premultiplied, float) times coverage, over
// `r`: `count` samples of `sample_count` in each pixel, `which` of them.
void BlendCoverage(const SkPixmap& dst,
                   const SkIRect& r,
                   const std::vector<uint8_t>& count,
                   const std::vector<uint8_t>& which,
                   const SkPaint& paint,
                   bool graphite,
                   bool transposed,
                   int sample_count) {
  const SkColor4f c = paint.getColor4f();
  const std::array<float, 4> colour = {c.fR * c.fA, c.fG * c.fA, c.fB * c.fA,
                                       c.fA};
  const bool multiply = paint.asBlendMode() == SkBlendMode::kMultiply;
  for (int y = r.fTop; y < r.fBottom; y++) {
    for (int x = r.fLeft; x < r.fRight; x++) {
      const int k = count[static_cast<size_t>(y - r.fTop) * r.width() + (x - r.fLeft)];
      if (!k) {
        continue;
      }
      if (graphite && MsaaPass().on && !transposed) {
        // In an MSAA pass the covered samples take the colour blended over
        // each one's own value (task 79).
        const unsigned mask =
            which[static_cast<size_t>(y - r.fTop) * r.width() + (x - r.fLeft)];
        WriteSamples(dst, x, y, mask, [&](uint32_t p) -> uint32_t {
          const std::array<unsigned, 4> d = {SkGetPackedR32(p), SkGetPackedG32(p),
                                             SkGetPackedB32(p), SkGetPackedA32(p)};
          std::array<uint8_t, 4> out;
          if (!multiply) {
            std::array<int, 4> src;
            for (int i = 0; i < 4; i++) {
              src[i] = GpuByte(colour[i]);
            }
            for (int i = 0; i < 4; i++) {
              out[i] = static_cast<uint8_t>(
                  src[i] + (static_cast<int>(d[i]) * (255 - src[3]) + 127) / 255);
            }
          } else {
            std::array<float, 4> dv;
            for (int i = 0; i < 4; i++) {
              dv[i] = static_cast<float>(d[i]) / 255.0f;
            }
            for (int i = 0; i < 3; i++) {
              out[i] = GpuByte((1 - colour[3]) * dv[i] + (1 - dv[3]) * colour[i] +
                               colour[i] * dv[i]);
            }
            out[3] = GpuByte(colour[3] + (1 - colour[3]) * dv[3]);
          }
          return SkPackARGB32(out[3], out[0], out[1], out[2]);
        });
        continue;
      }
      // Graphite: the covered samples get the colour blended at coverage 1,
      // then the resolve averages all four.
      const float coverage =
          graphite ? 1.0f
                   : static_cast<float>(GpuByte(static_cast<float>(k) / 8.0f)) /
                         255.0f;
      uint32_t* pixel = dst.writable_addr32(x, y);
      const uint32_t p = *pixel;
      const std::array<unsigned, 4> d = {SkGetPackedR32(p), SkGetPackedG32(p),
                                         SkGetPackedB32(p), SkGetPackedA32(p)};
      std::array<uint8_t, 4> out;
#if BUILDFLAG(AIRSIDE_PERSONA_MAC)
      // The Mac persona's Apple GPU blends in float before the store
      // (task 75).
      if (!multiply) {
        for (int i = 0; i < 4; i++) {
          const float s = colour[i] * coverage;
          out[i] = GpuByte(s + static_cast<float>(d[i]) / 255.0f *
                                   (1.0f - colour[3] * coverage));
        }
      } else
#endif
      if (!multiply) {
        std::array<int, 4> src;
        for (int i = 0; i < 4; i++) {
          src[i] = GpuByte(colour[i] * coverage);
        }
        for (int i = 0; i < 4; i++) {
          out[i] = static_cast<uint8_t>(
              src[i] + (static_cast<int>(d[i]) * (255 - src[3]) + 127) / 255);
        }
      } else {
        std::array<float, 4> dv;
        for (int i = 0; i < 4; i++) {
          dv[i] = static_cast<float>(d[i]) / 255.0f;
        }
        std::array<float, 4> blend;
        for (int i = 0; i < 3; i++) {
          blend[i] = (1 - colour[3]) * dv[i] + (1 - dv[3]) * colour[i] +
                     colour[i] * dv[i];
        }
        blend[3] = colour[3] + (1 - colour[3]) * dv[3];
        for (int i = 0; i < 4; i++) {
          out[i] = GpuByte(coverage * blend[i] + (1.0f - coverage) * dv[i]);
        }
      }
      if (graphite && k < sample_count) {
        for (int i = 0; i < 4; i++) {
          const int sum = k * out[i] + (sample_count - k) * static_cast<int>(d[i]);
#if BUILDFLAG(AIRSIDE_PERSONA_MAC)
          // An Apple GPU's resolve: the samples' unorm8 average, a half
          // rounded up (as measured on the reference Mac's canvases).
          out[i] = static_cast<uint8_t>((sum + sample_count / 2) / sample_count);
#else
          out[i] = GpuByte(static_cast<float>(static_cast<double>(sum) /
                                              (255.0 * sample_count)));
#endif
        }
      }
      *pixel = SkPackARGB32(out[3], out[0], out[1], out[2]);
    }
  }
}

}  // namespace

bool DrawPathLikeGpu(const SkPixmap& dst,
                     const SkRasterClip& clip,
                     const SkSurfaceProps* props,
                     const SkMatrix& ctm,
                     const SkPath& path,
                     const SkPaint& paint) {
  if (!Supported(dst, clip, props, ctm, path, paint)) {
    return false;
  }
  if (paint.getStyle() == SkPaint::kStroke_Style && MsaaPass().on &&
      !airside::persona::Off("tessellation") && !path.isLine(nullptr)) {
    // Graphite's own triangle strips (graphite_stroke above), in an MSAA
    // pass (strokes always start one; base_rendering_context_2d.cc).
    const SkScalar outset = paint.getStrokeWidth() *
                            std::max(1.0f, paint.getStrokeJoin() == SkPaint::kMiter_Join
                                               ? paint.getStrokeMiter()
                                               : 1.0f);
    const SkRect dev = ctm.mapRect(path.getBounds().makeOutset(outset, outset));
    SkIRect r = dev.roundOut().makeOutset(1, 1);
    if (dev.isFinite() && r.width() <= kGraphiteMaxPathSide &&
        r.height() <= kGraphiteMaxPathSide && r.intersect(clip.getBounds())) {
      std::vector<uint8_t> which;
      if (graphite_stroke::Coverage(path, ctm, paint, r, &which)) {
        std::vector<uint8_t> count(which.size());
        for (size_t i = 0; i < which.size(); i++) {
          count[i] = static_cast<uint8_t>(__builtin_popcount(which[i]));
        }
        BlendCoverage(dst, r, count, which, paint, /*graphite=*/true,
                      /*transposed=*/false, 4);
        return true;
      }
    } else if (dev.isFinite() && !r.intersect(clip.getBounds())) {
      return true;
    }
  }
  if (paint.getStyle() == SkPaint::kStroke_Style) {
    // The stroke's outline, filled (nonzero), as the tessellated stroke
    // covers it.
    SkPaint fill = paint;
    const SkPath outline = skpathutils::FillPathWithPaint(path, paint);
    fill.setStyle(SkPaint::kFill_Style);
    fill.setStrokeWidth(0);
    return DrawPathLikeGpu(dst, clip, props, ctm, outline, fill);
  }
  // The atlas slot: the path's bounds rounded out (AtlasPathRenderer).
  const SkRect dev_bounds = ctm.mapRect(path.getBounds());
  if (!dev_bounds.isFinite()) {
    return false;
  }
  const SkIRect ibounds = dev_bounds.roundOut();
  const int width = ibounds.width();
  const int height = ibounds.height();
  const bool graphite = Graphite();
  if (width <= 0 || height <= 0) {
    return false;
  }
  if (graphite ? (width > kGraphiteMaxPathSide || height > kGraphiteMaxPathSide)
               : (width > kAtlasMaxPathWidth || height > kAtlasMaxPathWidth ||
                  static_cast<int64_t>(width) * height >
                      static_cast<int64_t>(kAtlasMaxPathHeight) *
                          kAtlasMaxPathHeight)) {
    return false;
  }
  const bool transposed = !graphite && (NextPow2(width) == NextPow2(height)
                                            ? width > height
                                            : height > width);
  std::vector<std::array<int, 2>> samples;
  if (graphite) {
    samples.assign(kSamples4.begin(), kSamples4.end());
  } else {
    samples.assign(kSamples.begin(), kSamples.end());
  }
  const int sample_count = static_cast<int>(samples.size());

  std::vector<Edge> edges;
  for (const std::vector<Point>& contour : Flatten(path, ctm)) {
    if (contour.size() < 2) {
      continue;
    }
    for (size_t i = 0; i < contour.size(); i++) {
      const Point a = contour[i];
      const Point b = contour[(i + 1) % contour.size()];
      Edge e{Snap(a.x), Snap(a.y), Snap(b.x), Snap(b.y)};
      if (e.y0 != e.y1) {
        edges.push_back(e);
      }
    }
  }
  const bool even_odd = path.getFillType() == SkPathFillType::kEvenOdd;

  SkIRect r = ibounds;
  if (!r.intersect(clip.getBounds())) {
    return true;
  }

  // Coverage: samples in each pixel inside the path.
  std::vector<uint8_t> count(static_cast<size_t>(r.width()) * r.height(), 0);
  // And which (bit i: samples[i]), for an MSAA pass (gpu_text_blend.h).
  std::vector<uint8_t> which(count.size(), 0);
  struct Crossing {
    double x;
    int dir;
    size_t edge;
  };
  std::vector<Crossing> crossings;
  for (int y = r.fTop; y < r.fBottom; y++) {
    for (size_t si = 0; si < samples.size(); si++) {
      const std::array<int, 2>& pattern = samples[si];
      const int ox = transposed ? pattern[1] : pattern[0];
      const int oy = transposed ? pattern[0] : pattern[1];
      // The sample row in 1/256 px.
      const int64_t sy = static_cast<int64_t>(y) * 256 + 128 + oy * 16;
      crossings.clear();
      for (size_t i = 0; i < edges.size(); i++) {
        const Edge& e = edges[i];
        const int64_t lo = std::min(e.y0, e.y1);
        const int64_t hi = std::max(e.y0, e.y1);
        if (sy < lo || sy >= hi) {
          continue;
        }
        const double x = static_cast<double>(e.x0) +
                         static_cast<double>(sy - e.y0) *
                             static_cast<double>(e.x1 - e.x0) /
                             static_cast<double>(e.y1 - e.y0);
        crossings.push_back({x, e.y1 > e.y0 ? 1 : -1, i});
      }
      std::sort(crossings.begin(), crossings.end(),
                [](const Crossing& a, const Crossing& b) { return a.x < b.x; });
      // Whether a crossing lies left of (or on) the sample at sx, exactly.
      auto left_of = [sy, &edges](const Crossing& c, int64_t sx) {
        const Edge& e = edges[c.edge];
        // Sign of (x_cross - sx) * (y1 - y0).
        const int64_t s = (e.x0 - sx) * (e.y1 - e.y0) + (sy - e.y0) * (e.x1 - e.x0);
        return e.y1 > e.y0 ? s <= 0 : s >= 0;
      };
      size_t next = 0;
      int winding = 0;
      for (int x = r.fLeft; x < r.fRight; x++) {
        const int64_t sx = static_cast<int64_t>(x) * 256 + 128 + ox * 16;
        while (next < crossings.size() && left_of(crossings[next], sx)) {
          winding += crossings[next].dir;
          next++;
        }
        if (even_odd ? (winding & 1) : winding != 0) {
          const size_t at = static_cast<size_t>(y - r.fTop) * r.width() + (x - r.fLeft);
          count[at]++;
          which[at] |= static_cast<uint8_t>(1u << si);
        }
      }
    }
  }

  BlendCoverage(dst, r, count, which, paint, graphite, transposed, sample_count);
  return true;
}

namespace {

// Graphite's dither table (DitherUtils.cpp MakeDitherLUT), as bytes.
std::array<uint8_t, 64> DitherTable() {
  std::array<uint8_t, 64> t{};
  for (int x = 0; x < 8; ++x) {
    for (int y = 0; y < 8; ++y) {
      const unsigned m = (y & 1) << 5 | (x & 1) << 4 | (y & 2) << 2 |
                         (x & 2) << 1 | (y & 4) >> 1 | (x & 4) >> 2;
      const float value =
          static_cast<float>(m) * (1.0f / 64.0f) - (63.0f / 128.0f);
      t[y * 8 + x] = static_cast<uint8_t>((value + 0.5f) * 255.f + 0.5f);
    }
  }
  return t;
}

struct GradientModel {
  enum class Layout { kLinear, kRadial, kConicalRadial };
  Layout layout;
  SkMatrix matrix;  // device position -> gradient space
  float radius0 = 0;
  float d_radius = 1;
  std::vector<std::array<float, 4>> colours;  // unpremul or premul, as interpolated
  std::vector<float> offsets;
  bool premul_input = false;
};

bool MakeGradientModel(const SkShader* shader, const SkMatrix& ctm,
                       GradientModel* model) {
  const SkShaderBase* base = as_SB(shader);
  // Blink wraps canvas gradients in a local matrix (KeyHelpers:
  // add_local_matrix_to_key, gradient matrix * local matrix inverse).
  SkMatrix local = SkMatrix::I();
  if (base->type() == SkShaderBase::ShaderType::kLocalMatrix) {
    const auto* lm = static_cast<const SkLocalMatrixShader*>(base);
    local = lm->localMatrix();
    base = as_SB(lm->wrappedShader().get());
  }
  if (base->type() != SkShaderBase::ShaderType::kGradientBase) {
    return false;
  }
  const auto* grad = static_cast<const SkGradientBaseShader*>(base);
  if (grad->getTileMode() != SkTileMode::kClamp ||
      // Blink asks for sRGB, the destination here: no conversion.
      (grad->getInterpolation().fColorSpace !=
           SkGradient::Interpolation::ColorSpace::kDestination &&
       grad->getInterpolation().fColorSpace !=
           SkGradient::Interpolation::ColorSpace::kSRGB) ||
      grad->getColorCount() < 2) {
    return false;
  }
  SkMatrix inverse;
  if (!SkMatrix::Concat(ctm, local).invert(&inverse)) {
    return false;
  }
  SkMatrix gradient_matrix = grad->getGradientMatrix();
  switch (base->asGradient()) {
    case SkShaderBase::GradientType::kLinear:
      model->layout = GradientModel::Layout::kLinear;
      break;
    case SkShaderBase::GradientType::kRadial:
      model->layout = GradientModel::Layout::kRadial;
      break;
    case SkShaderBase::GradientType::kConical: {
      const auto* conical = static_cast<const SkConicalGradient*>(grad);
      if (conical->getType() != SkConicalGradient::Type::kRadial) {
        return false;
      }
      // KeyHelpers' get_gradient_matrix and add_gradient_to_key.
      gradient_matrix = SkMatrix::Translate(-conical->getStartCenter());
      const float scale = 1.0f / conical->getDiffRadius();
      gradient_matrix.postScale(scale, scale);
      model->radius0 = conical->getStartRadius() / conical->getDiffRadius();
      model->d_radius = model->radius0 > 0 ? 1 : -1;
      model->layout = GradientModel::Layout::kConicalRadial;
      break;
    }
    default:
      return false;
  }
  model->matrix = SkMatrix::Concat(gradient_matrix, inverse);
  model->premul_input = grad->getInterpolation().fInPremul ==
                        SkGradient::Interpolation::InPremul::kYes;
  for (size_t i = 0; i < grad->getColorCount(); i++) {
    const SkColor4f c = grad->colors()[i];
    if (model->premul_input) {
      model->colours.push_back({c.fR * c.fA, c.fG * c.fA, c.fB * c.fA, c.fA});
    } else {
      model->colours.push_back({c.fR, c.fG, c.fB, c.fA});
    }
    model->offsets.push_back(grad->getPos(i));
  }
  return true;
}

// The shader's colour at a device position (sk_*_grad_*_shader, the
// colour space step premultiplying), premultiplied.
std::array<float, 4> GradientColour(const GradientModel& m, float px, float py) {
  const float gx = m.matrix.getScaleX() * px + m.matrix.getSkewX() * py +
                   m.matrix.getTranslateX();
  const float gy = m.matrix.getSkewY() * px + m.matrix.getScaleY() * py +
                   m.matrix.getTranslateY();
  float t = 0;
  switch (m.layout) {
    case GradientModel::Layout::kLinear:
      t = gx + 0.00001f;
      break;
    case GradientModel::Layout::kRadial:
      t = std::sqrt(gx * gx + gy * gy);
      break;
    case GradientModel::Layout::kConicalRadial:
      t = std::sqrt(gx * gx + gy * gy) * m.d_radius - m.radius0;
      break;
  }
  t = std::clamp(t, 0.0f, 1.0f);
  const size_t n = m.colours.size();
  std::array<float, 4> c = m.colours[n - 1];
  if (t <= m.offsets[0]) {
    c = m.colours[0];
  } else {
    for (size_t i = 1; i < n; i++) {
      if (t < m.offsets[i]) {
        const float f = (t - m.offsets[i - 1]) / (m.offsets[i] - m.offsets[i - 1]);
        for (int k = 0; k < 4; k++) {
          c[k] = Mix(m.colours[i - 1][k], m.colours[i][k], f);
        }
        break;
      }
    }
  }
  if (!m.premul_input) {
    for (int k = 0; k < 3; k++) {
      c[k] = c[k] * c[3];
    }
  }
  return c;
}

}  // namespace

bool DrawRectLikeGpu(const SkPixmap& dst,
                     const SkRasterClip& clip,
                     const SkSurfaceProps* props,
                     const SkMatrix& ctm,
                     const SkRect& rect,
                     const SkPaint& paint) {
  if (!props || !(props->flags() & kGpuTextSurfaceFlag) || !Graphite() ||
      airside::persona::Off("gradients")) {
    return false;
  }
  if (dst.colorType() != kN32_SkColorType ||
      dst.alphaType() != kPremul_SkAlphaType ||
      (dst.colorSpace() && !dst.colorSpace()->isSRGB())) {
    return false;
  }
  if (!clip.isBW() || !clip.isRect() || clip.clipShader()) {
    return false;
  }
  if (!paint.getShader() || paint.getColorFilter() || paint.getMaskFilter() ||
      paint.getImageFilter() || paint.getPathEffect() ||
      paint.getStyle() != SkPaint::kFill_Style ||
      paint.asBlendMode().value_or(SkBlendMode::kClear) != SkBlendMode::kSrcOver ||
      paint.getAlphaf() != 1.0f) {
    return false;
  }
  if (!ctm.isTranslate()) {
    return false;
  }
  const SkRect dev = ctm.mapRect(rect.makeSorted());
  // Pixel-aligned only: every pixel fully covered (the rect's AA is another
  // render step).
  if (dev.fLeft != std::floor(dev.fLeft) || dev.fTop != std::floor(dev.fTop) ||
      dev.fRight != std::floor(dev.fRight) ||
      dev.fBottom != std::floor(dev.fBottom)) {
    return false;
  }
  GradientModel model;
  if (!MakeGradientModel(paint.getShader(), ctm, &model)) {
    return false;
  }
  SkIRect r = dev.round();
  if (!r.intersect(clip.getBounds())) {
    return true;
  }
  static const std::array<uint8_t, 64> kDither = DitherTable();
  const bool dither = paint.isDither();
  for (int y = r.fTop; y < r.fBottom; y++) {
    for (int x = r.fLeft; x < r.fRight; x++) {
      std::array<float, 4> c = GradientColour(
          model, static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f);
      if (dither) {
        // sk_dither: the table's value less its 0.5 bias, a 1/255 step,
        // clamped to [0, alpha].
        const float value =
            static_cast<float>(kDither[(y & 7) * 8 + (x & 7)]) / 255.0f - 0.5f;
        for (int k = 0; k < 3; k++) {
          c[k] = std::clamp(c[k] + value * (1.0f / 255.0f), 0.0f, c[3]);
        }
      }
      const float rest = 1.0f - c[3];
      WriteSamples(dst, x, y, FullPixelMask(), [&](uint32_t d) -> uint32_t {
        const float dv[4] = {static_cast<float>(SkGetPackedR32(d)) / 255.0f,
                             static_cast<float>(SkGetPackedG32(d)) / 255.0f,
                             static_cast<float>(SkGetPackedB32(d)) / 255.0f,
                             static_cast<float>(SkGetPackedA32(d)) / 255.0f};
        return SkPackARGB32(GpuByte(c[3] + dv[3] * rest),
                            GpuByte(c[0] + dv[0] * rest),
                            GpuByte(c[1] + dv[1] * rest),
                            GpuByte(c[2] + dv[2] * rest));
      });
    }
  }
  return true;
}

}  // namespace airside::text
