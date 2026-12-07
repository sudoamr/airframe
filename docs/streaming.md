# Streaming tabs as Skia draw commands

People watch and take over tabs from Tewaza Desktop (on this Mac or another)
through a stream of **Skia draw commands**, not video (architecture.md,
"Streaming tabs to people: Skia"). The server sends each tab's layers and
their paint ops, only what changed, with images and fonts as cached
resources; the viewer replays them with Skia. `<video>`, canvas and WebGL
go as video. Cloudflare's Browser Isolation ("Network Vector Rendering")
does the same.

This doc says where a tab's draw commands exist in Chromium, which one to
tap, and what the first spike (task 21) found.

## Where the draw commands are

A frame goes through four forms. Each is a possible tap.

```text
 renderer main thread      renderer compositor thread     GPU process          viz (GPU process)
 Blink paint ──commit──▶   layer tree (pending/active) ──▶ OOP raster ────────▶ CompositorFrames
 cc::Layer +               PictureLayerImpl +              tiles' serialized    render passes,
 DisplayItemList           RasterSource (same lists) +     paint ops → GPU      quads over tile
 + property trees          impl-side property trees        textures             textures
```

### 1. Blink's paint: the main thread's layer tree

- **What:** Blink paints each composited layer into a `cc::DisplayItemList`
  (`cc/paint/display_item_list.h`): a `cc::PaintOpBuffer` of Skia-like ops
  (rects, paths, text blobs, images, clips, saves) in the layer's own space,
  plus an R-tree of op bounds. `cc::PictureLayer`s hold one each;
  `SolidColorLayer`s are one color. Where layers go is in the property trees
  (`cc/trees/property_tree.h`): transform (with scroll offsets), clip, effect
  (opacity, filters, blend modes, rounded-corner masks), scroll. Blink
  (`PaintArtifactCompositor`) builds both and commits them to the compositor.
- **Form:** vector ops per layer, the layer list in paint order, and the
  trees. Blink records a layer's whole list again when anything in it
  changes, and tells cc the invalidated rects.
- **Coverage:** Blink paints a layer only around the viewport (the "cull
  rect", the viewport plus about 4000 px). Wikipedia's main layer here was
  2400×6205 device px: three screens of scrolling without asking for more.
- **Process / thread:** the renderer, main thread (where script runs).
- **Cost:** the lists already exist and are immutable, ref-counted and
  thread-safe once committed. Recording one into an `SkPicture` is a cheap
  replay; serializing and encoding images is the real work, and can run on
  a worker.
- **Can a page notice?** Anything done on the main thread runs between the
  page's tasks, so a page can measure it (long tasks, rAF gaps). Reading is
  fine, but a tap must never ask for a commit or a repaint
  (`SetNeedsCommit`, `SetNeedsDisplay`): that would run rAF and paint, which
  the page sees. Nothing here is JS-visible: unlike
  `chrome.gpuBenchmarking.printToSkPicture` (the same walk, but installed
  as a JS object and only with `--enable-gpu-benchmarking`), a mojo
  interface to the browser exposes nothing to the page.
- **Missing:** compositor-thread animations and scrolls (the main thread
  learns them a frame later, or never: see the Wikipedia halo below),
  pinch-zoom, and out-of-process iframes (another renderer's tree; the parent
  only has a `SurfaceLayer`).

### 2. The compositor thread: the committed (pending/active) tree

- **What:** the same `DisplayItemList`s, now held by each
  `PictureLayerImpl`'s `RasterSource` (`cc/raster/raster_source.h`), with
  the layer's invalidation `Region` for this commit, and the impl-side
  property trees: real scroll offsets, running animations (transform,
  opacity, filter), pinch-zoom, browser controls.
- **Form:** vector ops per layer + what changed + exact geometry per drawn
  frame.
- **Process / thread:** the renderer, compositor thread (no script runs
  there).
- **Cost:** at activation (`LayerTreeHostImpl::ActivateSyncTree`), taking a
  ref to the changed layers' lists and copying the trees is microseconds;
  serializing goes to a worker. Per drawn frame, only transform, opacity and
  scroll values change: a few bytes per layer.
- **Can a page notice?** No script runs on this thread. Its time shows only
  as compositor jank, so the work there must stay at "take refs, copy
  trees, post a task". Worker CPU is noise next to raster.
- **Needs:** a small cc hook (a Chromium patch): an observer called on
  activation and on draw. There is no embedder API at this level.

### 3. OOP raster: serialized paint ops to the GPU process

- **What:** for each tile to raster, the compositor serializes the ops that
  touch the tile (`cc/paint/paint_op_buffer_serializer.h`,
  `RasterImplementation::RasterCHROMIUM`, read back in the GPU process by
  `RasterDecoder` with `cc::PaintOpReader`).
- **Form:** vector ops, but per tile and per raster scale: the same ops sent
  again for every tile they touch, again on zoom, again when a tile is
  evicted. Images go as **decoded pixels** in transfer cache entries
  (`ImageTransferCacheEntry`), not as their JPEG/PNG bytes. Text goes as
  Slugs plus glyph strikes through Skia's remote glyph cache
  (`ClientFontManager` / `ServiceFontManager`), not as fonts. Shaders, paths
  and runtime effects go through `PaintCache` / the transfer cache. There is
  no layer tree: placing tiles is viz's job.
- **Process:** GPU process (the bytes are already serialized: copying them
  is almost free).
- **Can a page notice?** No (out of its process).
- **Viewer needs:** cc's own reader (not Skia's `.skp` format, and it
  changes with every Chromium), every transfer cache and paint cache entry,
  the strike data, and viz's frames to place the tiles. Only rasterized
  tiles are ever seen.

