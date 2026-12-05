// wave64_unsafe_test.hlsl - WaveSize(64) compute shader with UNSAFE wave ops (deny-list should reject)
// Compile: dxc.exe -T cs_6_6 -E main -Fo wave64_unsafe_test.dxil wave64_unsafe_test.hlsl

RWStructuredBuffer<uint> g_output : register(u0);

[numthreads(64, 1, 1)]
[WaveSize(64)]
void main(uint3 dtid : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint gi : SV_GroupIndex) {
    // UNSAFE: WaveReadLaneAt with runtime lane index (not uniform across wave)
    // This cannot be emulated on Pascal Wave32
    uint lane = gtid.x % 64;
    uint val = WaveReadLaneAt(gi, lane);
    g_output[dtid.x] = val;
}