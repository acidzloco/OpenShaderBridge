// Native Wave32 compute shader - explicitly requests WaveSize(32)
// Should pass on Pascal both WITH and WITHOUT shim
// Note: numthreads(64,1,1) matches clean_wave64 for controlled pair; WaveSize(32) makes 2 waves

RWStructuredBuffer<uint> g_output : register(u0);

[WaveSize(32)]
[numthreads(64, 1, 1)]
void main(uint3 dtid : SV_DispatchThreadID) {
    g_output[dtid.x] = dtid.x;
}
