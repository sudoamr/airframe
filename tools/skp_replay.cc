// airside-skp-replay: draws a .skp from tab.capture_skp to a PNG with the
// tree's own Skia, says how far two PNGs differ, and replays a recorded
// live stream (docs/streaming.md).
//
//   airside-skp-replay draw <in.skp> <out.png>
//   airside-skp-replay diff <a.png> <b.png> [<diff.png>]
//   airside-skp-replay stream <stream.rec> <dir> [@<message> ...] [-v]
//
// `stream` reads what app/stream_record.c wrote, applies each message as a
// viewer would, and draws <dir>/<name>-stream.png at each "shot <name>"
// marker (and at each @<message number> asked for). Where
// <name>-screenshot.png is there, it diffs the two. Then it prints, for
// each phase, the stream's bytes per second next to JPEG frames'. -v lists
// every message's records.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "base/command_line.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/memory/discardable_memory.h"
#include "base/memory/discardable_memory_allocator.h"
#include "base/no_destructor.h"
#include "base/numerics/byte_conversions.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/string_view_util.h"
#include "base/strings/stringprintf.h"
#include "airside/common/skia_stream_format.h"
#include "third_party/skia/include/codec/SkCodec.h"
#include "third_party/skia/include/core/SkFontArguments.h"
#include "third_party/skia/include/core/SkFontMetrics.h"
#include "third_party/skia/include/core/SkPath.h"
#include "third_party/skia/include/core/SkM44.h"
#include "third_party/skia/include/core/SkRect.h"
#include "skia/ext/font_utils.h"
#include "skia/ext/skia_utils_base.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkCanvas.h"
#include "third_party/skia/include/core/SkColor.h"
#include "third_party/skia/include/core/SkColorSpace.h"
#include "third_party/skia/include/core/SkData.h"
#include "third_party/skia/include/core/SkFontMgr.h"
#include "third_party/skia/include/core/SkImage.h"
#include "third_party/skia/include/core/SkPicture.h"
#include "third_party/skia/include/core/SkSerialProcs.h"
#include "third_party/skia/include/core/SkStream.h"
#include "third_party/skia/include/core/SkTypeface.h"
#include "third_party/skia/include/utils/SkCustomTypeface.h"
#include "ui/gfx/codec/jpeg_codec.h"
#include "ui/gfx/codec/png_codec.h"

namespace {

// Skia keeps glyphs and decoded images in Chromium's discardable memory;
// here plain memory that's never discarded does.
class Memory : public base::DiscardableMemory {
 public:
  explicit Memory(size_t size) : data_(size) {}
  bool Lock() override { return true; }
  void Unlock() override {}
  void* data() const override { return const_cast<uint8_t*>(data_.data()); }
  void DiscardForTesting() override {}
  base::trace_event::MemoryAllocatorDump* CreateMemoryAllocatorDump(
      const char* name,
      base::trace_event::ProcessMemoryDump* pmd) const override {
    return nullptr;
  }

