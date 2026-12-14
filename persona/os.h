// What a Windows build of Chrome answers where the answer is fixed when the
// browser is compiled, not read from the machine (task 72; airside_win_text
// only, private experiment): pages read these as "which OS is this binary
// for" (Clearcote's audit, fingerprint.com's agent). Header only, no deps.
//
//   * Windows' file-URL rules: new URL("C:/x") is file:///C:/x, not a URL of
//     scheme "c"; drive letters and UNC paths parse, canonicalize and
//     resolve as on Windows (the url library's WIN32 blocks, which run in
//     the persona: url_file.h's WindowsFileRules());
//   * Blob's {endings: "native"} writes CRLF (line_ending.cc's IS_WIN
//     branch);
//   * CompressionStream("gzip") stamps OS 10 (NTFS) in the header, as the
//     zlib of a Windows build does (zutil.h's OS_CODE).
//
// Each can go back to the Linux build's answer at run time
// (AIRSIDE_PERSONA_OFF=url,blob,gzip; ablate.h).

#ifndef AIRSIDE_PERSONA_OS_H_
#define AIRSIDE_PERSONA_OS_H_

#include <string>
#include <string_view>

#include "airside/text/buildflags.h"

namespace airside::persona {

#if BUILDFLAG(AIRSIDE_PERSONA_MAC)
// zlib's OS_CODE on Apple (19, measured with Chrome on macOS). The Mac
// persona's URL and Blob rules are Linux's (POSIX, as macOS's); only this
// one differs (task 75).
inline constexpr int kGzipOsCode = 19;
#else
// zlib's OS_CODE on Windows (RFC 1952: 10 is NTFS / Win32).
inline constexpr int kGzipOsCode = 10;
#endif

// `text` with every line break as CRLF, as Blink's
// InternalNormalizeLineEndingsToCrLf on Windows: CRLF stays, a lone CR or a
// lone LF becomes CRLF.
inline std::string ToCrLf(std::string_view text) {
  std::string out;
  out.reserve(text.size() + text.size() / 8);
  for (size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    if (c == '\r') {
      out += "\r\n";
      if (i + 1 < text.size() && text[i + 1] == '\n') {
        ++i;
      }
    } else if (c == '\n') {
      out += "\r\n";
    } else {
      out += c;
    }
  }
  return out;
}

}  // namespace airside::persona

#endif  // AIRSIDE_PERSONA_OS_H_
