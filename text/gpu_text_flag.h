// airside_win_text (Linux, private experiment; README.md here): canvas text
// blended like Chrome on Windows' GPU canvas. Shared by Blink's side
// (gpu_text.h) and Skia's (gpu_text_blend.h); no dependencies.

#ifndef AIRSIDE_TEXT_GPU_TEXT_FLAG_H_
#define AIRSIDE_TEXT_GPU_TEXT_FLAG_H_

#include <cstdint>

namespace airside::text {

// An SkSurfaceProps flag bit, above Skia's own: the surface is a canvas
// Chrome on Windows would draw with the GPU, so Skia blends its text the
// way that GPU does (gpu_text_blend.cc).
inline constexpr uint32_t kGpuTextSurfaceFlag = 1u << 31;

}  // namespace airside::text

#endif  // AIRSIDE_TEXT_GPU_TEXT_FLAG_H_
