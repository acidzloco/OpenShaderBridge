// RayQuery compute shader (cs_6_5)
// Should be rejected on Tier 1.0 (Pascal) both WITH and WITHOUT shim

RaytracingAccelerationStructure g_scene : register(t0);
RWStructuredBuffer<uint> g_output : register(u0);

[numthreads(1, 1, 1)]
void main() {
    RayQuery<0> ray;
    RayDesc desc;
    desc.Origin = float3(0, 0, 0);
    desc.Direction = float3(0, 0, 1);
    desc.TMin = 0.0f;
    desc.TMax = 10.0f;

    ray.TraceRayInline(g_scene, 0xFF, 0, desc);
    g_output[0] = ray.CommittedStatus();
}
