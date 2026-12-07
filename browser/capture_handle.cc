#include "tewaza/browser/capture_handle.h"

#include <cmath>

#include "base/compiler_specific.h"
#include "base/functional/bind.h"
#include "tewaza/browser/app.h"
#include "tewaza/browser/tab.h"
#include "tewaza/browser/tab_handle.h"
#include "third_party/skia/include/core/SkColorSpace.h"
#include "third_party/skia/modules/skcms/skcms.h"

namespace tewaza {

namespace {

// By the gamut alone: the display's profile comes as an ICC, close to but
// not exactly the named spaces, and with sRGB's transfer function.
tewaza_color_space_e ColorSpaceOf(const gfx::ColorSpace& space) {
  if (!space.IsValid()) {
    return TEWAZA_COLOR_SRGB;
  }
  sk_sp<SkColorSpace> sk = space.ToSkColorSpace();
  skcms_Matrix3x3 gamut;
  if (!sk || !sk->toXYZD50(&gamut)) {
    return TEWAZA_COLOR_OTHER;
  }
  auto near = [&](const skcms_Matrix3x3& named) {
    for (int r = 0; r < 3; ++r) {
      for (int c = 0; c < 3; ++c) {
        // SAFETY: 3x3.
        if (std::abs(UNSAFE_BUFFERS(gamut.vals[r][c] - named.vals[r][c])) >
            0.002f) {
          return false;
        }
      }
    }
    return true;
  };
  if (near(SkNamedGamut::kSRGB)) {
    return TEWAZA_COLOR_SRGB;
  }
  if (near(SkNamedGamut::kDisplayP3)) {
    return TEWAZA_COLOR_DISPLAY_P3;
  }
  return TEWAZA_COLOR_OTHER;
}

}  // namespace

CaptureHandle::CaptureHandle(TabHandle* tab,
                             const tewaza_capture_config_t& config)
    : tab_(tab), frame_cb_(config.frame), userdata_(config.userdata) {
  const int in_flight =
      config.in_flight == 0 ? 1 : static_cast<int>(config.in_flight);
  if (config.format == TEWAZA_FRAME_SKIA) {
    skia_ = std::make_unique<SkiaCapture>(
        tab->tab()->contents(), in_flight,
        base::BindRepeating(&CaptureHandle::OnSkiaMessage,
                            base::Unretained(this)));
  } else {
    capture_ = std::make_unique<FrameCapture>(
        tab->tab()->contents(), in_flight,
        base::BindRepeating(&CaptureHandle::OnFrame, base::Unretained(this)));
  }
}

CaptureHandle::~CaptureHandle() = default;

void CaptureHandle::Ack() {
  if (stopped_) {
    return;
  }
  if (capture_) {
    capture_->Ack();
  }
  if (skia_) {
    skia_->Ack();
  }
}

void CaptureHandle::Stop() {
  stopped_ = true;
}

void CaptureHandle::End() {
  stopped_ = true;
  App::Get()->Queue(base::BindOnce(
      [](tewaza_frame_cb frame, void* userdata) { frame(userdata, nullptr); },
      frame_cb_, userdata_.get()));
}

void CaptureHandle::OnFrame(const FrameCapture::Frame& frame) {
  if (stopped_) {
    return;
  }
  tewaza_frame_t out = {};
  out.number = frame.number;
  out.width = static_cast<uint32_t>(frame.size.width());
  out.height = static_cast<uint32_t>(frame.size.height());
  out.scale = frame.scale;
  out.dirty = {frame.dirty.x(), frame.dirty.y(), frame.dirty.width(),
               frame.dirty.height()};
  out.stride = static_cast<uint32_t>(frame.stride);
  out.pixels = frame.pixels.data();
  out.color_space = ColorSpaceOf(frame.color_space);
  frame_cb_(userdata_, &out);
}

void CaptureHandle::OnSkiaMessage(const SkiaCapture::Message& message) {
  if (stopped_) {
    return;
  }
  tewaza_frame_t out = {};
  out.number = message.number;
  out.width = static_cast<uint32_t>(message.size.width());
  out.height = static_cast<uint32_t>(message.size.height());
  out.scale = message.scale;
  out.data = message.bytes.data();
  out.size = message.bytes.size();
  frame_cb_(userdata_, &out);
}

}  // namespace tewaza
