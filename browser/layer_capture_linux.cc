#include "airside/browser/layer_capture.h"

namespace airframe {

// static
std::unique_ptr<LayerCapture> LayerCapture::Create(
    content::WebContents* contents,
    Callback callback) {
  return nullptr;  // a Mac's window server only
}

}  // namespace airframe
