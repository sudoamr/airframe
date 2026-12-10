#ifndef AIRSIDE_COMMON_SKIA_STREAM_REPLAY_H_
#define AIRSIDE_COMMON_SKIA_STREAM_REPLAY_H_

// Replaying the Skia stream (common/skia_stream_format.h) as a viewer does:
// its messages applied in order, then the viewport drawn on any SkCanvas
// (a bitmap's, or a PDF page's, which keeps it vector). Used by
// tools/skp_replay.cc and the server's vector page shots
// (server/vector_shot.h). The browser viewer has its own, in WebAssembly
// (viewer/wasm/viewer.cc).

#include <stdint.h>

#include <algorithm>
#include <array>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/containers/span.h"
#include "base/logging.h"
#include "base/numerics/byte_conversions.h"
#include "base/strings/stringprintf.h"
#include "airside/common/skia_stream_format.h"
#include "skia/ext/font_utils.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkBlendMode.h"
#include "third_party/skia/include/core/SkCanvas.h"
#include "third_party/skia/include/core/SkColor.h"
#include "third_party/skia/include/core/SkColorSpace.h"
#include "third_party/skia/include/core/SkData.h"
#include "third_party/skia/include/core/SkFontArguments.h"
#include "third_party/skia/include/core/SkFontMetrics.h"
#include "third_party/skia/include/core/SkFontMgr.h"
#include "third_party/skia/include/core/SkImage.h"
#include "third_party/skia/include/core/SkM44.h"
#include "third_party/skia/include/core/SkPaint.h"
#include "third_party/skia/include/core/SkPath.h"
#include "third_party/skia/include/core/SkPicture.h"
#include "third_party/skia/include/core/SkRect.h"
#include "third_party/skia/include/core/SkSerialProcs.h"
#include "third_party/skia/include/core/SkStream.h"
#include "third_party/skia/include/core/SkTypeface.h"
#include "third_party/skia/include/utils/SkCustomTypeface.h"

namespace airframe::skia_stream {

// Encoded image bytes as pixels, without applying EXIF orientation (the
// page's pictures draw images as decoded, and orient them themselves).
sk_sp<SkImage> DecodeStreamImage(base::span<const uint8_t> bytes);

// A Record's name, for people ("fragment").
std::string_view RecordName(int type);

// What a viewer keeps of a stream: resources by id, and each layer's fragments;
// Draw() and DrawTo() draw the viewport as the stream says it looks.
class Replay {
 public:
  Replay();
  Replay(const Replay&) = delete;
  Replay& operator=(const Replay&) = delete;
  ~Replay();

  // False if the message isn't one this reads.
  bool Apply(base::span<const uint8_t> message) {
    Reader reader(message);
    std::optional<Header> header = ReadHeader(reader);
    if (!header) {
      return false;
    }
    if (header->flags & kSnapshot) {
      typefaces_.clear();
      images_.clear();
      layers_.clear();
      order_.clear();
      groups_.clear();
      ++snapshots_;
    }
    header_ = *header;
    last_.clear();
    for (uint32_t i = 0; i < header->records && reader.ok(); ++i) {
      const auto type = static_cast<Record>(reader.U16());
      reader.U16();
      const uint32_t length = reader.U32();
      record_bytes_[static_cast<int>(type)] += kRecordHeaderSize + length;
      last_.push_back({type, length});
      Reader record(reader.Bytes(length));
      switch (type) {
        case Record::kTypeface:
          ReadTypeface(record);
          break;
        case Record::kImage:
          ReadImage(record);
          break;
        case Record::kLayers:
          ReadLayers(record);
          break;
        case Record::kFragment:
          ReadFragment(record);
          break;
        case Record::kProperties:
          ReadProperties(record);
          break;
        case Record::kScrolling:
          break;  // only for scrolling in a viewer: offsets are in transforms
        case Record::kScrollbars:
          ReadScrollbars(record);
          break;
        case Record::kGroups:
          ReadGroups(record);
          break;
        case Record::kPropertyChanges:
          ReadPropertyChanges(record);
          break;
      }
    }
    return reader.ok();
  }

