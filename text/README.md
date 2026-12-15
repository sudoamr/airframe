# Windows text on Linux (private experiment)

A Linux Airside that draws text (canvas and page) the way Chrome on Windows 11
does: Skia's own DirectWrite port (`SkFontMgr_win_dw`, `SkTypeface_win_dw`,
`SkScalerContext_win_dw`) running on DWriteCore (Microsoft's cross-platform
DirectWrite, via [libdwritecore](https://github.com/d4n3436/libdwritecore)),
with the Windows fonts only, and Blink taking its Windows font choices.
Task 67; the measuring stick is `~/projects/Airside/persona` (task 66). The
rest of what makes the build look like Windows is `../persona/README.md`.

Private: DWriteCore is a Microsoft binary and the fonts are Windows'. Neither
is in any repo; both are found at run time. Never ship this build.

## Build

GN args (`build/win_text.gni`), in their own out dir:

```gn
# out/LinuxWinText/args.gn
import("//airside/build/args/linux.gn")
airside_persona = "windows"                         # or airside_win_text = true
airside_dwritecore_dir = "/path/to/libdwritecore"   # its checkout
# The Windows persona's translated shaders (HLSL) and WebCodecs' AAC
# encoder in the GPU process (task 73):
angle_enable_hlsl = true
mojo_media_services = [ "video_decoder", "audio_encoder" ]
```

The persona also needs `script/apply-patches`' SwiftShader diffs
(`patches/third_party/`: NVIDIA's 8-bit colour rule, 2x and 8x
multisampling) and FFmpeg's AAC encoder.

```sh
third_party/depot_tools/autoninja -C out/LinuxWinText airside
```

Only libdwritecore's headers (`include/`) and its copy of DirectWrite's
fallback table (`cleartype/src/dwrite_fallback_table.h`) are read at build
time. With the arg off (every other build) nothing here is built and the
hooks compile to what they were.

## Run

Beside `airside-engine`, or where the environment says:

* `libdwritecore.so` (`$AIRSIDE_DWRITECORE`): libdwritecore's build
  (implementation embedded).
* `winfonts/` (`$AIRSIDE_WIN_FONTS`): the Windows fonts, and nothing else;
  they are the whole font list pages see. libdwritecore's
  `tools/winfonts.sh` (persona's `vm/fonts.sh`) fetches them.

The zygote loads both before the sandbox (`MainDelegate::ZygoteStarting`):
DWriteCore, and every font file mapped read-only. Renderers build their
font collection from those mappings, in memory, after the sandbox is up.

## What changes, all behind `BUILDFLAG(AIRSIDE_WIN_TEXT)`

* Skia (patch 0018): the DirectWrite port builds on Linux
  (`skia/BUILD.gn` `airside_win_text_dwrite`, the Win32 bits in `win/` and
  `win32.cc`); canvas and raster surface props get Windows' contrast 1.0 and
  sRGB gamma (`skia/ext/legacy_display_globals.cc`).
* Blink (patch 0019): `CreateSkFont`, render style, font metrics, family
  matching, synthetic bold and italic, fallback (Windows' curated table,
  then DirectWrite's), `local()` by full or PostScript name, web fonts,
  family aliases: the Windows code paths.
* Airside: the font manager (`win_text.cc`, with DirectWrite's own fallback
  table), Chrome on Windows' default fonts (`locale_settings_win.grd`), and
  `system-ui` as Segoe UI.
* Canvas text blended like Chrome on Windows' GPU canvas (patches 0020,
  0021; `gpu_text.h`, task 69). Windows draws a 2D canvas with Ganesh on
  the GPU unless it's willReadFrequently or read back too often; on NVIDIA
  the text shader's colour * coverage is stored to 8 bits with NVIDIA's
  rule, then blended src-over in whole numbers. Here such a canvas draws
  on the CPU in a surface marked for it (Blink, `gpu_text.cc`), and Skia
  hands its A8/BW glyph masks to `gpu_text_blend.cc`, which does that
  maths. Task 70 added colour glyphs (emoji) and circles (Ganesh's analytic
  circle op, src-over or multiply; patch 0026). Task 71 added whole-circle
  arcs (canvas `arc()` + `stroke()`, the same circle op) and the fills
  Ganesh gives its atlas path renderer (paths that aren't convex: 8x MSAA
  with Direct3D's sample pattern, `gpu_path_blend.cc`; patch 0029).
  Other canvases keep Skia's CPU blending, as on Windows. The rest of such
  a canvas is Skia's CPU raster, not NVIDIA's: convex paths, strokes of
  paths, partial arcs, rects, images, gradients, shadows. Circles are off
  by one level in some pixels: the GPU's own interpolation rounding
  (Mille's "triangle setup"), not measured here.
* Graphite on a Tesla T4 (task 79, measured against a real Chrome 159 on
  Windows Server 2025 + T4; `persona/tools/diag/` has each model in
  Python). Chrome 158 and later draw canvases with Graphite, not Ganesh,
  so these follow Graphite's render steps, rasterized as Direct3D does
  (1/256 px snapping, the top-left rule, the standard 4x sample pattern):
  * circles, round rects and rects not on pixel bounds:
    AnalyticRRectRenderStep (`graphite_rrect` in `gpu_text_blend.cc`);
  * partial arcs: CircularArcRenderStep (`graphite_arc`);
  * gradient-filled rects: Graphite's gradient shaders and 8x8 dither
    (`DrawRectLikeGpu` in `gpu_path_blend.cc`);
  * canvas shadows on rects: the legacy AnalyticBlurMask (Chrome sets
    `SK_SUPPORT_LEGACY_GRAPHITE_RRECT_BLUR`): an 8-bit integral table
    sampled with NVIDIA's 8-bit filtering weights (`DrawRectBlurLikeGpu`);
  * ClearType text: Dawn has no 565 textures, so the mask is widened to
    8888 (SkMasks' table) and blended by dual-source blending with
    NVIDIA's rounding;
  * path fills: tessellated wedges into 4x MSAA; stroked paths:
    TessellateStrokesRenderStep's triangle strips (`graphite_stroke`),
    each sample shaded once;
  * MSAA passes: a canvas flush with an anti-aliased path turns the whole
    flush into a 4x MSAA pass (patch 0063), so every draw in it writes
    samples and resolves as NVIDIA does.

  Hooks: patches 0062 (SkDraw rects and SkDevice arcs), 0063 (Blink's
  flush) and 0064 (blurred rects). Left: emoji texels and DirectWrite's
  diagonal edges (DWriteCore's rasterizer isn't Windows Server 2025's),
  WebGL's MSAA edge rounding, and three pixels a GPU transcendental away.
