// R1: Minimal DXR Tier 1.0 Raytraced Triangle on GTX 1080 Ti
// Hardware assertions only — no false-green tests

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstdint>
#include <vector>
#include <string>
#include <fstream>
#include <memory>
#include <algorithm>
#include <cmath>
#include <functional>

using Microsoft::WRL::ComPtr;

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "dxguid.lib")
#pragma comment(lib, "d3dcompiler.lib")

// ============================================================================
// Helpers
// ============================================================================

inline void ThrowIfFailed(HRESULT hr, const char* msg) {
    if (FAILED(hr)) {
        printf("FAIL: %s (0x%08lx)\n", msg, (unsigned long)hr);
        exit(1);
    }
}

std::vector<uint8_t> ReadFile(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) { printf("FAIL: Cannot open %s\n", path); exit(1); }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    std::vector<uint8_t> data(size);
    fread(data.data(), 1, size, f);
    fclose(f);
    return data;
}

void WritePPM(const char* path, uint32_t w, uint32_t h, std::function<uint32_t(uint32_t, uint32_t)> getPixel) {
    FILE* f = fopen(path, "wb");
    fprintf(f, "P6\n%u %u\n255\n", w, h);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            uint32_t p = getPixel(x, y);
            fputc(p & 0xFF, f);
            fputc((p >> 8) & 0xFF, f);
            fputc((p >> 16) & 0xFF, f);
        }
    }
    fclose(f);
    printf("Wrote %s\n", path);
}

// ============================================================================
// DXR Triangle Test
// ============================================================================

struct Vertex { float x, y, z; };