  // The viewport as the stream says it looks now, as pixels.
  SkBitmap Draw() const {
    // sRGB, as the screenshots: CSS colors draw as they are, images with
    // a profile are converted.
    SkBitmap bitmap;
    bitmap.allocPixels(SkImageInfo::MakeN32Premul(
        static_cast<int>(std::max(1u, header_.width)),
        static_cast<int>(std::max(1u, header_.height)),
        SkColorSpace::MakeSRGB()));
    SkCanvas canvas(bitmap);
    DrawTo(canvas, nullptr);
    return bitmap;
  }

  // Draws it on `canvas` (any canvas: a PDF's keeps it vector), in device
  // px. Areas Skia doesn't draw (video, canvas, WebGL) are left out, or
  // `pixels` fills them: it gets the canvas, its clip on that area, and
  // its matrix back at the viewport's.
  using PixelsFill = void (*)(SkCanvas& canvas, void* context);
  void DrawTo(SkCanvas& canvas, PixelsFill pixels, void* context = nullptr) const {
    const auto& bg = header_.background;
    canvas.drawColor(SkColor4f{bg[0], bg[1], bg[2], bg[3]});
    const SkM44 viewport = canvas.getLocalToDevice();
    std::vector<uint32_t> open;  // the groups drawing now, outermost first
    for (uint32_t id : order_) {
      const Layer& layer = layers_.at(id);
      if (IsPixels(layer.kind)) {
        // Pixels: the frame capture's.
        if (pixels) {
          SkAutoCanvasRestore restore(&canvas, /*doSave=*/true);
          canvas.clipRect(layer.clip);
          canvas.concat(layer.transform);
          canvas.clipRect(SkRect::MakeWH(layer.width, layer.height));
          canvas.setMatrix(viewport);
          pixels(canvas, context);
        }
        continue;
      }
      // Leave the groups it isn't in, enter those it is.
      std::vector<uint32_t> chain;
      for (uint32_t group = layer.group; group && chain.size() < 64;) {
        auto it = groups_.find(group);
        if (it == groups_.end()) {
          break;
        }
        chain.insert(chain.begin(), group);
        group = it->second.parent;
      }
      size_t same = 0;
      while (same < open.size() && same < chain.size() &&
             open[same] == chain[same]) {
        ++same;
      }
      for (; open.size() > same; open.pop_back()) {
        canvas.restore();
      }
      for (size_t i = same; i < chain.size(); ++i) {
        SkPaint blend;
        blend.setBlendMode(groups_.at(chain[i]).blend);
        canvas.saveLayer(nullptr, &blend);
        open.push_back(chain[i]);
      }
      SkAutoCanvasRestore restore(&canvas, /*doSave=*/true);
      canvas.clipRect(layer.clip);
      canvas.concat(layer.transform);
      const SkRect bounds = SkRect::MakeWH(layer.width, layer.height);
      canvas.clipRect(bounds);
      if (layer.kind == LayerKind::kColor) {
        SkPaint paint;
        paint.setColor(layer.color);
        paint.setAlphaf(paint.getAlphaf() * layer.opacity);
        canvas.drawRect(bounds, paint);
        continue;
      }
      if (layer.kind == LayerKind::kScrollbar) {
        // The track, then the thumb stretched to where the page has it.
        const Scrollbar& bar = layer.scrollbar;
        canvas.saveLayerAlphaf(&bounds, layer.opacity);
        if (bar.track) {
          canvas.drawPicture(bar.track);
        }
        if (bar.thumb && !bar.thumb_rect.isEmpty() &&
            !bar.thumb_size.isEmpty()) {
          SkAutoCanvasRestore thumb(&canvas, /*doSave=*/true);
          canvas.translate(bar.thumb_rect.x(), bar.thumb_rect.y());
          canvas.scale(bar.thumb_rect.width() / bar.thumb_size.width(),
                       bar.thumb_rect.height() / bar.thumb_size.height());
          const SkRect painted = SkRect::MakeSize(bar.thumb_size);
          canvas.saveLayerAlphaf(&painted, bar.thumb_opacity);
          canvas.drawPicture(bar.thumb);
          canvas.restore();
        }
        canvas.restore();
        continue;
      }
      // A layer of its own: fragments clear their rects as they draw.
      canvas.saveLayerAlphaf(&bounds, layer.opacity);
      for (const Fragment& fragment : layer.fragments) {
        SkAutoCanvasRestore inner(&canvas, /*doSave=*/true);
        canvas.clipRect(SkRect::Make(fragment.rect));
        canvas.drawPicture(fragment.picture);
      }
      canvas.restore();
    }
    for (; !open.empty(); open.pop_back()) {
      canvas.restore();
    }
  }

