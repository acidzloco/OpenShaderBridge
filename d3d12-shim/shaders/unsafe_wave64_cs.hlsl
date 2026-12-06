// Unsafe Wave64 compute shader - uses WaveReadLaneAt (not supported on Pascal)
// Should be rejected on Pascal both WITH and WITHOUT shim

RWStructuredBuffer<uint> g_output : register(u0);

[WaveSize(64)]
[numthreads(64, 1, 1)]
void main(uint3 dtid : SV_DispatchThreadID) {
    // WaveReadLaneAt is a WaveSize(64) operation that Pascal doesn't support
    uint val = WaveReadLaneAt(dtid.x, 0);
    g_output[dtid.x] = val;
}
