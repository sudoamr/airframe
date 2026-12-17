#ifndef AIRSIDE_RENDERER_SKP_CAPTURE_AGENT_H_
#define AIRSIDE_RENDERER_SKP_CAPTURE_AGENT_H_

#include <set>

#include "base/time/time.h"

#include "content/public/renderer/render_frame_observer.h"
#include "mojo/public/cpp/bindings/associated_receiver_set.h"
#include "airside/common/skp_capture.mojom.h"

namespace cc {
class LayerTreeHost;
}

namespace airframe {

// Hands the browser a main frame's draw commands as Skia pictures: each
// composited layer's display list, with where it goes (docs/streaming.md).
// Made for every main frame.
//
// Capture(), debug only (when the browser passes switches::kSkpCapture,
// else it answers null): the layer walk and the recording into SkPictures run on the
// main thread (a few ms, which a page could notice as a long task);
// serializing and PNG-encoding images run on a worker.
//
// StartStream(): a live stream from the compositor thread
// (renderer/skia_stream.h); the main thread only starts it.
class SkpCaptureAgent : public content::RenderFrameObserver,
                        public mojom::SkpCapturer {
 public:
  // Makes one for `frame` if it's a main frame.
  static void MaybeCreate(content::RenderFrame* frame);

  SkpCaptureAgent(const SkpCaptureAgent&) = delete;
  SkpCaptureAgent& operator=(const SkpCaptureAgent&) = delete;

 private:
  explicit SkpCaptureAgent(content::RenderFrame* frame);
  ~SkpCaptureAgent() override;

  cc::LayerTreeHost* Compositor();
  void Bind(mojo::PendingAssociatedReceiver<mojom::SkpCapturer> receiver);

  // content::RenderFrameObserver:
  void OnDestruct() override;

  // mojom::SkpCapturer:
  void Capture(CaptureCallback callback) override;
  void SetRasterPolicy(bool viewport_only, bool defer_raster) override;
  void Present(PresentCallback callback) override;
  void RedrawAfterCopy() override;
  void SampleHeap() override;
  void ReclaimIdleMemory() override;
  void StartStream(mojo::PendingRemote<mojom::SkiaStreamClient> client,
                   mojo::PendingReceiver<mojom::SkiaStreamControl> control,
                   uint32_t in_flight) override;

  mojo::AssociatedReceiverSet<mojom::SkpCapturer> receivers_;
  // The compositors this frame streamed from (their streams end with it).
  std::set<int> stream_hosts_;
  base::TimeTicks sampled_at_;
  uint64_t allocated_bytes_ = 0;
};

}  // namespace airframe

#endif  // AIRSIDE_RENDERER_SKP_CAPTURE_AGENT_H_