  // Some of it is pixels (video, canvas, WebGL...).
  bool HasPixels() const {
    for (const auto& [id, layer] : layers_) {
      if (IsPixels(layer.kind)) {
        return true;
      }
    }
    return false;
  }

  // Bytes by record type, and the resources, as sent.
  void PrintSizes() const {
    printf("by record:");
    for (const auto& [type, bytes] : record_bytes_) {
      const std::string name(RecordName(type));
      printf(" %s %llu", name.c_str(), static_cast<unsigned long long>(bytes));
    }
    printf("\n");
    for (const std::string& line : sent_) {
      printf("  %s\n", line.c_str());
    }
  }

  // The last message's records, as "fragment 1234, properties 120".
  std::string LastRecords() const {
    std::string out;
    for (const auto& [type, length] : last_) {
      out += base::StringPrintf("%s%s %u", out.empty() ? "" : ", ",
                                std::string(RecordName(static_cast<int>(type)))
                                    .c_str(),
                                length);
    }
    return out;
  }

  const Header& header() const { return header_; }
  const std::vector<std::pair<Record, uint32_t>>& last_records() const {
    return last_;
  }
  int snapshots() const { return snapshots_; }
  size_t layers() const { return order_.size(); }
  size_t typefaces() const { return typefaces_.size(); }
  size_t images() const { return images_.size(); }
  size_t fragments() const {
    size_t n = 0;
    for (const auto& [id, layer] : layers_) {
      n += layer.fragments.size();
    }
    return n;
  }

 private:
  struct Fragment {
    SkIRect rect;
    sk_sp<SkPicture> picture;
  };
  struct Scrollbar {
    SkRect thumb_rect = SkRect::MakeEmpty();  // layer px
    float thumb_opacity = 1;
    SkSize thumb_size = {1, 1};  // what `thumb` was painted at
    sk_sp<SkPicture> thumb;
    sk_sp<SkPicture> track;  // at the layer's bounds
  };
  struct Layer {
    LayerKind kind = LayerKind::kOther;
    float width = 0;
    float height = 0;
    SkM44 transform;
    SkRect clip = SkRect::MakeEmpty();
    float opacity = 1;
    SkColor4f color = SkColors::kTransparent;
    std::vector<Fragment> fragments;
    Scrollbar scrollbar;  // kScrollbar
    uint32_t group = 0;  // the innermost group it's in (0: none)
  };
  struct Group {
    uint32_t parent = 0;
    SkBlendMode blend = SkBlendMode::kSrcOver;
  };

