# The Windows persona (private experiment)

A Linux Airside built with `airside_win_text` (`../text/README.md`) says it
is Chrome 159 on Windows 11 24H2 (x64) with an NVIDIA GeForce RTX 2060
(Turing; the RTX 3060 until task 79), and
pages see a coherent Windows machine: the text drawn as Windows draws it
(`../text`), and everything else a page can read about the OS. Task 70;
the live checks and their results are in `~/projects/Airside/persona`
(`live/`, `notes/results/70/`).

Natively in C++, behind the same build flag (`BUILDFLAG(AIRSIDE_WIN_TEXT)`),
never script injection. With the flag off nothing here is built and every
hook compiles to what it was.

## What says Windows

The values are in `windows.h` and `webgl.h` (constants, no deps). Where they
were measured on real Windows machines (Chrome 153 on Windows 11 24H2 with
NVIDIA and Intel GPUs, public captures), the header says so.

* User-Agent and client hints (`browser/browser_client.cc`): `Windows NT
  10.0; Win64; x64`; `Sec-CH-UA-Platform: "Windows"`, platform version
  19.0.0, architecture x86, bitness 64.
* `navigator.platform` "Win32" (Blink, patch 0022).
* The screen's work area loses Windows 11's 48 px taskbar
  (`browser/screen_linux.cc`); Chrome's window is maximized in it, the page
  below 87 px of tabs and toolbar (`browser/tab_window_linux.cc`).
* A mouse: `pointer: fine`, `hover: hover` (`browser_client.cc`).
* CSS system colors: Windows 11's in light mode (`browser_main_parts_linux.cc`),
  `Highlight` from the color provider as `LayoutThemeWin` (patch 0022), no
  `linux.css` UA sheet; `font: menu | status-bar | small-caption` is Segoe UI
  12px (patch 0022).
* Default fonts: Chrome on Windows' (`locale_settings_win.grd`, the Windows
  per-script prefs, Consolas for monospace as with ClearType on;
  `build/gen_font_defaults.py`).
* Speech voices: the Microsoft voices of the install's display language
  before Chrome's Google voices (`browser/google_voices_linux.cc`).
* Web Bluetooth's `navigator.bluetooth` (on in Chrome on Windows;
  `renderer/renderer_client.cc`).
* WebGL (patch 0023): the unmasked vendor and renderer of ANGLE on Direct3D
  11 with NVIDIA, its limits, its shader precisions and its extension list
  (less the four SwiftShader can't do; KHR_parallel_shader_compile is
  ANGLE's own, asked for in the GPU process). Drawing is SwiftShader's, with
  NVIDIA's float-to-8-bit rule and full-precision sin/cos
  (`patches/third_party/swiftshader-nvidia-unorm8.patch`: SwiftShader isn't
  in the airside branch): the measured WebGL scene is byte for byte
  NVIDIA's.
* Media (patch 0025): HEVC Main/Main 10 playable (canPlayType "probably"),
  `mediaCapabilities` power-efficient where NVIDIA's decoder is (H.264, HEVC,
  VP9, AV1).
