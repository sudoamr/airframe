// Copied from persona/mac/engine/mac_raster.h (sync-to-chromium.sh); edit it there.
// mac_raster: our own glyph rasterizer that draws as CoreGraphics does
// (tasks 74-76, the Mac persona). Rules in RULES.md: found from CG's outputs
// (74, 75) and, since task 76, from reading CoreGraphics' binary (our own
// code; CG's algorithm and constants).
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
  // For CG's autohinter (integer sizes 7-18): the tops of the font's 'o'
  // and 'X' and of its bounding box, in font units. mac_raster_find_o fills
  // them (hint_ok 0: the font has no 'o' or 'X').
  int hint_ok;
  double o_top, x_top, font_top;
  double stem_h;  // CG's StemH for the face (1/1000 em; 0 if none)
  int normalize;  // FontParser normalises the face's glyph paths
} MacRasterRequest;

// Writes coverage (0..255, as CoreGraphics' 255 - red on white) into out
// (width*height, zeroed by the caller). Returns 0 on success.
int mac_raster_glyph(const MacRasterRequest* r, uint8_t* out);

// The same for an outline already loaded in font units (FT_LOAD_NO_SCALE,
// unhinted) of a face with `upem` units per em; r->path and r->face are
// unused. FT_Outline is FreeType's (ft2build.h, FT_IMAGE_H).
struct FT_Outline_;
struct FT_FaceRec_;
// Fills r's autohinter fields from the face (loads glyphs: call it before
// loading the glyph to draw).
void mac_raster_find_o(struct FT_FaceRec_* face, MacRasterRequest* r);
int mac_raster_outline(const struct FT_Outline_* outline, int upem,
                       const MacRasterRequest* r, uint8_t* out);

// Stage hooks for the harness (NULL in Chrome).
struct MacAAVertex;
typedef struct {
  void* ctx;
  void (*path)(void* ctx, int op, const double* p);  // the glyph path
  void (*contours)(void* ctx, const struct MacAAVertex* v, const int* starts, int n);
} MacRasterDebug;
extern MacRasterDebug* mac_raster_debug;

#ifdef __cplusplus
}
#endif

#endif  // MAC_RASTER_H_