  void ReadTypeface(Reader& record) {
    const uint32_t id = record.U32();
    const auto kind = static_cast<TypefaceKind>(record.U8());
    record.Bytes(3);
    const int collection = static_cast<int>(record.U32());
    std::vector<SkFontArguments::VariationPosition::Coordinate> axes(
        record.U32());
    for (auto& axis : axes) {
      axis.axis = record.U32();
      axis.value = record.F32();
    }
    const std::string family = record.String();
    const base::span<const uint8_t> bytes = record.Rest();
    if (!record.ok()) {
      return;
    }
    sent_.push_back(base::StringPrintf(
        "typeface %u %s: %s, %zu bytes", id, family.c_str(),
        kind == TypefaceKind::kFontData     ? "subset font"
        : kind == TypefaceKind::kGlyphPaths ? "glyph paths"
                                                : "by name",
        bytes.size()));
    sk_sp<SkData> data = SkData::MakeWithCopy(bytes.data(), bytes.size());
    sk_sp<SkTypeface> typeface;
    if (kind == TypefaceKind::kGlyphPaths) {
      typeface = GlyphPathsTypeface(bytes);
    } else if (kind == TypefaceKind::kFontData) {
      typeface = skia::DefaultFontMgr()->makeFromData(data, collection);
      if (typeface && !axes.empty()) {
        SkFontArguments args;
        args.setVariationDesignPosition(
            {axes.data(), static_cast<int>(axes.size())});
        typeface = typeface->makeClone(args);
      }
    } else {
      SkMemoryStream stream(data);
      typeface = SkTypeface::MakeDeserialize(&stream, skia::DefaultFontMgr());
    }
    if (!typeface) {
      LOG(WARNING) << "typeface " << id << " (" << family << ") didn't load";
      return;
    }
    typefaces_[id] = std::move(typeface);
  }

  // Kind 2: the glyphs as paths (skia_stream_format.h).
  static sk_sp<SkTypeface> GlyphPathsTypeface(base::span<const uint8_t> bytes) {
    Reader reader(bytes);
    SkFontMetrics metrics = {};
    metrics.fAscent = reader.F32();
    metrics.fDescent = reader.F32();
    metrics.fLeading = reader.F32();
    metrics.fTop = reader.F32();
    metrics.fBottom = reader.F32();
    const uint32_t count = reader.U32();
    SkCustomTypefaceBuilder builder;
    builder.setMetrics(metrics);
    for (uint32_t i = 0; i < count && reader.ok(); ++i) {
      const uint16_t glyph = reader.U16();
      reader.U16();
      const float advance = reader.F32();
      const base::span<const uint8_t> path_bytes = reader.Bytes(reader.U32());
      // Copied: SkPath reads only from 4-byte aligned memory.
      sk_sp<SkData> aligned =
          SkData::MakeWithCopy(path_bytes.data(), path_bytes.size());
      std::optional<SkPath> path =
          SkPath::ReadFromMemory(aligned->data(), aligned->size());
      builder.setGlyph(glyph, advance, path.value_or(SkPath()));
    }
    return reader.ok() ? builder.detach() : nullptr;
  }

  void ReadImage(Reader& record) {
    const uint64_t id = record.U64();
    const uint32_t width = record.U32();
    const uint32_t height = record.U32();
    const auto encoding = static_cast<ImageEncoding>(record.U8());
    record.Bytes(3);
    const base::span<const uint8_t> bytes = record.Rest();
    sent_.push_back(base::StringPrintf(
        "image %llx %ux%u: %s, %zu bytes", static_cast<unsigned long long>(id),
        width, height,
        encoding == ImageEncoding::kOriginal ? "the page's bytes" : "PNG",
        bytes.size()));
    if (sk_sp<SkImage> image = DecodeStreamImage(bytes)) {
      images_[id] = std::move(image);
    } else {
      LOG(WARNING) << "image " << id << " (" << bytes.size()
                   << " bytes) didn't decode";
    }
  }

  void ReadLayers(Reader& record) {
    const uint32_t count = record.U32();
    std::vector<uint32_t> order;
    std::map<uint32_t, Layer> layers;
    for (uint32_t i = 0; i < count && record.ok(); ++i) {
      const uint32_t id = record.U32();
      const auto kind = static_cast<LayerKind>(record.U8());
      record.Bytes(3);
      const float width = static_cast<float>(record.U32());
      const float height = static_cast<float>(record.U32());
      auto old = layers_.find(id);
      Layer layer = old != layers_.end() ? std::move(old->second) : Layer();
      layer.kind = kind;
      layer.width = width;
      layer.height = height;
      order.push_back(id);
      layers[id] = std::move(layer);
    }
    order_ = std::move(order);
    layers_ = std::move(layers);
  }