### 4. viz: CompositorFrames

- **What:** render passes of quads (`TileDrawQuad` over tile textures,
  `SolidColorDrawQuad`, `TextureDrawQuad` for canvas and WebGL,
  `SurfaceDrawQuad` for iframes and video), with transforms and clips.
- **Form:** **pixels** (textures in GPU memory) with layer geometry. It is
  video with structure. Tewaza already taps the end of it: `FrameCapture`
  (`viz::FrameSinkVideoCapturer`, what Chrome's tab capture uses).
- **Process:** GPU process. A page can't notice.
- **Use:** the placement and the pixels of the "video" areas (`<video>`,
  canvas, WebGL, plugins), and the fallback stream.

### Others looked at

- **DevTools `LayerTree.makeSnapshot` / tracing
  (`disabled-by-default-devtools.timeline.picture`).** The same lists, as
  snapshots or base64 `.skp` in trace events. Needs a DevTools session or
  global tracing, both of which change behaviour and timing for every page.
  No.
- **Paint Preview** (`components/paint_preview`,
  `WebLocalFrame::CapturePaintPreview`). Chrome's own page-to-SkPicture
  capture, used for long screenshots. It paints the page again (main
  thread, whole document), so it is too slow and too visible to run per
  frame. But its resource handling is the model to copy: subframes nested by
  id, typefaces subset to the glyphs used (`subset_font.cc`, HarfBuzz),
  images serialized once.

## Recommendation

**Tap 2: the renderer's compositor thread, at activation and at draw.**

- **At activation:** for each `PictureLayerImpl` with a new recording, take
  a ref to its `DisplayItemList` and its invalidation region; copy the
  property trees. On a worker, serialize the ops that intersect the
  invalidated rects (the list's R-tree finds them) as an `SkPicture`
  fragment per rect, with `SkSerialProcs` that replace images and typefaces
  by ids (resources sent once, see below).
- **At draw:** send changed transforms, opacities and scroll offsets.
  Alternatively, send cc's animation curves (`KeyframeModel`) once, and let
  the viewer run them.
- **Transport:** a tewaza mojo pipe (a data pipe) to the browser; the server
  forwards it over `/stream/<tab>`.
- **Per frame tree:** do this in every frame's renderer and nest
  out-of-process iframes by their `SurfaceId`.
- **Non-Skia layers** (`TextureLayer`, `VideoLayer`, `SurfaceLayer`): their
  rects go in the stream, and their pixels come from `FrameCapture`.

Why this one: it is vector and per layer, which is what the viewer replays
and can scroll locally. It sees exactly what the compositor draws, including
impl-side scrolls and animations, off the main thread. And it changes
nothing a page can see. It needs one small cc patch. Tap 1 is the same data
without the patch, so the spike used it. But on the main thread it costs
time per frame, and it misses impl-side motion.

`.skp` is the format to send: CanvasKit reads it (`MakePicture`), and the
server serves the WASM Skia, so the Skia versions always match. CanvasKit
needs our deserial procs for image and typeface ids (a custom build, which
we make anyway).

## What a viewer needs to replay

- **Pictures:** `.skp` per layer (or per invalidated rect), in layer space.
- **Placement:** for each layer, in paint order: bounds, screen transform,
  clip, opacity. Then what the spike leaves out: blend mode, filters,
  backdrop filters, rounded-corner masks, 3D sorting contexts, and the
  scroll tree (for local scrolling). Plus the background color and the
  device scale.
- **Fonts:**
  - In the spike, `SkTypeface::serialize` writes system fonts by name only
    (~60–130 bytes each) and web fonts with their data. That replays on
    this Mac only.
  - A remote or WASM viewer needs the font data. Full files are big
    (Helvetica.ttc 2.3 MB, Arial 0.8 MB, Georgia 0.4 MB), so send them
    subset to the glyphs used, as Paint Preview does, cached by id.
  - Color emoji (Apple Color Emoji is bitmap strikes, ~180 MB) want glyph
    images instead: Skia's remote glyph cache (`SkStrikeServer` /
    `SkStrikeClient`) sends exactly the glyphs drawn, at the sizes drawn.
- **Images:**
  - Key them by `PaintImage` stable id and content id, and send each once.
  - Send the original encoded bytes where Blink still has them (JPEG,
    WebP, AVIF), not re-encoded PNGs (the spike's) or decoded pixels (OOP
    raster's).
  - Animated images: by frame index.
- **Shaders:** gradients and image shaders are inline in the ops. Picture
  shaders nest pictures. Runtime effects (rare) need their SkSL.
- **Gaps in the ops:**
  - CSS Paint worklets and `PaintWorkletInput` images: drawn at raster with
    an image provider the capture doesn't have, so they come out blank.
  - Lottie (`DrawSkottieOp`): only with Skottie in the viewer.
  - Raster-inducing scrolls (non-composited scrollers drawn at their
    current offset): the scroll tree has the offsets.
- **Video areas:** rects of non-Skia layers, filled from the frame capture.

## The spike: `tab.capture_skp` (task 21)

It captures on request, at tap 1: the main frame's `cc::LayerTreeHost`.

- **Turn it on:** run the server with `TEWAZA_SKP_CAPTURE=1`. Run
  `tewaza server start` with it in the environment (it passes `TEWAZA_*`
  through), and reload or reopen tabs opened before. Without it, the tool
  doesn't exist and renderers bind nothing.
- **Call:** `tewaza api call tab.capture_skp tab=<id> [dir=<folder>]`
  (default `<home>/Captures/skp-<time>`). It writes:
  - `layer-<n>.skp`: each Skia layer, in its own space.
  - `page.skp`: all layers flattened into the viewport. Each layer is drawn
    into a layer of its own, clipped, transformed and faded.
  - `capture.json`: viewport, background, and per layer: id, bounds,
    row-major transform to viewport device px, clip, opacity, and which
    `.skp` it is (`-1`: not Skia, e.g. a canvas).
  - The typefaces and images used, and timings.
  - `screenshot.png` and `screenshot.jpg` (quality 80), taken right after,
    from the compositor's output, converted to sRGB as the pictures are.
- **Replay:**
  `out/Release/tewaza-skp-replay draw page.skp page.png`, then
  `tewaza-skp-replay diff page.png screenshot.png diff.png` (pixels that
  differ, and PSNR).
- **Code:**
  - `renderer/skp_capture_agent.cc`: walks the layers and records each one
    as `PictureLayer::GetPicture` does. On a worker, serializes the layers
    and the page, encoding images as PNG.
  - `browser/skp_capture.cc`: asks the renderer, takes the screenshot,
    writes the files.
  - `common/skp_capture.mojom`: what the two exchange.
  - `tools/skp_replay.cc`: the replay tool.
  - Patch 0010: friends the agent in `WebFrameWidget`, which keeps its
    `LayerTreeHost` private.
- **Test page:** `tools/skp_test_page.html` has text in four fonts, emoji
  and Japanese, an image, an SVG, a fixed header, a rotated layer, a 55%
  opacity layer, a canvas and a scroller.

### Results (MacBook, 2400×1906 device px, scale 2)

Shots and captures are in `~/projects/tewaza/.agent/shots/21-*`.

| Page | Layers (Skia + other) | Pixels that differ (>2 / >32 of 255) | PSNR |
|---|---|---|---|
| Test page | 5 + 1 canvas | 11.1% / 2.6% | 21 dB |
| Wikipedia, "Skia Graphics Engine" | 6 + 1 scrollbar | 0.20% / 0.028% | 47.6 dB |
| Same, scrolled 1148 CSS px | 6 + 1 | 0.12% / 0.002% | 58.4 dB |

- **Test page:** nearly all of the >32 differences are the canvas, a
  `TextureLayer` left for video (2.5% of the frame). The rest is
  anti-aliasing:
  - edges of large bold text (GPU raster vs Skia's CPU raster);
  - gradient dithering;
  - the rotated layer: the compositor rasters it upright and then rotates
    the texture, while the replay draws it rotated.
- **Wikipedia:** the differences are:
  - the scaled wordmark images (filtering);
  - the edges of circles;
  - one animated halo. It pulses by a compositor-thread opacity animation,
    so the main thread had a stale opacity (0.02 vs what was on screen).
    That is the case for tap 2.
- **Layout:** layers placed by the captured transforms and clips (fixed
  header, scroller contents, rotated card, scrolled page) land on the
  screenshot's pixels.

Sizes (bytes; the `.skp` files include their images as PNG):

| Page | page.skp | gzip | all layer .skp | JPEG q80 | PNG |
|---|---|---|---|---|---|
| Test page | 20,686 | 6,134 | 14,596 | 194,293 | 452,459 |
| Wikipedia | 140,264 | 62,279 | 131,565 | 355,244 | 480,950 |
| Wikipedia, scrolled | 158,902 | – | 150,203 | 250,227 | 341,311 |

- **Wikipedia's `page.skp`:**
  - It carries three PNG images (18.9 KB) and the ops for about three
    screens of the article (its main layer is the whole cull rect), not
    just the viewport. So the first frame costs less than one JPEG of the
    viewport (gzip: 1/6), and scrolling within those three screens costs
    nothing.
  - Its 18 typefaces were 3 families (Arial, Georgia, Helvetica), written as
    1.3 KB of names.
- **Timing:**
  - Main thread: 0.2–0.7 ms per capture (the layer walk and the recording).
  - Worker: 2–12 ms (mostly PNG-encoding images).

### Limits of the spike

- It captures on request, not as a stream: no invalidation and no deltas.
- It reads the main thread's tree, so it misses impl-side scroll and
  animation (see tap 2).
- Main frame only (no out-of-process iframes).
- Placement covers transform, clip and opacity only: no filters, blend
  modes or rounded-corner masks.
- Typefaces are by name: the captures replay on a Mac with the same fonts.
- Images are re-encoded as PNG.

## Next

1. The cc hook (tap 2): an activation and draw observer, a stream of
   per-layer picture fragments and property updates to the browser.
2. Resources: image ids with their original bytes, subset fonts, glyph
   images for emoji.
3. A test viewer (architecture.md "Order" step 3): CanvasKit with our
   deserial procs, layers as surfaces, local scroll, video areas from
   `FrameCapture`.
