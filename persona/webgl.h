// The Windows persona's GPU as WebGL shows it (README.md here): Chrome on
// Windows draws WebGL with ANGLE on Direct3D 11, and with an NVIDIA GPU a
// page reads these values. The Linux build draws with SwiftShader; Blink
// (patch 0023) answers with these instead of SwiftShader's.
//
// Measured on Chrome 159 on Windows (Server 2025, the Windows 11 24H2 code
// base) with a Tesla T4, the Turing chip of the RTX 2060 claimed (task 79;
// persona/notes/refs/windows): the strings' format, every core limit, the
// shader precisions and the extension lists, equal to Chrome 153 with an RTX
// 3070 Ti's but for WebGL 2's WEBGL_shader_pixel_local_storage. The extensions' own
// parameters, which weren't measured, are ANGLE's Direct3D 11 caps
// (third_party/angle/src/libANGLE/renderer/d3d/d3d11/renderer11_utils.cpp,
// feature level 11_1).
//
// Constants only, no deps (Blink's modules include it).

#ifndef AIRSIDE_PERSONA_WEBGL_H_
#define AIRSIDE_PERSONA_WEBGL_H_

#include "airside/text/buildflags.h"

// The Mac persona's (task 75) are in webgl_mac.h, under the same names.
#if BUILDFLAG(AIRSIDE_PERSONA_MAC)
#include "airside/persona/webgl_mac.h"  // IWYU pragma: export
#else

#include <cstdint>

