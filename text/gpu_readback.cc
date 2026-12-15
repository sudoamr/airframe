// Copyright 2026 The Airside Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "airside/text/gpu_readback.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

#include "airside/text/buildflags.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkPixmap.h"

namespace airside::text {

namespace {

// The exact halves (c * 255 / a = n + 1/2) the reference Mac rounds down,
// as (a << 8) | c, sorted; every other half rounds up. 615 halves, 166
// down (notes/results/75/ref/mac-ref-readback-putget.json).
constexpr std::array<uint16_t, 166> kHalvesDown = {
    0x0a07, 0x1203, 0x120f, 0x140e, 0x2203, 0x2205, 0x2207, 0x2209,
    0x220b, 0x220d, 0x220f, 0x2213, 0x2215, 0x2217, 0x2219, 0x221b,
    0x221d, 0x221f, 0x2221, 0x2406, 0x241e, 0x281c, 0x2a07, 0x2a23,
    0x320f, 0x322d, 0x4237, 0x4406, 0x440a, 0x440e, 0x4412, 0x4416,
    0x441a, 0x441e, 0x4426, 0x442a, 0x442e, 0x4432, 0x4436, 0x443a,
    0x443e, 0x4442, 0x4631, 0x463f, 0x480c, 0x483c, 0x4e0d, 0x4e41,
    0x5038, 0x540e, 0x5446, 0x5a03, 0x5a0f, 0x5a1b, 0x5a33, 0x5a39,
    0x5a3f, 0x5a51, 0x5a57, 0x641e, 0x645a, 0x6635, 0x6637, 0x6639,
    0x663b, 0x663d, 0x663f, 0x6e4d, 0x6e63, 0x820d, 0x8227, 0x825b,
    0x8275, 0x846e, 0x880c, 0x8814, 0x881c, 0x8824, 0x882c, 0x8834,
    0x883c, 0x884c, 0x8854, 0x885c, 0x8864, 0x886c, 0x8874, 0x887c,
    0x8884, 0x8a17, 0x8a73, 0x8c62, 0x8c7e, 0x9018, 0x9078, 0x9605,
    0x960f, 0x9619, 0x962d, 0x9637, 0x9655, 0x965f, 0x9669, 0x9673,
    0x967d, 0x9c1a, 0x9c82, 0xa070, 0xa21b, 0xa81c, 0xa88c, 0xaa57,
    0xaa59, 0xaa5b, 0xaa5d, 0xaa5f, 0xaa61, 0xaa63, 0xaa65, 0xaa67,
    0xaa69, 0xaa6b, 0xaa6d, 0xaa6f, 0xaa71, 0xaa73, 0xaa75, 0xaa77,
    0xaa79, 0xaa7b, 0xaa7d, 0xaa7f, 0xb406, 0xb41e, 0xb436, 0xb466,
    0xb472, 0xb47e, 0xb4a2, 0xb4ae, 0xc6a5, 0xc83c, 0xc8b4, 0xcc6a,
    0xcc6e, 0xcc72, 0xcc76, 0xcc7a, 0xcc7e, 0xd277, 0xdc9a, 0xdcc6,
    0xdeb9, 0xe6a1, 0xe6cf, 0xee3f, 0xee85, 0xee93, 0xeea1, 0xeeaf,
    0xeebd, 0xeecb, 0xeed9, 0xeee7, 0xfaaf, 0xfae1,
};

}  // namespace

uint8_t MacGpuUnpremul(uint8_t c, uint8_t a) {
  if (a == 0) {
    return 0;
  }
  if (a == 255) {
    return c;
  }
  const int twice = 2 * c * 255;
  int v;
  if (twice % a == 0 && (twice / a) % 2 == 1) {
    const uint16_t key = static_cast<uint16_t>((a << 8) | c);
    const bool down =
        std::binary_search(kHalvesDown.begin(), kHalvesDown.end(), key);
    v = (twice / a + (down ? -1 : 1)) / 2;
  } else {
    v = (twice + a) / (2 * a);
  }
  return static_cast<uint8_t>(std::min(v, 255));
}

namespace {

sk_sp<SkImage> Unpremultiplied(sk_sp<SkImage> image,
                               uint8_t (*unpremul)(uint8_t, uint8_t)) {
  if (!image || image->alphaType() != kPremul_SkAlphaType ||
      (image->colorType() != kRGBA_8888_SkColorType &&
       image->colorType() != kBGRA_8888_SkColorType)) {
    return image;
  }
  SkBitmap bitmap;
  if (!bitmap.tryAllocPixels(image->imageInfo()) ||
      !image->readPixels(nullptr, bitmap.pixmap(), 0, 0)) {
    return image;
  }
  // Alpha is the high byte in both orders; the others are colour.
  for (int y = 0; y < bitmap.height(); y++) {
    for (int x = 0; x < bitmap.width(); x++) {
      uint32_t* px = bitmap.getAddr32(x, y);
      const uint32_t v = *px;
      const uint8_t a = static_cast<uint8_t>(v >> 24);
      uint32_t out = v & 0xff000000u;
      for (int shift = 0; shift < 24; shift += 8) {
        out |= static_cast<uint32_t>(
                   unpremul(static_cast<uint8_t>(v >> shift), a))
               << shift;
      }
      *px = out;
    }
  }
  bitmap.setAlphaType(kUnpremul_SkAlphaType);
  bitmap.setImmutable();
  return bitmap.asImage();
}

}  // namespace

sk_sp<SkImage> MacGpuReadback(sk_sp<SkImage> image) {
  return Unpremultiplied(std::move(image), MacGpuUnpremul);
}

uint8_t NvidiaGpuUnpremul(uint8_t c, uint8_t a) {
  if (a == 0) {
    return 0;
  }
  // c * (1 / a): the reciprocal, then a product (a T4's circle edge reads
  // 119 where c / a gives 120).
  const float v = std::min(1.0f, (static_cast<float>(c) / 255.0f) *
                                     (1.0f / (static_cast<float>(a) / 255.0f)));
  if (!(v > 0.0f)) {
    return 0;
  }
  if (v >= 1.0f) {
    return 255;
  }
  const int q = static_cast<int>(std::floor(4096.0f * v));
  return static_cast<uint8_t>((255 * q + 2047) >> 12);
}

sk_sp<SkImage> PersonaGpuReadback(sk_sp<SkImage> image, int64_t area) {
#if BUILDFLAG(AIRSIDE_PERSONA_MAC)
  (void)area;
  return MacGpuReadback(std::move(image));
#else
  // Graphite converts reads under 64 x 64 px on the CPU.
  if (area < 64 * 64) {
    return image;
  }
  return Unpremultiplied(std::move(image), NvidiaGpuUnpremul);
#endif
}

}  // namespace airside::text
