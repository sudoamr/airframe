#ifndef AIRSIDE_BROWSER_FRAME_CAPTURE_H_
#define AIRSIDE_BROWSER_FRAME_CAPTURE_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/containers/span.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr_exclusion.h"
#include "base/memory/weak_ptr.h"
#include "components/viz/host/client_frame_sink_video_capturer.h"
#include "content/public/browser/web_contents_observer.h"
#include "ui/gfx/color_space.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/size.h"

namespace airframe {

// A tab's frames as BGRA pixels, as Chrome's tab capture and DevTools'
// screencast get them (viz::FrameSinkVideoCapturer): only when something
// changed, with the changed rectangle. The page can't tell it is watched.
// Each frame waits for an Ack of the ones before it (up to `in_flight`
// unacked); changes in the meantime merge, so a slow viewer gets fewer,
// larger updates, never a backlog. The first frame is the whole page.
//
// Used by the C API's captures (airframe_tab_capture_start), which the
// server's /stream (server/tab_stream.h) runs on.
class FrameCapture : public content::WebContentsObserver,
                     public viz::mojom::FrameSinkVideoConsumer {
 public:
  struct Frame {
    uint64_t number = 0;  // counts up from 1
    gfx::Size size;       // device px
    float scale = 1;      // device px per CSS px
    gfx::Rect dirty;      // what changed since the last frame
    size_t stride = 0;    // bytes per row of `pixels`
    // What the pixels are in: the display's (Display P3 on recent Macs).
    gfx::ColorSpace color_space;
    // The whole frame. Lives on the stack for one callback, over the
    // capture's own buffer: nothing to protect.
    RAW_PTR_EXCLUSION base::span<const uint8_t> pixels;
  };
  // Runs from its own task, never from inside a call on this object. It
  // may delete the capture (or close its tab).
  using FrameCallback = base::RepeatingCallback<void(const Frame& frame)>;

  // `in_flight`: frames sent before an ack is needed (1-8).
  FrameCapture(content::WebContents* contents,
               int in_flight,
               FrameCallback frame);
  FrameCapture(const FrameCapture&) = delete;
  FrameCapture& operator=(const FrameCapture&) = delete;
  ~FrameCapture() override;

  // A frame arrived; the next may come.
  void Ack();

 private:
  // content::WebContentsObserver:
  void RenderFrameHostChanged(content::RenderFrameHost* old_host,
                              content::RenderFrameHost* new_host) override;
  void RenderViewReady() override;
  void WebContentsDestroyed() override;

  // viz::mojom::FrameSinkVideoConsumer:
  void OnFrameCaptured(
      media::mojom::VideoBufferHandlePtr data,
      media::mojom::VideoFrameInfoPtr info,
      const gfx::Rect& content_rect,
      mojo::PendingRemote<viz::mojom::FrameSinkVideoConsumerFrameCallbacks>
          callbacks) override;
  void OnNewCaptureVersion(
      const media::CaptureVersion& capture_version) override {}
  void OnFrameWithEmptyRegionCapture() override {}
  void OnStopped() override {}
  void OnLog(const std::string& message) override {}

  // Captures the page's current view (it changes on cross-site
  // navigations).
  void Start();
  void ScheduleSend();
  void MaybeSend();

  const FrameCallback frame_callback_;
  const int in_flight_max_;
  std::unique_ptr<viz::ClientFrameSinkVideoCapturer> capturer_;
  // The page as last captured (BGRA, frame_size_), and what changed in it
  // since the last frame sent.
  std::vector<uint8_t> frame_;
  gfx::Size frame_size_;
  gfx::ColorSpace color_space_;
  gfx::Rect dirty_;
  std::optional<int> last_counter_;
  uint64_t number_ = 0;
  int in_flight_ = 0;
  bool send_pending_ = false;
  base::WeakPtrFactory<FrameCapture> weak_factory_{this};
};

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_FRAME_CAPTURE_H_
