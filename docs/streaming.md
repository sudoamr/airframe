# Streaming tabs as Skia draw commands

People watch and take over tabs from Airside (on this Mac or another)
through a stream of **Skia draw commands**, not video (architecture.md,
"Streaming tabs to people: Skia"). The server sends each tab's layers and
their paint ops, only what changed, with images and fonts as cached
resources; the viewer replays them with Skia. `<video>`, canvas and WebGL
go as video. Cloudflare's Browser Isolation ("Network Vector Rendering")
does the same.

This doc says where a tab's draw commands exist in Chromium, which one to
tap, what the first spike (task 21) found, and how the live stream (task
23) works: its message format, and what it costs next to JPEG frames.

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
  video with structure. Airside already taps the end of it: `FrameCapture`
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
- **Transport:** an Airframe mojo pipe (a data pipe) to the browser; the server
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

- **Turn it on:** run the server with `AIRSIDE_SKP_CAPTURE=1`. Run
  `airside server start` with it in the environment (it passes `AIRSIDE_*`
  through), and reload or reopen tabs opened before. Without it, the tool
  doesn't exist and renderers bind nothing.
- **Call:** `airside api call tab.capture_skp tab=<id> [dir=<folder>]`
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
  `out/Release/airside-skp-replay draw page.skp page.png`, then
  `airside-skp-replay diff page.png screenshot.png diff.png` (pixels that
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

Shots and captures are in `~/projects/Airside/.agent/shots/21-*`.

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

## The live stream (task 23)

A tab's draw commands as a stream of messages, from tap 2: the renderer's
compositor thread.

- **Always on** (since task 24; task 23 had it behind
  `AIRSIDE_SKP_CAPTURE=1`, which now gates only `tab.capture_skp`). Every
  renderer installs the cc observer and binds `SkpCapturer`. Until a
  capture starts a stream, cc's calls only note which compositors exist: a
  map write per drawn frame, on the compositor thread.
- **C API:** `airframe_tab_capture_start` with `format = AIRFRAME_FRAME_SKIA`.
  Each callback gets one message in `frame->data` / `frame->size` (and the
  viewport in `width`, `height`, `scale`). It's the same start, ack and stop
  as BGRA frames (task 08): at most `in_flight` messages go unacked, and the
  renderer merges what changes meanwhile. If the page moves to another
  renderer (a cross-site navigation, a crash), the new renderer's stream
  starts with a snapshot.
- **The cc hook:** patch 0012 adds `LayerTreeHostImpl::EmbedderObserver`,
  one per process, told on each tree activation, before each frame with
  damage is drawn, and when a `LayerTreeHostImpl` goes. Unset, it costs a
  null check.
- **On the compositor thread** (`renderer/skia_stream.cc`, the `Hub`):
  - At activation: each picture layer's invalidation for this commit (what
    cc re-rasters), merged until the next draw.
  - At draw: for each layer that draws content, in paint order: a ref to
    its display list, and where it goes: the transform to the viewport, the
    clip, the opacity, a solid color layer's color. Then a post to each
    stream's worker sequence. That is about 10 µs a frame (7 layers; at
    most 0.3 ms).
  - A new stream gets a snapshot of the last drawn state, read on the
    compositor thread between frames. Nothing asks for a commit or a
    redraw, so a page can't tell.
