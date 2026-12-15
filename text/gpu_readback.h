// Copyright 2026 The Airside Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef AIRSIDE_TEXT_GPU_READBACK_H_
#define AIRSIDE_TEXT_GPU_READBACK_H_

#include <cstdint>

#include "third_party/skia/include/core/SkImage.h"
#include "third_party/skia/include/core/SkRefCnt.h"

namespace airside::text {

// The Mac persona (task 75): a canvas Chrome on macOS draws on the GPU is
// read back (getImageData, toDataURL, toBlob) through the Apple GPU's
// unpremultiply. It rounds to nearest, but an exact half goes the way the
// reference Mac's does (measured: put/getImageData over every colour and
// alpha). Channel `c` of a premultiplied pixel with alpha `a`.
uint8_t MacGpuUnpremul(uint8_t c, uint8_t a);

// `image` (premultiplied 8-bit) unpremultiplied as above, as a raster
// image with kUnpremul_SkAlphaType; `image` itself if it isn't one.
sk_sp<SkImage> MacGpuReadback(sk_sp<SkImage> image);

// The Windows persona (task 79): Chrome on Windows reads a GPU canvas back
// through a Graphite draw that unpremultiplies in float, c * (1 / a), and
// writes with the NVIDIA GPU's float-to-8-bit rule, byte = (255 *
// floor(4096 v) + 2047) >> 12. Measured on a Tesla T4 (Turing): task 77's
// put/getImageData sweep gives the same hash. Reads under 64 x 64 px are
// converted on the CPU (Graphite's small-read path), as Skia's raster code
// does it here.
uint8_t NvidiaGpuUnpremul(uint8_t c, uint8_t a);

// The persona's readback (Mac or Windows, by the build) of a read covering
// `area` pixels of `image`.
sk_sp<SkImage> PersonaGpuReadback(sk_sp<SkImage> image, int64_t area);

}  // namespace airside::text

#endif  // AIRSIDE_TEXT_GPU_READBACK_H_
