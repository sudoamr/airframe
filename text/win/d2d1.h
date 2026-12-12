#pragma once
// airside_win_text: ID2D1SimplifiedGeometrySink as d2d1.h declares it (DirectWrite's
// GetGlyphRunOutline takes one); libdwritecore's headers only forward-declare
// it. Same layout as libdwritecore's cleartype/src/chromium/dwrite_raster.cpp.
#include "dwrite.h"
typedef enum D2D1_FILL_MODE { D2D1_FILL_MODE_ALTERNATE = 0, D2D1_FILL_MODE_WINDING = 1 } D2D1_FILL_MODE;
typedef enum D2D1_PATH_SEGMENT {
  D2D1_PATH_SEGMENT_NONE = 0, D2D1_PATH_SEGMENT_FORCE_UNSTROKED = 1,
  D2D1_PATH_SEGMENT_FORCE_ROUND_LINE_JOIN = 2 } D2D1_PATH_SEGMENT;
typedef enum D2D1_FIGURE_BEGIN { D2D1_FIGURE_BEGIN_FILLED = 0, D2D1_FIGURE_BEGIN_HOLLOW = 1 } D2D1_FIGURE_BEGIN;
typedef enum D2D1_FIGURE_END { D2D1_FIGURE_END_OPEN = 0, D2D1_FIGURE_END_CLOSED = 1 } D2D1_FIGURE_END;
typedef struct D2D1_BEZIER_SEGMENT { D2D1_POINT_2F point1, point2, point3; } D2D1_BEZIER_SEGMENT;
interface ID2D1SimplifiedGeometrySink : IUnknown {
  STDMETHOD_(void, SetFillMode)(D2D1_FILL_MODE fillMode) PURE;
  STDMETHOD_(void, SetSegmentFlags)(D2D1_PATH_SEGMENT vertexFlags) PURE;
  STDMETHOD_(void, BeginFigure)(D2D1_POINT_2F startPoint, D2D1_FIGURE_BEGIN figureBegin) PURE;
  STDMETHOD_(void, AddLines)(const D2D1_POINT_2F* points, UINT32 pointsCount) PURE;
  STDMETHOD_(void, AddBeziers)(const D2D1_BEZIER_SEGMENT* beziers, UINT32 beziersCount) PURE;
  STDMETHOD_(void, EndFigure)(D2D1_FIGURE_END figureEnd) PURE;
  STDMETHOD(Close)() PURE;
};
DWRITE_DEFINE_IID(ID2D1SimplifiedGeometrySink, 0x2cd9069e, 0x12e2, 0x11dc, 0x9f, 0xed, 0x00, 0x11, 0x43, 0xa0, 0x55, 0xf9)
// Used by Skia's COLRv1 paint code (DWRITE_CORE builds).
typedef D2D_COLOR_F D2D1_COLOR_F;
typedef enum D2D1_EXTEND_MODE { D2D1_EXTEND_MODE_CLAMP = 0, D2D1_EXTEND_MODE_WRAP = 1, D2D1_EXTEND_MODE_MIRROR = 2 } D2D1_EXTEND_MODE;
typedef struct D2D1_GRADIENT_STOP { FLOAT position; D2D1_COLOR_F color; } D2D1_GRADIENT_STOP;
