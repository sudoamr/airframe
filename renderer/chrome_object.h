#ifndef AIRSIDE_RENDERER_CHROME_OBJECT_H_
#define AIRSIDE_RENDERER_CHROME_OBJECT_H_

#include "v8/include/v8-forward.h"

namespace content {
class RenderFrame;
}

namespace airframe {

// Installs `window.chrome` exactly as Google Chrome exposes it to web pages:
// chrome.app (as the extensions system installs it on normal pages), and
// chrome.csi / chrome.loadTimes (ported from chrome/renderer/loadtimes_bindings.cc).
// Shapes, descriptors, names, lengths, toString and errors match Chrome 158
// (measured with parity/collect.html).
void InstallChromeObject(content::RenderFrame* frame,
                         v8::Local<v8::Context> context,
                         bool main_world);

}  // namespace airframe

#endif  // AIRSIDE_RENDERER_CHROME_OBJECT_H_
