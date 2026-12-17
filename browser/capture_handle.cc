#include "airside/browser/capture_handle.h"

#include <cmath>

#include "base/compiler_specific.h"
#include "base/functional/bind.h"
#include "airside/browser/app.h"
#include "airside/browser/tab.h"
#include "airside/browser/tab_handle.h"
#include "third_party/skia/include/core/SkColorSpace.h"
#include "third_party/skia/modules/skcms/skcms.h"

namespace airframe {

namespace {

// By the gamut alone: the display's profile comes as an ICC, close to but
// not exactly the named spaces, and with sRGB's transfer function.
airframe_color_space_e ColorSpaceOf(const gfx::ColorSpace& space) {
  if (!space.IsValid()) {
    return AIRFRAME_COLOR_SRGB;
  }
  sk_sp<SkColorSpace> sk = space.ToSkColorSpace();
  skcms_Matrix3x3 gamut;
  if (!sk || !sk->toXYZD50(&gamut)) {
    return AIRFRAME_COLOR_OTHER;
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
    return AIRFRAME_COLOR_SRGB;
  }
  if (near(SkNamedGamut::kDisplayP3)) {
    return AIRFRAME_COLOR_DISPLAY_P3;
  }
  return AIRFRAME_COLOR_OTHER;
}

}  // namespace

CaptureHandle::CaptureHandle(TabHandle* tab,
                             const airframe_capture_config_t& config)
    : tab_(tab), frame_cb_(config.frame), userdata_(config.userdata) {
  const int in_flight =
      config.in_flight == 0 ? 1 : static_cast<int>(config.in_flight);
  // The CAContext can still refer to the old raster-free frame. Hold the
  // first notification until Viz presents the real pixels. A navigation or
  // timeout must not prevent a persistent viewer from following later frames.
  tab->tab()->WhenPresented(base::BindOnce(&CaptureHandle::Start,
                                          weak_factory_.GetWeakPtr(),
                                          config.format, in_flight));
}

void CaptureHandle::Start(airframe_frame_format_e format, int in_flight,
                          bool /*presented*/) {
  if (stopped_) {
    return;
  }
  if (format == AIRFRAME_FRAME_LAYER) {
    layer_ = LayerCapture::Create(
        tab_->tab()->contents(),
        base::BindRepeating(&CaptureHandle::OnLayer, base::Unretained(this)));
  } else if (format == AIRFRAME_FRAME_SKIA) {
    skia_ = std::make_unique<SkiaCapture>(
        tab_->tab()->contents(), in_flight,
        base::BindRepeating(&CaptureHandle::OnSkiaMessage,
                            base::Unretained(this)));
  } else {
    capture_ = std::make_unique<FrameCapture>(
        tab_->tab()->contents(), in_flight,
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
      [](airframe_frame_cb frame, void* userdata) { frame(userdata, nullptr); },
      frame_cb_, userdata_.get()));
}

void CaptureHandle::OnFrame(const FrameCapture::Frame& frame) {
  if (stopped_) {
    return;
  }
  airframe_frame_t out = {};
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
  airframe_frame_t out = {};
  out.number = message.number;
  out.width = static_cast<uint32_t>(message.size.width());
  out.height = static_cast<uint32_t>(message.size.height());
  out.scale = message.scale;
  out.data = message.bytes.data();
  out.size = message.bytes.size();
  frame_cb_(userdata_, &out);
}

void CaptureHandle::OnLayer(const LayerCapture::Layer& layer) {
  if (stopped_) {
    return;
  }
  airframe_frame_t out = {};
  out.number = ++layer_number_;
  out.width = static_cast<uint32_t>(layer.size.width());
  out.height = static_cast<uint32_t>(layer.size.height());
  out.scale = layer.scale;
  out.layer_context = layer.context_id;
  frame_cb_(userdata_, &out);
}

}  // namespace airframe
