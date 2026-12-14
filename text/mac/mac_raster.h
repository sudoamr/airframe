// Copied from persona/mac/engine/mac_raster.h (sync-to-chromium.sh); edit it there.
// mac_raster: our own glyph rasterizer that draws as CoreGraphics does
// (task 74, the Mac persona). Clean room: every rule comes from
// CoreGraphics' outputs (RULES.md), never from Apple's code.
#ifndef MAC_RASTER_H_
#define MAC_RASTER_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  const char* path;  // font file
  int face;          // index in a collection
  int glyph;         // glyph id
  float size;        // Skia's vertical text size (px)
  float m[4];        // Skia's remaining matrix: scaleX skewX skewY scaleY
  float subx, suby;  // Skia's subpixel offset (px)
  int smooth;        // 1: CoreGraphics' font smoothing (the canvas default)
  int left, top, width, height;  // the box to draw (device px, y down)
} MacRasterRequest;

// Writes coverage (0..255, as CoreGraphics' 255 - red on white) into out
// (width*height, zeroed by the caller). Returns 0 on success.
int mac_raster_glyph(const MacRasterRequest* r, uint8_t* out);

// The same for an outline already loaded in font units (FT_LOAD_NO_SCALE,
// unhinted) of a face with `upem` units per em; r->path and r->face are
// unused. FT_Outline is FreeType's (ft2build.h, FT_IMAGE_H).
struct FT_Outline_;
int mac_raster_outline(const struct FT_Outline_* outline, int upem,
                       const MacRasterRequest* r, uint8_t* out);

#ifdef __cplusplus
}
#endif

#endif  // MAC_RASTER_H_