 private:
  std::vector<uint8_t> data_;
};

class MemoryAllocator : public base::DiscardableMemoryAllocator {
 public:
  std::unique_ptr<base::DiscardableMemory> AllocateLockedDiscardableMemory(
      size_t size) override {
    return std::make_unique<Memory>(size);
  }
  size_t GetBytesAllocated() const override { return 0; }
  void ReleaseFreeMemory() override {}
};

int Usage() {
  fprintf(stderr,
          "usage: airside-skp-replay draw <in.skp> <out.png>\n"
          "       airside-skp-replay diff <a.png> <b.png> [<diff.png>]\n"
          "       airside-skp-replay stream <stream.rec> <dir> "
          "[@<message> ...] [-v]\n");
  return 2;
}

std::optional<std::vector<uint8_t>> Read(const std::string& path) {
  std::optional<std::vector<uint8_t>> bytes =
      base::ReadFileToBytes(base::FilePath(path));
  if (!bytes) {
    fprintf(stderr, "can't read %s\n", path.c_str());
  }
  return bytes;
}

bool WritePng(const SkBitmap& bitmap, const std::string& path) {
  std::optional<std::vector<uint8_t>> png = gfx::PNGCodec::EncodeBGRASkBitmap(
      bitmap, /*discard_transparency=*/false);
  if (!png || !base::WriteFile(base::FilePath(path), *png)) {
    fprintf(stderr, "can't write %s\n", path.c_str());
    return false;
  }
  return true;
}

// Images come as PNG (renderer/skp_capture.cc encodes them so).
sk_sp<SkImage> DecodeImage(sk_sp<SkData> data,
                           std::optional<SkAlphaType>,
                           void*) {
  SkBitmap bitmap = gfx::PNGCodec::Decode(skia::as_byte_span(*data));
  if (bitmap.drawsNothing()) {
    return nullptr;
  }
  bitmap.setImmutable();
  return SkImages::RasterFromBitmap(bitmap);
}

sk_sp<SkImage> DecodeImageBytes(const void* data,
                                size_t length,
                                std::optional<SkAlphaType> alpha,
                                void* ctx) {
  return DecodeImage(SkData::MakeWithCopy(data, length), alpha, ctx);
}

// System fonts by name from this machine's fonts; web fonts from their data.
sk_sp<SkTypeface> DecodeTypeface(SkStream& stream, void*) {
  return SkTypeface::MakeDeserialize(&stream, skia::DefaultFontMgr());
}

int Draw(const std::string& in, const std::string& out) {
  std::optional<std::vector<uint8_t>> bytes = Read(in);
  if (!bytes) {
    return 1;
  }
  SkDeserialProcs procs;
  procs.fImageProc = &DecodeImageBytes;
  procs.fImageDataProc = &DecodeImage;
  procs.fTypefaceStreamProc = &DecodeTypeface;
  sk_sp<SkData> data = SkData::MakeWithCopy(bytes->data(), bytes->size());
  sk_sp<SkPicture> picture = SkPicture::MakeFromData(data.get(), &procs);
  if (!picture) {
    fprintf(stderr, "%s isn't a picture this Skia reads\n", in.c_str());
    return 1;
  }
  const SkRect cull = picture->cullRect();
  const int width = static_cast<int>(std::ceil(cull.width()));
  const int height = static_cast<int>(std::ceil(cull.height()));
  if (width <= 0 || height <= 0 || width > 16384 || height > 16384) {
    fprintf(stderr, "%s: can't draw a %dx%d picture\n", in.c_str(), width,
            height);
    return 1;
  }
  SkBitmap bitmap;
  bitmap.allocN32Pixels(width, height);
  bitmap.eraseColor(SK_ColorTRANSPARENT);
  SkCanvas canvas(bitmap);
  canvas.translate(-cull.left(), -cull.top());
  canvas.drawPicture(picture);
  if (!WritePng(bitmap, out)) {
    return 1;
  }
  printf("%s: %dx%d at (%g, %g), %d ops, %zu bytes -> %s\n", in.c_str(), width,
         height, cull.left(), cull.top(),
         picture->approximateOpCount(/*nested=*/true), bytes->size(),
         out.c_str());
  return 0;
}

SkBitmap ReadPng(const std::string& path) {
  std::optional<std::vector<uint8_t>> bytes = Read(path);
  return bytes ? gfx::PNGCodec::Decode(*bytes) : SkBitmap();
}

int Diff(const std::string& a_path,
         const std::string& b_path,
         const std::string& diff_path) {
  const SkBitmap a = ReadPng(a_path);
  const SkBitmap b = ReadPng(b_path);
  if (a.drawsNothing() || b.drawsNothing()) {
    fprintf(stderr, "can't decode the PNGs\n");
    return 1;
  }
  if (a.width() != b.width() || a.height() != b.height()) {
    fprintf(stderr, "sizes differ: %dx%d vs %dx%d\n", a.width(), a.height(),
            b.width(), b.height());
    return 1;
  }
  SkBitmap diff;
  diff.allocN32Pixels(a.width(), a.height());
  double squares = 0;
  int64_t differ = 0;  // any channel off by more than 2
  int64_t differ_much = 0;  // any channel off by more than 32
  int worst = 0;
  for (int y = 0; y < a.height(); ++y) {
    for (int x = 0; x < a.width(); ++x) {
      const SkColor pa = a.getColor(x, y);
      const SkColor pb = b.getColor(x, y);
      const int dr = std::abs(static_cast<int>(SkColorGetR(pa)) -
                              static_cast<int>(SkColorGetR(pb)));
      const int dg = std::abs(static_cast<int>(SkColorGetG(pa)) -
                              static_cast<int>(SkColorGetG(pb)));
      const int db = std::abs(static_cast<int>(SkColorGetB(pa)) -
                              static_cast<int>(SkColorGetB(pb)));
      const int d = std::max({dr, dg, db});
      squares += dr * dr + dg * dg + db * db;
      worst = std::max(worst, d);
      differ += d > 2;
      differ_much += d > 32;
      // White where they match, red as they differ, over a faint copy of a.
      const int faint = 230 + SkColorGetR(pa) / 10;
      *diff.getAddr32(x, y) =
          d > 2 ? SkPreMultiplyARGB(255, 255, 255 - std::min(255, d * 4),
                                    255 - std::min(255, d * 4))
                : SkPreMultiplyARGB(255, faint, faint, faint);
    }
  }
  const double pixels = static_cast<double>(a.width()) * a.height();
  const double mse = squares / (pixels * 3);
  const double psnr = mse > 0 ? 10 * std::log10(255.0 * 255.0 / mse) : 99;
  printf(
      "%dx%d: %.3f%% of pixels differ (>2), %.3f%% by more than 32, worst %d, "
      "PSNR %.1f dB\n",
      a.width(), a.height(), 100 * differ / pixels, 100 * differ_much / pixels,
      worst, psnr);
  if (!diff_path.empty() && !WritePng(diff, diff_path)) {
    return 1;
  }
  return 0;
}

// ---- stream: a recorded live stream, replayed as a viewer would ----------

namespace ss = airframe::skia_stream;

// Encoded image bytes as pixels, without applying EXIF orientation (the
// page's pictures draw images as decoded, and orient them themselves).
sk_sp<SkImage> DecodeStreamImage(base::span<const uint8_t> bytes) {
  SkBitmap bitmap;
  // Skia's codecs keep the image's color space (from its ICC profile).
  if (std::unique_ptr<SkCodec> codec = SkCodec::MakeFromData(
          SkData::MakeWithCopy(bytes.data(), bytes.size()))) {
    const SkImageInfo info = codec->getInfo()
                                 .makeColorType(kN32_SkColorType)
                                 .makeAlphaType(kPremul_SkAlphaType);
    if (!bitmap.tryAllocPixels(info) ||
        codec->getPixels(bitmap.pixmap()) != SkCodec::kSuccess) {
      bitmap.reset();
    }
  }
  if (bitmap.drawsNothing()) {
    bitmap = gfx::PNGCodec::Decode(bytes);
  }
  if (bitmap.drawsNothing()) {
    bitmap = gfx::JPEGCodec::Decode(bytes);
  }
  if (bitmap.drawsNothing()) {
    return nullptr;
  }
  bitmap.setImmutable();
  return SkImages::RasterFromBitmap(bitmap);
}

std::string_view RecordName(int type) {
  static constexpr auto kNames = std::to_array<std::string_view>(
      {"?", "typeface", "image", "layers", "fragment", "properties",
       "scrolling", "scrollbars", "groups", "property changes"});
  return kNames[type >= 1 && type < static_cast<int>(kNames.size()) ? type
                                                                     : 0];
}

// What a viewer keeps: resources by id, and each layer's fragments.
class Viewer {
 public:
  // False if the message isn't one this reads.
  bool Apply(base::span<const uint8_t> message) {
    ss::Reader reader(message);
    std::optional<ss::Header> header = ss::ReadHeader(reader);
    if (!header) {
      return false;
    }
    if (header->flags & ss::kSnapshot) {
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
      const auto type = static_cast<ss::Record>(reader.U16());
      reader.U16();
      const uint32_t length = reader.U32();
      record_bytes_[static_cast<int>(type)] += ss::kRecordHeaderSize + length;
      last_.push_back({type, length});
      ss::Reader record(reader.Bytes(length));
      switch (type) {
        case ss::Record::kTypeface:
          ReadTypeface(record);
          break;
        case ss::Record::kImage:
          ReadImage(record);
          break;
        case ss::Record::kLayers:
          ReadLayers(record);
          break;
        case ss::Record::kFragment:
          ReadFragment(record);
          break;
        case ss::Record::kProperties:
          ReadProperties(record);
          break;
        case ss::Record::kScrolling:
          break;  // only for scrolling in a viewer: offsets are in transforms
        case ss::Record::kScrollbars:
          ReadScrollbars(record);
          break;
        case ss::Record::kGroups:
          ReadGroups(record);
          break;
        case ss::Record::kPropertyChanges:
          ReadPropertyChanges(record);
          break;
      }
    }
    return reader.ok();
  }

