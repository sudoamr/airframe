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

#include "airside/persona/ablate.h"
#include "airside/text/gpu_text_flag.h"
#include "include/core/SkBlendMode.h"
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

// Graphite's AnalyticRRectRenderStep for a filled circle (task 73): its
// mesh, rasterized as Direct3D does, and the coverage its shader computes.
namespace graphite_circle {

struct Vertex {
  float x = 0;  // device space, before snapping
  float y = 0;
  // edgeDistances (L, T, R, B) and perPixelControl, the shader's varyings.
  std::array<float, 6> attrs = {};
};

// AnalyticRRectRenderStep.cpp's per-corner template: position, normal,
// normalScale, centerWeight.
struct Template {
  float px, py, nx, ny, normal_scale, center_weight;
};

constexpr float kHalfRoot2 = 0.70710678118f;
constexpr float kRoundScale = 0.41421356237f;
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

// analytic_rrect_vertex_fn for a filled circle of radius `r` at `center`
// (local), under a uniform scale and a translate.
std::array<Vertex, 36> Mesh(SkPoint center, float r, const SkMatrix& ctm) {
  const float j = 1.0f / ctm.getScaleX();  // the Jacobian's diagonal
  const float aa = j;                       // Transform::localAARadius
  const std::array<float, 4> xs = {center.fX - r, center.fX + r,
                                   center.fX + r, center.fX - r};
  const std::array<float, 4> ys = {center.fY - r, center.fY - r,
                                   center.fY + r, center.fY + r};
  std::array<float, 4> dx;
  std::array<float, 4> dy;
  for (int i = 0; i < 4; i++) {
    dx[i] = xs[i] - xs[(i + 3) % 4];
    dy[i] = ys[i] - ys[(i + 3) % 4];
    const float inv = 1.0f / std::max(std::abs(dx[i]),
                                      std::max(std::abs(dy[i]), 1.0f));
    dx[i] *= inv;
    dy[i] *= inv;
    const float inv_len = 1.0f / std::sqrt(dx[i] * dx[i] + dy[i] * dy[i]);
    dx[i] *= inv_len;
    dy[i] *= inv_len;
  }
  std::array<Vertex, 36> mesh;
  for (int corner = 0; corner < 4; corner++) {
    const int next = (corner + 1) % 4;
    const float x_axis_x = -dx[next];
    const float x_axis_y = -dy[next];
    const float y_axis_x = dx[corner];
    const float y_axis_y = dy[corner];
    for (int v = 0; v < 9; v++) {
      const Template& t = kCorner[v];
      float lx = center.fX;
      float ly = center.fY;
      if (t.normal_scale >= 0 || t.center_weight == 0) {
        float cx;
        float cy;
        if (t.normal_scale < 0) {
          cx = r * t.px - aa * t.nx;
          cy = r * t.py - aa * t.ny;
        } else {
          cx = r * (t.px + kRoundScale * t.py);
          cy = r * (t.py + kRoundScale * t.px);
        }
        cx -= r;
        cy -= r;
        lx = xs[corner] + x_axis_x * cx + y_axis_x * cy;
        ly = ys[corner] + x_axis_y * cx + y_axis_y * cy;
      }
      Vertex& out = mesh[corner * 9 + v];
      for (int i = 0; i < 4; i++) {
        out.attrs[i] = dy[i] * (xs[i] - lx) - dx[i] * (ys[i] - ly);
      }
      out.attrs[4] = t.center_weight != 0 ? 1.0f : 0.0f;
      const SkPoint dev = ctm.mapPoint({lx, ly});
      out.x = dev.fX;
      out.y = dev.fY;
      if (t.normal_scale > 0) {
        // The device-space AA outset: 1 px along the corner's normal,
        // perp(-yAxis) and perp(xAxis) through the Jacobian.
        const float nx = r * t.nx * y_axis_y * j + r * t.ny * -x_axis_y * j;
        const float ny = r * t.nx * -y_axis_x * j + r * t.ny * x_axis_x * j;
        const float inv = 1.0f / std::sqrt(nx * nx + ny * ny);
        out.x += nx * inv;
        out.y += ny * inv;
        out.attrs[5] = -1.0f;
      }
    }
  }
  return mesh;
}

// analytic_rrect_coverage_fn for a fill, from the interpolated varyings.
float Coverage(const std::array<float, 6>& a, float r, float j) {
  if (a[4] > 0) {
    return 1.0f;
  }
  const float inv_grad = 1.0f / std::sqrt(j * j);
  float d = inv_grad * std::min(std::min(a[0], a[2]), std::min(a[1], a[3]));
  float d_inner = -1.0f;
  const float scale =
      std::min(inv_grad * std::min(a[0] + a[2], a[1] + a[3]), 1.0f);
  const float bias = 1.0f - 0.5f * scale;
  constexpr std::array<std::array<int, 4>, 4> kCorners = {
      {{0, 1, -1, -1}, {2, 1, 1, -1}, {2, 3, 1, 1}, {0, 3, -1, 1}}};
  const float inv_r2 = 1.0f / (r * r);
  for (const std::array<int, 4>& c : kCorners) {
    const float ux = r - a[c[0]];
    const float uy = r - a[c[1]];
    if (!(ux > 0 && uy > 0)) {
      continue;
    }
    const float fx = ux * static_cast<float>(c[2]);
    const float fy = uy * static_cast<float>(c[3]);
    const float nx = inv_r2 * fx;
    const float ny = inv_r2 * fy;
    const float gx = nx * j;
    const float gy = ny * j;
    const float inv_grad_len = 1.0f / std::sqrt(gx * gx + gy * gy);
    const float f = 0.5f * inv_grad_len * ((fx * nx + fy * ny) - 1.0f);
    d = std::min(d, -f);
    d_inner = std::min(d_inner, -f);
  }
  const float outset = std::min(a[5], 0.0f);
  return std::clamp(scale * (std::min(d + outset, -d_inner) + bias), 0.0f,
                    1.0f);
}

// Calls `shade(x, y, coverage)` for each pixel of the mesh's triangles in
// `clip`, rasterized as Direct3D does (vertices snapped to 1/256 px, pixel
// centres, the top-left rule), the varyings interpolated over the snapped
// triangle (each a plane, a = c + (dadx * x + dady * y), in floats).
template <typename Shade>
void Rasterize(const std::array<Vertex, 36>& mesh,
               float r,
               float j,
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
        const int64_t px = static_cast<int64_t>(x) * 256 + 128;
        const int64_t py = static_cast<int64_t>(y) * 256 + 128;
        bool inside = true;
        for (int e = 0; e < 3 && inside; e++) {
          const int a = (e + 1) % 3;
          const int b = (e + 2) % 3;
          const int64_t w = ((sx[b] - sx[a]) * (py - sy[a]) -
                             (sy[b] - sy[a]) * (px - sx[a])) *
                            sign;
          if (w == 0) {
            // The top-left rule, in this orientation.
            const bool top = sy[a] == sy[b] &&
                             (sign > 0 ? sx[b] < sx[a] : sx[b] > sx[a]);
            const bool left = sign > 0 ? sy[b] < sy[a] : sy[b] > sy[a];
            inside = top || left;
          } else {
            inside = w > 0;
          }
        }
        if (!inside) {
          continue;
        }
        const float cx = static_cast<float>(x) + 0.5f;
        const float cy = static_cast<float>(y) + 0.5f;
        std::array<float, 6> attrs;
        for (int k = 0; k < 6; k++) {
          // The two slopes' terms summed first (task 79: the Tesla T4's
          // circle edges).
          attrs[k] = c[k] + (dadx[k] * cx + dady[k] * cy);
        }
        shade(x, y, Coverage(attrs, r, j));
      }
    }
  }
}

}  // namespace graphite_circle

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
          uint32_t* pixel = dst.writable_addr32(x, y);
          const uint32_t d = *pixel;
          auto over = [sa](int s, unsigned dc) {
            return static_cast<U8CPU>(
                s + (static_cast<int>(dc) * (255 - sa) + 127) / 255);
          };
          *pixel = SkPackARGB32(over(sa, SkGetPackedA32(d)),
                                over(texel(SkGetPackedR32(t)), SkGetPackedR32(d)),
                                over(texel(SkGetPackedG32(t)), SkGetPackedG32(d)),
                                over(texel(SkGetPackedB32(t)), SkGetPackedB32(d)));
        }
      }
      continue;
    }
    if (mask.fFormat == SkMask::kLCD16_Format) {
      // ClearType text on an opaque canvas (task 79, measured on a Tesla
      // T4): the 565 mask's channels are coverage (r / 31, g / 63, b / 31),
      // the colour and the destination mixed per channel (dual-source
      // blending's src * cov + dst * (1 - a * cov)), not Skia's 5-bit
      // integer blend.
      const float colour[4] = {ShaderColour(premul[0]), ShaderColour(premul[1]),
                               ShaderColour(premul[2]), ShaderColour(premul[3])};
      for (int y = r.fTop; y < r.fBottom; y++) {
        for (int x = r.fLeft; x < r.fRight; x++) {
          const uint16_t m = *mask.getAddrLCD16(x, y);
          if (!m) {
            continue;
          }
          const float cov[3] = {static_cast<float>(SkGetPackedR16(m)) / 31.0f,
                                static_cast<float>(SkGetPackedG16(m)) / 63.0f,
                                static_cast<float>(SkGetPackedB16(m)) / 31.0f};
          uint32_t* pixel = dst.writable_addr32(x, y);
          const uint32_t d = *pixel;
          // Each term rounds to nearest on its own (the closest fit: black
          // and white text exact, coloured text 96% of channels).
          auto mix = [](float s, float c, float a, unsigned dc) {
            const float src = std::nearbyint(s * c * 255.0f);
            const float rest = std::nearbyint(static_cast<float>(dc) *
                                              (1.0f - a * c));
            return static_cast<U8CPU>(std::clamp(src + rest, 0.0f, 255.0f));
          };
          *pixel = SkPackARGB32(
              mix(colour[3], cov[1], colour[3], SkGetPackedA32(d)),
              mix(colour[0], cov[0], colour[3], SkGetPackedR32(d)),
              mix(colour[1], cov[1], colour[3], SkGetPackedG32(d)),
              mix(colour[2], cov[2], colour[3], SkGetPackedB32(d)));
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
        uint32_t* pixel = dst.writable_addr32(x, y);
        const uint32_t d = *pixel;
        const int sa = src[3][m];
        auto over = [sa](int s, unsigned dc) {
          return static_cast<U8CPU>(
              s + (static_cast<int>(dc) * (255 - sa) + 127) / 255);
        };
        *pixel = SkPackARGB32(over(sa, SkGetPackedA32(d)),
                              over(src[0][m], SkGetPackedR32(d)),
                              over(src[1][m], SkGetPackedG32(d)),
                              over(src[2][m], SkGetPackedB32(d)));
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
  auto shade = [&](int x, int y, float coverage) {
      if (coverage <= 0) {
        return;
      }
      uint32_t* pixel = dst.writable_addr32(x, y);
      const uint32_t p = *pixel;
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
        *pixel = SkPackARGB32(out[3], out[0], out[1], out[2]);
        return;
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
        *pixel = SkPackARGB32(out[3], out[0], out[1], out[2]);
        return;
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
      *pixel = SkPackARGB32(out[3], out[0], out[1], out[2]);
  };

  // Graphite's filled circle: AnalyticRRectRenderStep's mesh (task 73).
  // Its strokes aren't modelled; they keep Ganesh's CircleOp below.
  if (Graphite() && !stroke) {
    const float local_radius = oval.width() / 2;
    graphite_circle::Rasterize(
        graphite_circle::Mesh({oval.centerX(), oval.centerY()}, local_radius,
                              ctm),
        local_radius, 1.0f / ctm.getScaleX(), clip.getBounds(), shade);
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
      shade(x, y, coverage);
    }
  }
  return true;
}

}  // namespace airside::text