  static sk_sp<SkImage> StreamImage(const void* data,
                                    size_t length,
                                    std::optional<SkAlphaType>,
                                    void* context) {
    if (length != 8) {
      return nullptr;
    }
    // SAFETY: Skia gives `length` bytes.
    const uint64_t id = base::U64FromLittleEndian(UNSAFE_BUFFERS(
        base::span<const uint8_t, 8>(static_cast<const uint8_t*>(data), 8u)));
    const auto& images = static_cast<Replay*>(context)->images_;
    auto it = images.find(id);
    return it != images.end() ? it->second : nullptr;
  }

  static sk_sp<SkTypeface> StreamTypeface(SkStream& stream, void* context) {
    uint32_t id = 0;
    if (stream.read(&id, sizeof(id)) != sizeof(id)) {
      return nullptr;
    }
    const auto& typefaces = static_cast<Replay*>(context)->typefaces_;
    auto it = typefaces.find(id);
    return it != typefaces.end() ? it->second : nullptr;
  }

  void ReadFragment(Reader& record) {
    const uint32_t id = record.U32();
    const uint8_t flags = record.U8();
    record.Bytes(3);
    const int x = record.I32();
    const int y = record.I32();
    const int width = record.I32();
    const int height = record.I32();
    const base::span<const uint8_t> bytes = record.Rest();
    auto layer = layers_.find(id);
    if (!record.ok() || layer == layers_.end()) {
      return;
    }
    SkDeserialProcs procs;
    procs.fImageProc = &Replay::StreamImage;
    procs.fImageCtx = this;
    procs.fTypefaceStreamProc = &Replay::StreamTypeface;
    procs.fTypefaceCtx = this;
    sk_sp<SkData> data = SkData::MakeWithCopy(bytes.data(), bytes.size());
    sk_sp<SkPicture> picture = SkPicture::MakeFromData(data.get(), &procs);
    if (!picture) {
      LOG(WARNING) << "a fragment of layer " << id << " didn't read";
      return;
    }
    std::vector<Fragment>& fragments = layer->second.fragments;
    const SkIRect rect = SkIRect::MakeXYWH(x, y, width, height);
    if (flags & kReplace) {
      fragments.clear();
    }
    // Older fragments under this one are gone.
    std::erase_if(fragments, [&](const Fragment& older) {
      return rect.contains(older.rect);
    });
    fragments.push_back({rect, std::move(picture)});
  }

  sk_sp<SkPicture> ReadPicture(Reader& record) {
    const base::span<const uint8_t> bytes = record.Bytes(record.U32());
    if (!record.ok()) {
      return nullptr;
    }
    SkDeserialProcs procs;
    procs.fImageProc = &Replay::StreamImage;
    procs.fImageCtx = this;
    procs.fTypefaceStreamProc = &Replay::StreamTypeface;
    procs.fTypefaceCtx = this;
    sk_sp<SkData> data = SkData::MakeWithCopy(bytes.data(), bytes.size());
    sk_sp<SkPicture> picture = SkPicture::MakeFromData(data.get(), &procs);
    if (!picture) {
      LOG(WARNING) << "a scrollbar picture didn't read";
    }
    return picture;
  }

  void ReadScrollbars(Reader& record) {
    const uint32_t count = record.U32();
    for (uint32_t i = 0; i < count && record.ok(); ++i) {
      const uint32_t id = record.U32();
      record.U8();  // vertical
      const uint8_t parts = record.U8();
      record.U16();
      record.U32();  // its scroller
      const float x = record.F32();
      const float y = record.F32();
      const float w = record.F32();
      const float h = record.F32();
      const float opacity = record.F32();
      record.F32();  // travel
      Scrollbar in;
      auto layer = layers_.find(id);
      if (layer != layers_.end()) {
        in = layer->second.scrollbar;
      }
      in.thumb_rect = SkRect::MakeXYWH(x, y, w, h);
      in.thumb_opacity = opacity;
      if (parts & kThumbPicture) {
        const float tw = record.F32();
        const float th = record.F32();
        in.thumb_size = SkSize::Make(tw, th);
        in.thumb = ReadPicture(record);
      }
      if (parts & kTrackPicture) {
        in.track = ReadPicture(record);
      }
      if (layer != layers_.end()) {
        layer->second.scrollbar = std::move(in);
      }
    }
  }

