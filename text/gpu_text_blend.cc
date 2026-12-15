// airside_win_text (Linux, private experiment): gpu_text_blend.h.
//
// What Chrome on Windows' GPU canvas does with text (persona task 69, worked
// out from Windows' own pixels; persona/notes/results/69): Ganesh puts each
// glyph's A8 mask in an atlas and draws one quad per glyph. It sends the
// premultiplied colour as unorm8 vertex colour (SkPMColor4f::toBytes_RGBA);
// the text shader multiplies it by the coverage, in floats. An NVIDIA GPU
// stores that to 8 bits with its own rule, byte = (255 * floor(4096 * v) +
// 2047) >> 12, then blends src-over in whole numbers: dst = src +
// round(dst * (255 - srcA) / 255). Quads blend one at a time, in order, so
// overlapping glyphs blend twice, as here.
//
// Task 70 added colour glyphs (emoji: Ganesh's vertex colour is the paint's
// alpha in all four channels, times the glyph's premultiplied texel) and
// circles (GrOvalOpFactory's CircleOp: coverage from the distance to the
// centre, in the shader), measured against Chrome on Windows with NVIDIA.
//
// Task 73: since Chrome 158, Chrome on Windows draws with Skia's Graphite
// (Dawn on Direct3D 11), not Ganesh, and that is the default here now (the
// persona says Chrome 159; AIRSIDE_PERSONA_OFF=graphite brings Ganesh's
// model back). Graphite gives the shader the paint's colour as a float, not
// 8-bit, and draws a filled circle with AnalyticRRectRenderStep: a mesh of
// 36 vertices whose positions the rasterizer snaps to 1/256 px, so the edge
// distances the shader gets are interpolated over the snapped triangles.
// That snapping is what left circles a level off at some pixels before.
// Fitted to a Chrome 155 + RTX 5060 Ti render of FingerprintJS' geometry
// canvas (persona/notes/results/73).

#include "airside/text/gpu_text_blend.h"

#include "airside/text/buildflags.h"
#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <cstdint>
#include <utility>
#include <vector>

#include "airside/persona/ablate.h"
#include "airside/text/gpu_text_flag.h"
#include "include/core/SkArc.h"
#include "include/core/SkBlendMode.h"
#include "include/core/SkColorFilter.h"
#include "include/core/SkBlurTypes.h"
#include "include/core/SkColor.h"
#include "include/core/SkColorSpace.h"
#include "include/core/SkMatrix.h"
#include "include/core/SkPaint.h"
#include "include/core/SkPath.h"
#include "include/core/SkPixmap.h"
#include "include/core/SkRect.h"
#include "include/core/SkSurfaceProps.h"
#include "include/private/SkTo.h"
#include "src/core/SkColorData.h"
#include "src/core/SkColorPriv.h"
#include "src/core/SkGlyph.h"
#include "src/core/SkMask.h"
#include "src/core/SkBlurMaskFilterImpl.h"
#include "src/core/SkMaskFilterBase.h"
#include "src/core/SkRasterClip.h"

