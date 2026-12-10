#ifndef AIRSIDE_BROWSER_LAYER_CAPTURE_H_
#define AIRSIDE_BROWSER_LAYER_CAPTURE_H_

#include <cstdint>
#include <memory>

#include "base/functional/callback.h"
#include "ui/gfx/geometry/size.h"

namespace content {
class WebContents;
}

namespace airframe {

// A tab's composited output as Core Animation has it, for a viewer on the
// same Mac to host (AIRFRAME_FRAME_LAYER): the id of the GPU process's
// CAContext that the tab's view shows (its CALayerHost), as Chrome's own
// window shows it. Another process hosts that id in a CALayerHost of its
// own and gets the page's pixels straight from the window server: nothing
// is copied or encoded, and the page can't tell.
//
// The id changes when the tab's view gets another compositor (a page in
// another renderer, the GPU process restarting): told again then, and
// when the page's size or scale changes. Checked at once and then a few
// times a second while it runs.
class LayerCapture {
 public:
  struct Layer {
    uint32_t context_id = 0;  // 0: nothing drawn yet
    gfx::Size size;           // device px
    float scale = 1;          // device px per DIP
  };
  using Callback = base::RepeatingCallback<void(const Layer&)>;

  // Null where there's no such thing (Linux).
  static std::unique_ptr<LayerCapture> Create(content::WebContents* contents,
                                              Callback callback);
  virtual ~LayerCapture() = default;
};

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_LAYER_CAPTURE_H_