  void ReadPropertyChanges(Reader& record) {
    const uint32_t count = record.U32();
    for (uint32_t i = 0; i < count && record.ok(); ++i) {
      const uint32_t id = record.U32();
      const uint8_t fields = record.U8();
      record.Bytes(3);
      auto layer = layers_.find(id);
      Layer scratch;
      Layer& l = layer != layers_.end() ? layer->second : scratch;
      if (fields & kChangedTranslation) {
        const float x = record.F32();
        const float y = record.F32();
        l.transform.setRC(0, 3, x);
        l.transform.setRC(1, 3, y);
      }
      if (fields & kChangedTransform) {
        std::array<float, 16> m;
        for (float& value : m) {
          value = record.F32();
        }
        l.transform = SkM44::RowMajor(m.data());
      }
      if (fields & kChangedClip) {
        const float x = record.F32();
        const float y = record.F32();
        const float w = record.F32();
        const float h = record.F32();
        l.clip = SkRect::MakeXYWH(x, y, w, h);
      }
      if (fields & kChangedOpacity) {
        l.opacity = record.F32();
      }
      if (fields & kChangedColor) {
        l.color.fR = record.F32();
        l.color.fG = record.F32();
        l.color.fB = record.F32();
        l.color.fA = record.F32();
      }
    }
  }

  void ReadGroups(Reader& record) {
    groups_.clear();
    const uint32_t count = record.U32();
    for (uint32_t i = 0; i < count && record.ok(); ++i) {
      const uint32_t id = record.U32();
      Group group;
      group.parent = record.U32();
      const uint8_t blend = record.U8();
      record.Bytes(3);
      if (blend <= static_cast<uint8_t>(SkBlendMode::kLastMode)) {
        group.blend = static_cast<SkBlendMode>(blend);
      }
      groups_[id] = group;
    }
    for (auto& [id, layer] : layers_) {
      layer.group = 0;
    }
    const uint32_t layers = record.U32();
    for (uint32_t i = 0; i < layers && record.ok(); ++i) {
      const uint32_t layer_id = record.U32();
      const uint32_t group = record.U32();
      if (auto layer = layers_.find(layer_id); layer != layers_.end()) {
        layer->second.group = group;
      }
    }
  }

  void ReadProperties(Reader& record) {
    const uint32_t count = record.U32();
    for (uint32_t i = 0; i < count && record.ok(); ++i) {
      const uint32_t id = record.U32();
      std::array<float, 16> m;
      for (float& value : m) {
        value = record.F32();
      }
      const float x = record.F32();
      const float y = record.F32();
      const float w = record.F32();
      const float h = record.F32();
      const float opacity = record.F32();
      SkColor4f color;
      color.fR = record.F32();
      color.fG = record.F32();
      color.fB = record.F32();
      color.fA = record.F32();
      auto layer = layers_.find(id);
      if (layer == layers_.end()) {
        continue;
      }
      layer->second.transform = SkM44::RowMajor(m.data());
      layer->second.clip = SkRect::MakeXYWH(x, y, w, h);
      layer->second.opacity = opacity;
      layer->second.color = color;
    }
  }

  Header header_;
  int snapshots_ = 0;
  std::map<int, uint64_t> record_bytes_;
  std::vector<std::pair<Record, uint32_t>> last_;
  std::vector<std::string> sent_;
  std::map<uint32_t, sk_sp<SkTypeface>> typefaces_;
  std::map<uint64_t, sk_sp<SkImage>> images_;
  std::vector<uint32_t> order_;
  std::map<uint32_t, Layer> layers_;
  std::map<uint32_t, Group> groups_;
};

}  // namespace airframe::skia_stream

#endif  // AIRSIDE_COMMON_SKIA_STREAM_REPLAY_H_