namespace airside::text {

namespace {

// NVIDIA's float-to-unorm8 (Mille).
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

// Graphite's maths (Chrome 158 and later on Windows), unless
// AIRSIDE_PERSONA_OFF=graphite asks for Ganesh's (task 73).
bool Graphite() {
  return !airside::persona::Off("graphite");
}

// A colour channel as the shader gets it: Ganesh's unorm8 vertex colour, or
// Graphite's float uniform as is.
float ShaderColour(float v) {
  if (Graphite()) {
    return v;
  }
  return static_cast<float>(static_cast<uint8_t>(
             std::clamp(v * 255.0f + 0.5f, 0.0f, 255.0f))) /
         255.0f;
}

// Task 79: the MSAA pass's samples (gpu_text_blend.h MsaaSamples).
struct MsaaBuffer {
  uintptr_t addr = 0;  // the pixmap's pixels
  int width = 0;
  int height = 0;
  uint64_t generation = 0;
  std::vector<std::array<uint32_t, 4>> samples;
  std::vector<uint32_t> resolved;
  std::vector<uint8_t> valid;
};

MsaaBuffer& Msaa() {
  thread_local MsaaBuffer buffer;
  return buffer;
}

// Direct3D 11's standard 4x sample positions, in 1/256 px from the pixel's
// top-left corner.
constexpr int kSample4[4][2] = {{128 - 32, 128 - 96},
                                {128 + 96, 128 - 32},
                                {128 - 96, 128 + 32},
                                {128 + 32, 128 + 96}};

// Whether a Direct3D triangle (vertices in 1/256 px, `sign` its winding)
// covers the point (px, py) in 1/256 px, with the top-left rule.
bool InsideTriangle(const std::array<int64_t, 3>& sx,
                    const std::array<int64_t, 3>& sy,
                    int64_t sign,
                    int64_t px,
                    int64_t py) {
  for (int e = 0; e < 3; e++) {
    const int a = (e + 1) % 3;
    const int b = (e + 2) % 3;
    const int64_t w =
        ((sx[b] - sx[a]) * (py - sy[a]) - (sy[b] - sy[a]) * (px - sx[a])) * sign;
    if (w == 0) {
      const bool top =
          sy[a] == sy[b] && (sign > 0 ? sx[b] < sx[a] : sx[b] > sx[a]);
      const bool left = sign > 0 ? sy[b] < sy[a] : sy[b] > sy[a];
      if (!(top || left)) {
        return false;
      }
    } else if (w < 0) {
      return false;
    }
  }
  return true;
}

// The pixel (x, y)'s coverage by the triangle: kPixelCenter if its centre is
// inside (no MSAA pass), or the mask of its four samples inside (an MSAA
// pass, where each sample the triangle covers takes its shaded colour).
unsigned Covered(const std::array<int64_t, 3>& sx,
                 const std::array<int64_t, 3>& sy,
                 int64_t sign,
                 int x,
                 int y) {
  const int64_t bx = static_cast<int64_t>(x) * 256;
  const int64_t by = static_cast<int64_t>(y) * 256;
  if (!MsaaPass().on) {
    return InsideTriangle(sx, sy, sign, bx + 128, by + 128) ? kPixelCenter : 0u;
  }
  unsigned mask = 0;
  for (int i = 0; i < 4; i++) {
    if (InsideTriangle(sx, sy, sign, bx + kSample4[i][0], by + kSample4[i][1])) {
      mask |= 1u << i;
    }
  }
  return mask;
}

// Graphite's AnalyticRRectRenderStep (Chrome 159; Skia's
// AnalyticRRectRenderStep.cpp writeVertices, analytic_rrect_vertex_fn and
// analytic_rrect_coverage_fn) for an identity or translate transform: filled
// and stroked circles and round rects, filled and stroked rects. Its mesh is
// rasterized as Direct3D does on a Tesla T4 (task 79, persona/tools/diag/
// arrect.py is the same in Python and checks it against the capture).
namespace graphite_rrect {

struct Vertex {
  float x = 0;  // device space, before snapping
  float y = 0;
  // edgeDistances (L, T, R, B) and perPixelControl, the shader's varyings.
  std::array<float, 6> attrs = {};
};

// The instance's flat values the fragment shader reads.
struct Flat {
  std::array<float, 4> x_radii = {};
  std::array<float, 4> y_radii = {};
  float stroke_radius = 0;
  float join = -1;
};

// AnalyticRRectRenderStep.cpp's per-corner template: position, normal,
// normalScale, centerWeight.
struct Template {
  float px, py, nx, ny, normal_scale, center_weight;
};

constexpr float kHalfRoot2 = 0.70710678118f;
constexpr float kRoundScale = 0.41421356237f;
constexpr float kMiterScale = 1.0f;
constexpr std::array<Template, 9> kCorner = {{
    {1, 0, 1, 0, 1, 0},
    {1, 0, kHalfRoot2, kHalfRoot2, 1, 0},
    {0, 1, kHalfRoot2, kHalfRoot2, 1, 0},
    {0, 1, 0, 1, 1, 0},
    {1, 0, kHalfRoot2, kHalfRoot2, 0, 0},
    {0, 1, kHalfRoot2, kHalfRoot2, 0, 0},
    {1, 0, 1, 0, -1, 0},
    {0, 1, 0, 1, -1, 0},
    {1, 0, 1, 0, -1, 1},
}};

// Its index buffer, a triangle strip of 73 (corners TL, TR, BR, BL).
constexpr std::array<int, 73> MakeStrip() {
  std::array<int, 73> s = {};
  int n = 0;
  for (int c = 0; c < 36; c += 9) {
    for (int i : {0, 4, 1, 5, 2, 3, 3, 5}) {
      s[n++] = c + i;
    }
  }
  s[n++] = 0;
  s[n++] = 4;
  for (int c = 0; c < 36; c += 9) {
    for (int i : {4, 6, 5, 7}) {
      s[n++] = c + i;
    }
  }
  s[n++] = 4;
  s[n++] = 6;
  for (int c = 0; c < 36; c += 9) {
    for (int i : {6, 8, 7, 7}) {
      s[n++] = c + i;
    }
    s[n++] = (c + 9) % 36 + 8;
  }
  s[n++] = 6;
  return s;
}
constexpr std::array<int, 73> kStrip = MakeStrip();

enum class Kind { kRRectFill, kRRectStroke, kRectFill, kRectStroke };

constexpr float kSolidInterior = 1.0f;
constexpr float kStrokeInterior = 0.0f;
constexpr float kFilledStrokeInterior = -1.0f;

// writeVertices' instance attributes.
struct Instance {
  std::array<float, 4> x_flags;
  std::array<float, 4> radii_q;
  std::array<float, 4> ltrb_q;
  std::array<float, 4> center;
};

Instance MakeInstance(Kind kind, const SkRect& b, float r, float half_width,
                      float join) {
  Instance in;
  const float w = b.width();
  const float h = b.height();
  float aa = 1.0f;  // localAARadius under a unit scale
  float center_weight = kSolidInterior;
  float stroke_inset = 0.0f;
  switch (kind) {
    case Kind::kRRectStroke:
    case Kind::kRectStroke:
      if (std::min(w, h) - 2 * half_width <= 0 && half_width > 0) {
        stroke_inset = -half_width;
      } else {
        center_weight = kStrokeInterior;
        stroke_inset = half_width;
      }
      in.x_flags = {-2.0f, 0.0f, half_width, join};
      in.radii_q = kind == Kind::kRRectStroke ? std::array<float, 4>{r, r, r, r}
                                              : std::array<float, 4>{};
      in.ltrb_q = {b.fLeft, b.fTop, b.fRight, b.fBottom};
      break;
    case Kind::kRRectFill:
      in.x_flags = {r, r, r, r};
      in.radii_q = {r, r, r, r};
      in.ltrb_q = {b.fLeft, b.fTop, b.fRight, b.fBottom};
      break;
    case Kind::kRectFill:
      in.x_flags = {-1.0f, -1.0f, -1.0f, -1.0f};
      in.radii_q = {b.fLeft, b.fRight, b.fRight, b.fLeft};
      in.ltrb_q = {b.fTop, b.fTop, b.fBottom, b.fBottom};
      break;
  }
  bool intersect;
  if (kind == Kind::kRectFill || kind == Kind::kRectStroke) {
    intersect = std::min(w, h) <= 2 * (stroke_inset + aa);
  } else {
    const float max_inset = stroke_inset + 2 * aa;
    intersect = max_inset >= w - r || max_inset >= h - r;
  }
  if (intersect) {
    aa = -1.0f;
    if (center_weight == kStrokeInterior) {
      center_weight = kFilledStrokeInterior;
    }
  }
  in.center = {(b.fLeft + b.fRight) / 2, (b.fTop + b.fBottom) / 2,
               center_weight, aa};
  return in;
}

float Sign(float v) {
  return v > 0 ? 1.0f : (v < 0 ? -1.0f : 0.0f);
}

// analytic_rrect_vertex_fn with an identity Jacobian, offset by (tx, ty).
Vertex MakeVertex(int corner, const Template& t, const Instance& in, float tx,
                  float ty, Flat* flat) {
  const int next = (corner + 1) % 4;
  const bool bidir = in.center[2] <= 0;
  bool device_dist = false;
  std::array<float, 4> edge_aa = {1, 1, 1, 1};
  float join_scale = kMiterScale;
  std::array<float, 4> xs;
  std::array<float, 4> ys;
  if (in.x_flags[0] < -1) {
    xs = {in.ltrb_q[0], in.ltrb_q[2], in.ltrb_q[2], in.ltrb_q[0]};
    ys = {in.ltrb_q[1], in.ltrb_q[1], in.ltrb_q[3], in.ltrb_q[3]};
    flat->x_radii = in.radii_q;
    flat->y_radii = in.radii_q;
    flat->stroke_radius = in.x_flags[2];
    flat->join = in.x_flags[3];
    join_scale = flat->join < 0 ? kRoundScale : Sign(flat->join);
  } else if (in.x_flags[0] > 0 || in.x_flags[1] > 0 || in.x_flags[2] > 0 ||
             in.x_flags[3] > 0) {
    xs = {in.ltrb_q[0], in.ltrb_q[2], in.ltrb_q[2], in.ltrb_q[0]};
    ys = {in.ltrb_q[1], in.ltrb_q[1], in.ltrb_q[3], in.ltrb_q[3]};
    flat->x_radii = in.x_flags;
    flat->y_radii = in.radii_q;
    flat->stroke_radius = 0;
    flat->join = -1;
  } else {
    xs = in.radii_q;
    ys = in.ltrb_q;
    for (int i = 0; i < 4; i++) {
      edge_aa[i] = -in.x_flags[i];
    }
    flat->x_radii = {};
    flat->y_radii = {};
    flat->stroke_radius = 0;
    flat->join = 1;
    device_dist = true;
  }
  float corner_radii[2] = {flat->x_radii[corner], flat->y_radii[corner]};
  if (corner % 2) {
    std::swap(corner_radii[0], corner_radii[1]);
  }
  float aspect[2] = {1, 1};
  if (corner_radii[0] > 0 && corner_radii[1] > 0) {
    join_scale = kRoundScale;
    aspect[0] = corner_radii[1];
    aspect[1] = corner_radii[0];
  }
  std::array<float, 4> dx;
  std::array<float, 4> dy;
  for (int i = 0; i < 4; i++) {
    dx[i] = xs[i] - xs[(i + 3) % 4];
    dy[i] = ys[i] - ys[(i + 3) % 4];
    const float inv =
        1.0f / std::max(std::abs(dx[i]), std::max(std::abs(dy[i]), 1.0f));
    dx[i] *= inv;
    dy[i] *= inv;
  }
  for (int i = 0; i < 4; i++) {
    const float inv_len = 1.0f / std::sqrt(dx[i] * dx[i] + dy[i] * dy[i]);
    dx[i] *= inv_len;
    dy[i] *= inv_len;
  }
  const float stroke_radius = flat->stroke_radius;
  const float x_axis[2] = {-dx[next], -dy[next]};
  const float y_axis[2] = {dx[corner], dy[corner]};
  float local[2] = {0, 0};
  bool snap = false;
  if (t.normal_scale < 0) {
    if (in.center[3] < 0 || t.center_weight * in.center[2] != 0) {
      snap = true;
    } else {
      const float aa = in.center[3];
      const float inset[2] = {
          corner_radii[0] + (bidir ? -stroke_radius : stroke_radius),
          corner_radii[1] + (bidir ? -stroke_radius : stroke_radius)};
      if (join_scale == kMiterScale || inset[0] <= aa || inset[1] <= aa) {
        local[0] = inset[0] - aa;
        local[1] = inset[1] - aa;
      } else {
        local[0] = inset[0] * t.px - aa * t.nx;
        local[1] = inset[1] * t.py - aa * t.ny;
      }
    }
  } else {
    local[0] = (corner_radii[0] + stroke_radius) * (t.px + join_scale * t.py);
    local[1] = (corner_radii[1] + stroke_radius) * (t.py + join_scale * t.px);
  }
  if (snap) {
    local[0] = in.center[0];
    local[1] = in.center[1];
  } else {
    local[0] -= corner_radii[0];
    local[1] -= corner_radii[1];
    const float lx = xs[corner] + x_axis[0] * local[0] + y_axis[0] * local[1];
    const float ly = ys[corner] + x_axis[1] * local[0] + y_axis[1] * local[1];
    local[0] = lx;
    local[1] = ly;
  }
  Vertex v;
  for (int i = 0; i < 4; i++) {
    v.attrs[i] = dy[i] * (xs[i] - local[0]) - dx[i] * (ys[i] - local[1]);
  }
  v.x = local[0] + tx;
  v.y = local[1] + ty;
  float ppc_y = 0;
  if (device_dist) {
    float dot = 0;
    for (int i = 0; i < 4; i++) {
      dot += std::abs(dx[i] * dx[(i + 1) % 4] + dy[i] * dy[(i + 1) % 4]);
    }
    const bool all_aa =
        edge_aa[0] == 1 && edge_aa[1] == 1 && edge_aa[2] == 1 && edge_aa[3] == 1;
    if (all_aa && dot < 0.00024f) {
      ppc_y = 1.0f + std::min(std::min(v.attrs[0] + v.attrs[2],
                                       v.attrs[1] + v.attrs[3]),
                              1.0f);
    } else {
      ppc_y = 2.0f;
    }
  }
  if (t.normal_scale > 0) {
    const float ean[2] = {edge_aa[corner] * t.nx, edge_aa[next] * t.ny};
    float nx[2] = {aspect[0] * ean[0] * y_axis[1], aspect[0] * ean[0] * -y_axis[0]};
    float ny[2] = {aspect[1] * ean[1] * -x_axis[1], aspect[1] * ean[1] * x_axis[0]};
    if (join_scale == kMiterScale && ean[0] != 0 && ean[1] != 0) {
      float len = std::sqrt(nx[0] * nx[0] + nx[1] * nx[1]);
      nx[0] /= len;
      nx[1] /= len;
      len = std::sqrt(ny[0] * ny[0] + ny[1] * ny[1]);
      ny[0] /= len;
      ny[1] /= len;
    }
    const float sx = nx[0] + ny[0];
    const float sy = nx[1] + ny[1];
    const float len = std::sqrt(sx * sx + sy * sy);
    if (len > 0) {
      v.x += sx / len;
      v.y += sy / len;
    }
    if (device_dist) {
      for (int i = 0; i < 4; i++) {
        v.attrs[i] -= 1.0f;
      }
    } else {
      ppc_y = -1.0f;
    }
  } else if (!device_dist) {
    ppc_y = 0;
  }
  v.attrs[4] = t.center_weight != 0 ? 1.0f : (bidir ? -1.0f : 0.0f);
  v.attrs[5] = ppc_y;
  return v;
}

std::array<Vertex, 36> Mesh(const Instance& in, float tx, float ty, Flat* flat) {
  std::array<Vertex, 36> mesh;
  for (int corner = 0; corner < 4; corner++) {
    for (int k = 0; k < 9; k++) {
      mesh[corner * 9 + k] = MakeVertex(corner, kCorner[k], in, tx, ty, flat);
    }
  }
  return mesh;
}

float InverseGradLen(float gx, float gy) {
  return 1.0f / std::sqrt(gx * gx + gy * gy);
}

// analytic_rrect_coverage_fn with an identity Jacobian.
float Coverage(const std::array<float, 6>& a, const Flat& f) {
  const float e[4] = {a[0], a[1], a[2], a[3]};
  if (a[4] > 0) {
    return 1.0f;
  }
  if (a[5] > 1) {
    const float outer = std::min(std::min(e[0], e[2]), std::min(e[1], e[3]));
    const float scale = a[5] - 1.0f;
    const float bias = 1.0f - 0.5f * scale;
    return std::clamp(scale * (outer + bias), 0.0f, 1.0f);
  }
  const float s = f.stroke_radius;
  const float outer[2] = {s + std::min(e[0], e[2]), s + std::min(e[1], e[3])};
  float d[2] = {std::min(outer[0], outer[1]), -1.0f};
  float scale;
  float bias;
  if (a[4] > -0.95f) {
    const float dim[2] = {(e[0] + e[2]) + 2 * s, (e[1] + e[3]) + 2 * s};
    scale = std::min(std::min(dim[0], dim[1]), 1.0f);
    bias = 1.0f - 0.5f * scale;
  } else {
    const float sw = 2 * s;
    const float inner[2] = {sw - outer[0], sw - outer[1]};
    d[1] = -std::max(inner[0], inner[1]);
    if (s > 0) {
      const float sd0 = inner[0] >= -0.5f ? sw : sw;
      const float sd1 = inner[1] >= -0.5f ? sw : sw;
      scale = std::clamp(std::max(sd0, sd1), 0.0f, 1.0f);
      bias = 1.0f - 0.5f * scale;
    } else {
      scale = 1.0f;
      bias = 1.0f;
    }
  }
  constexpr int kCorners[4][5] = {
      {0, 1, -1, -1, 0}, {2, 1, 1, -1, 1}, {2, 3, 1, 1, 2}, {0, 3, -1, 1, 3}};
  for (const auto& c : kCorners) {
    const float radii[2] = {f.x_radii[c[4]], f.y_radii[c[4]]};
    const float uv[2] = {radii[0] - e[c[0]], radii[1] - e[c[1]]};
    if (!(uv[0] > 0 && uv[1] > 0)) {
      continue;
    }
    if ((radii[0] > 0 && radii[1] > 0) || (s > 0 && f.join < 0)) {
      const float uf[2] = {uv[0] * static_cast<float>(c[2]),
                           uv[1] * static_cast<float>(c[3])};
      const float inv_r2[2] = {1.0f / (radii[0] * radii[0] + s * s),
                               1.0f / (radii[1] * radii[1] + s * s)};
      const float norm[2] = {inv_r2[0] * uf[0], inv_r2[1] * uf[1]};
      const float igl = InverseGradLen(norm[0], norm[1]);
      const float fv = 0.5f * igl * ((uf[0] * norm[0] + uf[1] * norm[1]) - 1.0f);
      const float width = radii[0] * s * inv_r2[0] * igl;
      float dd[2] = {width - fv, width + fv};
      dd[1] = radii[0] - s <= 0 ? 1.0f : -dd[1];
      d[0] = std::min(d[0], dd[0]);
      d[1] = std::min(d[1], dd[1]);
    } else if (f.join == 0) {
      const float bevel = (s - uv[0] - uv[1]) *
                          InverseGradLen(static_cast<float>(c[2]),
                                         static_cast<float>(c[3]));
      d[0] = std::min(d[0], bevel);
    }
  }
  const float outset = std::min(a[5], 0.0f);
  return std::clamp(scale * (std::min(d[0] + outset, -d[1]) + bias), 0.0f,
                    1.0f);
}

// Calls `shade(x, y, coverage)` for each pixel of the mesh's triangles in
// `clip`, rasterized as Direct3D does (vertices snapped to 1/256 px, pixel
// centres, the top-left rule), the varyings interpolated over the snapped
// triangle as planes evaluated with fused multiply-adds (the T4's).
template <typename Shade>
void Rasterize(const std::array<Vertex, 36>& mesh,
               const Flat& flat,
               const SkIRect& clip,
               Shade shade) {
  for (size_t t = 0; t + 2 < kStrip.size(); t++) {
    std::array<int, 3> id = {kStrip[t], kStrip[t + 1], kStrip[t + 2]};
    if (id[0] == id[1] || id[1] == id[2] || id[0] == id[2]) {
      continue;
    }
    if (t % 2) {
      std::swap(id[0], id[1]);  // a strip's odd triangles
    }
    std::array<int64_t, 3> sx;
    std::array<int64_t, 3> sy;
    std::array<float, 3> fx;
    std::array<float, 3> fy;
    for (int i = 0; i < 3; i++) {
      const Vertex& v = mesh[id[i]];
      sx[i] = static_cast<int64_t>(std::nearbyint(static_cast<double>(v.x) * 256));
      sy[i] = static_cast<int64_t>(std::nearbyint(static_cast<double>(v.y) * 256));
      fx[i] = static_cast<float>(sx[i]) / 256.0f;
      fy[i] = static_cast<float>(sy[i]) / 256.0f;
    }
    const int64_t area =
        (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sx[2] - sx[0]) * (sy[1] - sy[0]);
    if (area == 0) {
      continue;
    }
    const int64_t sign = area > 0 ? 1 : -1;

    const float farea = (fx[1] - fx[0]) * (fy[2] - fy[0]) -
                        (fx[2] - fx[0]) * (fy[1] - fy[0]);
    std::array<float, 6> c;
    std::array<float, 6> dadx;
    std::array<float, 6> dady;
    for (int k = 0; k < 6; k++) {
      const float a0 = mesh[id[0]].attrs[k];
      const float a1 = mesh[id[1]].attrs[k];
      const float a2 = mesh[id[2]].attrs[k];
      dadx[k] =
          ((a1 - a0) * (fy[2] - fy[0]) - (a2 - a0) * (fy[1] - fy[0])) / farea;
      dady[k] =
          ((a2 - a0) * (fx[1] - fx[0]) - (a1 - a0) * (fx[2] - fx[0])) / farea;
      c[k] = a0 - dadx[k] * fx[0] - dady[k] * fy[0];
    }

    const int64_t min_x = std::min({sx[0], sx[1], sx[2]});
    const int64_t max_x = std::max({sx[0], sx[1], sx[2]});
    const int64_t min_y = std::min({sy[0], sy[1], sy[2]});
    const int64_t max_y = std::max({sy[0], sy[1], sy[2]});
    const int x0 = static_cast<int>(std::max<int64_t>(clip.fLeft, (min_x >> 8) - 1));
    const int x1 = static_cast<int>(std::min<int64_t>(clip.fRight, (max_x >> 8) + 2));
    const int y0 = static_cast<int>(std::max<int64_t>(clip.fTop, (min_y >> 8) - 1));
    const int y1 = static_cast<int>(std::min<int64_t>(clip.fBottom, (max_y >> 8) + 2));
    for (int y = y0; y < y1; y++) {
      for (int x = x0; x < x1; x++) {
        const unsigned mask = Covered(sx, sy, sign, x, y);
        if (!mask) {
          continue;
        }
        const float cx = static_cast<float>(x) + 0.5f;
        const float cy = static_cast<float>(y) + 0.5f;
        std::array<float, 6> attrs;
        for (int k = 0; k < 6; k++) {
          attrs[k] = std::fma(dadx[k], cx, std::fma(dady[k], cy, c[k]));
        }
        shade(x, y, Coverage(attrs, flat), mask);
      }
    }
  }
}

// Graphite's join value for a stroke (StrokeStyle::joinLimit, corrected as
// writeVertices does): -1 round, 0 bevel, 1 miter.
float JoinOf(const SkPaint& paint) {
  switch (paint.getStrokeJoin()) {
    case SkPaint::kRound_Join:
      return -1.0f;
    case SkPaint::kBevel_Join:
      return 0.0f;
    default:
      return paint.getStrokeMiter() < 1.41421356f ? 0.0f : 1.0f;
  }
}

}  // namespace graphite_rrect

// As SkDraw_text.cpp's check_glyph_position.
bool GlyphPositionOk(SkPoint position) {
  auto gt = [](float a, int b) { return !(a <= (float)b); };
  auto lt = [](float a, int b) { return !(a >= (float)b); };
  return !(gt(position.fX, INT_MAX - (INT16_MAX + SkTo<int>(UINT16_MAX))) ||
           lt(position.fX, INT_MIN - (INT16_MIN + 0)) ||
           gt(position.fY, INT_MAX - (INT16_MAX + SkTo<int>(UINT16_MAX))) ||
           lt(position.fY, INT_MIN - (INT16_MIN + 0)));
}

}  // namespace

bool BlendGlyphMasksLikeGpu(const SkPixmap& dst,
                            const SkRasterClip& clip,
                            const SkSurfaceProps* props,
                            SkZip<const SkGlyph*, SkPoint> glyphs,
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
  if (paint.getShader() || paint.getColorFilter() || paint.getMaskFilter() ||
      paint.getImageFilter() || paint.asBlendMode() != SkBlendMode::kSrcOver) {
    return false;
  }
  for (auto [glyph, pos] : glyphs) {
    const SkMask::Format format = glyph->maskFormat();
    if (format != SkMask::kA8_Format && format != SkMask::kBW_Format &&
        format != SkMask::kARGB32_Format && format != SkMask::kLCD16_Format) {
      return false;
    }
  }

  // The shader's colour, then src[k][m]: channel k (R, G, B, A) of colour *
  // coverage m as the GPU stores it.
  const SkColor4f c = paint.getColor4f();
  const std::array<float, 4> premul = {c.fR * c.fA, c.fG * c.fA, c.fB * c.fA,
                                       c.fA};
  std::array<std::array<uint8_t, 256>, 4> src;
  for (int k = 0; k < 4; k++) {
    const float colour = ShaderColour(premul[k]);
    for (int m = 0; m < 256; m++) {
      src[k][m] = GpuByte(colour * (static_cast<float>(m) / 255.0f));
    }
  }

  // Colour glyphs: the paint's alpha in every channel (AtlasTextOp's
  // calculate_colors; Ganesh's as unorm8).
  const float vertex_alpha = ShaderColour(c.fA);

  const SkIRect& bounds = clip.getBounds();
  for (auto [glyph, pos] : glyphs) {
    if (!GlyphPositionOk(pos)) {
      continue;
    }
    const SkMask mask = glyph->mask(pos);
    SkIRect r;
    if (!r.intersect(mask.fBounds, bounds)) {
      continue;
    }
    if (mask.fFormat == SkMask::kARGB32_Format) {
      for (int y = r.fTop; y < r.fBottom; y++) {
        for (int x = r.fLeft; x < r.fRight; x++) {
          const uint32_t t = *mask.getAddr32(x, y);
          if (!t) {
            continue;
          }
          auto texel = [vertex_alpha](unsigned v) {
            return GpuByte(static_cast<float>(v) / 255.0f * vertex_alpha);
          };
          const int sa = texel(SkGetPackedA32(t));
          auto over = [sa](int s, unsigned dc) {
            return static_cast<U8CPU>(
                s + (static_cast<int>(dc) * (255 - sa) + 127) / 255);
          };
          WriteSamples(dst, x, y, FullPixelMask(), [&](uint32_t d) -> uint32_t {
            return SkPackARGB32(over(sa, SkGetPackedA32(d)),
                                over(texel(SkGetPackedR32(t)), SkGetPackedR32(d)),
                                over(texel(SkGetPackedG32(t)), SkGetPackedG32(d)),
                                over(texel(SkGetPackedB32(t)), SkGetPackedB32(d)));
          });
        }
      }
      continue;
    }
    if (mask.fFormat == SkMask::kLCD16_Format) {
      // ClearType text on an opaque canvas (task 79, measured on a Tesla
      // T4): Dawn has no 565 textures, so Graphite's atlas widens the mask
      // to 8888 (TextAtlasManager, SkMasks' table: round(v * 255 / max));
      // dual-source blending then mixes colour and destination per channel,
      // src * cov + dst * (1 - a * cov), stored with NVIDIA's rounding.
      const float colour[4] = {ShaderColour(premul[0]), ShaderColour(premul[1]),
                               ShaderColour(premul[2]), ShaderColour(premul[3])};
      auto widen = [](unsigned v, float max) {
        return std::floor(static_cast<float>(v) * 255.0f / max + 0.5f) / 255.0f;
      };
      for (int y = r.fTop; y < r.fBottom; y++) {
        for (int x = r.fLeft; x < r.fRight; x++) {
          const uint16_t m = *mask.getAddrLCD16(x, y);
          if (!m) {
            continue;
          }
          const float cov[3] = {widen(SkGetPackedR16(m), 31.0f),
                                widen(SkGetPackedG16(m), 63.0f),
                                widen(SkGetPackedB16(m), 31.0f)};
          auto mix = [](float s, float c, float a, unsigned dc) {
            return static_cast<U8CPU>(GpuByte(
                s * c + static_cast<float>(dc) / 255.0f * (1.0f - a * c)));
          };
          WriteSamples(dst, x, y, FullPixelMask(), [&](uint32_t d) -> uint32_t {
            return SkPackARGB32(
                mix(colour[3], cov[1], colour[3], SkGetPackedA32(d)),
                mix(colour[0], cov[0], colour[3], SkGetPackedR32(d)),
                mix(colour[1], cov[1], colour[3], SkGetPackedG32(d)),
                mix(colour[2], cov[2], colour[3], SkGetPackedB32(d)));
          });
        }
      }
      continue;
    }
    const bool bw = mask.fFormat == SkMask::kBW_Format;
    for (int y = r.fTop; y < r.fBottom; y++) {
      for (int x = r.fLeft; x < r.fRight; x++) {
        const int m = bw ? ((*mask.getAddr1(x, y) &
                             (0x80 >> ((x - mask.fBounds.fLeft) & 7)))
                                ? 255
                                : 0)
                         : *mask.getAddr8(x, y);
        if (!m) {
          continue;
        }
        const int sa = src[3][m];
        auto over = [sa](int s, unsigned dc) {
          return static_cast<U8CPU>(
              s + (static_cast<int>(dc) * (255 - sa) + 127) / 255);
        };
        WriteSamples(dst, x, y, FullPixelMask(), [&](uint32_t d) -> uint32_t {
          return SkPackARGB32(over(sa, SkGetPackedA32(d)),
                              over(src[0][m], SkGetPackedR32(d)),
                              over(src[1][m], SkGetPackedG32(d)),
                              over(src[2][m], SkGetPackedB32(d)));
        });
      }
    }
  }
  return true;
}

bool DrawCircleLikeGpu(const SkPixmap& dst,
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
      (mode != SkBlendMode::kSrcOver && mode != SkBlendMode::kMultiply) ||
      paint.getStyle() == SkPaint::kStrokeAndFill_Style) {
    return false;
  }
  SkRect oval;
  if (path.isInverseFillType() || !path.isOval(&oval) ||
      oval.width() != oval.height()) {
    return false;
  }
  // A similarity Ganesh maps radii through: scale and translate, the same
  // scale in x and y.
  if (!ctm.isScaleTranslate() || ctm.getScaleX() != ctm.getScaleY() ||
      ctm.getScaleX() <= 0) {
    return false;
  }

