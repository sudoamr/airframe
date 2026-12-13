// airside_win_text (Linux, private experiment): gpu_text.h.

#include "airside/text/gpu_text.h"

#include "airside/persona/ablate.h"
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
  // AIRSIDE_PERSONA_OFF=blend (task 72): such a canvas stays on the CPU, but
  // blends with Skia's own maths, not the GPU's (ablate.h).
  if (!g_gpu_text_surface || airside::persona::Off("blend")) {
    return props;
  }
  return SkSurfaceProps(props.flags() | kGpuTextSurfaceFlag,
                        props.pixelGeometry(), props.textContrast(),
                        props.textGamma());
}

}  // namespace airside::text
