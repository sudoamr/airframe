// airside_win_text (Linux, private experiment; README.md here): Skia's side
// of canvas text blended like Chrome on Windows' GPU canvas. Built into
// Skia's core (skia/BUILD.gn); SkDraw::paintMasks calls it.

#ifndef AIRSIDE_TEXT_GPU_TEXT_BLEND_H_
#define AIRSIDE_TEXT_GPU_TEXT_BLEND_H_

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

}  // namespace airside::text

#endif  // AIRSIDE_TEXT_GPU_TEXT_BLEND_H_
