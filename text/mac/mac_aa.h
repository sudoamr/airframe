// Copied from persona/mac/engine/mac_aa.h (sync-to-chromium.sh); edit it there.
// mac_aa: the polygon rasterizer behind CoreGraphics' glyph masks, rewritten
// from what task 76 learnt reading CoreGraphics (RULES.md, "From the binary").
// Input: closed contours in 1/4096 px (CG's AAVertex), y up. Output: 8-bit
// coverage. Our own code; Clipper2 (Boost licence) does the band clipping
// and the nonzero union, as it does inside CoreGraphics.
#ifndef MAC_AA_H_
#define MAC_AA_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct MacAAVertex {
  int32_t x, y;  // 1/4096 px, y up
} MacAAVertex;

// Contours are given as one vertex array and `n_contours` start offsets
// (starts[i] .. starts[i+1]-1; starts[n_contours] = n_vertices).
// Writes the mask of the vertices' bounding box (CG's glyph bitmap):
// *x0/*y0 = floor of the bounds' minimum in px, *w/*h its size; rows top
// first. `out` gets w*h bytes (malloc'd; caller frees). Returns 0 when CG
// draws nothing (bounds under 31/4096 px in x or y), 1 otherwise.
int mac_aa_render(const MacAAVertex* v, const int* starts, int n_contours, int mono,
                  int* x0, int* y0, int* w, int* h, uint8_t** out);

#ifdef __cplusplus
}
#endif

#endif  // MAC_AA_H_
