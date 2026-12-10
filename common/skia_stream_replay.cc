#include "airside/common/skia_stream_replay.h"

#include "third_party/skia/include/codec/SkCodec.h"
#include "ui/gfx/codec/jpeg_codec.h"
#include "ui/gfx/codec/png_codec.h"

namespace airframe::skia_stream {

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

Replay::Replay() = default;
Replay::~Replay() = default;

}  // namespace airframe::skia_stream