  // CircleOp's radii (GrOvalOpFactory.cpp), in device space.
  const SkPoint center = ctm.mapPoint({oval.centerX(), oval.centerY()});
  const float radius = ctm.mapRadius(oval.width() / 2);
  const bool stroke = paint.getStyle() == SkPaint::kStroke_Style;
  float inner = -0.5f;
  float outer = radius;
  if (stroke) {
    const float width = ctm.mapRadius(paint.getStrokeWidth());
    const float half = width == 0 ? 0.5f : width / 2;
    outer += half;
    inner = radius - half;
  }
  outer += 0.5f;
  inner -= 0.5f;
  const bool stroked = stroke && inner > 0;
  const float inner_normalized = inner / outer;

  // The colour (premultiplied): Ganesh's unorm8 vertex colour, Graphite's
  // float uniform.
  const SkColor4f c = paint.getColor4f();
  const std::array<float, 4> premul = {c.fR * c.fA, c.fG * c.fA, c.fB * c.fA,
                                       c.fA};
  std::array<float, 4> colour;
  for (int k = 0; k < 4; k++) {
    colour[k] = ShaderColour(premul[k]);
  }

  // One pixel's fragment at `coverage`, blended.
  auto shade = [&](int x, int y, float coverage, unsigned mask) {
      if (coverage <= 0) {
        return;
      }
      WriteSamples(dst, x, y, mask, [&](uint32_t p) -> uint32_t {
      const std::array<unsigned, 4> dst_bytes = {
          SkGetPackedR32(p), SkGetPackedG32(p), SkGetPackedB32(p),
          SkGetPackedA32(p)};
      std::array<uint8_t, 4> out;
#if BUILDFLAG(AIRSIDE_PERSONA_MAC)
      // The Mac persona: Graphite's shaders work in half floats on an Apple
      // GPU (fp16 coverage and colour), and Metal blends in float before
      // the store (task 75).
      if (mode == SkBlendMode::kSrcOver) {
        const float cov = static_cast<float>(static_cast<_Float16>(coverage));
        std::array<float, 4> s4;
        for (int k = 0; k < 4; k++) {
          s4[k] = static_cast<float>(static_cast<_Float16>(colour[k] * cov));
        }
        for (int k = 0; k < 4; k++) {
          out[k] = GpuByte(s4[k] + static_cast<float>(dst_bytes[k]) / 255.0f *
                                       (1.0f - s4[3]));
        }
        return SkPackARGB32(out[3], out[0], out[1], out[2]);
      }
      // Multiply: Graphite's blend_multiply reading the destination, then
      // Metal's mix(dst, blend, coverage) = dst + (blend - dst) * coverage.
      {
        std::array<float, 4> dv;
        for (int k = 0; k < 4; k++) {
          dv[k] = static_cast<float>(dst_bytes[k]) / 255.0f;
        }
        std::array<float, 4> blend;
        for (int k = 0; k < 3; k++) {
          blend[k] = (1 - colour[3]) * dv[k] + (1 - dv[3]) * colour[k] +
                     colour[k] * dv[k];
        }
        blend[3] = colour[3] + (1 - colour[3]) * dv[3];
        for (int k = 0; k < 4; k++) {
          out[k] = GpuByte(dv[k] + (blend[k] - dv[k]) * coverage);
        }
        return SkPackARGB32(out[3], out[0], out[1], out[2]);
      }
#endif
      if (mode == SkBlendMode::kSrcOver) {
        // Coverage times colour stored, then the blender in whole numbers.
        std::array<int, 4> src;
        for (int k = 0; k < 4; k++) {
          src[k] = GpuByte(colour[k] * coverage);
        }
        for (int k = 0; k < 4; k++) {
          out[k] = static_cast<uint8_t>(
              src[k] +
              (static_cast<int>(dst_bytes[k]) * (255 - src[3]) + 127) / 255);
        }
      } else {
        // Multiply has no fixed-function blend: Ganesh reads the destination
        // and blends in the shader (blend_multiply), then lerps by coverage
        // (DefaultCoverageModulation), and the result is stored.
        std::array<float, 4> dv;
        for (int k = 0; k < 4; k++) {
          dv[k] = static_cast<float>(dst_bytes[k]) / 255.0f;
        }
        std::array<float, 4> blend;
        for (int k = 0; k < 3; k++) {
          blend[k] = (1 - colour[3]) * dv[k] + (1 - dv[3]) * colour[k] +
                     colour[k] * dv[k];
        }
        blend[3] = colour[3] + (1 - colour[3]) * dv[3];
        for (int k = 0; k < 4; k++) {
          out[k] = GpuByte(coverage * blend[k] + (1.0f - coverage) * dv[k]);
        }
      }
      return SkPackARGB32(out[3], out[0], out[1], out[2]);
      });
  };

