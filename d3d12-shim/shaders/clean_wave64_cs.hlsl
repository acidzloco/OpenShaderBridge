// Clean Wave64 compute shader - writes thread ID to UAV
// Should be rejected on Pascal without shim, accepted with shim

RWStructuredBuffer<uint> g_output : register(u0);

[WaveSize(64)]
[numthreads(64, 1, 1)]
void main(uint3 dtid : SV_DispatchThreadID) {
    g_output[dtid.x] = dtid.x;
}
