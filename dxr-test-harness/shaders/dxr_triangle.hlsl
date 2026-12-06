// DXR Tier 1.0 Raytraced Triangle - Minimal HLSL Library
// Compile: dxc.exe -T lib_6_3 -E RayGen -E Miss -E ClosestHit -Fo dxr_triangle.dxil dxr_triangle.hlsl

#include "dxr_helpers.hlsli"

RaytracingAccelerationStructure g_scene : register(t0);
RWTexture2D<float4> g_output : register(u0);

struct Payload {
    float4 color;
};

[shader("raygeneration")]
void RayGen() {
    uint2 pixel = DispatchRaysIndex().xy;
    uint2 dim = DispatchRaysDimensions().xy;

    float2 uv = (float2(pixel) + 0.5f) / float2(dim);
    float2 ndc = uv * 2.0f - 1.0f;
    ndc.y = -ndc.y; // Flip Y for texture coordinates

    // Orthographic ray toward z=1 plane
    RayDesc ray;
    ray.Origin = float3(ndc.x, ndc.y, 0.0f);
    ray.Direction = float3(0.0f, 0.0f, 1.0f);
    ray.TMin = 0.0f;
    ray.TMax = 10.0f;

    Payload payload;
    payload.color = float4(0.0f, 0.0f, 0.2f, 1.0f); // Miss color (dark blue)

    TraceRay(g_scene, RAY_FLAG_NONE, 0xFF, 0, 1, 0, ray, payload);

    g_output[pixel] = payload.color;
}

[shader("miss")]
void Miss(inout Payload payload) {
    payload.color = float4(0.0f, 0.0f, 0.2f, 1.0f); // Dark blue
}

[shader("closesthit")]
void ClosestHit(inout Payload payload, in BuiltInTriangleIntersectionAttributes attr) {
    // Barycentric coordinates: attr.barycentrics.x = beta, attr.barycentrics.y = gamma
    // alpha = 1 - beta - gamma
    float alpha = 1.0f - attr.barycentrics.x - attr.barycentrics.y;
    float beta = attr.barycentrics.x;
    float gamma = attr.barycentrics.y;

    // RGB = (alpha, beta, gamma) - barycentric visualization
    payload.color = float4(alpha, beta, gamma, 1.0f);
}