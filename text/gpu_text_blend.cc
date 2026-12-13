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

#include "airside/text/gpu_text_blend.h"

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <cstdint>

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
  const int q = static_cast<int>(std::floor(4096.0f * v));
  return static_cast<uint8_t>((255 * q + 2047) >> 12);
}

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
        format != SkMask::kARGB32_Format) {
      return false;
    }
  }

  // The vertex colour, then src[k][m]: channel k (R, G, B, A) of colour *
  // coverage m as the GPU stores it.
  const SkColor4f c = paint.getColor4f();
  const std::array<float, 4> premul = {c.fR * c.fA, c.fG * c.fA, c.fB * c.fA,
                                       c.fA};
  std::array<std::array<uint8_t, 256>, 4> src;
  for (int k = 0; k < 4; k++) {
    const float v = std::clamp(premul[k] * 255.0f + 0.5f, 0.0f, 255.0f);
    const float colour = static_cast<float>(static_cast<uint8_t>(v)) / 255.0f;
    for (int m = 0; m < 256; m++) {
      src[k][m] = GpuByte(colour * (static_cast<float>(m) / 255.0f));
    }
  }

  // Colour glyphs: the vertex colour is the paint's alpha in every channel
  // (AtlasTextOp's calculate_colors), as unorm8.
  const float vertex_alpha =
      static_cast<float>(static_cast<uint8_t>(
          std::clamp(c.fA * 255.0f + 0.5f, 0.0f, 255.0f))) /
      255.0f;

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

  // The vertex colour (premultiplied, unorm8).
  const SkColor4f c = paint.getColor4f();
  const std::array<float, 4> premul = {c.fR * c.fA, c.fG * c.fA, c.fB * c.fA,
                                       c.fA};
  std::array<float, 4> colour;
  for (int k = 0; k < 4; k++) {
    colour[k] = static_cast<float>(static_cast<uint8_t>(std::clamp(
                    premul[k] * 255.0f + 0.5f, 0.0f, 255.0f))) /
                255.0f;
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
      if (coverage <= 0) {
        continue;
      }
      uint32_t* pixel = dst.writable_addr32(x, y);
      const uint32_t p = *pixel;
      const std::array<unsigned, 4> dst_bytes = {
          SkGetPackedR32(p), SkGetPackedG32(p), SkGetPackedB32(p),
          SkGetPackedA32(p)};
      std::array<uint8_t, 4> out;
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
    }
  }
  return true;
}

}  // namespace airside::text
