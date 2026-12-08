#ifndef AIRSIDE_BROWSER_CLIPBOARD_H_
#define AIRSIDE_BROWSER_CLIPBOARD_H_

#include <string>

#include "base/values.h"
#include "content/public/browser/clipboard_types.h"

namespace content {
class WebContents;
}  // namespace content

namespace ui {
class ClipboardFormatType;
struct ClipboardMetadata;
}  // namespace ui

namespace airframe {

// The clipboard pages here copy to and paste from (public/airframe.h,
// "Clipboard"). Never the person's: on a Mac it is a pasteboard of the
// lib's own, which Chrome's clipboard code uses as it would the general
// one (so pages see Chrome's formats); on Linux it is Chrome's in-memory
// clipboard. On top of it each profile has its own: what a page copies is
// its profile's, and a page pastes only what its own profile copied (the
// clipboard keeps the last copy; a profile that didn't make it gets its own
// last copy instead).

// At startup, before anything uses the clipboard; and at the end.
void InstallClipboard();
void ShutdownClipboard();

// BrowserClient's clipboard hooks: a page copies `data` (one format of a
// copy), or pastes `data` (what the clipboard holds of one format), which
// becomes what its profile copied last.
void OnClipboardCopy(const content::ClipboardEndpoint& source,
                     const ui::ClipboardFormatType& type,
                     const content::ClipboardPasteData& data);
void OnClipboardPaste(const content::ClipboardEndpoint& destination,
                      const ui::ClipboardMetadata& metadata,
                      content::ClipboardPasteData& data);

// Puts `text` on the clipboard for `contents`' profile. `copied`: it is a
// copy out of the page (Copy Link Address), which its tab reports
// (tab.copied); not for text pasted in.
void WriteClipboardText(content::WebContents* contents,
                        const std::u16string& text,
                        bool copied = true);

// What `contents`' profile copied last: {"text", "html", "png" (base64)},
// each only if there.
base::DictValue ReadClipboard(content::WebContents* contents);

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_CLIPBOARD_H_
