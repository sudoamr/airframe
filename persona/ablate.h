// The Windows persona's ablation switches (task 71; airside_win_text only,
// private experiment): turn single persona surfaces back to what the Linux
// build shows, at run time, to find which one a detector reacts to.
//
//   AIRSIDE_PERSONA_OFF=ua,webgl,...   the surfaces to turn off (or "all"):
//     ua       User-Agent, client hints, navigator.platform (Linux's)
//     webgl    WebGL's vendor/renderer, limits, precisions, extension list
//              (SwiftShader's own)
//     canvas   2D canvases on the GPU (SwiftShader), not the CPU with the
//              GPU's text and circle blend
//     raster   glyphs, metrics and hinting from Skia's FreeType port over the
//              same Windows fonts, not DirectWrite (which still matches
//              them; Blink keeps its Windows choices) (task 72)
//     blend    those CPU canvases blend text, emoji, circles and path fills
//              with Skia's CPU maths, not the GPU's (task 72)
//     screen   the work area (no taskbar) and the window (not maximized)
//     voices   no Microsoft voices
//     colors   Chrome's CSS system colors, not Windows 11's
//     pointer  no mouse (pointer: none)
//     theme    Linux's UA sheet (linux.css), Highlight and font: menu /
//              status-bar / small-caption (task 72)
//     url      new URL("C:/x") has the scheme "c" (os.h; task 72)
//     blob     Blob's {endings: "native"} writes LF
//     gzip     CompressionStream("gzip") stamps OS 3 (Unix)
//     audio    this host's audio devices (none on a server), not a Windows
//              PC's speakers and microphone at 48 kHz
//     media    WebCodecs' prefer-hardware answers are this host's (none),
//              not the NVIDIA decoder's mediaCapabilities claims
//   AIRSIDE_PERSONA_CORES=<n>, AIRSIDE_PERSONA_MEMORY=<gb>: what
//     navigator.hardwareConcurrency and deviceMemory say.
//   AIRSIDE_PERSONA_SWITCHES="--a --b=c": more Chromium switches.
//   AIRSIDE_PERSONA_PLATFORM_VERSION=15.0.0: another Windows release in the
//     client hints (15.0.0 is Windows 11 23H2).
//
// Read from the environment, which every process inherits from the server.
// Header only (Blink, ui and //airside include it).

#ifndef AIRSIDE_PERSONA_ABLATE_H_
#define AIRSIDE_PERSONA_ABLATE_H_

#include <stdlib.h>

#include <string>
#include <string_view>

namespace airside::persona {

// Whether AIRSIDE_PERSONA_OFF names `surface` (or is "all").
inline bool Off(std::string_view surface) {
  const char* env = getenv("AIRSIDE_PERSONA_OFF");
  if (!env || !*env) {
    return false;
  }
  const std::string list = "," + std::string(env) + ",";
  return list == ",all," ||
         list.find("," + std::string(surface) + ",") != std::string::npos;
}

// AIRSIDE_PERSONA_<name> as a positive number, or 0 if unset.
inline int Number(const char* env_name) {
  const char* env = getenv(env_name);
  const int n = env ? atoi(env) : 0;
  return n > 0 ? n : 0;
}

}  // namespace airside::persona

#endif  // AIRSIDE_PERSONA_ABLATE_H_