  // The viewport as the stream says it looks now.
  SkBitmap Draw() const {
    // sRGB, as the screenshots: CSS colors draw as they are, images with
    // a profile are converted.
    SkBitmap bitmap;
    bitmap.allocPixels(SkImageInfo::MakeN32Premul(
        static_cast<int>(std::max(1u, header_.width)),
        static_cast<int>(std::max(1u, header_.height)),
        SkColorSpace::MakeSRGB()));
    SkCanvas canvas(bitmap);
    const auto& bg = header_.background;
    canvas.drawColor(SkColor4f{bg[0], bg[1], bg[2], bg[3]});
    std::vector<uint32_t> open;  // the groups drawing now, outermost first
    for (uint32_t id : order_) {
      const Layer& layer = layers_.at(id);
      if (ss::IsPixels(layer.kind)) {
        continue;  // pixels: the frame capture's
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
      if (layer.kind == ss::LayerKind::kColor) {
        SkPaint paint;
        paint.setColor(layer.color);
        paint.setAlphaf(paint.getAlphaf() * layer.opacity);
        canvas.drawRect(bounds, paint);
        continue;
      }
      if (layer.kind == ss::LayerKind::kScrollbar) {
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
    return bitmap;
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

  const ss::Header& header() const { return header_; }
  const std::vector<std::pair<ss::Record, uint32_t>>& last_records() const {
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
    ss::LayerKind kind = ss::LayerKind::kOther;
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

  void ReadTypeface(ss::Reader& record) {
    const uint32_t id = record.U32();
    const auto kind = static_cast<ss::TypefaceKind>(record.U8());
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
        kind == ss::TypefaceKind::kFontData     ? "subset font"
        : kind == ss::TypefaceKind::kGlyphPaths ? "glyph paths"
                                                : "by name",
        bytes.size()));
    sk_sp<SkData> data = SkData::MakeWithCopy(bytes.data(), bytes.size());
    sk_sp<SkTypeface> typeface;
    if (kind == ss::TypefaceKind::kGlyphPaths) {
      typeface = GlyphPathsTypeface(bytes);
    } else if (kind == ss::TypefaceKind::kFontData) {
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
      fprintf(stderr, "typeface %u (%s) didn't load\n", id, family.c_str());
      return;
    }
    typefaces_[id] = std::move(typeface);
  }

  // Kind 2: the glyphs as paths (skia_stream_format.h).
  static sk_sp<SkTypeface> GlyphPathsTypeface(base::span<const uint8_t> bytes) {
    ss::Reader reader(bytes);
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

  void ReadImage(ss::Reader& record) {
    const uint64_t id = record.U64();
    const uint32_t width = record.U32();
    const uint32_t height = record.U32();
    const auto encoding = static_cast<ss::ImageEncoding>(record.U8());
    record.Bytes(3);
    const base::span<const uint8_t> bytes = record.Rest();
    sent_.push_back(base::StringPrintf(
        "image %llx %ux%u: %s, %zu bytes", static_cast<unsigned long long>(id),
        width, height,
        encoding == ss::ImageEncoding::kOriginal ? "the page's bytes" : "PNG",
        bytes.size()));
    if (sk_sp<SkImage> image = DecodeStreamImage(bytes)) {
      images_[id] = std::move(image);
    } else {
      fprintf(stderr, "image %llx (%zu bytes) didn't decode\n",
              static_cast<unsigned long long>(id), bytes.size());
    }
  }

  void ReadLayers(ss::Reader& record) {
    const uint32_t count = record.U32();
    std::vector<uint32_t> order;
    std::map<uint32_t, Layer> layers;
    for (uint32_t i = 0; i < count && record.ok(); ++i) {
      const uint32_t id = record.U32();
      const auto kind = static_cast<ss::LayerKind>(record.U8());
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
    const auto& images = static_cast<Viewer*>(context)->images_;
    auto it = images.find(id);
    return it != images.end() ? it->second : nullptr;
  }

  static sk_sp<SkTypeface> StreamTypeface(SkStream& stream, void* context) {
    uint32_t id = 0;
    if (stream.read(&id, sizeof(id)) != sizeof(id)) {
      return nullptr;
    }
    const auto& typefaces = static_cast<Viewer*>(context)->typefaces_;
    auto it = typefaces.find(id);
    return it != typefaces.end() ? it->second : nullptr;
  }

  void ReadFragment(ss::Reader& record) {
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
    procs.fImageProc = &Viewer::StreamImage;
    procs.fImageCtx = this;
    procs.fTypefaceStreamProc = &Viewer::StreamTypeface;
    procs.fTypefaceCtx = this;
    sk_sp<SkData> data = SkData::MakeWithCopy(bytes.data(), bytes.size());
    sk_sp<SkPicture> picture = SkPicture::MakeFromData(data.get(), &procs);
    if (!picture) {
      fprintf(stderr, "a fragment of layer %u didn't read\n", id);
      return;
    }
    std::vector<Fragment>& fragments = layer->second.fragments;
    const SkIRect rect = SkIRect::MakeXYWH(x, y, width, height);
    if (flags & ss::kReplace) {
      fragments.clear();
    }
    // Older fragments under this one are gone.
    std::erase_if(fragments, [&](const Fragment& older) {
      return rect.contains(older.rect);
    });
    fragments.push_back({rect, std::move(picture)});
  }

  sk_sp<SkPicture> ReadPicture(ss::Reader& record) {
    const base::span<const uint8_t> bytes = record.Bytes(record.U32());
    if (!record.ok()) {
      return nullptr;
    }
    SkDeserialProcs procs;
    procs.fImageProc = &Viewer::StreamImage;
    procs.fImageCtx = this;
    procs.fTypefaceStreamProc = &Viewer::StreamTypeface;
    procs.fTypefaceCtx = this;
    sk_sp<SkData> data = SkData::MakeWithCopy(bytes.data(), bytes.size());
    sk_sp<SkPicture> picture = SkPicture::MakeFromData(data.get(), &procs);
    if (!picture) {
      fprintf(stderr, "a scrollbar picture didn't read\n");
    }
    return picture;
  }

  void ReadScrollbars(ss::Reader& record) {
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
      if (parts & ss::kThumbPicture) {
        const float tw = record.F32();
        const float th = record.F32();
        in.thumb_size = SkSize::Make(tw, th);
        in.thumb = ReadPicture(record);
      }
      if (parts & ss::kTrackPicture) {
        in.track = ReadPicture(record);
      }
      if (layer != layers_.end()) {
        layer->second.scrollbar = std::move(in);
      }
    }
  }

  void ReadPropertyChanges(ss::Reader& record) {
    const uint32_t count = record.U32();
    for (uint32_t i = 0; i < count && record.ok(); ++i) {
      const uint32_t id = record.U32();
      const uint8_t fields = record.U8();
      record.Bytes(3);
      auto layer = layers_.find(id);
      Layer scratch;
      Layer& l = layer != layers_.end() ? layer->second : scratch;
      if (fields & ss::kChangedTranslation) {
        const float x = record.F32();
        const float y = record.F32();
        l.transform.setRC(0, 3, x);
        l.transform.setRC(1, 3, y);
      }
      if (fields & ss::kChangedTransform) {
        std::array<float, 16> m;
        for (float& value : m) {
          value = record.F32();
        }
        l.transform = SkM44::RowMajor(m.data());
      }
      if (fields & ss::kChangedClip) {
        const float x = record.F32();
        const float y = record.F32();
        const float w = record.F32();
        const float h = record.F32();
        l.clip = SkRect::MakeXYWH(x, y, w, h);
      }
      if (fields & ss::kChangedOpacity) {
        l.opacity = record.F32();
      }
      if (fields & ss::kChangedColor) {
        l.color.fR = record.F32();
        l.color.fG = record.F32();
        l.color.fB = record.F32();
        l.color.fA = record.F32();
      }
    }
  }

  void ReadGroups(ss::Reader& record) {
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

  void ReadProperties(ss::Reader& record) {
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

  ss::Header header_;
  int snapshots_ = 0;
  std::map<int, uint64_t> record_bytes_;
  std::vector<std::pair<ss::Record, uint32_t>> last_;
  std::vector<std::string> sent_;
  std::map<uint32_t, sk_sp<SkTypeface>> typefaces_;
  std::map<uint64_t, sk_sp<SkImage>> images_;
  std::vector<uint32_t> order_;
  std::map<uint32_t, Layer> layers_;
  std::map<uint32_t, Group> groups_;
};

// One entry of stream.rec (app/stream_record.c).
struct Entry {
  uint8_t kind = 0;  // 1 message, 2 marker, 3 JPEG frame
  uint64_t time_us = 0;
  base::span<const uint8_t> payload;
};

// Bytes and counts in a phase.
struct Phase {
  std::string name;
  uint64_t start_us = 0;
  uint64_t end_us = 0;
  uint64_t stream_bytes = 0;
  int messages = 0;
  uint64_t jpeg_bytes = 0;
  int jpegs = 0;
  std::map<int, uint64_t> record_bytes;  // by record type
};

void DrawPoint(const Viewer& viewer,
               const std::string& dir,
               const std::string& name) {
  const std::string png = dir + "/" + name + "-stream.png";
  if (!WritePng(viewer.Draw(), png)) {
    return;
  }
  printf("%s: message %llu, %zu layers, %zu fragments, %zu typefaces, %zu "
         "images -> %s\n",
         name.c_str(), static_cast<unsigned long long>(viewer.header().number),
         viewer.layers(), viewer.fragments(), viewer.typefaces(),
         viewer.images(), png.c_str());
  const std::string shot = dir + "/" + name + "-screenshot.png";
  if (base::PathExists(base::FilePath(shot))) {
    printf("  vs screenshot: ");
    Diff(png, shot, dir + "/" + name + "-diff.png");
  }
}

std::string Rate(uint64_t bytes, uint64_t us) {
  if (us == 0) {
    return "-";
  }
  const double per_second = static_cast<double>(bytes) * 1e6 / us;
  return per_second >= 1e6   ? base::StringPrintf("%.2f MB/s", per_second / 1e6)
         : per_second >= 1e3 ? base::StringPrintf("%.1f KB/s", per_second / 1e3)
                             : base::StringPrintf("%.0f B/s", per_second);
}

int Stream(const std::string& in,
           const std::string& dir,
           const std::set<uint64_t>& at,
           bool verbose) {
  std::optional<std::vector<uint8_t>> file = Read(in);
  if (!file) {
    return 1;
  }
  ss::Reader reader(*file);
  if (base::as_string_view(reader.Bytes(8)) != "TWSKREC1") {
    fprintf(stderr, "%s isn't a stream recording\n", in.c_str());
    return 1;
  }
  std::vector<Entry> entries;
  while (reader.remaining() > 0) {
    Entry entry;
    entry.kind = reader.U8();
    reader.Bytes(3);
    const uint32_t length = reader.U32();
    entry.time_us = reader.U64();
    entry.payload = reader.Bytes(length);
    if (!reader.ok()) {
      fprintf(stderr, "%s ends early\n", in.c_str());
      break;
    }
    entries.push_back(entry);
  }

  // Phases run from their marker to the next phase's.
  std::vector<Phase> phases;
  for (const Entry& entry : entries) {
    const std::string_view text = base::as_string_view(entry.payload);
    if (entry.kind == 2 && text.starts_with("phase ")) {
      if (!phases.empty()) {
        phases.back().end_us = entry.time_us;
      }
      phases.push_back({std::string(text.substr(6)), entry.time_us});
    }
  }
  if (!phases.empty() && phases.back().end_us == 0) {
    phases.back().end_us = entries.back().time_us;
  }
  auto phase_at = [&](uint64_t time_us) -> Phase* {
    for (Phase& phase : phases) {
      if (time_us >= phase.start_us && time_us < phase.end_us) {
        return &phase;
      }
    }
    return nullptr;
  };

  Viewer viewer;
  uint64_t stream_bytes = 0;
  uint64_t jpeg_bytes = 0;
  int messages = 0;
  int jpegs = 0;
  for (const Entry& entry : entries) {
    Phase* phase = phase_at(entry.time_us);
    if (entry.kind == 1) {
      if (!viewer.Apply(entry.payload)) {
        fprintf(stderr, "message %d doesn't read\n", messages + 1);
      }
      ++messages;
      stream_bytes += entry.payload.size();
      if (verbose) {
        printf("  #%llu %.3f s %s%zu bytes: %s\n",
               static_cast<unsigned long long>(viewer.header().number),
               entry.time_us / 1e6, phase ? (phase->name + ", ").c_str() : "",
               entry.payload.size(), viewer.LastRecords().c_str());
      }
      if (phase) {
        phase->stream_bytes += entry.payload.size();
        ++phase->messages;
        for (const auto& [type, length] : viewer.last_records()) {
          phase->record_bytes[static_cast<int>(type)] +=
              ss::kRecordHeaderSize + length;
        }
      }
      if (at.contains(viewer.header().number)) {
        DrawPoint(viewer, dir,
                  "message-" + base::NumberToString(viewer.header().number));
      }
    } else if (entry.kind == 3 && entry.payload.size() >= 4) {
      const uint32_t bytes =
          base::U32FromLittleEndian(entry.payload.first<4>());
      ++jpegs;
      jpeg_bytes += bytes;
      if (phase) {
        phase->jpeg_bytes += bytes;
        ++phase->jpegs;
      }
    } else if (entry.kind == 2) {
      const std::string_view text = base::as_string_view(entry.payload);
      if (text.starts_with("shot ")) {
        DrawPoint(viewer, dir, std::string(text.substr(5)));
      }
    }
  }

  printf("\n%d messages (%d snapshots), %llu bytes; %d JPEG frames, %llu "
         "bytes\n",
         messages, viewer.snapshots(),
         static_cast<unsigned long long>(stream_bytes), jpegs,
         static_cast<unsigned long long>(jpeg_bytes));
  viewer.PrintSizes();
  printf("%-10s %7s %9s %12s %12s %7s %12s %12s\n", "phase", "secs",
         "messages", "skia bytes", "skia rate", "jpegs", "jpeg bytes",
         "jpeg rate");
  for (const Phase& phase : phases) {
    if (phase.end_us <= phase.start_us) {
      continue;
    }
    const uint64_t us = phase.end_us - phase.start_us;
    printf("%-10s %7.2f %9d %12llu %12s %7d %12llu %12s\n", phase.name.c_str(),
           us / 1e6, phase.messages,
           static_cast<unsigned long long>(phase.stream_bytes),
           Rate(phase.stream_bytes, us).c_str(), phase.jpegs,
           static_cast<unsigned long long>(phase.jpeg_bytes),
           Rate(phase.jpeg_bytes, us).c_str());
  }
  printf("stream bytes per second by record:\n");
  for (const Phase& phase : phases) {
    if (phase.end_us <= phase.start_us || phase.record_bytes.empty()) {
      continue;
    }
    std::string line;
    for (const auto& [type, bytes] : phase.record_bytes) {
      line += base::StringPrintf(" %s %s",
                                 std::string(RecordName(type)).c_str(),
                                 Rate(bytes, phase.end_us - phase.start_us)
                                     .c_str());
    }
    printf("%-10s%s\n", phase.name.c_str(), line.c_str());
  }
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  base::CommandLine::Init(argc, argv);
  static base::NoDestructor<MemoryAllocator> allocator;
  base::DiscardableMemoryAllocator::SetInstance(allocator.get());
  const std::vector<std::string> args =
      base::CommandLine::ForCurrentProcess()->GetArgs();
  if (args.size() == 3 && args[0] == "draw") {
    return Draw(args[1], args[2]);
  }
  if ((args.size() == 3 || args.size() == 4) && args[0] == "diff") {
    return Diff(args[1], args[2], args.size() == 4 ? args[3] : std::string());
  }
  if (args.size() >= 3 && args[0] == "stream") {
    std::set<uint64_t> at;
    // A switch to CommandLine, so not among `args`.
    const bool verbose = base::CommandLine::ForCurrentProcess()->HasSwitch("v");
    for (size_t i = 3; i < args.size(); ++i) {
      uint64_t number = 0;
      if (!args[i].starts_with("@") ||
          !base::StringToUint64(args[i].substr(1), &number)) {
        return Usage();
      }
      at.insert(number);
    }
    return Stream(args[1], args[2], at, verbose);
  }
  return Usage();
}
