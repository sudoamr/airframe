// airside_win_text (Linux, private experiment; README.md here): Skia's
// DirectWrite font manager on DWriteCore, over the Windows fonts only, as
// Chrome on Windows has it in a renderer.

#ifndef AIRSIDE_TEXT_WIN_TEXT_H_
#define AIRSIDE_TEXT_WIN_TEXT_H_

#include <string>

#include "third_party/skia/include/core/SkRefCnt.h"

class SkFontMgr;
class SkTypeface;

namespace airside::win_text {

// In the zygote, before the sandbox: loads DWriteCore, maps the Windows
// fonts ($AIRSIDE_WIN_FONTS, else winfonts/ beside the executable) and makes
// FontMgr() Skia's default font manager in every process forked from it.
void InitBeforeSandbox();

// The DirectWrite font manager over the Windows fonts. Made on first use.
sk_sp<SkFontMgr> FontMgr();

// @font-face src: local(): a face by its full or PostScript name, any case,
// as Chrome on Windows looks it up (font_unique_name_lookup_win.cc); null if
// no Windows font has that name.
sk_sp<SkTypeface> MatchUniqueName(const std::string& name);

}  // namespace airside::win_text

#endif  // AIRSIDE_TEXT_WIN_TEXT_H_
