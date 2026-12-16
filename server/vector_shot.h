#ifndef AIRSIDE_SERVER_VECTOR_SHOT_H_
#define AIRSIDE_SERVER_VECTOR_SHOT_H_

#include <stdint.h>

#include <optional>
#include <vector>

#include "base/functional/callback.h"
#include "airside/public/airframe.h"
#include "airside/server/request_handler.h"

namespace airside::server {

// A page as a small PDF, for a board's cards (boards.h): sharp at any size.
//
// One snapshot of the tab's Skia stream (AIRFRAME_FRAME_SKIA: the page's
// layers and draw commands, recorded on the compositor thread, as a
// phone's viewer gets them; the page can't tell), replayed on a worker
// into Skia's PDF writer (common/skia_stream_replay.h): text and shapes
// stay vector (fonts subset), opaque images go in as JPEG. Areas Skia
// doesn't draw (video, canvas, WebGL) are filled from the page's last
// frame, which `pixels` gets (a JPEG `width` device px wide; nullopt: left
// out). The page is CSS px in points.
//
// The same replay produces a small JPEG, even if the PDF exceeds 4 MB.
// Both may be absent if the tab closed or no snapshot came within 3 s.
using PreviewImage = std::optional<std::vector<uint8_t>>;
struct PagePreview {
  PreviewImage pdf;
  PreviewImage jpeg;
};
using PreviewCallback = base::OnceCallback<void(PagePreview)>;
using PixelsCallback = base::OnceCallback<void(int width, ImageCallback)>;
void TakeVectorShot(airframe_tab_t* tab,
                    PixelsCallback pixels,
                    PreviewCallback done);

}  // namespace airside::server

#endif  // AIRSIDE_SERVER_VECTOR_SHOT_H_
