// The Windows persona's WebGPU adapter (airside_win_text; README.md here):
// what Chrome on Windows with an NVIDIA Turing card (D3D12) reports.
// Measured: Chrome 159 on Windows (Server 2025) with a Tesla T4 (task 79),
// the limits equal to Chrome 153 with an RTX 3070 Ti's; both power
// preferences give the same adapter. Drawing is SwiftShader's Vulkan
// adapter underneath.
//
// Constants only (no deps), as windows.h.

#ifndef AIRSIDE_PERSONA_WEBGPU_H_
#define AIRSIDE_PERSONA_WEBGPU_H_

#include <stdint.h>

#include "airside/text/buildflags.h"

namespace airside::persona {

#if BUILDFLAG(AIRSIDE_PERSONA_MAC)
// The Mac persona (task 75): Chrome 159 on the reference Mac, an Apple M1
// Pro on Metal (measured; both power preferences the same adapter).
inline constexpr char kWebGPUVendor[] = "apple";
inline constexpr char kWebGPUArchitecture[] = "metal-3";
inline constexpr uint32_t kWebGPUSubgroupMinSize = 32;
inline constexpr uint32_t kWebGPUSubgroupMaxSize = 32;

inline constexpr const char* kWebGPUFeatures[] = {
    "bgra8unorm-storage",
    "clip-distances",
    "core-features-and-limits",
    "depth-clip-control",
    "depth32float-stencil8",
    "dual-source-blending",
    "float32-blendable",
    "float32-filterable",
    "indirect-first-instance",
    "primitive-index",
    "rg11b10ufloat-renderable",
    "shader-f16",
    "subgroup-size-control",
    "subgroups",
    "texture-component-swizzle",
    "texture-compression-astc",
    "texture-compression-astc-sliced-3d",
    "texture-compression-bc",
    "texture-compression-bc-sliced-3d",
    "texture-compression-etc2",
    "texture-compression-unaligned",
    "texture-formats-tier1",
    "texture-formats-tier2",
    "timestamp-query",
};

struct WebGPULimit {
  const char* name;
  uint64_t value;
};

inline constexpr WebGPULimit kWebGPULimits[] = {
    {"maxTextureDimension1D", 16384},
    {"maxTextureDimension2D", 16384},
    {"maxTextureDimension3D", 2048},
    {"maxTextureArrayLayers", 2048},
    {"maxBindGroups", 4},
    {"maxBindGroupsPlusVertexBuffers", 24},
    {"maxBindingsPerBindGroup", 1000},
    {"maxDynamicUniformBuffersPerPipelineLayout", 10},
    {"maxDynamicStorageBuffersPerPipelineLayout", 8},
    {"maxSampledTexturesPerShaderStage", 48},
    {"maxSamplersPerShaderStage", 16},
    {"maxStorageBuffersPerShaderStage", 10},
    {"maxStorageTexturesPerShaderStage", 8},
    {"maxUniformBuffersPerShaderStage", 12},
    {"maxUniformBufferBindingSize", 65536},
    {"maxStorageBufferBindingSize", 4294967292},
    {"minUniformBufferOffsetAlignment", 256},
    {"minStorageBufferOffsetAlignment", 256},
    {"maxVertexBuffers", 8},
    {"maxBufferSize", 4294967292},
    {"maxVertexAttributes", 30},
    {"maxVertexBufferArrayStride", 2048},
    {"maxInterStageShaderVariables", 28},
    {"maxColorAttachments", 8},
    {"maxColorAttachmentBytesPerSample", 128},
    {"maxComputeWorkgroupStorageSize", 32768},
    {"maxComputeInvocationsPerWorkgroup", 1024},
    {"maxComputeWorkgroupSizeX", 1024},
    {"maxComputeWorkgroupSizeY", 1024},
    {"maxComputeWorkgroupSizeZ", 64},
    {"maxComputeWorkgroupsPerDimension", 65535},
    {"maxImmediateSize", 64},
    {"maxStorageBuffersInFragmentStage", 10},
    {"maxStorageTexturesInFragmentStage", 8},
    {"maxStorageBuffersInVertexStage", 10},
    {"maxStorageTexturesInVertexStage", 8},
};
#else
// GPUAdapterInfo (no WebGPU developer features: device and description
// stay empty).
inline constexpr char kWebGPUVendor[] = "nvidia";
inline constexpr char kWebGPUArchitecture[] = "turing";
inline constexpr uint32_t kWebGPUSubgroupMinSize = 32;
inline constexpr uint32_t kWebGPUSubgroupMaxSize = 32;

// GPUAdapter.features, as listed (measured).
inline constexpr const char* kWebGPUFeatures[] = {
    "atomic-vec2u-min-max",
    "bgra8unorm-storage",
    "clip-distances",
    "core-features-and-limits",
    "depth-clip-control",
    "depth32float-stencil8",
    "dual-source-blending",
    "float32-blendable",
    "float32-filterable",
    "indirect-first-instance",
    "primitive-index",
    "rg11b10ufloat-renderable",
    "shader-f16",
    "subgroup-size-control",
    "subgroups",
    "texture-component-swizzle",
    "texture-compression-bc",
    "texture-compression-bc-sliced-3d",
    "texture-compression-unaligned",
    "texture-formats-tier1",
    "texture-formats-tier2",
    "timestamp-query",
};

// GPUAdapter.limits (measured).
struct WebGPULimit {
  const char* name;
  uint64_t value;
};
inline constexpr WebGPULimit kWebGPULimits[] = {
    {"maxTextureDimension1D", 16384},
    {"maxTextureDimension2D", 16384},
    {"maxTextureDimension3D", 2048},
    {"maxTextureArrayLayers", 2048},
    {"maxBindGroups", 4},
    {"maxBindGroupsPlusVertexBuffers", 24},
    {"maxBindingsPerBindGroup", 1000},
    {"maxDynamicUniformBuffersPerPipelineLayout", 10},
    {"maxDynamicStorageBuffersPerPipelineLayout", 8},
    {"maxSampledTexturesPerShaderStage", 48},
    {"maxSamplersPerShaderStage", 16},
    {"maxStorageBuffersPerShaderStage", 16},
    {"maxStorageTexturesPerShaderStage", 8},
    {"maxUniformBuffersPerShaderStage", 12},
    {"maxUniformBufferBindingSize", 65536},
    {"maxStorageBufferBindingSize", 2147483644},
    {"minUniformBufferOffsetAlignment", 256},
    {"minStorageBufferOffsetAlignment", 256},
    {"maxVertexBuffers", 8},
    {"maxBufferSize", 2147483648},
    {"maxVertexAttributes", 30},
    {"maxVertexBufferArrayStride", 2048},
    {"maxInterStageShaderVariables", 28},
    {"maxColorAttachments", 8},
    {"maxColorAttachmentBytesPerSample", 128},
    {"maxComputeWorkgroupStorageSize", 32768},
    {"maxComputeInvocationsPerWorkgroup", 1024},
    {"maxComputeWorkgroupSizeX", 1024},
    {"maxComputeWorkgroupSizeY", 1024},
    {"maxComputeWorkgroupSizeZ", 64},
    {"maxComputeWorkgroupsPerDimension", 65535},
    {"maxImmediateSize", 64},
    {"maxStorageBuffersInFragmentStage", 16},
    {"maxStorageTexturesInFragmentStage", 8},
    {"maxStorageBuffersInVertexStage", 16},
    {"maxStorageTexturesInVertexStage", 8},
};

#endif  // BUILDFLAG(AIRSIDE_PERSONA_MAC)

}  // namespace airside::persona

#endif  // AIRSIDE_PERSONA_WEBGPU_H_
