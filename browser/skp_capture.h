#ifndef AIRSIDE_BROWSER_SKP_CAPTURE_H_
#define AIRSIDE_BROWSER_SKP_CAPTURE_H_

#include <string>

#include "base/files/file_path.h"
#include "base/functional/callback.h"
#include "base/types/expected.h"
#include "base/values.h"

namespace content {
class WebContents;
}

namespace airframe {

// The Skia streaming spike (docs/streaming.md): a tab's draw commands as
// .skp files. Debug only, off unless the browser runs with
// AIRSIDE_SKP_CAPTURE=1; then the tab.capture_skp tool exists and renderers
// serve it (switches::kSkpCapture, renderer/skp_capture_agent.h).
bool SkpCaptureEnabled();

// Captures the main frame's composited layers into `dir` (made if needed;
// empty: <home>/Captures/skp-<time>):
// layer-<n>.skp per layer Skia draws, page.skp (all of them flattened into
// the viewport), capture.json (where each layer goes), and a screenshot of
// the same moment (screenshot.png, screenshot.jpg at quality 80) to compare
// with. `done` gets a summary, or why not.
void CaptureSkp(
    content::WebContents* contents,
    const base::FilePath& dir,
    base::OnceCallback<void(base::expected<base::Value, std::string>)> done);

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_SKP_CAPTURE_H_
