// airside_win_text (Linux, private experiment; README.md here): Blink's side
// of canvas text blended like Chrome on Windows' GPU canvas.
//
// Chrome on Windows draws a 2D canvas with the GPU (Ganesh, on NVIDIA in the
// common case) unless it's willReadFrequently or read back too often. Here
// such a canvas draws on the CPU instead, in a surface marked with
// kGpuTextSurfaceFlag, and Skia blends its text as that GPU would
// (gpu_text_blend.cc). Canvases Windows draws on the CPU keep Skia's CPU
// blending, as there.

#ifndef AIRSIDE_TEXT_GPU_TEXT_H_
#define AIRSIDE_TEXT_GPU_TEXT_H_

#include "third_party/skia/include/core/SkSurfaceProps.h"

namespace airside::text {

// While one is alive, GpuTextSurfaceProps() on this thread marks the props.
class ScopedGpuTextSurface {
 public:
  ScopedGpuTextSurface();
  ScopedGpuTextSurface(const ScopedGpuTextSurface&) = delete;
  ScopedGpuTextSurface& operator=(const ScopedGpuTextSurface&) = delete;
  ~ScopedGpuTextSurface();

 private:
  const bool was_;
};

// `props`, with kGpuTextSurfaceFlag added inside a ScopedGpuTextSurface.
SkSurfaceProps GpuTextSurfaceProps(const SkSurfaceProps& props);

}  // namespace airside::text

#endif  // AIRSIDE_TEXT_GPU_TEXT_H_