namespace airside::persona {

// UNMASKED_VENDOR_WEBGL, UNMASKED_RENDERER_WEBGL: ANGLE's on Direct3D 11.
inline constexpr char kWebGLVendor[] = "Google Inc. (NVIDIA)";
inline constexpr char kWebGLRenderer[] =
    "ANGLE (NVIDIA, NVIDIA GeForce RTX 2060 (0x00001F08) Direct3D11 vs_5_0 "
    "ps_5_0, D3D11)";

enum class WebGLValue : uint8_t {
  kInt,
  kInt64,
  kFloat,
  kIntPair,
  kFloatPair,
};

struct WebGLParameter {
  uint32_t pname;
  WebGLValue type;
  double value;
  double second = 0;   // pairs
  bool webgl2 = false;  // WebGL 2 contexts only
  // The extension that must be enabled for this pname, or empty.
  const char* extension = nullptr;
};

inline constexpr WebGLParameter kWebGLParameters[] = {
    // WebGL 1 and 2 (measured).
    {0x846D, WebGLValue::kFloatPair, 1, 1024},   // ALIASED_POINT_SIZE_RANGE
    {0x846E, WebGLValue::kFloatPair, 1, 1},      // ALIASED_LINE_WIDTH_RANGE
    {0x8B4D, WebGLValue::kInt, 32},              // MAX_COMBINED_TEXTURE_IMAGE_UNITS
    {0x851C, WebGLValue::kInt, 16384},           // MAX_CUBE_MAP_TEXTURE_SIZE
    {0x8DFD, WebGLValue::kInt, 1024},            // MAX_FRAGMENT_UNIFORM_VECTORS
    {0x84E8, WebGLValue::kInt, 16384},           // MAX_RENDERBUFFER_SIZE
    {0x8872, WebGLValue::kInt, 16},              // MAX_TEXTURE_IMAGE_UNITS
    {0x0D33, WebGLValue::kInt, 16384},           // MAX_TEXTURE_SIZE
    {0x8DFC, WebGLValue::kInt, 30},              // MAX_VARYING_VECTORS
    {0x8869, WebGLValue::kInt, 16},              // MAX_VERTEX_ATTRIBS
    {0x8B4C, WebGLValue::kInt, 16},              // MAX_VERTEX_TEXTURE_IMAGE_UNITS
    {0x8DFB, WebGLValue::kInt, 4095},            // MAX_VERTEX_UNIFORM_VECTORS
    {0x0D3A, WebGLValue::kIntPair, 32767, 32767},  // MAX_VIEWPORT_DIMS
    {0x0D50, WebGLValue::kInt, 4},               // SUBPIXEL_BITS (Tesla T4, task 79)
    // WebGL 2 only (measured).
    {0x8073, WebGLValue::kInt, 2048, 0, true},   // MAX_3D_TEXTURE_SIZE
    {0x88FF, WebGLValue::kInt, 2048, 0, true},   // MAX_ARRAY_TEXTURE_LAYERS
    {0x8CDF, WebGLValue::kInt, 8, 0, true},      // MAX_COLOR_ATTACHMENTS
    {0x8A33, WebGLValue::kInt64, 200704, 0, true},  // MAX_COMBINED_FRAGMENT_UNIFORM_COMPONENTS
    {0x8A2E, WebGLValue::kInt, 24, 0, true},     // MAX_COMBINED_UNIFORM_BLOCKS
    {0x8A31, WebGLValue::kInt64, 212988, 0, true},  // MAX_COMBINED_VERTEX_UNIFORM_COMPONENTS
    {0x8824, WebGLValue::kInt, 8, 0, true},      // MAX_DRAW_BUFFERS
    {0x8D6B, WebGLValue::kInt64, 4294967294.0, 0, true},  // MAX_ELEMENT_INDEX
    {0x80E9, WebGLValue::kInt, 2147483647, 0, true},  // MAX_ELEMENTS_INDICES
    {0x80E8, WebGLValue::kInt, 2147483647, 0, true},  // MAX_ELEMENTS_VERTICES
    {0x9125, WebGLValue::kInt, 120, 0, true},    // MAX_FRAGMENT_INPUT_COMPONENTS
    {0x8A2D, WebGLValue::kInt, 12, 0, true},     // MAX_FRAGMENT_UNIFORM_BLOCKS
    {0x8B49, WebGLValue::kInt, 4096, 0, true},   // MAX_FRAGMENT_UNIFORM_COMPONENTS
    {0x8905, WebGLValue::kInt, 7, 0, true},      // MAX_PROGRAM_TEXEL_OFFSET
    {0x8D57, WebGLValue::kInt, 8, 0, true},      // MAX_SAMPLES
    {0x9111, WebGLValue::kInt64, 0, 0, true},    // MAX_SERVER_WAIT_TIMEOUT
    {0x84FD, WebGLValue::kFloat, 2, 0, true},    // MAX_TEXTURE_LOD_BIAS
    {0x8C8A, WebGLValue::kInt, 120, 0, true},    // MAX_TRANSFORM_FEEDBACK_INTERLEAVED_COMPONENTS
    {0x8C8B, WebGLValue::kInt, 4, 0, true},      // MAX_TRANSFORM_FEEDBACK_SEPARATE_ATTRIBS
    {0x8C80, WebGLValue::kInt, 4, 0, true},      // MAX_TRANSFORM_FEEDBACK_SEPARATE_COMPONENTS
    {0x8A30, WebGLValue::kInt64, 65536, 0, true},  // MAX_UNIFORM_BLOCK_SIZE
    {0x8A2F, WebGLValue::kInt, 24, 0, true},     // MAX_UNIFORM_BUFFER_BINDINGS
    {0x8B4B, WebGLValue::kInt, 120, 0, true},    // MAX_VARYING_COMPONENTS
    {0x9122, WebGLValue::kInt, 120, 0, true},    // MAX_VERTEX_OUTPUT_COMPONENTS
    {0x8A2B, WebGLValue::kInt, 12, 0, true},     // MAX_VERTEX_UNIFORM_BLOCKS
    {0x8B4A, WebGLValue::kInt, 16380, 0, true},  // MAX_VERTEX_UNIFORM_COMPONENTS
    {0x8904, WebGLValue::kInt, -8, 0, true},     // MIN_PROGRAM_TEXEL_OFFSET
    {0x8A34, WebGLValue::kInt, 256, 0, true},    // UNIFORM_BUFFER_OFFSET_ALIGNMENT
    // WEBGL_draw_buffers in WebGL 1 (the same limits as WebGL 2's).
    {0x8CDF, WebGLValue::kInt, 8, 0, false, "WEBGL_draw_buffers"},
    {0x8824, WebGLValue::kInt, 8, 0, false, "WEBGL_draw_buffers"},
    // Extensions' parameters: ANGLE's Direct3D 11 caps.
    {0x84FF, WebGLValue::kFloat, 16, 0, false,
     "EXT_texture_filter_anisotropic"},  // MAX_TEXTURE_MAX_ANISOTROPY_EXT
    {0x88FC, WebGLValue::kInt, 1, 0, false,
     "WEBGL_blend_func_extended"},  // MAX_DUAL_SOURCE_DRAW_BUFFERS_EXT
    {0x8E4F, WebGLValue::kInt, 0x8E4E, 0, true,
     "WEBGL_provoking_vertex"},  // PROVOKING_VERTEX: LAST_VERTEX_CONVENTION
    {0x0D32, WebGLValue::kInt, 8, 0, true,
     "WEBGL_clip_cull_distance"},  // MAX_CLIP_DISTANCES
    {0x82F9, WebGLValue::kInt, 8, 0, true,
     "WEBGL_clip_cull_distance"},  // MAX_CULL_DISTANCES
    {0x82FA, WebGLValue::kInt, 8, 0, true,
     "WEBGL_clip_cull_distance"},  // MAX_COMBINED_CLIP_AND_CULL_DISTANCES
    {0x9632, WebGLValue::kInt, 16, 0, true,
     "OVR_multiview2"},  // MAX_VIEWS_OVR
    {0x8E5B, WebGLValue::kFloat, -0.5, 0, true,
     "OES_shader_multisample_interpolation"},  // MIN_FRAGMENT_INTERPOLATION_OFFSET
    {0x8E5C, WebGLValue::kFloat, 0.4375, 0, true,
     "OES_shader_multisample_interpolation"},  // MAX_FRAGMENT_INTERPOLATION_OFFSET
    {0x8E5D, WebGLValue::kInt, 4, 0, true,
     "OES_shader_multisample_interpolation"},  // FRAGMENT_INTERPOLATION_OFFSET_BITS
};

// DRAW_BUFFER0..7: up to the claimed MAX_DRAW_BUFFERS.
inline constexpr uint32_t kWebGLDrawBuffer0 = 0x8825;
inline constexpr int kWebGLMaxDrawBuffers = 8;

// getShaderPrecisionFormat: Direct3D 11 has only 32-bit floats and ints
// (measured: the same for every precision and both shader types).
struct WebGLPrecision {
  int range_min;
  int range_max;
  int precision;
};
inline constexpr WebGLPrecision kWebGLFloatPrecision = {127, 127, 23};
inline constexpr WebGLPrecision kWebGLIntPrecision = {31, 30, 0};

// getSupportedExtensions (measured), in Blink's registration order (the
// order the page sees, whatever the order here). Blink lists those of these
// SwiftShader also has: WEBGL_blend_func_extended (no dual-source blending
// in SwiftShader), and in WebGL 2 EXT_render_snorm, EXT_texture_norm16 and
// WEBGL_provoking_vertex stay unlisted, as a listed extension must work.
inline constexpr const char* kWebGL1Extensions[] = {
    "ANGLE_instanced_arrays",
    "EXT_blend_minmax",
    "EXT_clip_control",
    "EXT_color_buffer_half_float",
    "EXT_depth_clamp",
    "EXT_disjoint_timer_query",
    "EXT_float_blend",
    "EXT_frag_depth",
    "EXT_polygon_offset_clamp",
    "EXT_shader_texture_lod",
    "EXT_texture_compression_bptc",
    "EXT_texture_compression_rgtc",
    "EXT_texture_filter_anisotropic",
    "EXT_texture_mirror_clamp_to_edge",
    "EXT_sRGB",
    "KHR_parallel_shader_compile",
    "OES_element_index_uint",
    "OES_fbo_render_mipmap",
    "OES_standard_derivatives",
    "OES_texture_float",
    "OES_texture_float_linear",
    "OES_texture_half_float",
    "OES_texture_half_float_linear",
    "OES_vertex_array_object",
    "WEBGL_blend_func_extended",
    "WEBGL_color_buffer_float",
    "WEBGL_compressed_texture_s3tc",
    "WEBGL_compressed_texture_s3tc_srgb",
    "WEBGL_debug_renderer_info",
    "WEBGL_debug_shaders",
    "WEBGL_depth_texture",
    "WEBGL_draw_buffers",
    "WEBGL_lose_context",
    "WEBGL_multi_draw",
    "WEBGL_polygon_mode",
};

inline constexpr const char* kWebGL2Extensions[] = {
    "EXT_clip_control",
    "EXT_color_buffer_float",
    "EXT_color_buffer_half_float",
    "EXT_conservative_depth",
    "EXT_depth_clamp",
    "EXT_disjoint_timer_query_webgl2",
    "EXT_float_blend",
    "EXT_polygon_offset_clamp",
    "EXT_render_snorm",
    "EXT_texture_compression_bptc",
    "EXT_texture_compression_rgtc",
    "EXT_texture_filter_anisotropic",
    "EXT_texture_mirror_clamp_to_edge",
    "EXT_texture_norm16",
    "KHR_parallel_shader_compile",
    "NV_shader_noperspective_interpolation",
    "OES_draw_buffers_indexed",
    "OES_sample_variables",
    "OES_shader_multisample_interpolation",
    "OES_texture_float_linear",
    "OVR_multiview2",
    "WEBGL_blend_func_extended",
    "WEBGL_clip_cull_distance",
    "WEBGL_compressed_texture_s3tc",
    "WEBGL_compressed_texture_s3tc_srgb",
    "WEBGL_debug_renderer_info",
    "WEBGL_debug_shaders",
    "WEBGL_lose_context",
    "WEBGL_multi_draw",
    "WEBGL_polygon_mode",
    "WEBGL_provoking_vertex",
    "WEBGL_shader_pixel_local_storage",
    "WEBGL_stencil_texturing",
};

}  // namespace airside::persona

#endif  // BUILDFLAG(AIRSIDE_PERSONA_MAC)

#endif  // AIRSIDE_PERSONA_WEBGL_H_
