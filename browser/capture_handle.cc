#include "tewaza/browser/capture_handle.h"

#include "base/functional/bind.h"
#include "tewaza/browser/app.h"
#include "tewaza/browser/tab.h"
#include "tewaza/browser/tab_handle.h"

namespace tewaza {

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
