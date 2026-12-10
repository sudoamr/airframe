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
// `done` gets the PDF, or nullopt: the tab closed or isn't loaded, no
// snapshot came within 3 s, or the PDF would be over 4 MB.
using PixelsCallback = base::OnceCallback<void(int width, ImageCallback)>;
void TakeVectorShot(airframe_tab_t* tab,
                    PixelsCallback pixels,
                    ImageCallback done);

}  // namespace airside::server

#endif  // AIRSIDE_SERVER_VECTOR_SHOT_H_
