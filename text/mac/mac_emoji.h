// Copied from persona/mac/engine/mac_emoji.h (sync-to-chromium.sh); edit it there.
// mac_emoji: Apple Color Emoji as CoreText draws it (task 76): the sbix
// strike image resampled by CoreGraphics' image filter into a whole-pixel
// box. From reading CoreGraphics (resample_filter: Lanczos-2 weights in
// 1/16384, two passes); our own code.
#ifndef MAC_EMOJI_H_
#define MAC_EMOJI_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Resamples a premultiplied 4-channel image (alpha in channel `alpha`,
// rows of sw*4 bytes) of sw x sh pixels to dw x dh, as CoreGraphics does
// when CoreText draws an sbix glyph (corner-aligned: the first and last
// pixels map to the first and last). Writes dw*dh*4 bytes.
void mac_emoji_resample(const uint8_t* src, int sw, int sh, int alpha, uint8_t* dst, int dw,
                        int dh);

// CG's premultiplication of an 8-bit colour by alpha.
uint8_t mac_emoji_premultiply(uint8_t c, uint8_t a);

// CoreText's box for an sbix glyph at text size s with the pen at x (y
// up, baseline 0): whole pixels. Returns the side; *x0/*y0 its left and
// bottom. *draw_size is the size CoreText scales the image to (> s below
// 24 px).
int mac_emoji_box(double s, double x, int* x0, int* y0, double* draw_size);

#ifdef __cplusplus
}
#endif

#endif  // MAC_EMOJI_H_
