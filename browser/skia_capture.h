#ifndef TEWAZA_BROWSER_SKIA_CAPTURE_H_
#define TEWAZA_BROWSER_SKIA_CAPTURE_H_

#include <cstdint>

#include "base/containers/circular_deque.h"
#include "base/containers/span.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr_exclusion.h"
#include "base/memory/weak_ptr.h"
#include "content/public/browser/web_contents_observer.h"
#include "mojo/public/cpp/base/big_buffer.h"
#include "mojo/public/cpp/bindings/associated_remote.h"
#include "mojo/public/cpp/bindings/receiver.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "tewaza/common/skp_capture.mojom.h"
#include "ui/gfx/geometry/size.h"

namespace tewaza {

// A tab's draw commands as a live Skia stream (docs/streaming.md): its main
// frame's renderer sends them from its compositor thread as messages
// (common/skia_stream_format.h). The first message is a snapshot, and so is
// the first after the page moves to another renderer; then only what
// changed. Each message waits for an Ack of the ones before it (up to
// `in_flight` unacked); the renderer merges changes in the meantime, so a
// slow viewer gets fewer, larger updates. The page can't tell.
//
// Debug only, while SkpCaptureEnabled() (renderers serve it only then).
// Used by the C API's captures (TEWAZA_FRAME_SKIA).
class SkiaCapture : public content::WebContentsObserver,
                    public mojom::SkiaStreamClient {
 public:
  struct Message {
    uint64_t number = 0;  // counts up from 1 in each renderer's stream
    gfx::Size size;       // the viewport, device px
    float scale = 1;      // device px per CSS px
    // Lives on the stack for one callback, over the capture's own buffer.
    RAW_PTR_EXCLUSION base::span<const uint8_t> bytes;
  };
  // Runs from its own task, never from inside a call on this object. It
  // may delete the capture (or close its tab).
  using MessageCallback = base::RepeatingCallback<void(const Message& message)>;

  // `in_flight`: messages sent before an ack is needed (1-8).
  SkiaCapture(content::WebContents* contents,
              int in_flight,
              MessageCallback message);
  SkiaCapture(const SkiaCapture&) = delete;
  SkiaCapture& operator=(const SkiaCapture&) = delete;
  ~SkiaCapture() override;

  // A message arrived; the next may come.
  void Ack();

 private:
  // content::WebContentsObserver:
  void RenderFrameHostChanged(content::RenderFrameHost* old_host,
                              content::RenderFrameHost* new_host) override;
  void RenderViewReady() override;
  void WebContentsDestroyed() override;

  // mojom::SkiaStreamClient:
  void OnMessage(mojo_base::BigBuffer message) override;

  // Streams from the page's current main frame.
  void Start();
  void Deliver();

  const MessageCallback message_callback_;
  const int in_flight_;
  mojo::AssociatedRemote<mojom::SkpCapturer> capturer_;
  mojo::Receiver<mojom::SkiaStreamClient> client_{this};
  mojo::Remote<mojom::SkiaStreamControl> control_;
  base::circular_deque<mojo_base::BigBuffer> queue_;
  // Delivered and not acked: from this stream, and from earlier ones (whose
  // acks have nowhere to go).
  int unacked_ = 0;
  int unacked_earlier_ = 0;
  base::WeakPtrFactory<SkiaCapture> weak_factory_{this};
};

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_SKIA_CAPTURE_H_