  // Graphite's filled or stroked circle: AnalyticRRectRenderStep (tasks 73,
  // 79), under a translate.
  if (Graphite() && ctm.isTranslate() &&
      (!stroke || paint.getStrokeWidth() > 0)) {
    const float local_radius = oval.width() / 2;
    graphite_rrect::Flat flat;
    const graphite_rrect::Instance in = graphite_rrect::MakeInstance(
        stroke ? graphite_rrect::Kind::kRRectStroke
               : graphite_rrect::Kind::kRRectFill,
        oval, local_radius, stroke ? paint.getStrokeWidth() / 2 : 0.0f,
        stroke ? graphite_rrect::JoinOf(paint) : -1.0f);
    graphite_rrect::Rasterize(
        graphite_rrect::Mesh(in, ctm.getTranslateX(), ctm.getTranslateY(), &flat),
        flat, clip.getBounds(), shade);
    return true;
  }

  SkIRect r = SkRect::MakeLTRB(center.fX - outer, center.fY - outer,
                               center.fX + outer, center.fY + outer)
                  .roundOut();
  if (!r.intersect(clip.getBounds())) {
    return true;
  }
  for (int y = r.fTop; y < r.fBottom; y++) {
    for (int x = r.fLeft; x < r.fRight; x++) {
      // The shader: circleEdge.xy is the offset over the outer radius,
      // interpolated to the pixel's centre.
      const float ex = (static_cast<float>(x) + 0.5f - center.fX) / outer;
      const float ey = (static_cast<float>(y) + 0.5f - center.fY) / outer;
      const float d = std::sqrt(ex * ex + ey * ey);
      float coverage = std::clamp(outer * (1.0f - d), 0.0f, 1.0f);
      if (stroked) {
        coverage *= std::clamp(outer * (d - inner_normalized), 0.0f, 1.0f);
      }
      shade(x, y, coverage, kPixelCenter);
    }
  }
  return true;
}

