// airside_win_text (Linux, private experiment): gpu_text.h.

#include "airside/text/gpu_text.h"

#include "airside/text/gpu_text_flag.h"

namespace airside::text {

namespace {
constinit thread_local bool g_gpu_text_surface = false;
}  // namespace

ScopedGpuTextSurface::ScopedGpuTextSurface() : was_(g_gpu_text_surface) {
  g_gpu_text_surface = true;
}

ScopedGpuTextSurface::~ScopedGpuTextSurface() {
  g_gpu_text_surface = was_;
}

SkSurfaceProps GpuTextSurfaceProps(const SkSurfaceProps& props) {
  if (!g_gpu_text_surface) {
    return props;
  }
  return SkSurfaceProps(props.flags() | kGpuTextSurfaceFlag,
                        props.pixelGeometry(), props.textContrast(),
                        props.textGamma());
}

}  // namespace airside::text