int main() {
    printf("=== OpenShaderBridge dxr-test-harness R1: DXR Tier 1.0 Raytraced Triangle ===\n");
    fflush(stdout);

    // --------------------------------------------------------------------
    // 1. Device + Feature Query
    // --------------------------------------------------------------------
    ComPtr<IDXGIFactory6> factory;
    ThrowIfFailed(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)), "CreateDXGIFactory2");

    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<ID3D12Device> device;
    for (UINT i = 0; SUCCEEDED(factory->EnumAdapters1(i, &adapter)); ++i) {
        DXGI_ADAPTER_DESC1 desc{};
        adapter->GetDesc1(&desc);
        if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
        if (SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_1, IID_PPV_ARGS(&device)))) break;
        adapter.Reset();
    }
    if (!device) { printf("FAIL: No D3D12 device at FL 12_1\n"); return 1; }

    // QI for ID3D12Device5
    ComPtr<ID3D12Device5> device5;
    ThrowIfFailed(device.As(&device5), "Query ID3D12Device5");
    printf("OK: Queried ID3D12Device5\n");
    fflush(stdout);

    D3D12_FEATURE_DATA_D3D12_OPTIONS5 opts5{};
    ThrowIfFailed(device5->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &opts5, sizeof(opts5)),
                  "CheckFeatureSupport OPTIONS5");
    printf("RaytracingTier: %u (need >= %u)\n", (unsigned)opts5.RaytracingTier, (unsigned)D3D12_RAYTRACING_TIER_1_0);
    if (opts5.RaytracingTier < D3D12_RAYTRACING_TIER_1_0) {
        printf("FAIL: RaytracingTier < 1.0\n");
        return 1;
    }
    printf("OK: Device supports DXR Tier 1.0\n");
    fflush(stdout);

    // --------------------------------------------------------------------
    // 2. Command Queue + Fence
    // --------------------------------------------------------------------
    printf("Creating command queue...\n");
    fflush(stdout);
    ComPtr<ID3D12CommandQueue> queue;
    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ThrowIfFailed(device5->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue)), "CreateCommandQueue");
    printf("OK: Command queue created\n");
    fflush(stdout);

    printf("Creating fence...\n");
    fflush(stdout);
    ComPtr<ID3D12Fence> fence;
    ThrowIfFailed(device5->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "CreateFence");
    printf("OK: Fence created\n");
    fflush(stdout);
    HANDLE fenceEvent = CreateEvent(nullptr, FALSE, FALSE, nullptr);
    if (!fenceEvent) { printf("FAIL: CreateEvent\n"); return 1; }
    printf("OK: Fence event created\n");
    fflush(stdout);
    UINT64 fenceValue = 1;

    // --------------------------------------------------------------------
    // 3. Acceleration Structures (BLAS + TLAS)
    // --------------------------------------------------------------------
    // Triangle vertices covering screen center
    Vertex vertices[] = {
        { -0.6f, -0.6f, 1.0f },
        {  0.0f,  0.6f, 1.0f },
        {  0.6f, -0.6f, 1.0f }
    };

    // Vertex buffer (UPLOAD)
    ComPtr<ID3D12Resource> vertexBuffer;
    D3D12_RESOURCE_DESC vbDesc = {};
    vbDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    vbDesc.Width = sizeof(vertices);
    vbDesc.Height = 1;
    vbDesc.DepthOrArraySize = 1;
    vbDesc.MipLevels = 1;
    vbDesc.Format = DXGI_FORMAT_UNKNOWN;
    vbDesc.SampleDesc.Count = 1;
    vbDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    vbDesc.Flags = D3D12_RESOURCE_FLAG_NONE;

    D3D12_HEAP_PROPERTIES uploadHeap{};
    uploadHeap.Type = D3D12_HEAP_TYPE_UPLOAD;
    uploadHeap.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
    uploadHeap.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
    uploadHeap.CreationNodeMask = 1;
    uploadHeap.VisibleNodeMask = 1;
    ThrowIfFailed(device5->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &vbDesc,
        D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&vertexBuffer)), "Create vertex buffer");

    void* mapped;
    vertexBuffer->Map(0, nullptr, &mapped);
    memcpy(mapped, vertices, sizeof(vertices));
    vertexBuffer->Unmap(0, nullptr);

    // BLAS build
    D3D12_RAYTRACING_GEOMETRY_DESC geomDesc{};
    geomDesc.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
    geomDesc.Triangles.VertexBuffer.StartAddress = vertexBuffer->GetGPUVirtualAddress();
    geomDesc.Triangles.VertexBuffer.StrideInBytes = sizeof(Vertex);
    geomDesc.Triangles.VertexCount = 3;
    geomDesc.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
    geomDesc.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;

    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS blasInputs{};
    blasInputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
    blasInputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    blasInputs.NumDescs = 1;
    blasInputs.pGeometryDescs = &geomDesc;
    blasInputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;

    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO blasPrebuild{};
    device5->GetRaytracingAccelerationStructurePrebuildInfo(&blasInputs, &blasPrebuild);

    // Scratch buffer
    ComPtr<ID3D12Resource> blasScratch;
    D3D12_RESOURCE_DESC scratchDesc = vbDesc;
    scratchDesc.Width = blasPrebuild.ScratchDataSizeInBytes;
    scratchDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    D3D12_HEAP_PROPERTIES defaultHeap{};
    defaultHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
    defaultHeap.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
    defaultHeap.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
    defaultHeap.CreationNodeMask = 1;
    defaultHeap.VisibleNodeMask = 1;
    ThrowIfFailed(device5->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &scratchDesc,
        D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&blasScratch)), "Create BLAS scratch");

    // BLAS result buffer
    ComPtr<ID3D12Resource> blasResult;
    D3D12_RESOURCE_DESC blasDesc = vbDesc;
    blasDesc.Width = blasPrebuild.ResultDataMaxSizeInBytes;
    blasDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    ThrowIfFailed(device5->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &blasDesc,
        D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, nullptr, IID_PPV_ARGS(&blasResult)), "Create BLAS result");

    printf("Creating command allocator...\n");
    fflush(stdout);
    ComPtr<ID3D12CommandAllocator> cmdAlloc;
    ThrowIfFailed(device5->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&cmdAlloc)), "Create command allocator");
    printf("OK: Command allocator created\n");

    printf("Creating command list...\n");
    fflush(stdout);
    ComPtr<ID3D12GraphicsCommandList> cmdList;
    ThrowIfFailed(device5->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, cmdAlloc.Get(), nullptr, IID_PPV_ARGS(&cmdList)), "Create command list");
    printf("OK: Command list created\n");
    fflush(stdout);

    printf("Querying ID3D12GraphicsCommandList4...\n");
    fflush(stdout);
    ComPtr<ID3D12GraphicsCommandList4> cmdList4;
    ThrowIfFailed(cmdList.As(&cmdList4), "Query ID3D12GraphicsCommandList4");
    printf("OK: ID3D12GraphicsCommandList4 queried\n");
    fflush(stdout);

    printf("Building BLAS...\n");
    fflush(stdout);
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC blasBuild{};
    blasBuild.Inputs = blasInputs;
    blasBuild.DestAccelerationStructureData = blasResult->GetGPUVirtualAddress();
    blasBuild.ScratchAccelerationStructureData = blasScratch->GetGPUVirtualAddress();
    cmdList4->BuildRaytracingAccelerationStructure(&blasBuild, 0, nullptr);
    printf("OK: BLAS build command issued\n");
    fflush(stdout);

    // UAV barrier for BLAS
    printf("Adding UAV barrier for BLAS...\n");
    fflush(stdout);
    D3D12_RESOURCE_BARRIER uavBarrier{};
    uavBarrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    uavBarrier.UAV.pResource = blasResult.Get();
    cmdList4->ResourceBarrier(1, &uavBarrier);
    printf("OK: UAV barrier added\n");
    fflush(stdout);

    printf("Creating TLAS instance buffer...\n");
    fflush(stdout);
    // TLAS build
    D3D12_RAYTRACING_INSTANCE_DESC instanceDesc{};
    instanceDesc.Transform[0][0] = 1.0f; instanceDesc.Transform[0][1] = 0.0f; instanceDesc.Transform[0][2] = 0.0f; instanceDesc.Transform[0][3] = 0.0f;
    instanceDesc.Transform[1][0] = 0.0f; instanceDesc.Transform[1][1] = 1.0f; instanceDesc.Transform[1][2] = 0.0f; instanceDesc.Transform[1][3] = 0.0f;
    instanceDesc.Transform[2][0] = 0.0f; instanceDesc.Transform[2][1] = 0.0f; instanceDesc.Transform[2][2] = 1.0f; instanceDesc.Transform[2][3] = 0.0f;
    instanceDesc.InstanceMask = 0xFF;
    instanceDesc.InstanceContributionToHitGroupIndex = 0;
    instanceDesc.Flags = D3D12_RAYTRACING_INSTANCE_FLAG_NONE;
    instanceDesc.AccelerationStructure = blasResult->GetGPUVirtualAddress();

    ComPtr<ID3D12Resource> instanceBuffer;
    D3D12_RESOURCE_DESC ibDesc = vbDesc;
    ibDesc.Width = sizeof(instanceDesc);
    ThrowIfFailed(device5->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &ibDesc,
        D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&instanceBuffer)), "Create instance buffer");
    printf("OK: Instance buffer created\n");
    fflush(stdout);
    instanceBuffer->Map(0, nullptr, &mapped);
    memcpy(mapped, &instanceDesc, sizeof(instanceDesc));
    instanceBuffer->Unmap(0, nullptr);
    printf("OK: Instance buffer mapped and copied\n");
    fflush(stdout);

    printf("Getting TLAS prebuild info...\n");
    fflush(stdout);
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS tlasInputs{};
    tlasInputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
    tlasInputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    tlasInputs.NumDescs = 1;
    tlasInputs.InstanceDescs = instanceBuffer->GetGPUVirtualAddress();
    tlasInputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;

    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO tlasPrebuild{};
    device5->GetRaytracingAccelerationStructurePrebuildInfo(&tlasInputs, &tlasPrebuild);
    printf("OK: TLAS prebuild info retrieved\n");
    fflush(stdout);

    printf("Creating TLAS scratch buffer...\n");
    fflush(stdout);
    ComPtr<ID3D12Resource> tlasScratch;
    scratchDesc.Width = tlasPrebuild.ScratchDataSizeInBytes;
    ThrowIfFailed(device5->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &scratchDesc,
        D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&tlasScratch)), "Create TLAS scratch");
    printf("OK: TLAS scratch created\n");
    fflush(stdout);

    printf("Creating TLAS result buffer...\n");
    fflush(stdout);
    ComPtr<ID3D12Resource> tlasResult;
    D3D12_RESOURCE_DESC tlasDesc = vbDesc;
    tlasDesc.Width = tlasPrebuild.ResultDataMaxSizeInBytes;
    tlasDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    ThrowIfFailed(device5->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &tlasDesc,
        D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, nullptr, IID_PPV_ARGS(&tlasResult)), "Create TLAS result");
    printf("OK: TLAS result created\n");
    fflush(stdout);

    printf("Building TLAS...\n");
    fflush(stdout);
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC tlasBuild{};
    tlasBuild.Inputs = tlasInputs;
    tlasBuild.DestAccelerationStructureData = tlasResult->GetGPUVirtualAddress();
    tlasBuild.ScratchAccelerationStructureData = tlasScratch->GetGPUVirtualAddress();
    cmdList4->BuildRaytracingAccelerationStructure(&tlasBuild, 0, nullptr);
    printf("OK: TLAS build command issued\n");
    fflush(stdout);

    // UAV barrier for TLAS
    printf("Adding UAV barrier for TLAS...\n");
    fflush(stdout);
    uavBarrier.UAV.pResource = tlasResult.Get();
    cmdList4->ResourceBarrier(1, &uavBarrier);
    printf("OK: TLAS UAV barrier added\n");
    fflush(stdout);

    printf("Closing command list...\n");
    fflush(stdout);
    ThrowIfFailed(cmdList4->Close(), "Close command list");
    printf("OK: Command list closed\n");
    fflush(stdout);
    ID3D12CommandList* lists[] = { cmdList4.Get() };
    printf("Executing command lists...\n");
    fflush(stdout);
    queue->ExecuteCommandLists(1, lists);
    printf("OK: Command lists executed\n");
    fflush(stdout);

    printf("Signaling fence...\n");
    fflush(stdout);
    ThrowIfFailed(queue->Signal(fence.Get(), fenceValue), "Signal fence");
    printf("OK: Fence signaled\n");
    fflush(stdout);
    if (fence->GetCompletedValue() < fenceValue) {
        printf("Waiting for fence...\n");
        fflush(stdout);
        ThrowIfFailed(fence->SetEventOnCompletion(fenceValue, fenceEvent), "SetEventOnCompletion");
        WaitForSingleObject(fenceEvent, INFINITE);
        printf("OK: Fence wait complete\n");
        fflush(stdout);
    }
    fenceValue++;

    printf("OK: BLAS + TLAS built\n");
    fflush(stdout);

    // --------------------------------------------------------------------
    // 4. RTPSO
    // --------------------------------------------------------------------
    printf("Reading DXIL...\n");
    fflush(stdout);
    auto dxil = ReadFile("shaders/dxr_triangle.dxil");
    printf("OK: DXIL read (%zu bytes)\n", dxil.size());
    fflush(stdout);

    // Root signature: [0] Root SRV (TLAS), [1] Descriptor Table with 1 UAV (output)
    printf("Creating root signature...\n");
    fflush(stdout);
    D3D12_ROOT_PARAMETER rootParams[2] = {};
    rootParams[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    rootParams[0].Descriptor.ShaderRegister = 0;
    rootParams[0].Descriptor.RegisterSpace = 0;
    rootParams[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_DESCRIPTOR_RANGE uavRange{};
    uavRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    uavRange.NumDescriptors = 1;
    uavRange.BaseShaderRegister = 0;
    uavRange.RegisterSpace = 0;
    uavRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

    rootParams[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    rootParams[1].DescriptorTable.NumDescriptorRanges = 1;
    rootParams[1].DescriptorTable.pDescriptorRanges = &uavRange;
    rootParams[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_ROOT_SIGNATURE_DESC rsDesc{};
    rsDesc.NumParameters = 2;
    rsDesc.pParameters = rootParams;
    rsDesc.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;

    printf("Serializing root signature...\n");
    fflush(stdout);
    ComPtr<ID3DBlob> rsBlob, errBlob;
    ThrowIfFailed(D3D12SerializeRootSignature(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &rsBlob, &errBlob), "SerializeRootSignature");
    printf("OK: Root signature serialized\n");
    fflush(stdout);
    ComPtr<ID3D12RootSignature> rootSig;
    ThrowIfFailed(device5->CreateRootSignature(0, rsBlob->GetBufferPointer(), rsBlob->GetBufferSize(), IID_PPV_ARGS(&rootSig)), "CreateRootSignature");
    printf("OK: Root signature created\n");
    fflush(stdout);

    // State object (RTPSO)
    printf("Creating RTPSO...\n");
    fflush(stdout);
    ComPtr<ID3D12StateObject> stateObject;
    D3D12_STATE_OBJECT_DESC soDesc{};
    soDesc.Type = D3D12_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE;

    // Subobjects
    std::vector<D3D12_STATE_SUBOBJECT> subobjects;

    // DXIL Library
    D3D12_DXIL_LIBRARY_DESC libDesc{};
    libDesc.DXILLibrary.pShaderBytecode = dxil.data();
    libDesc.DXILLibrary.BytecodeLength = dxil.size();
    D3D12_EXPORT_DESC exports[3] = {};
    exports[0].Name = L"RayGen";
    exports[0].ExportToRename = nullptr;
    exports[0].Flags = D3D12_EXPORT_FLAG_NONE;
    exports[1].Name = L"Miss";
    exports[1].ExportToRename = nullptr;
    exports[1].Flags = D3D12_EXPORT_FLAG_NONE;
    exports[2].Name = L"ClosestHit";
    exports[2].ExportToRename = nullptr;
    exports[2].Flags = D3D12_EXPORT_FLAG_NONE;
    libDesc.NumExports = 3;
    libDesc.pExports = exports;

    D3D12_STATE_SUBOBJECT libSub{};
    libSub.Type = D3D12_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY;
    libSub.pDesc = &libDesc;
    subobjects.push_back(libSub);

    // Hit Group
    D3D12_HIT_GROUP_DESC hgDesc{};
    hgDesc.HitGroupExport = L"HitGroup";
    hgDesc.Type = D3D12_HIT_GROUP_TYPE_TRIANGLES;
    hgDesc.ClosestHitShaderImport = L"ClosestHit";

    D3D12_STATE_SUBOBJECT hgSub{};
    hgSub.Type = D3D12_STATE_SUBOBJECT_TYPE_HIT_GROUP;
    hgSub.pDesc = &hgDesc;
    subobjects.push_back(hgSub);

    // Shader Config
    D3D12_RAYTRACING_SHADER_CONFIG scDesc{};
    scDesc.MaxPayloadSizeInBytes = 16;
    scDesc.MaxAttributeSizeInBytes = 8;

    D3D12_STATE_SUBOBJECT scSub{};
    scSub.Type = D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG;
    scSub.pDesc = &scDesc;
    subobjects.push_back(scSub);

    // Pipeline Config
    D3D12_RAYTRACING_PIPELINE_CONFIG pcDesc{};
    pcDesc.MaxTraceRecursionDepth = 1;

    D3D12_STATE_SUBOBJECT pcSub{};
    pcSub.Type = D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG;
    pcSub.pDesc = &pcDesc;
    subobjects.push_back(pcSub);

    // Global Root Signature - CORRECT: use D3D12_GLOBAL_ROOT_SIGNATURE struct
    D3D12_GLOBAL_ROOT_SIGNATURE gsDesc{};
    gsDesc.pGlobalRootSignature = rootSig.Get();

    D3D12_STATE_SUBOBJECT rsSub{};
    rsSub.Type = D3D12_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE;
    rsSub.pDesc = &gsDesc;
    subobjects.push_back(rsSub);

    soDesc.NumSubobjects = (UINT)subobjects.size();
    soDesc.pSubobjects = subobjects.data();

    printf("Subobject count: %u\n", soDesc.NumSubobjects);
    for (UINT i = 0; i < soDesc.NumSubobjects; ++i) {
        printf("  Subobject %u: type=%u, pDesc=%p\n", i, (unsigned)subobjects[i].Type, subobjects[i].pDesc);
    }
    fflush(stdout);

    // Try minimal state object first (just DXIL library + root signature)
    printf("Trying minimal state object (DXIL lib + root sig only)...\n");
    fflush(stdout);
    D3D12_STATE_OBJECT_DESC minSoDesc{};
    minSoDesc.Type = D3D12_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE;
    D3D12_STATE_SUBOBJECT minSubs[2] = {};
    minSubs[0].Type = D3D12_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY;
    minSubs[0].pDesc = &libDesc;

    D3D12_GLOBAL_ROOT_SIGNATURE minGsDesc{};
    minGsDesc.pGlobalRootSignature = rootSig.Get();
    minSubs[1].Type = D3D12_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE;
    minSubs[1].pDesc = &minGsDesc;
    minSoDesc.NumSubobjects = 2;
    minSoDesc.pSubobjects = minSubs;

    printf("Minimal subobjects:\n");
    for (UINT i = 0; i < minSoDesc.NumSubobjects; ++i) {
        printf("  MinSub %u: type=%u, pDesc=%p\n", i, (unsigned)minSubs[i].Type, minSubs[i].pDesc);
    }
    fflush(stdout);

    ComPtr<ID3D12StateObject> minStateObject;
    printf("Calling minimal CreateStateObject...\n");
    fflush(stdout);
    HRESULT hr = device5->CreateStateObject(&minSoDesc, IID_PPV_ARGS(&minStateObject));
    printf("Minimal CreateStateObject hr=0x%08lx\n", (unsigned long)hr);
    fflush(stdout);
    if (SUCCEEDED(hr)) {
        printf("OK: Minimal RTPSO created\n");
        fflush(stdout);
    }

    printf("Calling full CreateStateObject...\n");
    fflush(stdout);
    ThrowIfFailed(device5->CreateStateObject(&soDesc, IID_PPV_ARGS(&stateObject)), "CreateStateObject");
    printf("OK: RTPSO created\n");
    fflush(stdout);

    // State Object Properties for SBT
    printf("Querying StateObjectProperties...\n");
    fflush(stdout);
    ComPtr<ID3D12StateObjectProperties> stateObjectProps;
    ThrowIfFailed(stateObject.As(&stateObjectProps), "Query StateObjectProperties");
    printf("OK: StateObjectProperties queried\n");
    fflush(stdout);

    // --------------------------------------------------------------------
    // 5. Shader Binding Table (SBT)
    // --------------------------------------------------------------------
    const UINT64 shaderIdSize = D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES;
    const UINT64 shaderRecordSize = shaderIdSize; // no local root args
    const UINT64 sbtAlignment = D3D12_RAYTRACING_SHADER_TABLE_BYTE_ALIGNMENT;

    auto AlignUp = [](UINT64 v, UINT64 a) { return (v + a - 1) & ~(a - 1); };

    // 3 tables: RayGen (1), Miss (1), HitGroup (1)
    UINT64 rayGenOffset = 0;
    UINT64 missOffset = AlignUp(rayGenOffset + shaderRecordSize, sbtAlignment);
    UINT64 hitGroupOffset = AlignUp(missOffset + shaderRecordSize, sbtAlignment);
    UINT64 totalSbtSize = AlignUp(hitGroupOffset + shaderRecordSize, sbtAlignment);

    ComPtr<ID3D12Resource> sbtBuffer;
    D3D12_RESOURCE_DESC sbtDesc = vbDesc;
    sbtDesc.Width = totalSbtSize;
    ThrowIfFailed(device5->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &sbtDesc,
        D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&sbtBuffer)), "Create SBT buffer");

    sbtBuffer->Map(0, nullptr, &mapped);
    uint8_t* sbtPtr = static_cast<uint8_t*>(mapped);

    // RayGen
    void* rayGenId = stateObjectProps->GetShaderIdentifier(L"RayGen");
    memcpy(sbtPtr + rayGenOffset, rayGenId, shaderIdSize);

    // Miss
    void* missId = stateObjectProps->GetShaderIdentifier(L"Miss");
    memcpy(sbtPtr + missOffset, missId, shaderIdSize);

    // HitGroup
    void* hitGroupId = stateObjectProps->GetShaderIdentifier(L"HitGroup");
    memcpy(sbtPtr + hitGroupOffset, hitGroupId, shaderIdSize);

    sbtBuffer->Unmap(0, nullptr);
    printf("OK: SBT built (%llu bytes)\n", totalSbtSize);

    // --------------------------------------------------------------------
    // 6. Output Texture (UAV) + Readback Buffer
    // --------------------------------------------------------------------
    const uint32_t W = 256, H = 256;

    ComPtr<ID3D12Resource> outputTex;
    D3D12_RESOURCE_DESC texDesc{};
    texDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    texDesc.Width = W;
    texDesc.Height = H;
    texDesc.DepthOrArraySize = 1;
    texDesc.MipLevels = 1;
    texDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texDesc.SampleDesc.Count = 1;
    texDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    ThrowIfFailed(device5->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &texDesc,
        D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&outputTex)), "Create output texture");

    // Readback buffer - use GetCopyableFootprints for correct footprint
    ComPtr<ID3D12Resource> readback;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT64 rowPitch, totalBytes;
    UINT numRows;
    device5->GetCopyableFootprints(&texDesc, 0, 1, 0, &footprint, &numRows, &rowPitch, &totalBytes);
    printf("Footprint: Offset=%llu, Width=%u, Height=%u, Depth=%u, RowPitch=%llu, Format=%u\n",
           (unsigned long long)footprint.Offset, footprint.Footprint.Width, footprint.Footprint.Height,
           footprint.Footprint.Depth, (unsigned long long)footprint.Footprint.RowPitch, footprint.Footprint.Format);
    printf("numRows=%u, rowPitch=%llu, totalBytes=%llu\n", numRows, (unsigned long long)rowPitch, (unsigned long long)totalBytes);
    fflush(stdout);

    D3D12_RESOURCE_DESC rbDesc{};
    rbDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rbDesc.Width = totalBytes;
    rbDesc.Height = 1;
    rbDesc.DepthOrArraySize = 1;
    rbDesc.MipLevels = 1;
    rbDesc.Format = DXGI_FORMAT_UNKNOWN;
    rbDesc.SampleDesc.Count = 1;
    rbDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    rbDesc.Flags = D3D12_RESOURCE_FLAG_NONE;
    // Use DEFAULT heap for CopyTextureRegion destination (needs COPY_DEST state)
    D3D12_HEAP_PROPERTIES rbDefaultHeap{};
    rbDefaultHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
    rbDefaultHeap.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
    rbDefaultHeap.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
    rbDefaultHeap.CreationNodeMask = 0;
    rbDefaultHeap.VisibleNodeMask = 0;
    HRESULT hr_rb = device5->CreateCommittedResource(&rbDefaultHeap, D3D12_HEAP_FLAG_NONE, &rbDesc,
        D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback));
    printf("Create readback buffer hr=0x%08lx\n", (unsigned long)hr_rb);
    fflush(stdout);
    ThrowIfFailed(hr_rb, "Create readback buffer");

    // Staging buffer for CPU readback (UPLOAD heap)
    ComPtr<ID3D12Resource> readbackStaging;
    D3D12_HEAP_PROPERTIES rbStagingHeap{};
    rbStagingHeap.Type = D3D12_HEAP_TYPE_UPLOAD;
    rbStagingHeap.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
    rbStagingHeap.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
    rbStagingHeap.CreationNodeMask = 0;
    rbStagingHeap.VisibleNodeMask = 0;
    HRESULT hr_rbs = device5->CreateCommittedResource(&rbStagingHeap, D3D12_HEAP_FLAG_NONE, &rbDesc,
        D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&readbackStaging));
    printf("Create readback staging buffer hr=0x%08lx\n", (unsigned long)hr_rbs);
    fflush(stdout);
    ThrowIfFailed(hr_rbs, "Create readback staging buffer");

    printf("Creating UAV descriptor heap...\n");
    fflush(stdout);
    // Descriptor Heap for UAV
    ComPtr<ID3D12DescriptorHeap> uavHeap;
    D3D12_DESCRIPTOR_HEAP_DESC dhDesc{};
    dhDesc.NumDescriptors = 1;
    dhDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    dhDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ThrowIfFailed(device5->CreateDescriptorHeap(&dhDesc, IID_PPV_ARGS(&uavHeap)), "Create UAV heap");
    printf("OK: UAV heap created\n");
    fflush(stdout);
    device5->CreateUnorderedAccessView(outputTex.Get(), nullptr, nullptr, uavHeap->GetCPUDescriptorHandleForHeapStart());
    printf("OK: UAV created\n");
    fflush(stdout);

    // --------------------------------------------------------------------
    // 7. DispatchRays
    // --------------------------------------------------------------------
    printf("Creating command allocator 2...\n");
    fflush(stdout);
    ComPtr<ID3D12CommandAllocator> cmdAlloc2;
    ThrowIfFailed(device5->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&cmdAlloc2)), "Create command allocator 2");
    printf("OK: Command allocator 2 created\n");
    fflush(stdout);
    ComPtr<ID3D12GraphicsCommandList> cmdList2;
    ThrowIfFailed(device5->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, cmdAlloc2.Get(), nullptr, IID_PPV_ARGS(&cmdList2)), "Create command list 2");
    printf("OK: Command list 2 created\n");
    fflush(stdout);
    ThrowIfFailed(cmdList2.As(&cmdList4), "Query ID3D12GraphicsCommandList4 for dispatch");
    printf("OK: ID3D12GraphicsCommandList4 queried\n");
    fflush(stdout);

    printf("Recording SetPipelineState1...\n");
    fflush(stdout);
    cmdList4->SetPipelineState1(stateObject.Get()); // Must use SetPipelineState1 for RTPSO
    printf("OK: SetPipelineState1\n");
    fflush(stdout);

    printf("Recording SetComputeRootSignature...\n");
    fflush(stdout);
    // Try setting root signature explicitly even though it's in the state object
    cmdList4->SetComputeRootSignature(rootSig.Get());
    printf("OK: SetComputeRootSignature\n");
    fflush(stdout);

    printf("Recording SetComputeRootShaderResourceView...\n");
    fflush(stdout);
    cmdList4->SetComputeRootShaderResourceView(0, tlasResult->GetGPUVirtualAddress());
    printf("OK: SetComputeRootShaderResourceView\n");
    fflush(stdout);

    printf("Recording SetDescriptorHeaps...\n");
    fflush(stdout);
    cmdList4->SetDescriptorHeaps(1, uavHeap.GetAddressOf());
    printf("OK: SetDescriptorHeaps\n");
    fflush(stdout);

    printf("Recording SetComputeRootDescriptorTable...\n");
    fflush(stdout);
    cmdList4->SetComputeRootDescriptorTable(1, uavHeap->GetGPUDescriptorHandleForHeapStart());
    printf("OK: SetComputeRootDescriptorTable\n");
    fflush(stdout);

    D3D12_DISPATCH_RAYS_DESC dispatchDesc{};
    dispatchDesc.RayGenerationShaderRecord.StartAddress = sbtBuffer->GetGPUVirtualAddress() + rayGenOffset;
    dispatchDesc.RayGenerationShaderRecord.SizeInBytes = shaderRecordSize;
    dispatchDesc.MissShaderTable.StartAddress = sbtBuffer->GetGPUVirtualAddress() + missOffset;
    dispatchDesc.MissShaderTable.SizeInBytes = shaderRecordSize;
    dispatchDesc.MissShaderTable.StrideInBytes = shaderRecordSize;
    dispatchDesc.HitGroupTable.StartAddress = sbtBuffer->GetGPUVirtualAddress() + hitGroupOffset;
    dispatchDesc.HitGroupTable.SizeInBytes = shaderRecordSize;
    dispatchDesc.HitGroupTable.StrideInBytes = shaderRecordSize;
    dispatchDesc.Width = W;
    dispatchDesc.Height = H;
    dispatchDesc.Depth = 1;

    printf("Recording DispatchRays...\n");
    fflush(stdout);
    cmdList4->DispatchRays(&dispatchDesc);
    printf("OK: DispatchRays\n");
    fflush(stdout);

    // Transition output texture to COPY_SOURCE
    printf("Recording barrier: outputTex to COPY_SOURCE...\n");
    fflush(stdout);
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = outputTex.Get();
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    cmdList4->ResourceBarrier(1, &barrier);
    printf("OK: Barrier recorded\n");
    fflush(stdout);

    // Copy output to readback - use the footprint from GetCopyableFootprints
    printf("Recording CopyTextureRegion...\n");
    fflush(stdout);
    D3D12_TEXTURE_COPY_LOCATION dst{}, src{};
    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst.pResource = readback.Get();
    dst.PlacedFootprint = footprint;
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    src.pResource = outputTex.Get();
    src.SubresourceIndex = 0;
    cmdList4->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    printf("OK: CopyTextureRegion\n");
    fflush(stdout);

    // Transition output texture back to UNORDERED_ACCESS (not strictly needed but good practice)
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    cmdList4->ResourceBarrier(1, &barrier);

    // Copy from DEFAULT heap readback buffer to UPLOAD heap staging buffer
    printf("Recording CopyBufferRegion (readback -> staging)...\n");
    fflush(stdout);
    cmdList4->CopyBufferRegion(readbackStaging.Get(), 0, readback.Get(), 0, totalBytes);
    printf("OK: CopyBufferRegion\n");
    fflush(stdout);

    printf("Closing command list...\n");
    fflush(stdout);
    ThrowIfFailed(cmdList4->Close(), "Close dispatch command list");
    printf("OK: Command list closed\n");
    fflush(stdout);

    printf("Executing command lists...\n");
    fflush(stdout);
    lists[0] = cmdList4.Get();
    queue->ExecuteCommandLists(1, lists);
    printf("OK: Command lists executed\n");
    fflush(stdout);

    ThrowIfFailed(queue->Signal(fence.Get(), fenceValue), "Signal fence 2");
    if (fence->GetCompletedValue() < fenceValue) {
        ThrowIfFailed(fence->SetEventOnCompletion(fenceValue, fenceEvent), "SetEventOnCompletion 2");
        WaitForSingleObject(fenceEvent, INFINITE);
    }
    fenceValue++;

    // --------------------------------------------------------------------
    // 8. Readback + Assertions
    // --------------------------------------------------------------------
    readbackStaging->Map(0, nullptr, &mapped);
    uint8_t* rowBase = static_cast<uint8_t*>(mapped);
    UINT64 readbackRowPitch = footprint.Footprint.RowPitch;

    auto GetPixel = [&](uint32_t x, uint32_t y) -> uint32_t {
        return *reinterpret_cast<uint32_t*>(rowBase + y * readbackRowPitch + x * 4);
    };

    // Assertions
    uint32_t corner = GetPixel(0, 0);
    uint32_t center = GetPixel(128, 128);

    uint8_t corner_r = corner & 0xFF, corner_g = (corner >> 8) & 0xFF, corner_b = (corner >> 16) & 0xFF, corner_a = (corner >> 24) & 0xFF;
    uint8_t center_r = center & 0xFF, center_g = (center >> 8) & 0xFF, center_b = (center >> 16) & 0xFF, center_a = (center >> 24) & 0xFF;

    printf("Corner (0,0): R=%u G=%u B=%u A=%u (expected 0,0,51,255)\n", corner_r, corner_g, corner_b, corner_a);
    printf("Center (128,128): R=%u G=%u B=%u A=%u (expected ~64,128,64,255 +/-2)\n", center_r, center_g, center_b, center_a);

    bool pass = true;
    if (corner_r != 0 || corner_g != 0 || corner_b != 51 || corner_a != 255) {
        printf("FAIL: Corner pixel mismatch\n");
        pass = false;
    }

    // Center pixel analytic: alpha=0.5, beta=0.25, gamma=0.25 => (64, 128, 64, 255) +/-2
    if (abs(int(center_r) - 64) > 2 || abs(int(center_g) - 128) > 2 || abs(int(center_b) - 64) > 2 || center_a != 255) {
        printf("FAIL: Center pixel mismatch (expected 64,128,64,255 +/-2)\n");
        pass = false;
    }

    // Hit pixel count (non-miss color)
    uint32_t missColor = 0xFF330000; // B=51 in BGRA
    uint32_t hitCount = 0;
    for (uint32_t y = 0; y < H; ++y) {
        for (uint32_t x = 0; x < W; ++x) {
            if (GetPixel(x, y) != missColor) hitCount++;
        }
    }
    double hitPct = double(hitCount) * 100.0 / double(W * H);
    printf("Hit pixels: %u / %u (%.1f%%) [expected 15-22%%]\n", hitCount, W*H, hitPct);
    if (hitPct < 15.0 || hitPct > 22.0) {
        printf("FAIL: Hit pixel coverage out of range\n");
        pass = false;
    }

    // Write PPM BEFORE Unmap (pixels pointer invalid after Unmap)
    WritePPM("dxr_triangle.ppm", W, H, [&](uint32_t x, uint32_t y) -> uint32_t {
        return GetPixel(x, y);
    });

    readbackStaging->Unmap(0, nullptr);

    if (pass) {
        printf("\n=== R1 PASSED ===\n");
        return 0;
    } else {
        printf("\n=== R1 FAILED ===\n");
        return 1;
    }
}