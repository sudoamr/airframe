#ifndef TEWAZA_RENDERER_SKP_CAPTURE_AGENT_H_
#define TEWAZA_RENDERER_SKP_CAPTURE_AGENT_H_

#include "content/public/renderer/render_frame_observer.h"
#include "mojo/public/cpp/bindings/associated_receiver_set.h"
#include "tewaza/common/skp_capture.mojom.h"

namespace tewaza {

// Hands the browser a main frame's draw commands as Skia pictures: each
// composited layer's display list, with where it goes (docs/streaming.md).
// Debug only: made when the browser passes switches::kSkpCapture.
//
// The layer walk and the recording into SkPictures run on the main thread
// (a few ms, which a page could notice as a long task); serializing and
// PNG-encoding images run on a worker.
class SkpCaptureAgent : public content::RenderFrameObserver,
                        public mojom::SkpCapturer {
 public:
  // Makes one for `frame` if it's a main frame and the switch is on.
  static void MaybeCreate(content::RenderFrame* frame);

  SkpCaptureAgent(const SkpCaptureAgent&) = delete;
  SkpCaptureAgent& operator=(const SkpCaptureAgent&) = delete;

 private:
  explicit SkpCaptureAgent(content::RenderFrame* frame);
  ~SkpCaptureAgent() override;

  void Bind(mojo::PendingAssociatedReceiver<mojom::SkpCapturer> receiver);

  // content::RenderFrameObserver:
  void OnDestruct() override;

  // mojom::SkpCapturer:
  void Capture(CaptureCallback callback) override;

  mojo::AssociatedReceiverSet<mojom::SkpCapturer> receivers_;
};

}  // namespace tewaza

#endif  // TEWAZA_RENDERER_SKP_CAPTURE_AGENT_H_
