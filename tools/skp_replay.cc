// tewaza-skp-replay: draws a .skp from tab.capture_skp to a PNG with the
// tree's own Skia, and says how far two PNGs differ (docs/streaming.md).
//
//   tewaza-skp-replay draw <in.skp> <out.png>
//   tewaza-skp-replay diff <a.png> <b.png> [<diff.png>]

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/command_line.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/memory/discardable_memory.h"
#include "base/memory/discardable_memory_allocator.h"
#include "base/no_destructor.h"
#include "skia/ext/font_utils.h"
#include "skia/ext/skia_utils_base.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkCanvas.h"
#include "third_party/skia/include/core/SkColor.h"
#include "third_party/skia/include/core/SkData.h"
#include "third_party/skia/include/core/SkFontMgr.h"
#include "third_party/skia/include/core/SkImage.h"
#include "third_party/skia/include/core/SkPicture.h"
#include "third_party/skia/include/core/SkSerialProcs.h"
#include "third_party/skia/include/core/SkStream.h"
#include "third_party/skia/include/core/SkTypeface.h"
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
          "usage: tewaza-skp-replay draw <in.skp> <out.png>\n"
          "       tewaza-skp-replay diff <a.png> <b.png> [<diff.png>]\n");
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
  return Usage();
}
