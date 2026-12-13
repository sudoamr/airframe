# The Windows persona (private experiment)

A Linux Airside built with `airside_win_text` (`../text/README.md`) says it
is Chrome 159 on Windows 11 24H2 (x64) with an NVIDIA GeForce RTX 3060, and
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
* Canvas (patch 0026, `../text/gpu_text_blend.cc`): besides text, colour
  glyphs (emoji) and circles drawn as Chrome on Windows' GPU canvas draws
  them on NVIDIA.

## Ablation switches (task 71)

`ablate.h`: run-time environment switches that turn single surfaces back to
the Linux build's (`AIRSIDE_PERSONA_OFF=ua,webgl,canvas,webgpu,...`, cores,
memory, extra Chromium switches), to find which one a detector reacts to.
Patch 0027 and the hooks here; unset, nothing changes. The runs are in
`~/projects/Airside/persona` (`live/ablate.sh`, `notes/results/71/`).

## Not covered

What the VM or the host gives away is not the persona's: the TCP/IP stack's
OS (a server's), the disk size behind the storage quota, audio devices. The
report of task 70 lists what's left.