bool DrawRectAnalyticLikeGpu(const SkPixmap& dst,
                             const SkRasterClip& clip,
                             const SkSurfaceProps* props,
                             const SkMatrix& ctm,
                             const SkRect& rect,
                             const SkPaint& paint) {
  if (!props || !(props->flags() & kGpuTextSurfaceFlag) || !Graphite() ||
      airside::persona::Off("rects")) {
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
  if (paint.getShader() || paint.getColorFilter() || paint.getMaskFilter() ||
      paint.getImageFilter() || paint.getPathEffect() || !paint.isAntiAlias() ||
      paint.asBlendMode().value_or(SkBlendMode::kClear) != SkBlendMode::kSrcOver ||
      paint.getStyle() == SkPaint::kStrokeAndFill_Style || !ctm.isTranslate()) {
    return false;
  }
  const SkRect r = rect.makeSorted();
  const bool stroke = paint.getStyle() == SkPaint::kStroke_Style;
  if (stroke ? paint.getStrokeWidth() <= 0 : r.isEmpty()) {
    return false;
  }
  if (!stroke) {
    // Pixel-aligned fills have no AA (the non-AA bounds renderer): Skia's
    // own fill is already exact.
    const SkRect dev = ctm.mapRect(r);
    if (dev.fLeft == std::floor(dev.fLeft) && dev.fTop == std::floor(dev.fTop) &&
        dev.fRight == std::floor(dev.fRight) &&
        dev.fBottom == std::floor(dev.fBottom)) {
      return false;
    }
  }
  const SkColor4f c = paint.getColor4f();
  const std::array<float, 4> colour = {c.fR * c.fA, c.fG * c.fA, c.fB * c.fA,
                                       c.fA};
  auto shade = [&](int x, int y, float coverage, unsigned mask) {
    if (coverage <= 0) {
      return;
    }
    std::array<int, 4> src;
    for (int k = 0; k < 4; k++) {
      src[k] = GpuByte(colour[k] * coverage);
    }
    WriteSamples(dst, x, y, mask, [&](uint32_t p) -> uint32_t {
      const std::array<unsigned, 4> d = {SkGetPackedR32(p), SkGetPackedG32(p),
                                         SkGetPackedB32(p), SkGetPackedA32(p)};
      std::array<uint8_t, 4> out;
      for (int k = 0; k < 4; k++) {
        out[k] = static_cast<uint8_t>(
            src[k] + (static_cast<int>(d[k]) * (255 - src[3]) + 127) / 255);
      }
      return SkPackARGB32(out[3], out[0], out[1], out[2]);
    });
  };
  graphite_rrect::Flat flat;
  const graphite_rrect::Instance in = graphite_rrect::MakeInstance(
      stroke ? graphite_rrect::Kind::kRectStroke
             : graphite_rrect::Kind::kRectFill,
      r, 0.0f, stroke ? paint.getStrokeWidth() / 2 : 0.0f,
      stroke ? graphite_rrect::JoinOf(paint) : 1.0f);
  graphite_rrect::Rasterize(
      graphite_rrect::Mesh(in, ctm.getTranslateX(), ctm.getTranslateY(), &flat),
      flat, clip.getBounds(), shade);
  return true;
}

namespace graphite_arc {

// CircularArcRenderStep's 18 vertices: octagons circumscribing (outer, +0.5
// AA) and inscribing (inner, -0.5) the unit circle.
constexpr float kOct = 0.41421356237f;
constexpr float kCos8 = 0.923579533f;
constexpr float kSin8 = 0.382683432f;
constexpr float kVerts[18][3] = {
    {-kOct, -1, .5f},    {-kSin8, -kCos8, -.5f}, {kOct, -1, .5f},
    {kSin8, -kCos8, -.5f}, {1, -kOct, .5f},      {kCos8, -kSin8, -.5f},
    {1, kOct, .5f},      {kCos8, kSin8, -.5f},   {kOct, 1, .5f},
    {kSin8, kCos8, -.5f},  {-kOct, 1, .5f},      {-kSin8, kCos8, -.5f},
    {-1, kOct, .5f},     {-kCos8, kSin8, -.5f},  {-1, -kOct, .5f},
    {-kCos8, -kSin8, -.5f}, {-kOct, -1, .5f},    {-kSin8, -kCos8, -.5f}};

struct Instance {
  float cx, cy, local_outer, local_inner;
  float outer, inner, flags;
  float geo[3];
  float clip0[3];
  float clip1[3];
  float cap0[2];
  float cap1[2];
  float cap_radius;
};

void Normalize(float& x, float& y) {
  const float inv = 1.0f / std::sqrt(x * x + y * y);
  x *= inv;
  y *= inv;
}

// writeVertices under a translate.
Instance MakeInstance(const SkArc& arc, const SkPaint& paint) {
  Instance in = {};
  in.cx = arc.fOval.centerX();
  in.cy = arc.fOval.centerY();
  float local_outer = arc.fOval.width() / 2;
  float local_inner = 0;
  const float radius = local_outer;
  const bool stroke = paint.getStyle() == SkPaint::kStroke_Style;
  float inner = -0.5f;
  float outer = radius;
  float half = 0;
  if (stroke) {
    float local_half = paint.getStrokeWidth() / 2;
    half = local_half;
    if (SkScalarNearlyZero(half)) {
      half = 0.5f;
      local_half = half;
    }
    outer += half;
    inner = radius - half;
    local_inner = local_outer - local_half;
    local_outer += local_half;
  }
  outer += 0.5f;
  inner -= 0.5f;
  const float start = SkDegreesToRadians(arc.fStartAngle);
  const float sweep = SkDegreesToRadians(arc.fSweepAngle);
  const float p0[2] = {std::cos(start), std::sin(start)};
  const float end = start + sweep;
  const float p1[2] = {std::cos(end), std::sin(end)};
  float start_pt[2] = {p0[0], p0[1]};
  float stop_pt[2] = {p1[0], p1[1]};
  Normalize(start_pt[0], start_pt[1]);
  Normalize(stop_pt[0], stop_pt[1]);
  const float abs_sweep = std::abs(sweep);
  const bool use_center =
      (arc.isWedge() || stroke) && !SkScalarNearlyEqual(abs_sweep, SK_ScalarPI);
  in.geo[0] = 0;
  in.geo[1] = 0;
  in.geo[2] = 1;
  float flags = 1;
  if (stroke && half > 0 && paint.getStrokeCap() == SkPaint::kRound_Cap) {
    const float mid = (inner + outer) / (2 * outer);
    in.cap0[0] = start_pt[0] * mid;
    in.cap0[1] = start_pt[1] * mid;
    in.cap1[0] = stop_pt[0] * mid;
    in.cap1[1] = stop_pt[1] * mid;
    flags = 2;
    in.cap_radius = (outer - inner) / (2 * outer);
  }
  if (use_center) {
    float n0[2] = {start_pt[1], -start_pt[0]};
    float n1[2] = {stop_pt[1], -stop_pt[0]};
    if (sweep < 0) {
      std::swap(n0[0], n1[0]);
      std::swap(n0[1], n1[1]);
    }
    n0[0] = -n0[0];
    n0[1] = -n0[1];
    in.clip0[0] = n0[0];
    in.clip0[1] = n0[1];
    in.clip0[2] = 0.5f;
    in.clip1[0] = n1[0];
    in.clip1[1] = n1[1];
    in.clip1[2] = 0.5f;
    if (abs_sweep > SK_ScalarPI) {
      flags = -flags;
    } else if (!stroke && abs_sweep < 0.5f * SK_ScalarPI) {
      float l0[2] = {p0[1], -p0[0]};
      float l1[2] = {p1[1], -p1[0]};
      if (sweep < 0) {
        std::swap(l0[0], l1[0]);
        std::swap(l0[1], l1[1]);
      }
      float cn[2] = {-l0[1] - l1[1], l1[0] + l0[0]};
      Normalize(cn[0], cn[1]);
      in.geo[0] = cn[0];
      in.geo[1] = cn[1];
      in.geo[2] = 0.5f / radius;
    }
  } else {
    start_pt[0] *= radius;
    start_pt[1] *= radius;
    stop_pt[0] *= radius;
    stop_pt[1] *= radius;
    float n[2] = {start_pt[1] - stop_pt[1], stop_pt[0] - start_pt[0]};
    Normalize(n[0], n[1]);
    if (sweep > 0) {
      n[0] = -n[0];
      n[1] = -n[1];
    }
    in.clip0[0] = n[0];
    in.clip0[1] = n[1];
    in.clip0[2] = -(n[0] * start_pt[0] + n[1] * start_pt[1]) + 0.5f;
    in.clip1[0] = 0;
    in.clip1[1] = 0;
    in.clip1[2] = 1;
  }
  if (stroke && inner < -0.5f) {
    inner = -0.5f;
    local_inner = 0;
  }
  in.local_outer = local_outer;
  in.local_inner = local_inner;
  in.outer = outer;
  in.inner = inner / outer;
  in.flags = flags;
  return in;
}

float Sat(float v) {
  return std::clamp(v, 0.0f, 1.0f);
}

// circular_arc_coverage_fn from the interpolated circleEdge.xy.
float Coverage(float ox, float oy, const Instance& in) {
  const float z = in.outer;
  const float d = std::sqrt(ox * ox + oy * oy);
  float edge = Sat(z * (1.0f - d));
  edge *= Sat(z * (d - in.inner));
  const float* isect = in.clip1;
  static constexpr float kNone[3] = {0, 0, 1};
  static constexpr float kZero[3] = {0, 0, 0};
  const float* uni = kZero;
  if (in.flags < 0) {
    isect = kNone;
    uni = in.clip1;
  }
  auto plane = [&](const float* p) {
    return Sat(z * (ox * p[0] + oy * p[1]) + p[2]);
  };
  float clip = plane(in.clip0) * plane(isect);
  clip = clip + plane(uni);
  const float c1x = ox - in.cap0[0];
  const float c1y = oy - in.cap0[1];
  const float c2x = ox - in.cap1[0];
  const float c2y = oy - in.cap1[1];
  const float d1 = z * (in.cap_radius - std::sqrt(c1x * c1x + c1y * c1y));
  const float d2 = z * (in.cap_radius - std::sqrt(c2x * c2x + c2y * c2y));
  clip = Sat(clip + (std::max(d1, 0.0f) + std::max(d2, 0.0f)));
  return clip * edge;
}

template <typename Shade>
void Rasterize(const Instance& in, float tx, float ty, const SkIRect& clip,
               Shade shade) {
  struct V {
    float x, y, ox, oy;
  };
  std::array<V, 18> v;
  for (int i = 0; i < 18; i++) {
    float px = kVerts[i][0];
    float py = kVerts[i][1];
    const float pz = kVerts[i][2];
    const float dist = std::min(px * in.geo[0] + py * in.geo[1] + in.geo[2], 0.0f);
    px -= in.geo[0] * dist;
    py -= in.geo[1] * dist;
    const float offset_scale = std::sqrt(px * px + py * py);
    const float sc = pz > 0 ? in.local_outer : in.local_inner;
    const float lx = in.cx + px * sc;
    const float ly = in.cy + py * sc;
    float dx = lx + tx;
    float dy = ly + ty;
    float ox = dx - (in.cx + tx);
    float oy = dy - (in.cy + ty);
    if (ox != 0 || oy != 0) {
      Normalize(ox, oy);
      dx += pz * ox;
      dy += pz * oy;
      const float k = pz > 0 ? offset_scale : offset_scale * in.inner;
      ox *= k;
      oy *= k;
    }
    v[i] = {dx, dy, ox, oy};
  }
  for (int t = 0; t + 2 < 18; t++) {
    std::array<int, 3> id = {t, t + 1, t + 2};
    if (t % 2) {
      std::swap(id[0], id[1]);
    }
    std::array<int64_t, 3> sx;
    std::array<int64_t, 3> sy;
    std::array<float, 3> fx;
    std::array<float, 3> fy;
    for (int i = 0; i < 3; i++) {
      sx[i] = static_cast<int64_t>(std::nearbyint(static_cast<double>(v[id[i]].x) * 256));
      sy[i] = static_cast<int64_t>(std::nearbyint(static_cast<double>(v[id[i]].y) * 256));
      fx[i] = static_cast<float>(sx[i]) / 256.0f;
      fy[i] = static_cast<float>(sy[i]) / 256.0f;
    }
    const int64_t area =
        (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sx[2] - sx[0]) * (sy[1] - sy[0]);
    if (area == 0) {
      continue;
    }
    const int64_t sign = area > 0 ? 1 : -1;
    const float farea = (fx[1] - fx[0]) * (fy[2] - fy[0]) -
                        (fx[2] - fx[0]) * (fy[1] - fy[0]);
    float c[2];
    float dadx[2];
    float dady[2];
    for (int k = 0; k < 2; k++) {
      const float a0 = k ? v[id[0]].oy : v[id[0]].ox;
      const float a1 = k ? v[id[1]].oy : v[id[1]].ox;
      const float a2 = k ? v[id[2]].oy : v[id[2]].ox;
      dadx[k] = ((a1 - a0) * (fy[2] - fy[0]) - (a2 - a0) * (fy[1] - fy[0])) / farea;
      dady[k] = ((a2 - a0) * (fx[1] - fx[0]) - (a1 - a0) * (fx[2] - fx[0])) / farea;
      c[k] = a0 - dadx[k] * fx[0] - dady[k] * fy[0];
    }
    const int x0 = static_cast<int>(std::max<int64_t>(clip.fLeft, (std::min({sx[0], sx[1], sx[2]}) >> 8) - 1));
    const int x1 = static_cast<int>(std::min<int64_t>(clip.fRight, (std::max({sx[0], sx[1], sx[2]}) >> 8) + 2));
    const int y0 = static_cast<int>(std::max<int64_t>(clip.fTop, (std::min({sy[0], sy[1], sy[2]}) >> 8) - 1));
    const int y1 = static_cast<int>(std::min<int64_t>(clip.fBottom, (std::max({sy[0], sy[1], sy[2]}) >> 8) + 2));
    for (int y = y0; y < y1; y++) {
      for (int x = x0; x < x1; x++) {
        const unsigned mask = Covered(sx, sy, sign, x, y);
        if (!mask) {
          continue;
        }
        const float cx = static_cast<float>(x) + 0.5f;
        const float cy = static_cast<float>(y) + 0.5f;
        const float ox = std::fma(dadx[0], cx, std::fma(dady[0], cy, c[0]));
        const float oy = std::fma(dadx[1], cx, std::fma(dady[1], cy, c[1]));
        shade(x, y, Coverage(ox, oy, in), mask);
      }
    }
  }
}

}  // namespace graphite_arc

bool DrawArcLikeGpu(const SkPixmap& dst,
                    const SkIRect& clip,
                    const SkSurfaceProps& props,
                    const SkMatrix& ctm,
                    const SkArc& arc,
                    const SkPaint& paint) {
  if (!(props.flags() & kGpuTextSurfaceFlag) || !Graphite() ||
      airside::persona::Off("arcs")) {
    return false;
  }
  if (dst.colorType() != kN32_SkColorType ||
      dst.alphaType() != kPremul_SkAlphaType ||
      (dst.colorSpace() && !dst.colorSpace()->isSRGB())) {
    return false;
  }
  if (paint.getShader() || paint.getColorFilter() || paint.getMaskFilter() ||
      paint.getImageFilter() || paint.getPathEffect() || !paint.isAntiAlias() ||
      paint.asBlendMode().value_or(SkBlendMode::kClear) != SkBlendMode::kSrcOver ||
      paint.getStyle() == SkPaint::kStrokeAndFill_Style || !ctm.isTranslate() ||
      arc.isWedge() || std::abs(arc.fSweepAngle) >= 360.f ||
      arc.fOval.width() != arc.fOval.height() ||
      (paint.getStyle() == SkPaint::kStroke_Style &&
       paint.getStrokeCap() == SkPaint::kSquare_Cap)) {
    return false;
  }
  const SkColor4f c = paint.getColor4f();
  const std::array<float, 4> colour = {c.fR * c.fA, c.fG * c.fA, c.fB * c.fA,
                                       c.fA};
  auto shade = [&](int x, int y, float coverage, unsigned mask) {
    if (coverage <= 0) {
      return;
    }
    std::array<int, 4> src;
    for (int k = 0; k < 4; k++) {
      src[k] = GpuByte(colour[k] * coverage);
    }
    WriteSamples(dst, x, y, mask, [&](uint32_t p) -> uint32_t {
      const std::array<unsigned, 4> d = {SkGetPackedR32(p), SkGetPackedG32(p),
                                         SkGetPackedB32(p), SkGetPackedA32(p)};
      std::array<uint8_t, 4> out;
      for (int k = 0; k < 4; k++) {
        out[k] = static_cast<uint8_t>(
            src[k] + (static_cast<int>(d[k]) * (255 - src[3]) + 127) / 255);
      }
      return SkPackARGB32(out[3], out[0], out[1], out[2]);
    });
  };
  graphite_arc::Rasterize(graphite_arc::MakeInstance(arc, paint),
                          ctm.getTranslateX(), ctm.getTranslateY(), clip, shade);
  return true;
}

uint32_t* MsaaSamples(const SkPixmap& dst, int x, int y) {
  MsaaBuffer& b = Msaa();
  const MsaaPassState& pass = MsaaPass();
  if (b.addr != reinterpret_cast<uintptr_t>(dst.addr()) || b.width != dst.width() ||
      b.height != dst.height() || b.generation != pass.generation) {
    b.addr = reinterpret_cast<uintptr_t>(dst.addr());
    b.width = dst.width();
    b.height = dst.height();
    b.generation = pass.generation;
    const size_t n = static_cast<size_t>(dst.width()) * dst.height();
    b.samples.assign(n, {});
    b.resolved.assign(n, 0);
    b.valid.assign(n, 0);
  }
  const size_t i = static_cast<size_t>(y) * b.width + x;
  const uint32_t pixel = *dst.addr32(x, y);
  // Loaded from the pixel at the pass's start, or when Skia's own drawing
  // changed it since the last resolve.
  if (!b.valid[i] || b.resolved[i] != pixel) {
    b.samples[i] = {pixel, pixel, pixel, pixel};
    b.resolved[i] = pixel;
    b.valid[i] = 1;
  }
  return b.samples[i].data();
}

void MsaaResolve(const SkPixmap& dst, int x, int y) {
  MsaaBuffer& b = Msaa();
  const size_t i = static_cast<size_t>(y) * b.width + x;
  const std::array<uint32_t, 4>& s = b.samples[i];
  uint8_t out[4];
  for (int k = 0; k < 4; k++) {
    const int shift = k * 8;
    unsigned sum = 0;
    for (uint32_t v : s) {
      sum += (v >> shift) & 0xff;
    }
    out[k] = GpuByte(static_cast<float>(sum) / (255.0f * 4.0f));
  }
  const uint32_t v = static_cast<uint32_t>(out[0]) | static_cast<uint32_t>(out[1]) << 8 |
                     static_cast<uint32_t>(out[2]) << 16 |
                     static_cast<uint32_t>(out[3]) << 24;
  *dst.writable_addr32(x, y) = v;
  b.resolved[i] = v;
}

bool InsideTriangleD3D(const std::array<int64_t, 3>& sx,
                       const std::array<int64_t, 3>& sy,
                       int64_t sign,
                       int64_t px,
                       int64_t py) {
  return InsideTriangle(sx, sy, sign, px, py);
}

unsigned FullPixelMask() {
  return MsaaPass().on ? 0xfu : kPixelCenter;
}

namespace {

// The legacy AnalyticBlurMask's integral table (Chrome sets
// SK_SUPPORT_LEGACY_GRAPHITE_RRECT_BLUR): the Gaussian's integral over six
// sigma, from 3 sigma down to -3 sigma, 8-bit (BlurUtils.cpp's
// CreateIntegralTable and ComputeIntegralTableWidth).
std::vector<uint8_t> IntegralTable(float six_sigma) {
  const int min_width = 2 * static_cast<int>(std::ceil(six_sigma));
  int width = 32;
  while (width < min_width) {
    width *= 2;
  }
  std::vector<uint8_t> table(static_cast<size_t>(width));
  table[0] = 255;
  const float inv_width = 1.f / static_cast<float>(width);
  for (int i = 1; i < width - 1; ++i) {
    float x = (static_cast<float>(i) + 0.5f) * inv_width;
    x = (-6 * x + 3) * 0.707106781f;
    const float integral = 0.5f * (std::erf(x) + 1.f);
    table[static_cast<size_t>(i)] =
        static_cast<uint8_t>(std::floor(255.f * integral + 0.5f));
  }
  table[static_cast<size_t>(width - 1)] = 0;
  return table;
}

// The table sampled with linear filtering and clamping, as NVIDIA filters:
// 8-bit weights, the fraction truncated.
float SampleIntegral(const std::vector<uint8_t>& table, float coord) {
  const int width = static_cast<int>(table.size());
  const float t = coord * static_cast<float>(width) - 0.5f;
  const float i0 = std::floor(t);
  const float f = std::floor((t - i0) * 256.0f) / 256.0f;
  auto texel = [&](int i) {
    return static_cast<float>(table[static_cast<size_t>(std::clamp(i, 0, width - 1))]) /
           255.0f;
  };
  const int i = static_cast<int>(i0);
  return texel(i) * (1.0f - f) + texel(i + 1) * f;
}

}  // namespace

bool DrawRectBlurLikeGpu(const SkPixmap& dst,
                         const SkRasterClip& clip,
                         const SkSurfaceProps* props,
                         const SkMatrix& ctm,
                         const SkRect& rect,
                         const SkPaint& paint) {
  if (!props || !(props->flags() & kGpuTextSurfaceFlag) || !Graphite() ||
      airside::persona::Off("blurs")) {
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
  // Blink's canvas shadows come from cc::DrawLooper: a blur that ignores the
  // CTM and a kSrcIn colour filter carrying the shadow colour.
  const SkMaskFilterBase* mf = as_MFB(paint.getMaskFilter());
  if (!mf || mf->type() != SkMaskFilterBase::Type::kBlur || paint.getShader() ||
      paint.getImageFilter() || paint.getPathEffect() ||
      paint.asBlendMode().value_or(SkBlendMode::kClear) != SkBlendMode::kSrcOver ||
      paint.getStyle() != SkPaint::kFill_Style || !ctm.isTranslate()) {
    return false;
  }
  const auto* blur = static_cast<const SkBlurMaskFilterImpl*>(mf);
  if (blur->blurStyle() != kNormal_SkBlurStyle) {
    return false;
  }
  SkColor4f c = paint.getColor4f();
  if (paint.getColorFilter()) {
    SkColor filter_colour;
    SkBlendMode mode;
    if (!paint.getColorFilter()->asAColorMode(&filter_colour, &mode) ||
        mode != SkBlendMode::kSrcIn) {
      return false;
    }
    const float alpha = c.fA;
    c = SkColor4f::FromColor(filter_colour);
    c.fA *= alpha;
  }
  // AnalyticBlurRenderStep's rect blur (task 79): the integral table looked
  // up by the distance past the rect inset by 3 sigma, along x and along y,
  // multiplied; when the rect is under 6 sigma across, both edges count.
  const float sigma = blur->computeXformedLocalSigma(ctm).x;
  if (!(sigma > 0.0f) || sigma > 100.0f || !paint.isAntiAlias()) {
    return false;
  }
  const SkRect r = ctm.mapRect(rect.makeSorted());
  const float six_sigma = 6.0f * sigma;
  const float three_sigma = 3.0f * sigma;
  const std::vector<uint8_t> table = IntegralTable(six_sigma);
  const SkRect shape = SkRect::MakeLTRB(r.fLeft + three_sigma, r.fTop + three_sigma,
                                        r.fRight - three_sigma,
                                        r.fBottom - three_sigma);
  const bool fast = shape.fLeft <= shape.fRight && shape.fTop <= shape.fBottom;
  const float inv_six_sigma = 1.0f / six_sigma;
  const std::array<float, 4> colour = {c.fR * c.fA, c.fG * c.fA, c.fB * c.fA,
                                       c.fA};
  // The quad over the rect outset by 3 sigma, rasterized at 1/256 px with
  // the top-left rule.
  auto snap = [](float v) { return std::round(v * 256.0f) / 256.0f; };
  const SkRect bounds =
      SkRect::MakeLTRB(snap(r.fLeft - three_sigma), snap(r.fTop - three_sigma),
                       snap(r.fRight + three_sigma), snap(r.fBottom + three_sigma));
  SkIRect area = bounds.roundOut();
  if (!area.intersect(clip.getBounds())) {
    return true;
  }
  for (int y = area.fTop; y < area.fBottom; y++) {
    for (int x = area.fLeft; x < area.fRight; x++) {
      const float px = static_cast<float>(x) + 0.5f;
      const float py = static_cast<float>(y) + 0.5f;
      if (!(px >= bounds.fLeft && px < bounds.fRight && py >= bounds.fTop &&
            py < bounds.fBottom)) {
        continue;
      }
      float v;
      if (fast) {
        const float dx = std::max(shape.fLeft - px, px - shape.fRight);
        const float dy = std::max(shape.fTop - py, py - shape.fBottom);
        v = SampleIntegral(table, inv_six_sigma * dx) *
            SampleIntegral(table, inv_six_sigma * dy);
      } else {
        const float xc = 1 - SampleIntegral(table, inv_six_sigma * (shape.fLeft - px)) -
                         SampleIntegral(table, inv_six_sigma * (px - shape.fRight));
        const float yc = 1 - SampleIntegral(table, inv_six_sigma * (shape.fTop - py)) -
                         SampleIntegral(table, inv_six_sigma * (py - shape.fBottom));
        v = xc * yc;
      }
      if (v <= 0) {
        continue;
      }
      std::array<int, 4> src;
      for (int i = 0; i < 4; i++) {
        src[i] = GpuByte(colour[i] * v);
      }
      WriteSamples(dst, x, y, FullPixelMask(), [&](uint32_t p) -> uint32_t {
        const std::array<unsigned, 4> d = {SkGetPackedR32(p), SkGetPackedG32(p),
                                           SkGetPackedB32(p), SkGetPackedA32(p)};
        std::array<uint8_t, 4> out;
        for (int i = 0; i < 4; i++) {
          out[i] = static_cast<uint8_t>(
              src[i] + (static_cast<int>(d[i]) * (255 - src[3]) + 127) / 255);
        }
        return SkPackARGB32(out[3], out[0], out[1], out[2]);
      });
    }
  }
  return true;
}

}  // namespace airside::text
