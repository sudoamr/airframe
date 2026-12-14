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

}  // namespace airside::text

#endif  // AIRSIDE_TEXT_GPU_READBACK_H_
