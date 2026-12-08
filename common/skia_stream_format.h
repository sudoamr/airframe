#ifndef AIRSIDE_COMMON_SKIA_STREAM_FORMAT_H_
#define AIRSIDE_COMMON_SKIA_STREAM_FORMAT_H_

// The Skia stream's binary format: a tab's draw commands as messages
// (docs/streaming.md, "The stream format"). Written by the renderer
// (renderer/skia_stream.cc), read by viewers and tools/skp_replay.cc.
// On //base alone (the :skia_stream_format target).
//
// Little-endian. A message is a 56-byte header, then records:
//
//   0  "TWSK"          4  u16 version     6  u16 flags (kSnapshot)
//   8  u64 number      16 u64 time (us, the renderer's clock)
//   24 u32 width       28 u32 height (viewport, device px)
//   32 f32 scale       36 f32 background r, g, b, a
//   52 u32 records
//
// Each record: u16 type (Record), u16 0, u32 payload length, payload.

#include <stddef.h>
#include <stdint.h>

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "base/containers/span.h"
#include "base/containers/span_reader.h"
#include "base/memory/stack_allocated.h"

namespace airframe::skia_stream {

inline constexpr char kMagic[] = "TWSK";
inline constexpr uint16_t kVersion = 1;
inline constexpr size_t kHeaderSize = 56;
inline constexpr size_t kRecordHeaderSize = 8;

// Message flags.
inline constexpr uint16_t kSnapshot = 1;  // drop everything from before

enum class Record : uint16_t {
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

// What a Record::kPropertyChanges entry carries, in this order.
inline constexpr uint8_t kChangedTranslation = 1;  // f32 x, y (m03, m13)
inline constexpr uint8_t kChangedTransform = 2;    // f32 x 16
inline constexpr uint8_t kChangedClip = 4;         // f32 x, y, w, h
inline constexpr uint8_t kChangedOpacity = 8;      // f32
inline constexpr uint8_t kChangedColor = 16;       // f32 r, g, b, a

// What a layer is. kTexture, kVideo, kSurface and kOther aren't drawn by
// Skia: their pixels come from the frame capture.
enum class LayerKind : uint8_t {
  kPicture = 0,    // fragments
  kColor = 1,      // one color (its properties' color)
  kTexture = 2,    // canvas, WebGL, plugins
  kVideo = 3,
  kSurface = 4,    // an iframe in another process, and the like
  kScrollbar = 5,  // its thumb and track as pictures (Record::kScrollbars)
  kOther = 6,
};

// Whether the frame capture fills the layer.
inline bool IsPixels(LayerKind kind) {
  return kind != LayerKind::kPicture && kind != LayerKind::kColor &&
         kind != LayerKind::kScrollbar;
}

enum class TypefaceKind : uint8_t {
  kFontData = 0,  // an sfnt file, subset to the glyphs sent so far
  kSkia = 1,      // SkTypeface::serialize() (by name; no longer sent)
  kGlyphPaths = 2,  // the glyphs sent so far as paths (WriteGlyphPaths)
};

// TypefaceKind::kGlyphPaths data, for a font with no subset a viewer can
// load: f32 ascent, descent, leading, top, bottom (font units of 1 em,
// as SkFontMetrics), u32 count, then per glyph: u16 id, u16 0, f32
// advance (em), u32 length + SkPath::serialize() (em units, y down).
inline constexpr size_t kGlyphPathsHeaderSize = 24;

enum class ImageEncoding : uint8_t {
  kOriginal = 0,  // the page's own bytes (JPEG, PNG, WebP, ...)
  kPng = 1,       // made here
};

// Fragment flags.
inline constexpr uint8_t kReplace = 1;  // drop the layer's earlier fragments

// Which of a scrollbar's pictures follow its geometry (Record::kScrollbars).
inline constexpr uint8_t kThumbPicture = 1;
inline constexpr uint8_t kTrackPicture = 2;

// Builds a message.
class Writer {
 public:
  Writer();
  Writer(const Writer&) = delete;
  Writer& operator=(const Writer&) = delete;
  ~Writer();

  void U8(uint8_t v);
  void U16(uint16_t v);
  void U32(uint32_t v);
  void U64(uint64_t v);
  void I32(int32_t v);
  void F32(float v);
  void Bytes(base::span<const uint8_t> bytes);
  void String(std::string_view text);  // u32 length, UTF-8

  // A record's header; EndRecord() fills in its length.
  void BeginRecord(Record type);
  void EndRecord();

  size_t size() const { return bytes_.size(); }
  int records() const { return records_; }
  std::vector<uint8_t>& bytes() { return bytes_; }

 private:
  std::vector<uint8_t> bytes_;
  size_t record_start_ = 0;
  int records_ = 0;
};

// Reads one. Reading past the end gives zeros and clears ok().
class Reader {
  STACK_ALLOCATED();

 public:
  explicit Reader(base::span<const uint8_t> bytes);
  Reader(const Reader&) = delete;
  Reader& operator=(const Reader&) = delete;
  ~Reader();

  uint8_t U8();
  uint16_t U16();
  uint32_t U32();
  uint64_t U64();
  int32_t I32();
  float F32();
  base::span<const uint8_t> Bytes(size_t n);
  std::string String();
  base::span<const uint8_t> Rest();

  size_t remaining() const { return reader_.remaining(); }
  bool ok() const { return ok_; }

 private:
  template <size_t N>
  std::optional<base::span<const uint8_t, N>> Fixed();

  base::SpanReader<const uint8_t> reader_;
  bool ok_ = true;
};

// A message's header.
struct Header {
  uint16_t version = 0;
  uint16_t flags = 0;
  uint64_t number = 0;
  uint64_t time_us = 0;
  uint32_t width = 0;
  uint32_t height = 0;
  float scale = 1;
  std::array<float, 4> background = {1, 1, 1, 1};
  uint32_t records = 0;
};

// Null unless `reader` starts with a header this code reads.
std::optional<Header> ReadHeader(Reader& reader);
void WriteHeader(Writer& writer, const Header& header);

}  // namespace airframe::skia_stream

#endif  // AIRSIDE_COMMON_SKIA_STREAM_FORMAT_H_
