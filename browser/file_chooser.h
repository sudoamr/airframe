#ifndef TEWAZA_BROWSER_FILE_CHOOSER_H_
#define TEWAZA_BROWSER_FILE_CHOOSER_H_

#include "base/memory/scoped_refptr.h"
#include "third_party/blink/public/mojom/choosers/file_chooser.mojom-forward.h"

namespace base {
class FilePath;
}

namespace content {
class FileSelectListener;
class RenderFrameHost;
}  // namespace content

namespace tewaza {

class Tab;

// <input type=file> and the File System Access save dialog, as Chrome's
// FileSelectHelper (chrome/browser/file_select_helper.cc): only for a visible
// tab, folder uploads list every file and then ask Chrome's "Upload N files
// to this site?". The chooser is the tab's dialog (kind "file"); a person
// answers with paths, or in the tab's window with Chrome's own panel
// (ui::SelectFileDialog).
void RunFileChooser(Tab* tab,
                    content::RenderFrameHost* render_frame_host,
                    scoped_refptr<content::FileSelectListener> listener,
                    const blink::mojom::FileChooserParams& params);

// A folder dropped on <input webkitdirectory>: every file in it, no dialog.
void EnumerateDirectory(scoped_refptr<content::FileSelectListener> listener,
                        const base::FilePath& path);

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_FILE_CHOOSER_H_
