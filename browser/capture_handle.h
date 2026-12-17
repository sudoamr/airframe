#ifndef AIRSIDE_BROWSER_CAPTURE_HANDLE_H_
#define AIRSIDE_BROWSER_CAPTURE_HANDLE_H_

#include <memory>

#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "airside/browser/frame_capture.h"
#include "airside/browser/layer_capture.h"
#include "airside/browser/skia_capture.h"
#include "airside/public/airframe.h"

// The C API's capture handle is the CaptureHandle (below).
struct airframe_capture_s {
 protected:
  airframe_capture_s() = default;
  ~airframe_capture_s() = default;
};

namespace airframe {

class TabHandle;

// A tab's frames streamed to the host (airframe_tab_capture_start): what
// public/airframe.h calls airframe_capture_t. BGRA frames come from a
// FrameCapture, Skia stream messages from a SkiaCapture, a Mac's layer from
// a LayerCapture. Its tab's handle owns it
// (TabHandle::StartCapture) until it is stopped or its tab closes.
class CaptureHandle : public airframe_capture_s {
 public:
  // `tab` is open.
  CaptureHandle(TabHandle* tab, const airframe_capture_config_t& config);
  CaptureHandle(const CaptureHandle&) = delete;
  CaptureHandle& operator=(const CaptureHandle&) = delete;
  ~CaptureHandle();

  static CaptureHandle* From(airframe_capture_t* capture) {
    return static_cast<CaptureHandle*>(capture);
  }
  airframe_capture_t* handle() { return this; }
  TabHandle* tab() { return tab_; }

  // airframe_capture_ack.
  void Ack();
  // No more frames: it was stopped.
  void Stop();
  // Its tab is going: no more frames, then the host's last one (NULL),
  // queued before tab.closed.
  void End();

 private:
  void Start(airframe_frame_format_e format, int in_flight, bool presented);
  void OnFrame(const FrameCapture::Frame& frame);
  void OnSkiaMessage(const SkiaCapture::Message& message);
  void OnLayer(const LayerCapture::Layer& layer);

  const raw_ptr<TabHandle> tab_;
  const airframe_frame_cb frame_cb_;
  const raw_ptr<void> userdata_;
  std::unique_ptr<FrameCapture> capture_;  // AIRFRAME_FRAME_BGRA
  std::unique_ptr<SkiaCapture> skia_;      // AIRFRAME_FRAME_SKIA
  std::unique_ptr<LayerCapture> layer_;    // AIRFRAME_FRAME_LAYER
  uint64_t layer_number_ = 0;
  bool stopped_ = false;
  base::WeakPtrFactory<CaptureHandle> weak_factory_{this};
};

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_CAPTURE_HANDLE_H_