- **On the worker** (the `Stream`), only what changed since the last
  message the host acked:
  - The layer list, when layers come, go or change size.
  - For a new layer, all of its content. For a changed one, a picture
    fragment for each invalidated rect: the display list's ops in that rect,
    found by its R-tree. It goes whole again when the update would cover
    half of it, or leave more than 32 fragments.
  - Properties for the layers whose transform, clip, opacity or color
    changed. That's all a scroll or a compositor animation costs.
  - Scrollbars (task 30): where the thumb is and how opaque, and the thumb
    and track as pictures when Blink paints them differently. cc keeps a
    painted scrollbar's parts only as bitmaps; patch 0015 has it record
    each part as paint ops too (the theme's own drawing: Mac overlay
    scroll bars, their fade and their expansion under the pointer, dark
    mode, `scrollbar-color`), raster from that record, and push it to the
    compositor thread. A solid color thumb goes as a picture of its color.
    Aura's overlay scrollbars (a nine-patch thumb) stay pixels.
  - Resources, once per stream. Images: the page's own bytes (JPEG, PNG,
    WebP...) when Blink has them, else a PNG. Typefaces: subset with
    HarfBuzz to the glyphs drawn so far, glyph ids kept, as Paint Preview
    does. Variable fonts are pinned to the instance drawn (San Francisco's
    variation tables alone are 6 MB) and layout tables dropped (the text is
    shaped already). When a typeface's glyphs grow (typing, say), it goes
    again, with every Latin-1 letter, so the next keystrokes don't need it.
    Color emoji fonts (`sbix`, `CBDT`) are too big to send: their glyphs go
    as images at the size drawn, as do fonts that are only bitmaps
    (`bdat`, `EBDT`: "GB18030 Bitmap"). When HarfBuzz can't make a subset
    with outlines (pinning PingFang's `CFF2` drops it), the glyphs go as
    paths instead (task 30), so every typeface draws in any viewer.
  - Encoding a message took at most 6 ms (a snapshot with 7 fonts).
- **Code:** `renderer/skia_stream.cc` (both sides above),
  `common/skia_stream_format.{h,cc}` (the format), `browser/skia_capture.cc`
  (the browser side, like `FrameCapture`), `browser/capture_handle.cc` (the
  C API).

### The stream format (version 1)

`common/skia_stream_format.h`. Little-endian. A message is a 56-byte header
and records:

| Offset | Field |
|---|---|
| 0 | `"TWSK"` |
| 4 | u16 version (1) |
| 6 | u16 flags: 1 = snapshot |
| 8 | u64 number (from 1, per stream) |
| 16 | u64 time (µs, the renderer's clock, when the frame was drawn) |
| 24 | u32 width, u32 height: the viewport in device px |
| 32 | f32 scale: device px per CSS px |
| 36 | f32 × 4: background color (r, g, b, a) |
| 52 | u32 number of records |

Each record is u16 type, u16 0, u32 payload length, then the payload:

| Type | Payload |
|---|---|
| 1 typeface | u32 id, u8 kind (0: sfnt font data; 2: glyph paths, below; 1, `SkTypeface::serialize`, a font by name, is no longer sent), 3 × u8 0, u32 collection index, u32 axis count, (u32 tag, f32 value) per axis, u32 length + family name (UTF-8), then the data |
| 2 image | u64 id, u32 width, u32 height, u8 encoding (0: the page's bytes, 1: PNG made here), 3 × u8 0, then the bytes |
| 3 layers | u32 count, then per layer in paint order: u32 id, u8 kind, 3 × u8 0, u32 width, u32 height |
| 4 fragment | u32 layer id, u8 flags (1: replace), 3 × u8 0, i32 x, y, width, height (layer px), then an `.skp` |
| 5 properties | u32 count, then per layer: u32 id, f32 × 16 transform (row-major, layer px to viewport device px), f32 × 4 clip (x, y, w, h in viewport device px), f32 opacity, f32 × 4 color (color layers) |
| 6 scrolling | u32 count, then per scroller: u32 id, u32 parent (the scroller around it, 0: none), f32 × 2 offset, f32 × 2 max offset (0 on an axis the person can't scroll), f32 × 4 container (x, y, w, h in viewport device px), f32 scale (device px per offset unit); then u32 count, per layer that scrolls: u32 layer id, u32 scroller id (the innermost that moves it) |
| 8 groups | u32 count, then per group: u32 id (cc's effect node), u32 parent (the group around it, 0: none), u8 blend mode (`SkBlendMode`), 3 × u8 0; then u32 count, per layer in a group: u32 layer id, u32 group id (the innermost) |
| 9 property changes | u32 count, then per layer: u32 id, u8 fields (1: translation, 2: transform, 4: clip, 8: opacity, 16: color), 3 × u8 0, then the fields in that order: f32 × 2 translation (the transform's m03, m13; the rest as before), f32 × 16 transform, f32 × 4 clip, f32 opacity, f32 × 4 color |
| 7 scrollbars | u32 count, then per scrollbar layer: u32 layer id, u8 orientation (0: horizontal, 1: vertical), u8 pictures (1: thumb, 2: track), 2 × u8 0, u32 scroller (the one it shows, 0: none), f32 × 4 thumb (x, y, w, h in layer px; empty: no thumb), f32 thumb opacity, f32 travel (layer px the thumb moves per scroll unit); then with the thumb: f32 × 2 the size it was painted at, u32 length + `.skp`; then with the track: u32 length + `.skp` (layer px, the layer's bounds) |

Glyph paths (typeface kind 2): f32 ascent, descent, leading, top, bottom
(in ems, as `SkFontMetrics`), u32 count, then per glyph: u16 glyph id, u16
0, f32 advance (ems), u32 length + `SkPath::serialize` (ems, y down). A
viewer makes an `SkCustomTypefaceBuilder` typeface of them. (Copy each path
to aligned memory first: `SkPath::ReadFromMemory` fails on unaligned
bytes.)

Layer kinds: 0 picture (fragments), 1 color, 5 scrollbar (record 7), and
the ones Skia doesn't draw, which are only marked: 2 texture (canvas,
WebGL), 3 video, 4 surface (an iframe from another process), 6 other.
Their pixels come from the frame capture.

Ids and order:

- **Within a message,** resources come first, then the layer list, then
  fragments, scrollbars, properties, property changes, scrolling and
  groups. Apply a message whole,
  then draw.
- **Groups** (task 30) are the effects that blend other than by
  source-over, and the render surfaces they blend into. A focused field
  on Wikipedia is clipped by mask layers: black rounded rects that cc
  draws with `DstIn` into the field's surface. Drawn as plain content,
  they made the field black, or a stray line where the field's own
  layer didn't cover them. It's whole each time it changes; most pages
  have none.
- **Scrollbars** come for each scrollbar layer in a snapshot, then for
  those whose thumb moved, faded or was painted again; a picture comes
  only when its bytes changed. A viewer keeps the last of each.
- **Scrolling** (task 24) is only for a viewer that scrolls ahead of the
  page: offsets are in the transforms already. It's whole each time
  anything in it changes (every scrolled frame: about 50 bytes a
  scroller). Scrollers are cc's scroll nodes (the page is the outer
  viewport's), and a layer moves with one when that node's transform is its
  transform or an ancestor of it. Readers skip record types they don't
  know.
- **Typeface ids** (u32) and **image ids** (u64) are the stream's. In an
  `.skp`, a typeface is its 4-byte id and an image its 8-byte id (the
  `SkSerialProcs` / `SkDeserialProcs` data). A typeface record with an id
  seen before replaces it: the new font is a superset with the same glyph
  ids, so pictures read earlier still draw.
- **Page images** have id `stable id << 32 | content id` (cc's
  `PaintImage`); ids with the top bit set are the stream's own (glyph
  images). Decode them without applying EXIF orientation: the pictures
  orient images themselves.
- **Layer ids** are cc's. The layer list is complete: a layer not in it is
  gone. Properties come whole (record 5) for every layer in a snapshot and
  for a new layer, then only what changed (record 9, task 30): a scrolled
  layer's translation is 16 bytes instead of 104.
- **A late joiner** (any new capture) gets its own stream: first a snapshot
  (flag 1: drop everything from before), with every resource its pictures
  need, the layer list, a replace fragment per picture layer and the
  properties of all layers. Then deltas.

Drawing (what `airside-skp-replay stream` does):

1. Clear to the background color.
2. For each layer in order: leave the groups it isn't in (restore, which
   blends them), enter those it is in (outermost first: `saveLayer` with
   the group's blend mode), then clip to its clip, apply its transform,
   clip to its bounds. Leave every group at the end.
3. Color layers: fill with the color, times the opacity. Scrollbar
   layers: into a layer of their own at the layer's opacity, the track,
   then the thumb picture scaled from the size it was painted at to the
   thumb rect, at the thumb opacity. Picture layers:
   draw into a layer of its own at the layer's opacity
   (`saveLayerAlphaf`): each fragment, in order, clipped to its rect. A
   fragment's picture starts by clearing its rect (to the layer's
   background if it's opaque), as a re-rastered tile does. A replace
   fragment drops the earlier ones, and a fragment drops those its rect
   covers.
4. Pixel layers: the frame capture's pixels in the same rect. Its frames
   are in the display's color space (Display P3 on recent Macs), and the
   pictures draw in sRGB.

### Testing the stream

`Airframe Stream Record.app` (`app/stream_record.c`, built only when asked)
opens `tools/stream_test_page.html` (or any URL) in a temporary profile,
with a Skia capture and a BGRA capture from the start. It waits for the
load, then idles for 3 s, scrolls 2400 CSS px, types into a field (the
agent's `input.type`), and starts a CSS animation (a spin and a pulse that
run on the compositor). It writes `stream.rec` and, at the end of each
phase, a screenshot from the BGRA capture converted to sRGB. Each BGRA
frame's changed rect is also encoded as JPEG (ImageIO, quality 0.8), to
count what a JPEG stream would send.

```sh
autoninja -C out/Release airframe_stream_record
"out/Release/Airframe Stream Record.app/Contents/MacOS/Airframe Stream Record" \
    file://$PWD/airside/tools/stream_test_page.html /tmp/run
out/Release/airside-skp-replay stream /tmp/run/stream.rec /tmp/run [-v] [@<message>...]
```

The replay draws `<phase>-stream.png` at each screenshot, diffs it against
`<phase>-screenshot.png`, and prints bytes per second for each phase, for
the stream and for JPEG frames. `-v` lists every message's records.

### Results (MacBook, 120 Hz display, 2400×1906 device px, scale 2)

Shots, recordings and replays are in `~/projects/Airside/.agent/shots/23-*`.

How close the replay is to the screenshot at the same moment:

| Page, point | Pixels that differ (>2 / >32 of 255) | PSNR |
|---|---|---|
| Test page, loaded | 2.46% / 2.30% | 22.3 dB |
| Test page, scrolled | 0.021% / 0.000% | 52.5 dB |
| Test page, typed into | 0.024% / 0.001% | 52.4 dB |
| Test page, animating | 0.85% / 0.05% | 43.4 dB |
| Wikipedia, loaded | 0.197% / 0.016% | 50.8 dB |
| Wikipedia, scrolled | 0.206% / 0.002% | 56.9 dB |

- **Test page, loaded:** the differences are the canvas, a pixels region
  (2.4% of the frame) that the replay leaves empty. Off the canvas, the
  replay matches to the pixel.
- **Animating:** the spinner is caught at slightly different moments.
- **Wikipedia:** the scaled wordmark (filtering) and the edges of circles,
  as in task 21. Its halo pulses by a compositor opacity animation, which
  task 21's main-thread capture missed: the stream sends its opacity every
  frame (the 257 messages while idle).

Bytes per second, stream vs JPEG frames of the same run:

| Page | Phase | Seconds | Messages | Stream | JPEG frames |
|---|---|---|---|---|---|
| Test page | load (the snapshot) | 2.2 | 1 | 230 KB | 599 KB (1 frame) |
| | idle | 3.1 | 0 | 0 B/s | 0 B/s |
| | scroll | 4.6 | 196 | 20.0 KB/s | 20.2 MB/s |
| | typing | 11.2 | 48 | 6.2 KB/s | 22.3 KB/s |
| | animation | 3.3 | 370 | 19.9 KB/s | 2.1 MB/s |
| Wikipedia | load (network) | 21.1 | 107 | 25.8 KB/s (544 KB) | 92 KB/s (1.9 MB) |
| | idle (the halo pulses) | 3.1 | 257 | 14.3 KB/s | 57 KB/s |
| | scroll | 4.6 | 330 | 33.5 KB/s | 12.1 MB/s |

- **The snapshot** (230 KB on the test page) is fonts (7 subsets, 110 KB),
  the main layer's ops for about three screens (95 KB) and images (22 KB:
  the page's 14 KB JPEG and three emoji glyph images).
- **Scrolling** is properties (276 bytes a frame for two layers, at 120 Hz)
  plus a fragment of about 12 KB each time Blink records the next screens.
  JPEG frames resend most of the viewport every frame.
- **Typing** is one font resend (31 KB, the typeface with all of Latin-1)
  and then about 0.8 KB a keystroke: the field's text as a fragment. JPEG
  frames send the field's rect (22 KB/s).
- **Animations** are about 170 bytes a frame: the spinner's transform and
  opacity.
- JPEG sizes are ImageIO's at quality 0.8 (599 KB for the full test page);
  libjpeg at quality 80 makes smaller files. The frames come at 60 Hz at
  most; the stream follows the display (120 Hz here).

### Task 30: scrollbars, fonts, masks, property deltas

The recorder now also shoots the scroll bar just after the scroll
(`scrolling`) and expanded under the pointer (`scrollbar`), and the replay
prints each phase's bytes per second by record. Shots:
`.agent/shots/30-*`.

- **Scrollbars:** the replay matches the screenshots at those two points
  (thin, then expanded with its track); a scrollbar is about 40 bytes a
  frame while it moves or fades, and its pictures (200–600 bytes) when
  Blink paints it differently (each step of the expansion).
- **Fonts:** a page of every system font family (194) replays with no
  blank text: PingFang (4 typefaces) goes as glyph paths, GB18030 Bitmap
  as glyph images.
- **Masks:** the focused Wikipedia search field draws as on the page.

Property deltas, stream bytes per second (same recorder, the run before and
after the change; "properties" is records 5 and 9):

| Page, phase | Properties before | after | Whole stream before | after |
|---|---|---|---|---|
| Test page, scroll | 7.0 KB/s | 1.5 KB/s | 20.5 KB/s | 15.2 KB/s |
| Test page, typing | 553 B/s | 145 B/s | 7.0 KB/s | 6.3 KB/s |
| Test page, animation | 13.9 KB/s | 10.5 KB/s | 20.9 KB/s | 17.4 KB/s |
| Wikipedia, idle (the halo pulses) | 9.6 KB/s | 7.9 KB/s | 14.2 KB/s | 13.0 KB/s |
| Wikipedia, scroll | 19.4 KB/s | 6.4 KB/s | 33.6 KB/s | 22.6 KB/s |

The spinner rotates, so its transform still goes whole (with its
opacity); an opacity animation alone is 12 bytes a layer.

Through the viewer (as in task 24's table, headless Chrome for Testing):
the test page's CSS animation now costs 14 KB/s with no pixel regions
(79 KB/s before, 57 of it the scrollbar strip as JPEG), and 40 wheel steps
36 KB/s, of it 2 KB/s pixel regions (the canvas; 48 KB/s and 35 before).

### Limits of the live stream

- Main frame only: an iframe from another process is a surface (pixels).
- Placement is transform, clip, opacity and blend groups (task 30: the
  effects that blend other than by source-over, which is how CSS masks and
  clip-paths reach cc). No filters, fast rounded corners or backdrop
  filters yet. (The scroll tree came with task 24.)
- Scrolling (record 6) still goes whole with every scrolled frame (about
  64 bytes a scroller).
- Animated images: each frame goes as a PNG of that frame, keyed by its
  content id (not tested yet).
- CSS paint worklets and Lottie draw nothing (as in task 21).
- A font that HarfBuzz can't subset goes as glyph paths: it draws without
  the font's hinting or color layers (CoreText's text came out a little
  bolder than the paths in a test of PingFang).
- The stream is per capture: two viewers make two streams.

## The viewer (task 24)

`/viewer/<tab>` on the server's socket: a page that replays the tab's Skia
stream with the server's own Skia, compiled to WebAssembly, and sends the
person's input back. Desktop's tab viewer (architecture.md "Order" step 4)
can show it as is, or take its parts.

### Its Skia

- **Built from this tree's Skia** by `script/build-canvaskit`: CanvasKit's
  build (Skia's GN with `is_canvaskit=true`, the emsdk version Skia pins,
  fetched once into `<build root>/.emsdk`), cut to what a stream needs.
  Skia's DEPS come from Chromium's copies (FreeType, libpng, zlib) through a
  staged tree of links in `out/canvaskit/skia`, so nothing is written into
  `third_party/skia`. It takes about 2 minutes.
- **What's in it:** Skia's core, Ganesh on WebGL 2, FreeType (for the
  stream's sfnt fonts, with their variation axes), picture
  deserialization with the effects pictures carry (gradients, filters).
  Optimized for size (`skia_enable_optimize_size`).
- **What's not:** codecs (the browser decodes the stream's images: its own
  codecs, AVIF included, with the image's color profile and no EXIF
  rotation), HarfBuzz, ICU, paragraphs, Skottie, PDF, SVG, path ops, and
  CanvasKit's JS API: instead of `canvaskit_bindings.cpp` (600 calls), our
  own bindings, `viewer/wasm/viewer.cc`, with the replay itself in C++
  (about 15 calls: apply a message, draw, add an image, the pixel regions,
  scrolling).
- **Size:** 2.47 MB of wasm, 1.09 MB gzipped (the server sends it gzipped
  when the browser takes it), plus 63 KB of emscripten's JS. CanvasKit's
  default build is about 7 MB.
- **In the build:** `script/build-canvaskit` writes
  `out/canvaskit/airside_viewer.{js,wasm}` and the Chromium version it was
  built from. BUILD.gn's `:viewer_wasm` copies them (and compressed copies)
  beside the page and stops the build if they're missing or from another
  Chromium: after a bump, run the script again. The files go in the
  framework's `Resources/viewer` (Mac) or `<exe dir>/viewer` (Linux), and
  the server reads them from there (`base::DIR_ASSETS`).
- The deserial procs: a typeface's 4 bytes are its id, loaded from the
  record's sfnt data (collection index, axes) through FreeType; an image's 8
  bytes are its id, decoded by the browser beforehand. Glyph paths (kind 2)
  become an `SkCustomTypefaceBuilder` typeface.

### The page

`viewer/viewer.html` and `viewer/viewer.js`.

- **Two canvases:** the Skia canvas (WebGL 2) on top, and under it a 2D
  canvas with the pixel regions. Skia leaves those regions transparent
  (`kClear`), so they show through in their place, under whatever is drawn
  over them.
- **Messages** wait in a queue while their images decode, and are applied
  in order. Each is acked after it's applied (4 in flight). The tab is
  drawn as soon as the queue is empty, not at the next frame (that saves up
  to a frame of delay), and again at the display's frames while scrolling
  locally.
- **Scale:** the stream is scaled to fit the pane and drawn in its middle,
  with the page's background color around it. Input maps back to the
  page's CSS px. While the viewer's client owns the tab (a person took it
  there: api.md, "Who has the page"), the tab's window follows the pane
  (`size`), so the stream fits 1:1, within Chrome's limits for a window (on
  a Mac at least 500×375, at most the screen's work area, and kept on it);
  a pane outside them shows the page centred again. Other viewers show it
  scaled; their sizes are kept for when their client owns it. With no owner
  the size stays. When the person moves a window of the tab's own
  (Desktop's "Open in New Window", placed where the page is told it is),
  the host sends `move` and the window the page is told moves with it
  (whole points, kept on the work area, Chrome's toolbar above the page),
  while its client owns the tab or no one does.
- **Input:** mouse moves (at most one a frame), buttons, wheel, keys, the
  input method (what it commits, as typed text) and paste (the browser's
  paste event; ⌘V itself isn't sent). Mouse, wheel and key events say which
  modifier keys are down (`modifiers`), as each Mac event does, and the
  page's modifier state follows them: ⌘-click opens a tab behind, and a ⌘
  whose release the viewer never saw (⌘-Tab away) doesn't stay down. A
  modifier key alone doesn't take the page from the agent. Keys come to a hidden text field, so
  input methods work. The first input pauses the agent, as with every
  viewer, and each click, key, wheel, paste or toolbar use makes the
  viewer's client the tab's owner. `?client=<id>` in the page's URL says
  whose viewer it is (Airside's `/events` id); without it the viewer is a
  client of its own. The cursor follows `C` messages, and the agent's hand shows as
  a dot.
- **In Airside** (task 25) the page runs in a WKWebView in the tab
  window, which draws the bar, the agent's hand and glow, and the prompts
  itself. The page finds `/stream/<tab>` beside `/viewer/<tab>` under the
  prefix it was served from (Desktop's loopback bridge puts a token in
  front), and, when the window's `airside` message handler is there, posts
  it `{type: "state", k}` (each `S`; `k`: window px per page CSS px),
  `{type: "hand", x, y, pressed}` (in the page's CSS px, instead of
  drawing the dot), `{type: "drawn"}` (the page is on screen the first
  time: Airside then takes away the tab's last frame, which it shows from
  the moment the person switches to it), `{type: "copy", text, html, png}` (`B`: the person
  copied in the page, for the Mac's pasteboard), `{type: "end", reason}`
  (`E`) and `{type: "closed"}`. Without Desktop, `B`'s text goes to the
  browser's clipboard. The window sends the bar's `nav` messages
  with `airsideSend()`. Images go to `createImageBitmap` in a Blob typed
  from their first bytes: WebKit decodes no WebP from an untyped one.
  WebKit (macOS 26) has WebGL 2 and takes `imageOrientation: 'none'`.
  Switching tabs doesn't wait for a web view, this page and Skia to load:
  Airside keeps a spare viewer page loaded (`?defer`: no tab yet) and starts
  the next tab on it with `airsideOpen(tab, client)` (task 56).
- **A share link's page** (task 45, docs/sharing.md: `viewer/share.html`,
  `share.js`) hosts it in a phone's browser the way Airside does: it sets
  `window.airsideHost` (the same messages as Airside's handler, plus
  `reply` for an `rpc`'s `R`), `airsideStreamUrl`, `airsideStage` (the part
  of the window the page is drawn in, above its bar), `airsideTouch` (it
  turns touches into clicks and wheel scrolls itself, through
  `window.airsideViewer`) and `airsideMinPane` (a pane smaller than Chrome's
  smallest window asks for the smallest window of its shape, so the page
  fills the phone, scaled down).
- **`?format=jpeg`** shows today's JPEG frames instead, to compare;
  **`?stats=1`** shows bytes, messages and the delay from a key to its
  change. `window.airsideStats` and `airsideDebug()` are for tests.

### On /stream/<tab>

`server/tab_stream.h` has the messages. New ones (the earlier viewers are
unchanged):

- `hello` takes `format: "skia"` (the stream as `K` messages) and
  `binary: true` (binary messages in binary WebSocket frames: net's server
  sends only text frames, which browsers close the socket over unless
  they're UTF-8; ours are written by hand), and `client` (task 40): the
  `/events` client it's a viewer of, or, with none, `kind`, `name`,
  `version`, `host` for a client of its own. `S` then has `viewer_client`.
- `regions {rects}`: the pixel layers' rects on screen, which the viewer
  works out from the layers and properties (at most 30 times a second).
  The server runs a BGRA capture while there are some, and sends `P`
  messages: for each region that changed (or is new), its pixels converted
  from the display's color space to sRGB (`airframe_frame_t.color_space`),
  as a JPEG at the hello's quality (80 by default). A new region goes whole
  with the next frame, or from a new capture if no frame comes in 200 ms.
- `ack {regions: true}` acks a `P`.
- `E {reason}` (task 25) comes last: `closed` (the tab closed) or `hidden`
  (`tab.close_window`, or the tab's show ended). While a stream is open the
  tab's `window_open` is true.
- `/stream/<tab>` is the path; `/stream?tab=<tab>` still works.
- `hello {compress: "gzip"}` (task 46, a share link's page): `K` messages
  of 1 KB or more come gzipped as `Z`, compressed off the main thread and
  in order with the rest; the viewer inflates them with the browser's
  `DecompressionStream`. Fonts and draw commands shrink to a third or
  less, the images (JPEG) not at all. Same-machine viewers don't ask.
- `S` has `focus` (task 46): the focused editable field, as TabState has
  it (`public/airframe.h`), for a viewer far away to bring up its device's
  keyboard (docs/sharing.md, "The keyboard").

### Scrolling locally

The stream sends the scroll tree (record 6). On a wheel, the viewer picks
the innermost scroller under the pointer that can still move that way
(else the page), moves it at once by the wheel's delta (within its range),
and draws: every layer that scroller moves (and those inside it) is
translated by what it's ahead, and the thumb of a scrollbar showing that
scroller by its travel. The wheel goes to the page as before. As the
page's offsets come in, what they moved is no longer ahead; whatever is
still ahead 600 ms after the last wheel is dropped (the page didn't
follow: it was at its end, or snapped, or stopped the scroll).

What's left:

- Beyond what Blink recorded (about 4000 px past the viewport), a local
  scroll shows blank until the page's frame comes.
- The scroller is guessed from the container rects, not hit-tested: over a
  fixed element that sits on an inner scroller, the viewer may move the
  wrong one until the page's offsets correct it.
- No keyboard scrolling, flings, or pinch-zoom ahead of the page.
- Scroll-linked effects (sticky headers, scroll-driven animations) follow
  only when the page's frames come.

### Results (MacBook Pro M1 Pro, Chrome for Testing 158 on the same Mac)

The viewer at 1280×757 CSS px, device scale 1, in headless Chrome (WebGL
through ANGLE on Metal); the tab at 2560×1514 device px (scale 2, the
window following the pane). A small Node bridge put the socket on
127.0.0.1 for the test. Shots: `.agent/shots/24-*`.

What a person sees:

- The test page (`tools/stream_test_page.html`) and Wikipedia ("Skia
  Graphics Engine") load, scroll (locally and from the page), take clicks
  and typing, and the CSS animation spins and pulses.
- A `<video>` (VP9, 30 fps) and a ticking canvas play in place as pixel
  regions; the text around them is Skia's.
- Drawing a frame of Wikipedia takes the wasm 1.6 ms; applying a message
  well under 0.1 ms.

Bytes per second through the viewer, Skia stream vs `?format=jpeg` (q80),
same steps on the test page:

| Phase | Skia (of it pixel regions) | JPEG frames |
|---|---|---|
| idle (the caret blinks) | 0.3 KB/s | 0.7 KB/s |
| scroll (40 wheel steps) | 48 KB/s (35 KB/s) | 5.5 MB/s |
| typing (4 keys a second) | 3.5 KB/s | 11 KB/s |
| CSS animation | 79 KB/s (57 KB/s) | 775 KB/s |
| video page (video + canvas) | 1.04 MB/s (all) | 0.98 MB/s |

- While scrolling, the pixel regions are the canvas and the scrollbar
  moving. During the animation they're the scrollbar strip, which the
  spinner's bounds overlap (so it's resent as the spinner turns). The
  stream itself is 21 KB/s there.
- On a video page the two cost the same: the video is pixels either way.

The delay from a key to its change (median of 25 keys; same Mac, so no
network):

| | key → message arrives | key → drawn |
|---|---|---|
| Skia | 10 ms | 11 ms |
| JPEG frames | 15 ms | 15 ms |

Over a network both add the round trip; a JPEG update
(2.8 KB a key here) also adds its transfer, the Skia one (0.9 KB) hardly. Scrolling: the
local scroll is drawn on the next frame; the page's own scroll comes back
2–8 ms after the wheel here, and a round trip later over a network.

### Limits of the viewer

- The same as the stream's (no filters or fast rounded corners;
  out-of-process iframes as pixels).
- A pixel layer inside a blend group clears only the group, so its
  pixels don't show through there (not seen yet).
- No composition preview for input methods in the page (what they commit
  goes in as text), no copy out of the page, no drag and drop, no touch.
- `createImageBitmap`'s `imageOrientation: 'none'` (no EXIF rotation) is
  recent: an older browser would rotate EXIF-rotated JPEGs twice.

## Same Mac: the tab's layer (task 61)

On the server's own Mac, Airside doesn't replay the stream: it shows the
tab's own pixels, as Chrome's window does. A tab's view already shows the
GPU process's Core Animation context through a `CALayerHost` (Chromium's
`DisplayCALayerTree`), and any process of the same user can host that
context by its id. The engine hands the id out as a capture format,
`AIRFRAME_FRAME_LAYER` (`browser/layer_capture_mac.mm`: it reads the
view's `CALayerHost`, at start, on navigations and a few times a second,
and tells the id, the page's size in device px and its scale whenever one
changes). `/stream` gives it to a viewer that says `hello {format:
"layer"}` as `'L' {context, width, height, scale}`; the rest of the stream
(state, cursor, hand, copies, input) is as for any viewer.

Airside's `NativePage` hosts it in its own `CALayerHost`, scaled to fit
and centred on the page's background as the viewer page draws the
stream, and sends the person's input back as the viewer page does (mouse,
wheel, keys with DOM key names, input methods through `NSTextInputClient`,
pastes, the Edit menu). Nothing is copied or encoded: the window server
composites the GPU's layers into Airside's window. Video, canvas, WebGL,
out-of-process iframes and every effect show as they are. No entitlement
or special signing is needed (checked with ad-hoc signed processes).

What it saves: the viewer's WKWebView and its spare (WebKit's WebContent,
GPU and Networking processes, Skia's wasm heap and WebGL) are gone; a
light tab's total footprint (Airside, the server and everything they run) went from about 456 MB to about 260 MB
(report 61 has the table). A tab shows as soon as its id comes (tens of
ms), so no spare page is kept.

The page can't tell: the server's tab window, its visibility, size and
screen geometry are unchanged; only the browser process reads its own
layer tree. `AIRSIDE_WEB_VIEWER=1` makes Airside use the viewer page
instead, for comparing.

## Next

1. ~~Desktop's tab viewer on this~~ (step 4, task 25).
2. The remaining effect properties (filters, fast rounded corners,
   backdrop filters), so the viewer draws every page. (Blend modes and
   masks: task 30.)
3. Out-of-process iframes: a stream per frame's renderer, nested by
   `SurfaceId`.
4. ~~Scrollbars drawn by the viewer, and properties as deltas~~ (task
   30).
