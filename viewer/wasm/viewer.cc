// The tab viewer's Skia, in WebAssembly (docs/streaming.md, "The viewer"):
// it applies a tab's Skia stream (common/skia_stream_format.h) and draws it
// with Ganesh on WebGL 2. The page's JS (viewer/viewer.js) owns the
// WebSocket, decodes the stream's images with the browser and hands them
// over as pixels before the message that needs them; this owns the layers,
// fonts and pictures. Built by script/build-canvaskit with Skia's own
// toolchain, not Chromium's: plain C++ and Skia, no //base.
//
// The same replay as tools/skp_replay.cc's Viewer, plus pixel regions (the
// layers Skia doesn't draw: holes the page fills from the frame capture)
// and local scrolling (a scroller's offset moved here before the server's
// frames catch up).

#include <emscripten.h>
#include <emscripten/html5.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "include/core/SkBitmap.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkColorSpace.h"
#include "include/core/SkData.h"
#include "include/core/SkFontArguments.h"
#include "include/core/SkFontMetrics.h"
#include "include/core/SkFontMgr.h"
#include "include/core/SkImage.h"
#include "include/core/SkM44.h"
#include "include/core/SkPaint.h"
#include "include/core/SkPath.h"
#include "include/core/SkPicture.h"
#include "include/core/SkPixmap.h"
#include "include/core/SkSerialProcs.h"
#include "include/core/SkStream.h"
#include "include/core/SkSurface.h"
#include "include/core/SkTypeface.h"
#include "include/gpu/ganesh/GrBackendSurface.h"
#include "include/gpu/ganesh/GrDirectContext.h"
#include "include/gpu/ganesh/SkSurfaceGanesh.h"
#include "include/gpu/ganesh/gl/GrGLBackendSurface.h"
#include "include/gpu/ganesh/gl/GrGLDirectContext.h"
#include "include/gpu/ganesh/gl/GrGLInterface.h"
#include "include/gpu/ganesh/gl/GrGLMakeWebGLInterface.h"
#include "include/gpu/ganesh/gl/GrGLTypes.h"
#include "include/ports/SkFontMgr_empty.h"
#include "include/utils/SkCustomTypeface.h"

namespace {

// ---- The format (common/skia_stream_format.h) -----------------------------

constexpr size_t kHeaderSize = 56;
constexpr uint16_t kSnapshot = 1;
constexpr uint8_t kReplace = 1;
constexpr uint8_t kThumbPicture = 1;
constexpr uint8_t kTrackPicture = 2;

enum Record : uint16_t {
  kTypeface = 1,
  kImage = 2,
  kLayers = 3,
  kFragment = 4,
  kProperties = 5,
  kScrolling = 6,
  kScrollbars = 7,
  kGroups = 8,
  kPropertyChanges = 9,
};

// Record 9's fields.
constexpr uint8_t kChangedTranslation = 1;
constexpr uint8_t kChangedTransform = 2;
constexpr uint8_t kChangedClip = 4;
constexpr uint8_t kChangedOpacity = 8;
constexpr uint8_t kChangedColor = 16;

enum LayerKind : uint8_t {
  kPicture = 0,
  kColor = 1,
  kScrollbar = 5,  // drawn from record 7
  // The rest are pixels: the frame capture's.
};

bool IsPixels(uint8_t kind) {
  return kind != kPicture && kind != kColor && kind != kScrollbar;
}

// Little-endian reads; past the end gives zeros and clears ok.
class Reader {
 public:
  Reader(const uint8_t* data, size_t size) : data_(data), size_(size) {}

  template <typename T>
  T Read() {
    T value{};
    if (size_ - pos_ < sizeof(T)) {
      ok_ = false;
      pos_ = size_;
      return value;
    }
    std::memcpy(&value, data_ + pos_, sizeof(T));
    pos_ += sizeof(T);
    return value;
  }
  uint8_t U8() { return Read<uint8_t>(); }
  uint16_t U16() { return Read<uint16_t>(); }
  uint32_t U32() { return Read<uint32_t>(); }
  uint64_t U64() { return Read<uint64_t>(); }
  int32_t I32() { return Read<int32_t>(); }
  float F32() { return Read<float>(); }
  const uint8_t* Bytes(size_t n) {
    if (size_ - pos_ < n) {
      ok_ = false;
      pos_ = size_;
      return nullptr;
    }
    const uint8_t* at = data_ + pos_;
    pos_ += n;
    return at;
  }
  std::string String() {
    const uint32_t n = U32();
    const uint8_t* at = Bytes(n);
    return at ? std::string(reinterpret_cast<const char*>(at), n) : "";
  }
  size_t remaining() const { return size_ - pos_; }
  const uint8_t* here() const { return data_ + pos_; }
  bool ok() const { return ok_; }

