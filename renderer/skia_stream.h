#ifndef AIRSIDE_RENDERER_SKIA_STREAM_H_
#define AIRSIDE_RENDERER_SKIA_STREAM_H_

#include <stdint.h>

#include "mojo/public/cpp/bindings/pending_receiver.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "airside/common/skp_capture.mojom.h"

namespace cc {
class LayerTreeHost;
}

// Live streams of main frames' draw commands, from the renderer's
// compositor thread (docs/streaming.md, tap 2): cc tells us of every tree
// activation and drawn frame (patch 0012). There we only take refs to the
// layers' display lists, copy their placement and post; picture fragments,
// fonts and images are made on a worker. No script runs on the compositor
// thread and nothing here asks for a commit or a redraw, so a page can't
// tell. Installed in every renderer; with no stream running, cc's calls only
// note which compositors exist.
namespace airframe::skia_stream {

// Renderer main thread, before any compositor exists.
void Install();

// Main thread. Streams `host`'s frames (mojom::SkpCapturer::StartStream).
// The first message is a snapshot of what was drawn last.
void Start(cc::LayerTreeHost* host,
           mojo::PendingRemote<mojom::SkiaStreamClient> client,
           mojo::PendingReceiver<mojom::SkiaStreamControl> control,
           uint32_t in_flight);

// Main thread. Ends the streams of the host with this id (its frame went).
void StopAll(int host_id);

}  // namespace airframe::skia_stream

#endif  // AIRSIDE_RENDERER_SKIA_STREAM_H_
