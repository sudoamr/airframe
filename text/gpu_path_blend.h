// airside_win_text (Linux, private experiment; README.md here): Skia's side
// of canvas paths drawn like Chrome on Windows' GPU canvas (Ganesh on an
// NVIDIA GPU). Built into Skia's core (skia/BUILD.gn); SkDraw::drawPath
// calls it, as it calls gpu_text_blend.h's circles.

#ifndef AIRSIDE_TEXT_GPU_PATH_BLEND_H_
#define AIRSIDE_TEXT_GPU_PATH_BLEND_H_

class SkMatrix;
class SkPaint;
class SkPath;
class SkPixmap;
class SkRasterClip;
class SkSurfaceProps;

namespace airside::text {

// Draws `path` as Ganesh does with its atlas path renderer, if `props` carry
// kGpuTextSurfaceFlag and the draw is one it knows: an anti-aliased fill of
// a path Ganesh gives that renderer (not convex, not a rect, oval or round
// rect, small enough for the atlas), in a solid colour, src-over or
// multiply, on an 8888 premul sRGB (or untagged) pixmap with a rect clip.
// Returns false otherwise; Skia's own scan converter draws it then.
bool DrawPathLikeGpu(const SkPixmap& dst,
                     const SkRasterClip& clip,
                     const SkSurfaceProps* props,
                     const SkMatrix& ctm,
                     const SkPath& path,
                     const SkPaint& paint);

}  // namespace airside::text

#endif  // AIRSIDE_TEXT_GPU_PATH_BLEND_H_
