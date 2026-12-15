// airside_win_text (Linux, private experiment; README.md here): Skia's side
// of canvas text blended like Chrome on Windows' GPU canvas. Built into
// Skia's core (skia/BUILD.gn); SkDraw::paintMasks calls it.

#ifndef AIRSIDE_TEXT_GPU_TEXT_BLEND_H_
#define AIRSIDE_TEXT_GPU_TEXT_BLEND_H_

#include <array>
#include <cstdint>

#include "include/core/SkPixmap.h"
#include "include/core/SkPoint.h"
#include "src/core/SkZip.h"

class SkGlyph;
class SkMatrix;
class SkPaint;
class SkPath;
class SkPixmap;
class SkRasterClip;
struct SkArc;
struct SkIRect;
struct SkRect;
class SkSurfaceProps;

namespace airside::text {

// Draws the glyph masks as Ganesh on an NVIDIA GPU (Chrome on Windows' GPU
// canvas) does, if `props` carry kGpuTextSurfaceFlag and the draw is one it
// knows: A8, BW or colour (ARGB, emoji) masks, a solid colour, src-over, an
// 8888 premul sRGB (or untagged) pixmap, a rect clip. Returns false
// otherwise; Skia's own blitters draw it then.
bool BlendGlyphMasksLikeGpu(const SkPixmap& dst,
                            const SkRasterClip& clip,
                            const SkSurfaceProps* props,
                            SkZip<const SkGlyph*, SkPoint> glyphs,
                            const SkPaint& paint);

// Draws `path` as Ganesh on an NVIDIA GPU does if it's a circle Ganesh draws
// with its analytic circle op (GrOvalOpFactory's CircleOp: a filled or
// stroked circle, anti-aliased, under a scale and translate), in a solid
// colour, src-over or multiply, on a surface as above. Returns false
// otherwise.
bool DrawCircleLikeGpu(const SkPixmap& dst,
                       const SkRasterClip& clip,
                       const SkSurfaceProps* props,
                       const SkMatrix& ctm,
                       const SkPath& path,
                       const SkPaint& paint);

// Draws an anti-aliased rect fill that isn't pixel-aligned, or a rect
// stroke, as Chrome on Windows' Graphite does (AnalyticRRectRenderStep;
// task 79), in a solid colour, src-over, under a translate, on a surface
// as above. Returns false otherwise.
bool DrawRectAnalyticLikeGpu(const SkPixmap& dst,
                             const SkRasterClip& clip,
                             const SkSurfaceProps* props,
                             const SkMatrix& ctm,
                             const SkRect& rect,
                             const SkPaint& paint);

// Draws a circular arc (not a wedge, under 360 degrees), filled or stroked
// with butt or round caps, as Chrome on Windows' Graphite does
// (CircularArcRenderStep; task 79), in a solid colour, src-over, under a
// translate, into `dst` clipped to the rect `clip`. Returns false otherwise.
bool DrawArcLikeGpu(const SkPixmap& dst,
                    const SkIRect& clip,
                    const SkSurfaceProps& props,
                    const SkMatrix& ctm,
                    const SkArc& arc,
                    const SkPaint& paint);

// Draws a rect under a normal blur mask filter (canvas shadows) as Chrome
// on Windows' Graphite does (AnalyticBlurRenderStep; task 79), in a
// solid colour, src-over, under a translate. Returns false otherwise.
bool DrawRectBlurLikeGpu(const SkPixmap& dst,
                         const SkRasterClip& clip,
                         const SkSurfaceProps* props,
                         const SkMatrix& ctm,
                         const SkRect& rect,
                         const SkPaint& paint);

// Task 79: a pass's 4x MSAA samples (MsaaPass(), gpu_text_flag.h) for the
// pixmap `dst`: the four samples of pixel (x, y) as premultiplied 8888,
// loaded from the pixel when the pass starts or when something else drew
// it since (Skia's own drawing). nullptr when no MSAA pass is on.
uint32_t* MsaaSamples(const SkPixmap& dst, int x, int y);
// Writes pixel (x, y) as its samples resolve (the float mean, NVIDIA's
// float-to-8-bit rule).
void MsaaResolve(const SkPixmap& dst, int x, int y);

// The sample-mask value meaning "the pixel itself" (no MSAA pass).
inline constexpr unsigned kPixelCenter = 0x10;

// Applies `blend` (premultiplied 8888 in, out) to pixel (x, y), or, in an
// MSAA pass, to each sample in `mask` (bits 0-3) and resolves.
template <typename Blend>
void WriteSamples(const SkPixmap& dst, int x, int y, unsigned mask, Blend blend) {
  if (mask & kPixelCenter) {
    uint32_t* pixel = dst.writable_addr32(x, y);
    *pixel = blend(*pixel);
    return;
  }
  uint32_t* samples = MsaaSamples(dst, x, y);
  for (int i = 0; i < 4; i++) {
    if (mask & (1u << i)) {
      samples[i] = blend(samples[i]);
    }
  }
  MsaaResolve(dst, x, y);
}

// Whether a Direct3D triangle (vertices in 1/256 px, `sign` its winding)
// covers the point (px, py) in 1/256 px, with the top-left rule.
bool InsideTriangleD3D(const std::array<int64_t, 3>& sx,
                       const std::array<int64_t, 3>& sy,
                       int64_t sign,
                       int64_t px,
                       int64_t py);

// The sample mask a whole-pixel draw (aligned quads: glyphs, pixel-aligned
// rects) covers: every sample in an MSAA pass, else the pixel.
unsigned FullPixelMask();

}  // namespace airside::text

#endif  // AIRSIDE_TEXT_GPU_TEXT_BLEND_H_