 private:
  const uint8_t* data_;
  size_t size_;
  size_t pos_ = 0;
  bool ok_ = true;
};

// ---- The tab, as the stream says it looks ----------------------------------

struct Fragment {
  SkIRect rect;
  sk_sp<SkPicture> picture;
};

// A scrollbar layer's look (record 7): its track, and its thumb where the
// page has it.
struct Scrollbar {
  bool vertical = true;
  uint32_t scroller = 0;  // the scroller it shows
  SkRect thumb = SkRect::MakeEmpty();  // layer px
  float thumb_opacity = 1;
  float travel = 0;  // layer px per scroll unit
  SkSize thumb_size = {1, 1};  // what the thumb picture was painted at
  sk_sp<SkPicture> thumb_picture;
  sk_sp<SkPicture> track_picture;  // at the layer's bounds
};

struct Layer {
  uint8_t kind = 6;
  float width = 0;
  float height = 0;
  SkM44 transform;
  SkRect clip = SkRect::MakeEmpty();
  float opacity = 1;
  SkColor4f color = SkColors::kTransparent;
  std::vector<Fragment> fragments;
  uint32_t scroller = 0;  // the scroll node that moves it (0: none)
  Scrollbar scrollbar;  // kScrollbar
  uint32_t group = 0;  // the innermost group it's in (record 8; 0: none)
};

// Layers drawn together, then blended into what's under them (record 8:
// a CSS mask or clip-path's mask layer blends DstIn).
struct Group {
  uint32_t parent = 0;
  SkBlendMode blend = SkBlendMode::kSrcOver;
};

// A scroll node (record 6), and what the viewer scrolled it by that the
// server's frames don't show yet.
struct Scroller {
  uint32_t parent = 0;
  float x = 0, y = 0;          // offset, scroll units
  float max_x = 0, max_y = 0;  // the most it scrolls
  SkRect container = SkRect::MakeEmpty();  // viewport device px
  float scale = 1;  // device px per scroll unit
  // Local: scrolled here, not yet in the server's offset.
  float ahead_x = 0, ahead_y = 0;
};

struct State {
  uint32_t width = 0, height = 0;  // device px
  float scale = 1;
  SkColor4f background = SkColors::kWhite;
  std::map<uint32_t, sk_sp<SkTypeface>> typefaces;
  std::map<uint64_t, sk_sp<SkImage>> images;
  std::vector<uint32_t> order;
  std::map<uint32_t, Layer> layers;
  std::map<uint32_t, Scroller> scrollers;
  std::map<uint32_t, Group> groups;
  std::vector<uint64_t> missing_images;  // asked for, not there (tests)
};

State& S() {
  static State* state = new State;
  return *state;
}

sk_sp<SkFontMgr>& FontMgr() {
  static sk_sp<SkFontMgr>* mgr = new sk_sp<SkFontMgr>(SkFontMgr_New_Custom_Empty());
  return *mgr;
}

// ---- Records -------------------------------------------------------------------

// A typeface sent as its glyphs' paths (kind 2; skia_stream_format.h).
sk_sp<SkTypeface> GlyphPathsTypeface(Reader& r) {
  SkFontMetrics metrics = {};
  metrics.fAscent = r.F32();
  metrics.fDescent = r.F32();
  metrics.fLeading = r.F32();
  metrics.fTop = r.F32();
  metrics.fBottom = r.F32();
  const uint32_t count = r.U32();
  SkCustomTypefaceBuilder builder;
  builder.setMetrics(metrics);
  for (uint32_t i = 0; i < count && r.ok(); ++i) {
    const uint16_t glyph = r.U16();
    r.U16();
    const float advance = r.F32();
    const uint32_t length = r.U32();
    const uint8_t* bytes = r.Bytes(length);
    if (!bytes) {
      break;
    }
    // Copied: SkPath reads only from 4-byte aligned memory.
    sk_sp<SkData> aligned = SkData::MakeWithCopy(bytes, length);
    std::optional<SkPath> path =
        SkPath::ReadFromMemory(aligned->data(), aligned->size());
    builder.setGlyph(glyph, advance, path.value_or(SkPath()));
  }
  return r.ok() ? builder.detach() : nullptr;
}

void ReadTypeface(Reader& r) {
  const uint32_t id = r.U32();
  const uint8_t kind = r.U8();
  r.Bytes(3);
  const int collection = static_cast<int>(r.U32());
  std::vector<SkFontArguments::VariationPosition::Coordinate> axes(r.U32());
  if (!r.ok() || axes.size() > 64) {
    return;
  }
  for (auto& axis : axes) {
    axis.axis = r.U32();
    axis.value = r.F32();
  }
  r.String();  // family
  if (kind == 2) {
    if (sk_sp<SkTypeface> typeface = GlyphPathsTypeface(r)) {
      S().typefaces[id] = std::move(typeface);
    }
    return;
  }
  const size_t size = r.remaining();
  sk_sp<SkData> data = SkData::MakeWithCopy(r.here(), size);
  if (!r.ok()) {
    return;
  }
  sk_sp<SkTypeface> typeface;
  if (kind == 0) {
    SkFontArguments args;
    args.setCollectionIndex(collection);
    if (!axes.empty()) {
      args.setVariationDesignPosition(
          {axes.data(), static_cast<int>(axes.size())});
    }
    typeface = FontMgr()->makeFromStream(
        std::make_unique<SkMemoryStream>(std::move(data)), args);
  }
  // Kind 1 (a font by name, which only its own Mac has) isn't sent any
  // more.
  if (typeface) {
    S().typefaces[id] = std::move(typeface);
  }
}

void ReadLayers(Reader& r) {
  State& s = S();
  const uint32_t count = r.U32();
  std::vector<uint32_t> order;
  std::map<uint32_t, Layer> layers;
  for (uint32_t i = 0; i < count && r.ok(); ++i) {
    const uint32_t id = r.U32();
    const uint8_t kind = r.U8();
    r.Bytes(3);
    const float width = static_cast<float>(r.U32());
    const float height = static_cast<float>(r.U32());
    auto old = s.layers.find(id);
    Layer layer = old != s.layers.end() ? std::move(old->second) : Layer();
    layer.kind = kind;
    layer.width = width;
    layer.height = height;
    order.push_back(id);
    layers[id] = std::move(layer);
  }
  s.order = std::move(order);
  s.layers = std::move(layers);
}

sk_sp<SkImage> StreamImage(const void* data,
                           size_t length,
                           std::optional<SkAlphaType>,
                           void*) {
  if (length != 8) {
    return nullptr;
  }
  uint64_t id;
  std::memcpy(&id, data, 8);
  auto it = S().images.find(id);
  if (it == S().images.end()) {
    S().missing_images.push_back(id);
    return nullptr;
  }
  return it->second;
}

sk_sp<SkTypeface> StreamTypeface(SkStream& stream, void*) {
  uint32_t id = 0;
  if (stream.read(&id, sizeof(id)) != sizeof(id)) {
    return nullptr;
  }
  auto it = S().typefaces.find(id);
  return it != S().typefaces.end() ? it->second : nullptr;
}

void ReadFragment(Reader& r) {
  const uint32_t id = r.U32();
  const uint8_t flags = r.U8();
  r.Bytes(3);
  const int x = r.I32();
  const int y = r.I32();
  const int width = r.I32();
  const int height = r.I32();
  auto layer = S().layers.find(id);
  if (!r.ok() || layer == S().layers.end()) {
    return;
  }
  SkDeserialProcs procs;
  procs.fImageProc = &StreamImage;
  procs.fTypefaceStreamProc = &StreamTypeface;
  sk_sp<SkPicture> picture =
      SkPicture::MakeFromData(r.here(), r.remaining(), &procs);
  if (!picture) {
    return;
  }
  std::vector<Fragment>& fragments = layer->second.fragments;
  const SkIRect rect = SkIRect::MakeXYWH(x, y, width, height);
  if (flags & kReplace) {
    fragments.clear();
  }
  // Older fragments under this one are gone.
  std::erase_if(fragments,
                [&](const Fragment& older) { return rect.contains(older.rect); });
  fragments.push_back({rect, std::move(picture)});
}

sk_sp<SkPicture> ReadPicture(Reader& r) {
  const uint32_t length = r.U32();
  const uint8_t* bytes = r.Bytes(length);
  if (!bytes) {
    return nullptr;
  }
  SkDeserialProcs procs;
  procs.fImageProc = &StreamImage;
  procs.fTypefaceStreamProc = &StreamTypeface;
  return SkPicture::MakeFromData(bytes, length, &procs);
}

void ReadScrollbars(Reader& r) {
  const uint32_t count = r.U32();
  for (uint32_t i = 0; i < count && r.ok(); ++i) {
    const uint32_t id = r.U32();
    Scrollbar in;
    in.vertical = r.U8() != 0;
    const uint8_t parts = r.U8();
    r.U16();
    in.scroller = r.U32();
    const float x = r.F32();
    const float y = r.F32();
    const float w = r.F32();
    const float h = r.F32();
    in.thumb = SkRect::MakeXYWH(x, y, w, h);
    in.thumb_opacity = r.F32();
    in.travel = r.F32();
    auto layer = S().layers.find(id);
    Scrollbar* out = layer != S().layers.end() ? &layer->second.scrollbar
                                               : nullptr;
    if (out) {
      in.thumb_size = out->thumb_size;
      in.thumb_picture = out->thumb_picture;
      in.track_picture = out->track_picture;
    }
    if (parts & kThumbPicture) {
      const float tw = r.F32();
      const float th = r.F32();
      in.thumb_size = SkSize::Make(tw, th);
      in.thumb_picture = ReadPicture(r);
    }
    if (parts & kTrackPicture) {
      in.track_picture = ReadPicture(r);
    }
    if (out) {
      *out = std::move(in);
    }
  }
}

void ReadGroups(Reader& r) {
  State& s = S();
  s.groups.clear();
  const uint32_t count = r.U32();
  for (uint32_t i = 0; i < count && r.ok(); ++i) {
    const uint32_t id = r.U32();
    Group group;
    group.parent = r.U32();
    const uint8_t blend = r.U8();
    r.Bytes(3);
    if (blend <= static_cast<uint8_t>(SkBlendMode::kLastMode)) {
      group.blend = static_cast<SkBlendMode>(blend);
    }
    s.groups[id] = group;
  }
  for (auto& [id, layer] : s.layers) {
    layer.group = 0;
  }
  const uint32_t layers = r.U32();
  for (uint32_t i = 0; i < layers && r.ok(); ++i) {
    const uint32_t layer_id = r.U32();
    const uint32_t group = r.U32();
    if (auto layer = s.layers.find(layer_id); layer != s.layers.end()) {
      layer->second.group = group;
    }
  }
}

// The groups a layer in `group` is in, outermost first.
std::vector<uint32_t> GroupChain(uint32_t group) {
  std::vector<uint32_t> chain;
  for (int depth = 0; group && depth < 64; ++depth) {
    auto it = S().groups.find(group);
    if (it == S().groups.end()) {
      break;
    }
    chain.insert(chain.begin(), group);
    group = it->second.parent;
  }
  return chain;
}

void ReadProperties(Reader& r) {
  const uint32_t count = r.U32();
  for (uint32_t i = 0; i < count && r.ok(); ++i) {
    const uint32_t id = r.U32();
    std::array<float, 16> m;
    for (float& value : m) {
      value = r.F32();
    }
    const float x = r.F32();
    const float y = r.F32();
    const float w = r.F32();
    const float h = r.F32();
    const float opacity = r.F32();
    SkColor4f color;
    color.fR = r.F32();
    color.fG = r.F32();
    color.fB = r.F32();
    color.fA = r.F32();
    auto layer = S().layers.find(id);
    if (layer == S().layers.end()) {
      continue;
    }
    layer->second.transform = SkM44::RowMajor(m.data());
    layer->second.clip = SkRect::MakeXYWH(x, y, w, h);
    layer->second.opacity = opacity;
    layer->second.color = color;
  }
}

void ReadPropertyChanges(Reader& r) {
  const uint32_t count = r.U32();
  for (uint32_t i = 0; i < count && r.ok(); ++i) {
    const uint32_t id = r.U32();
    const uint8_t fields = r.U8();
    r.Bytes(3);
    auto layer = S().layers.find(id);
    Layer scratch;
    Layer& l = layer != S().layers.end() ? layer->second : scratch;
    if (fields & kChangedTranslation) {
      const float x = r.F32();
      const float y = r.F32();
      l.transform.setRC(0, 3, x);
      l.transform.setRC(1, 3, y);
    }
    if (fields & kChangedTransform) {
      std::array<float, 16> m;
      for (float& value : m) {
        value = r.F32();
      }
      l.transform = SkM44::RowMajor(m.data());
    }
    if (fields & kChangedClip) {
      const float x = r.F32();
      const float y = r.F32();
      const float w = r.F32();
      const float h = r.F32();
      l.clip = SkRect::MakeXYWH(x, y, w, h);
    }
    if (fields & kChangedOpacity) {
      l.opacity = r.F32();
    }
    if (fields & kChangedColor) {
      l.color.fR = r.F32();
      l.color.fG = r.F32();
      l.color.fB = r.F32();
      l.color.fA = r.F32();
    }
  }
}

// What the server's offset moved since the last record is no longer ahead.
float Settle(float ahead, float moved) {
  if (ahead > 0) {
    return std::max(0.f, ahead - std::max(0.f, moved));
  }
  return std::min(0.f, ahead - std::min(0.f, moved));
}

void ReadScrolling(Reader& r) {
  State& s = S();
  std::map<uint32_t, Scroller> scrollers;
  const uint32_t count = r.U32();
  for (uint32_t i = 0; i < count && r.ok(); ++i) {
    const uint32_t id = r.U32();
    Scroller node;
    node.parent = r.U32();
    node.x = r.F32();
    node.y = r.F32();
    node.max_x = r.F32();
    node.max_y = r.F32();
    const float cx = r.F32();
    const float cy = r.F32();
    const float cw = r.F32();
    const float ch = r.F32();
    node.container = SkRect::MakeXYWH(cx, cy, cw, ch);
    node.scale = r.F32();
    if (auto old = s.scrollers.find(id); old != s.scrollers.end()) {
      node.ahead_x = Settle(old->second.ahead_x, node.x - old->second.x);
      node.ahead_y = Settle(old->second.ahead_y, node.y - old->second.y);
    }
    scrollers[id] = node;
  }
  s.scrollers = std::move(scrollers);
  const uint32_t layers = r.U32();
  for (auto& [id, layer] : s.layers) {
    layer.scroller = 0;
  }
  for (uint32_t i = 0; i < layers && r.ok(); ++i) {
    const uint32_t layer_id = r.U32();
    const uint32_t scroller = r.U32();
    if (auto layer = s.layers.find(layer_id); layer != s.layers.end()) {
      layer->second.scroller = scroller;
    }
  }
}

// How far a layer moves on screen from scrolling done here, in device px:
// its scroller's and every scroller around that.
SkV2 LocalScroll(uint32_t scroller) {
  SkV2 moved = {0, 0};
  const auto& scrollers = S().scrollers;
  for (int depth = 0; scroller && depth < 64; ++depth) {
    auto it = scrollers.find(scroller);
    if (it == scrollers.end()) {
      break;
    }
    moved.x -= it->second.ahead_x * it->second.scale;
    moved.y -= it->second.ahead_y * it->second.scale;
    scroller = it->second.parent;
  }
  return moved;
}

// A scrollbar layer, in its own px: the track, then the thumb where the
// page has it, moved by what the viewer scrolled ahead.
void DrawScrollbar(SkCanvas* canvas, const Layer& layer, const SkRect& bounds) {
  const Scrollbar& bar = layer.scrollbar;
  canvas->saveLayerAlphaf(&bounds, layer.opacity);
  if (bar.track_picture) {
    canvas->drawPicture(bar.track_picture);
  }
  if (bar.thumb_picture && !bar.thumb.isEmpty() && bar.thumb_size.width() > 0 &&
      bar.thumb_size.height() > 0) {
    SkRect thumb = bar.thumb;
    auto scroller = S().scrollers.find(bar.scroller);
    if (scroller != S().scrollers.end()) {
      const float ahead = bar.vertical ? scroller->second.ahead_y
                                       : scroller->second.ahead_x;
      thumb.offset(bar.vertical ? 0 : ahead * bar.travel,
                   bar.vertical ? ahead * bar.travel : 0);
    }
    SkAutoCanvasRestore restore(canvas, /*doSave=*/true);
    canvas->translate(thumb.x(), thumb.y());
    canvas->scale(thumb.width() / bar.thumb_size.width(),
                  thumb.height() / bar.thumb_size.height());
    const SkRect painted = SkRect::MakeSize(bar.thumb_size);
    canvas->saveLayerAlphaf(&painted, bar.thumb_opacity);
    canvas->drawPicture(bar.thumb_picture);
    canvas->restore();
  }
  canvas->restore();
}

// ---- GL -------------------------------------------------------------------------

EMSCRIPTEN_WEBGL_CONTEXT_HANDLE g_gl = 0;
sk_sp<GrDirectContext>& Context() {
  static sk_sp<GrDirectContext>* context = new sk_sp<GrDirectContext>;
  return *context;
}
sk_sp<SkSurface>& Surface() {
  static sk_sp<SkSurface>* surface = new sk_sp<SkSurface>;
  return *surface;
}
int g_canvas_width = 0;
uint32_t g_debug_skip = 0;  // a layer not to draw (tests)
int g_canvas_height = 0;

}  // namespace