* WebGPU's `preferredCanvasFormat` is Windows' `bgra8unorm` (patch 0023).
* WebGPU (patch 0028, `webgpu.h`): an adapter, as Chrome on Windows with an
  NVIDIA card always has (with none, fingerprint.com says "virtual
  machine"). The GPU process gives WebGPU SwiftShader's Vulkan adapter
  (safe APIs only; canvases copied through ANGLE's SwiftShader), and Blink
  presents it as the persona's: `nvidia`/`ampere`, not a fallback adapter,
  the measured features and limits. A page asking for more than SwiftShader
  has gets what SwiftShader can do, while the device reports what was asked;
  `shader-f16` and other features SwiftShader lacks fail when a shader uses
  them, and `subgroupSize` in a shader is SwiftShader's. Pixels are
  SwiftShader's with NVIDIA's float-to-8-bit rule (as WebGL's).
* The keyboard layout map (patch 0024).
* Answers a Windows build compiles in (patch 0030, `os.h`, task 72):
  Windows' file-URL rules (`new URL("C:/x")` is `file:///C:/x`; drive
  letters and UNC paths as the url library's WIN32 blocks do them), Blob's `{endings: "native"}` writes CRLF, CompressionStream's
  gzip header names OS 10 (NTFS). A Linux binary gives `c:`, LF and 3
  whatever it claims; fingerprint.com's agent reads the URL one, and it
  alone set its tampering anomaly score to 1.
* Audio (patch 0031, `persona_audio_manager.cc`): a stock Windows 11 PC's
  speakers and microphone (one audio input, one audio output before
  permission, Realtek names and one group after) and its shared-mode
  format, 48 kHz with 10 ms buffers (AudioContext sampleRate 48000,
  baseLatency 0.01). Sound goes nowhere; the microphone is silent.
* WebGL's persona renderer string and line/point ranges still make their
  GPU-process round trip (patch 0032), so they take as long as in Chrome.
* WebCodecs' `isConfigSupported` with prefer-hardware follows the NVIDIA
  decoder rule mediaCapabilities' `powerEfficient` uses (patch 0033); such
  a decoder decodes in software here.
* Canvas (patch 0026, `../text/gpu_text_blend.cc`): besides text, colour
  glyphs (emoji) and circles drawn as Chrome on Windows' GPU canvas draws
  them on NVIDIA.
* Task 79:
  * WebGL multisampling as Direct3D 11 on NVIDIA: 2x, 4x and 8x
    (MAX_SAMPLES 8, RGBA8 [8, 4, 2]), each really drawn with that many
    samples at the standard positions
    (`patches/third_party/swiftshader-samples-8x.patch`). With 8x offered
    but backed by 4x (task 73), fingerprint.com said "virtual machine".
  * Every extension NVIDIA's list has comes with its object, the ones
    SwiftShader lacks included (WEBGL_blend_func_extended with one
    dual-source draw buffer; WebGL 2's EXT_render_snorm, EXT_texture_norm16,
    WEBGL_provoking_vertex). Using them fails.
  * WebRTC lists the NVIDIA card's Media Foundation codecs
    (`webrtc_windows.h`: NVENC H.264 High 5.1 and H.265 Main/Main 10 6.0 as
    a Tesla T4 lists them; NVDEC H.264 High and H.265 Main/Main 10). Sending
    them would fail.
  * A typical RTX 2060 desktop's CPU and memory (`windows.h`): 12 threads,
    16 GB (hardwareConcurrency, deviceMemory, the Device-Memory hint, the
    high CPU tier, V8's heap limit 4395630592).
  * Classic scroll bars (15 px of layout width), not Airside's overlay ones.
  * Shared and service workers get the page's languages (both personas).
  * A real reference (Chrome 159, Windows Server 2025, Tesla T4;
    `~/projects/Airside/persona/notes/refs/windows`, task 77's capture page):
    the canvas rules depend on the NVIDIA generation (the T4 and the public
    RTX 5060 Ti differ), so the persona now claims the T4's generation and
    follows it: readback unpremultiplies as c * (1 / a) with NVIDIA's
    float-to-8-bit rule (reads of 64x64 px and up), ClearType text on opaque
    canvases mixes the 565 mask in float, stroked paths use the fills' 4x
    MSAA, WebGL resolves MSAA as the float mean with NVIDIA's rule and snaps
    vertices to 1/256 px (`patches/third_party/swiftshader-snap-resolve.patch`;
    SUBPIXEL_BITS still reads 4), formats list 1x, Turing's codecs (NVENC
    H.264 High 5.1, H.265 Main/Main 10; no AV1 decode), WebGPU `turing`.
    176 of the 361 capture images are equal to the T4's; the rest are listed
    in the task 79 report.
  * Not changed, checked: FingerprintJS' audio value is already every real
    Windows x86 Chrome's (124.04347776696522; same CPU, same maths); no
    camera (desktops have none); Widevine answers as Windows with the CDM
    in the home; Wasm relaxed SIMD is x86's own.

## Ablation switches (task 71)

`ablate.h`: run-time environment switches that turn single surfaces back to
the Linux build's (`AIRSIDE_PERSONA_OFF=ua,webgl,canvas,webgpu,...`, cores,
memory, extra Chromium switches), to find which one a detector reacts to.
Patch 0027 and the hooks here; unset, nothing changes. Task 72 added
`url`, `blob`, `gzip`, `audio`, `media`, `theme` (patch 0034), `raster`
(FreeType over the same Windows fonts, `../text/win_text.cc`) and `blend`
(Skia's CPU blend on the GPU-style canvases); `AIRSIDE_WIN_FONTS` swaps the
font set. The runs are in `~/projects/Airside/persona` (`live/ablate.sh`,
`notes/results/71/`, `notes/results/72/`). Later: `glcaps`, `hlsl`,
`graphite` (task 73); `glcaps-limits`, `glcaps-attach`, `glcaps-samples`
(one part of `glcaps` each), `glcaps-8x1` (8x drawn with one sample),
`webrtc`, `scrollbars`, `workerlangs`, `heap`, `cores` (task 79).

## Not covered

What the VM or the host gives away is not the persona's: the TCP/IP stack's
OS (a server's), the disk size behind the storage quota. Still Linux or
SwiftShader underneath: task 73 gave WebCodecs an AAC encoder, HLSL
translated shaders and the D3D11 limits in the shader linker. WebRTC gets
no server-reflexive candidate when the proxy can't relay UDP. The exit's
TCP stack is its own (fingerprint.com's `os_mismatch` when it isn't
Windows'). The reports of tasks 70-73 and 79 list what's left.

## The Mac persona (task 75)

`airside_persona = "mac"` (GN, `build/win_text.gni`; `airside_win_text` is
the Windows one, `BUILDFLAG(AIRSIDE_PERSONA)` either) makes the Linux build
say it is Chrome 159 on a 16" MacBook Pro, Apple M1 Pro, macOS 27.2.1. Every
value was measured with Chrome on that Mac (`~/projects/Airside/persona`,
`notes/results/75/ref`). `platform.h` picks `mac.h` or `windows.h`;
`webgl.h` and `webgpu.h` hold both personas' values.

* UA `Macintosh; Intel Mac OS X 10_15_7`, client hints `macOS` 27.2.1,
  arm, 64; `navigator.platform` MacIntel; 10 cores, 32 GB.
* The built-in display: 1728x1117 points at 2x, 30-bit, Display P3 with
  EDR headroom, the menu bar's 33 px off the work area; windows keep their
  place (screenX/screenY).
* macOS's selection colours (Highlight blended as LayoutThemeMac), no
  linux.css, overlay scrollbars, `system-ui` = SF Pro (SFNS.ttf).
* The 180 macOS voices (`mac_voices.h`, Samantha first), MacBook Pro
  speakers and microphone at 48 kHz / 256 frames, gzip OS 19, IntlBackslash
  `§`, HEVC (Main, Main 10, MSP, RExt) and VideoToolbox's power-efficient
  rule (no AV1), AudioToolbox's AAC bitrates.
* WebGL as ANGLE on Metal on the M1 Pro (`webgl_mac.h`), WebGPU's `apple` /
  `metal-3` adapter.
* Fonts: the stock macOS faces Chrome lists, copied privately to the test
  machine, are the only fonts (fontconfig, `FONTCONFIG_FILE`). Blink takes
  its Mac font choices; glyphs are drawn by `../text/mac` (CoreGraphics'
  rules, found black-box; patch 0039).

Not yet: the Apple GPU's canvas rules (canvases are Skia's CPU raster), the
small-size vertical fitting CoreGraphics does at 9-18 px, emoji as CG draws
them, PingFang (its `hvgl` outlines are Apple's own format), a camera,
HEVC encoding, ANGLE's MSL translated shaders.
