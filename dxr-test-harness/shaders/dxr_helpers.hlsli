// DXR Helper Definitions (matches D3D12RaytracingFallback / standard DXR)

#ifndef DXR_HELPERS_HLSLI
#define DXR_HELPERS_HLSLI

// Ray flags
#define RAY_FLAG_NONE                              0x0
#define RAY_FLAG_FORCE_OPAQUE                      0x1
#define RAY_FLAG_FORCE_NON_OPAQUE                  0x2
#define RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH   0x4
#define RAY_FLAG_SKIP_CLOSEST_HIT_SHADER           0x8
#define RAY_FLAG_CULL_BACK_FACING_TRIANGLES        0x10
#define RAY_FLAG_CULL_FRONT_FACING_TRIANGLES       0x20
#define RAY_FLAG_CULL_OPAQUE                       0x40
#define RAY_FLAG_CULL_NON_OPAQUE                   0x80
#define RAY_FLAG_SKIP_TRIANGLES                    0x100
#define RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES        0x200

// RaytracingAccelerationStructure declaration (intrinsic in lib_6_3+)
#define RaytracingAccelerationStructure RaytracingAccelerationStructure

#endif // DXR_HELPERS_HLSLI