extern "C" {

// Makes the WebGL 2 context on the canvas `selector` ("#id") and Skia's
// context on it. False if WebGL 2 isn't there.
EMSCRIPTEN_KEEPALIVE bool tw_init(const char* selector) {
  EmscriptenWebGLContextAttributes attrs;
  emscripten_webgl_init_context_attributes(&attrs);
  attrs.majorVersion = 2;
  attrs.alpha = true;  // pixel regions show through from underneath
  attrs.premultipliedAlpha = true;
  attrs.antialias = false;  // Skia antialiases itself
  attrs.depth = false;
  attrs.stencil = true;
  attrs.enableExtensionsByDefault = true;
  attrs.powerPreference = EM_WEBGL_POWER_PREFERENCE_HIGH_PERFORMANCE;
  g_gl = emscripten_webgl_create_context(selector, &attrs);
  if (g_gl <= 0 || emscripten_webgl_make_context_current(g_gl) !=
                       EMSCRIPTEN_RESULT_SUCCESS) {
    return false;
  }
  Context() = GrDirectContexts::MakeGL(GrGLInterfaces::MakeWebGL());
  return Context() != nullptr;
}

// The canvas's drawing buffer changed size (device px).
EMSCRIPTEN_KEEPALIVE void tw_resize(int width, int height) {
  if (!Context() || (width == g_canvas_width && height == g_canvas_height &&
                     Surface())) {
    return;
  }
  g_canvas_width = width;
  g_canvas_height = height;
  Surface().reset();
  Context()->resetContext();
  GrGLFramebufferInfo info;
  info.fFBOID = 0;
  info.fFormat = 0x8058;  // GL_RGBA8
  auto target = GrBackendRenderTargets::MakeGL(width, height, /*sampleCnt=*/0,
                                               /*stencilBits=*/8, info);
  Surface() = SkSurfaces::WrapBackendRenderTarget(
      Context().get(), target, kBottomLeft_GrSurfaceOrigin,
      kRGBA_8888_SkColorType, SkColorSpace::MakeSRGB(), nullptr);
}

// One of the stream's images, decoded by the browser: unpremultiplied
// RGBA, `width` * `height` * 4 bytes (copied).
EMSCRIPTEN_KEEPALIVE void tw_add_image(uint32_t id_low,
                                       uint32_t id_high,
                                       int width,
                                       int height,
                                       const uint8_t* rgba) {
  const uint64_t id = (static_cast<uint64_t>(id_high) << 32) | id_low;
  // Premultiplied here, once, as Skia draws them.
  const SkImageInfo unpremul = SkImageInfo::Make(
      width, height, kRGBA_8888_SkColorType, kUnpremul_SkAlphaType,
      SkColorSpace::MakeSRGB());
  SkBitmap bitmap;
  if (!bitmap.tryAllocPixels(unpremul.makeAlphaType(kPremul_SkAlphaType)) ||
      !SkPixmap(unpremul, rgba, width * 4).readPixels(bitmap.pixmap())) {
    return;
  }
  bitmap.setImmutable();
  if (sk_sp<SkImage> image = bitmap.asImage()) {
    S().images[id] = std::move(image);
  }
}

// Applies one message (its images already added). False if it isn't one.
EMSCRIPTEN_KEEPALIVE bool tw_apply(const uint8_t* bytes, size_t size) {
  Reader r(bytes, size);
  const uint8_t* magic = r.Bytes(4);
  if (!magic || std::memcmp(magic, "TWSK", 4) != 0 || r.U16() != 1) {
    return false;
  }
  State& s = S();
  const uint16_t flags = r.U16();
  r.U64();  // number
  r.U64();  // time
  const uint32_t width = r.U32();
  const uint32_t height = r.U32();
  const float scale = r.F32();
  SkColor4f background;
  background.fR = r.F32();
  background.fG = r.F32();
  background.fB = r.F32();
  background.fA = r.F32();
  const uint32_t records = r.U32();
  if (!r.ok()) {
    return false;
  }
  if (flags & kSnapshot) {
    // Images were added for this message already: keep those.
    s.typefaces.clear();
    s.layers.clear();
    s.order.clear();
    s.scrollers.clear();
    s.groups.clear();
  }
  s.width = width;
  s.height = height;
  s.scale = scale;
  s.background = background;
  for (uint32_t i = 0; i < records && r.ok(); ++i) {
    const uint16_t type = r.U16();
    r.U16();
    const uint32_t length = r.U32();
    const uint8_t* payload = r.Bytes(length);
    if (!payload) {
      break;
    }
    Reader record(payload, length);
    switch (type) {
      case kTypeface:
        ReadTypeface(record);
        break;
      case kLayers:
        ReadLayers(record);
        break;
      case kFragment:
        ReadFragment(record);
        break;
      case kProperties:
        ReadProperties(record);
        break;
      case kScrolling:
        ReadScrolling(record);
        break;
      case kScrollbars:
        ReadScrollbars(record);
        break;
      case kGroups:
        ReadGroups(record);
        break;
      case kPropertyChanges:
        ReadPropertyChanges(record);
        break;
      default:
        break;  // images (added already), and records this doesn't know
    }
  }
  return r.ok();
}

// Drops the images no picture holds (after a snapshot).
EMSCRIPTEN_KEEPALIVE void tw_drop_images_except(const uint32_t* ids,
                                                int count) {
  std::map<uint64_t, sk_sp<SkImage>> kept;
  for (int i = 0; i < count; ++i) {
    const uint64_t id =
        (static_cast<uint64_t>(ids[2 * i + 1]) << 32) | ids[2 * i];
    if (auto it = S().images.find(id); it != S().images.end()) {
      kept[id] = it->second;
    }
  }
  S().images = std::move(kept);
}

EMSCRIPTEN_KEEPALIVE uint32_t tw_width() { return S().width; }
EMSCRIPTEN_KEEPALIVE uint32_t tw_height() { return S().height; }
EMSCRIPTEN_KEEPALIVE float tw_scale() { return S().scale; }

// The pixel regions (layers Skia doesn't draw), in paint order, as x, y,
// w, h in viewport device px (the layer's bounds on screen, clipped), into
// `out` (4 floats each, at most `max`). Returns how many there are.
EMSCRIPTEN_KEEPALIVE int tw_regions(float* out, int max) {
  int n = 0;
  for (uint32_t id : S().order) {
    const Layer& layer = S().layers.at(id);
    if (!IsPixels(layer.kind)) {
      continue;
    }
    const SkV2 moved = LocalScroll(layer.scroller);
    SkRect rect = SkMatrix(layer.transform.asM33())
                      .mapRect(SkRect::MakeWH(layer.width, layer.height))
                      .makeOffset(moved.x, moved.y);
    if (!rect.intersect(layer.clip)) {
      continue;
    }
    if (n < max) {
      out[4 * n] = rect.x();
      out[4 * n + 1] = rect.y();
      out[4 * n + 2] = rect.width();
      out[4 * n + 3] = rect.height();
    }
    ++n;
  }
  return n;
}

// Draws the tab, `fit` canvas px per viewport device px, at the top left.
// Pixel regions are left transparent, for what's under the canvas.
EMSCRIPTEN_KEEPALIVE void tw_draw(float fit) {
  SkSurface* surface = Surface().get();
  if (!surface) {
    return;
  }
  const State& s = S();
  SkCanvas* canvas = surface->getCanvas();
  canvas->clear(SkColors::kTransparent);
  canvas->save();
  canvas->scale(fit, fit);
  canvas->clipRect(SkRect::MakeWH(s.width, s.height));
  canvas->drawColor(s.background);
  std::vector<uint32_t> open;  // the groups drawing now, outermost first
  for (uint32_t id : s.order) {
    const Layer& layer = s.layers.at(id);
    if (id == g_debug_skip) {
      continue;
    }
    // Leave the groups it isn't in, enter those it is.
    const std::vector<uint32_t> chain = GroupChain(layer.group);
    size_t same = 0;
    while (same < open.size() && same < chain.size() &&
           open[same] == chain[same]) {
      ++same;
    }
    for (; open.size() > same; open.pop_back()) {
      canvas->restore();
    }
    for (size_t i = same; i < chain.size(); ++i) {
      SkPaint blend;
      blend.setBlendMode(S().groups.at(chain[i]).blend);
      canvas->saveLayer(nullptr, &blend);
      open.push_back(chain[i]);
    }
    SkAutoCanvasRestore restore(canvas, /*doSave=*/true);
    canvas->clipRect(layer.clip);
    const SkV2 moved = LocalScroll(layer.scroller);
    canvas->translate(moved.x, moved.y);
    canvas->concat(layer.transform);
    const SkRect bounds = SkRect::MakeWH(layer.width, layer.height);
    canvas->clipRect(bounds);
    if (layer.kind == kScrollbar) {
      DrawScrollbar(canvas, layer, bounds);
      continue;
    }
    if (IsPixels(layer.kind)) {
      // A hole: the frame capture's pixels show through.
      SkPaint clear;
      clear.setBlendMode(SkBlendMode::kClear);
      canvas->drawRect(bounds, clear);
      continue;
    }
    if (layer.kind == kColor) {
      SkPaint paint;
      paint.setColor(layer.color);
      paint.setAlphaf(paint.getAlphaf() * layer.opacity);
      canvas->drawRect(bounds, paint);
      continue;
    }
    // A layer of its own: fragments clear their rects as they draw.
    canvas->saveLayerAlphaf(&bounds, layer.opacity);
    for (const Fragment& fragment : layer.fragments) {
      SkAutoCanvasRestore inner(canvas, /*doSave=*/true);
      canvas->clipRect(SkRect::Make(fragment.rect));
      canvas->drawPicture(fragment.picture);
    }
    canvas->restore();
  }
  for (; !open.empty(); open.pop_back()) {
    canvas->restore();
  }
  canvas->restore();
  Context()->flushAndSubmit();
}

// ---- Local scrolling ----------------------------------------------------------

// The scroller a wheel at (x, y) viewport device px moving (dx, dy) scroll
// units would scroll: the innermost one there that can still move that
// way, else the outermost (the page). 0: none.
EMSCRIPTEN_KEEPALIVE uint32_t tw_scroll_target(float x, float y, float dx,
                                               float dy) {
  const auto& scrollers = S().scrollers;
  uint32_t best = 0;
  float best_area = 0;
  uint32_t root = 0;
  float root_area = 0;
  for (const auto& [id, node] : scrollers) {
    const float area = node.container.width() * node.container.height();
    if (node.max_x <= 0 && node.max_y <= 0) {
      continue;
    }
    if (area > root_area) {
      root = id;
      root_area = area;
    }
    if (!node.container.contains(x, y)) {
      continue;
    }
    const float at_x = node.x + node.ahead_x;
    const float at_y = node.y + node.ahead_y;
    const bool can = (dx > 0 && at_x < node.max_x) ||
                     (dx < 0 && at_x > 0) || (dy > 0 && at_y < node.max_y) ||
                     (dy < 0 && at_y > 0);
    if (can && (!best || area < best_area)) {
      best = id;
      best_area = area;
    }
  }
  return best ? best : root;
}

// Scrolls `id` here by (dx, dy) scroll units, within its range, ahead of
// the server. Returns false if it couldn't move.
EMSCRIPTEN_KEEPALIVE bool tw_scroll_by(uint32_t id, float dx, float dy) {
  auto it = S().scrollers.find(id);
  if (it == S().scrollers.end()) {
    return false;
  }
  Scroller& node = it->second;
  const float to_x = std::clamp(node.x + node.ahead_x + dx, 0.f,
                                std::max(0.f, node.max_x));
  const float to_y = std::clamp(node.y + node.ahead_y + dy, 0.f,
                                std::max(0.f, node.max_y));
  const float new_x = to_x - node.x;
  const float new_y = to_y - node.y;
  const bool moved = new_x != node.ahead_x || new_y != node.ahead_y;
  node.ahead_x = new_x;
  node.ahead_y = new_y;
  return moved;
}

// Drops what's still ahead of the server (it didn't follow: the page
// stopped the scroll, or snapped). True if anything was.
EMSCRIPTEN_KEEPALIVE bool tw_scroll_settle() {
  bool any = false;
  for (auto& [id, node] : S().scrollers) {
    any = any || node.ahead_x != 0 || node.ahead_y != 0;
    node.ahead_x = 0;
    node.ahead_y = 0;
  }
  return any;
}

// The layers as text (for tests: viewer.js's airsideDebug()): one line
// each. Valid until the next call.
EMSCRIPTEN_KEEPALIVE const char* tw_debug() {
  static std::string* out = new std::string;
  out->clear();
  char line[256];
  for (uint32_t id : S().order) {
    const Layer& l = S().layers.at(id);
    snprintf(line, sizeof(line),
             "%u kind %u %gx%g at %g,%g clip %g,%g %gx%g opacity %g "
             "fragments %zu scroller %u group %u\n",
             id, l.kind, l.width, l.height, l.transform.rc(0, 3),
             l.transform.rc(1, 3), l.clip.x(), l.clip.y(), l.clip.width(),
             l.clip.height(), l.opacity, l.fragments.size(), l.scroller,
             l.group);
    *out += line;
    if (l.kind == kScrollbar) {
      const Scrollbar& b = l.scrollbar;
      snprintf(line, sizeof(line),
               "  scrollbar of %u: thumb %g,%g %gx%g opacity %g travel %g "
               "pictures %d%d\n",
               b.scroller, b.thumb.x(), b.thumb.y(), b.thumb.width(),
               b.thumb.height(), b.thumb_opacity, b.travel,
               b.thumb_picture != nullptr, b.track_picture != nullptr);
      *out += line;
    }
  }
  snprintf(line, sizeof(line), "images %zu, missing %zu", S().images.size(),
           S().missing_images.size());
  *out += line;
  for (uint64_t id : S().missing_images) {
    snprintf(line, sizeof(line), " %llx", static_cast<unsigned long long>(id));
    *out += line;
  }
  for (const auto& [id, image] : S().images) {
    snprintf(line, sizeof(line), " [%llx %dx%d]",
             static_cast<unsigned long long>(id), image->width(),
             image->height());
    *out += line;
  }
  *out += "\n";
  for (const auto& [id, n] : S().scrollers) {
    snprintf(line, sizeof(line),
             "scroller %u parent %u at %g,%g of %g,%g ahead %g,%g in %g,%g "
             "%gx%g scale %g\n",
             id, n.parent, n.x, n.y, n.max_x, n.max_y, n.ahead_x, n.ahead_y,
             n.container.x(), n.container.y(), n.container.width(),
             n.container.height(), n.scale);
    *out += line;
  }
  return out->c_str();
}

// Tests: leaves layer `id` out of tw_draw (0: none).
EMSCRIPTEN_KEEPALIVE void tw_debug_skip(uint32_t id) {
  g_debug_skip = id;
}

// Device px per scroll unit of `id` (0 if there's no such scroller).
EMSCRIPTEN_KEEPALIVE float tw_scroll_scale(uint32_t id) {
  auto it = S().scrollers.find(id);
  return it == S().scrollers.end() ? 0 : it->second.scale;
}

}  // extern "C"
