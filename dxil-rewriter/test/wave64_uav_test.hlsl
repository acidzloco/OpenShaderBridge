// wave64_uav_test.hlsl - WaveSize(64) compute shader writing SV_GroupIndex to UAV
// Compile: dxc.exe -T cs_6_6 -E main -Fo wave64_uav_test.dxil wave64_uav_test.hlsl

RWStructuredBuffer<uint> g_output : register(u0);

[numthreads(64, 1, 1)]
[WaveSize(64)]
void main(uint3 dtid : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint gi : SV_GroupIndex) {
    g_output[dtid.x] = gi;
}