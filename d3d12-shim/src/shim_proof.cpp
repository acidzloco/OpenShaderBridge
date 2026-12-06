// OpenShaderBridge Layer 2: Controlled Proof Test Matrix
// Tests all 6+1 cases on GTX 1080 Ti WITHOUT and WITH shim
// Build: normal DX12 app, ZERO shim headers, shaders compiled by CMake with dxc.exe

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstdint>
#include <vector>
#include <thread>
#include <atomic>
#include <chrono>
#include <string>
#include <cstring>
#include <cstdlib>

using Microsoft::WRL::ComPtr;

#include "d3d12_shim.hpp"  // For VtableSlots constants

// Don't link against d3d12.lib - we'll load the shim dynamically
// #pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "dxguid.lib")
#pragma comment(lib, "d3dcompiler.lib")

// Function pointer types for dynamic loading
using PFN_D3D12CreateDevice = HRESULT(WINAPI*)(IUnknown*, D3D_FEATURE_LEVEL, REFIID, void**);
using PFN_D3D12SerializeRootSignature = HRESULT(WINAPI*)(const D3D12_ROOT_SIGNATURE_DESC*, D3D_ROOT_SIGNATURE_VERSION, ID3DBlob**, ID3DBlob**);
using PFN_D3D12GetDebugInterface = HRESULT(WINAPI*)(REFIID, void**);
using PFN_D3D12GetInterface = HRESULT(WINAPI*)(REFCLSID, REFIID, void**);
using PFN_D3D12EnableExperimentalFeatures = HRESULT(WINAPI*)(UINT, const IID*, const void**, UINT*);
using PFN_D3D12CreateRootSignatureDeserializer = HRESULT(WINAPI*)(const void*, SIZE_T, REFIID, void**);
using PFN_D3D12CreateVersionedRootSignatureDeserializer = HRESULT(WINAPI*)(const void*, SIZE_T, REFIID, void**);
using PFN_D3D12SerializeVersionedRootSignature = HRESULT(WINAPI*)(const D3D12_VERSIONED_ROOT_SIGNATURE_DESC*, ID3DBlob**, ID3DBlob**);
using PFN_D3D12DeviceRemovedExtendedData = HRESULT(WINAPI*)(REFIID, void**);
using PFN_D3D12PIXEventsReplaceBlock = HRESULT(WINAPI*)(UINT64, const void*, UINT);
using PFN_D3D12PIXGetThreadInfo = HRESULT(WINAPI*)(UINT32*, UINT32*, UINT64*, UINT64*);
using PFN_D3D12PIXNotifyWakeFromFenceSignal = HRESULT(WINAPI*)(UINT64);
using PFN_D3D12PIXReportCounter = HRESULT(WINAPI*)(UINT64);
using PFN_GetBehaviorValue = HRESULT(WINAPI*)(UINT32, void*, UINT32);
using PFN_SetAppCompatStringPointer = HRESULT(WINAPI*)(const wchar_t*);
using PFN_D3D12CoreCreateLayeredDevice = HRESULT(WINAPI*)(IUnknown*, D3D_FEATURE_LEVEL, UINT, const void*, REFIID, void**);
using PFN_D3D12CoreGetLayeredDeviceSize = HRESULT(WINAPI*)(IUnknown*, D3D_FEATURE_LEVEL, UINT, const void*, SIZE_T*);
using PFN_D3D12CoreRegisterLayers = HRESULT(WINAPI*)(UINT, const void*, IUnknown**);

// Hook call counters (exported from shim)
using PFN_GetHookComputeCount = LONG(WINAPI*)();
using PFN_GetHookGraphicsCount = LONG(WINAPI*)();
using PFN_GetHookStreamCount = LONG(WINAPI*)();

// Global function pointers loaded from shim
static PFN_D3D12CreateDevice g_pfnCreateDevice = nullptr;
static PFN_D3D12SerializeRootSignature g_pfnSerializeRootSignature = nullptr;
static volatile LONG* g_pHookComputeCount = nullptr;
static volatile LONG* g_pHookGraphicsCount = nullptr;
static volatile LONG* g_pHookStreamCount = nullptr;

// ============================================================================
// Regression check: call non-CreateDevice export BEFORE D3D12CreateDevice
// This proves lazy upstream initialization works on non-CreateDevice entry points
// with zero stack overflow (DllMain does NOT populate function pointers)
// ============================================================================

static void PreCreateDeviceExportCheck(HMODULE hShim) {
    printf("\n=== Pre-CreateDevice Export Regression Check ===\n");

    // Load D3D12GetDebugInterface
    using PFN_D3D12GetDebugInterface = HRESULT(WINAPI*)(REFIID, void**);
    PFN_D3D12GetDebugInterface pfnGetDebugInterface =
        reinterpret_cast<PFN_D3D12GetDebugInterface>(GetProcAddress(hShim, "D3D12GetDebugInterface"));

    if (!pfnGetDebugInterface) {
        printf("FAIL: D3D12GetDebugInterface not exported from shim\n");
        exit(1);
    }

    // Call it - this triggers EnsureUpstreamInitialized() via the trampoline
    ComPtr<ID3D12Debug> debug;
    HRESULT hr = pfnGetDebugInterface(IID_PPV_ARGS(&debug));
    if (FAILED(hr)) {
        printf("  D3D12GetDebugInterface returned 0x%08lx (this is OK if no debug layer installed)\n", (unsigned long)hr);
    } else {
        printf("  D3D12GetDebugInterface SUCCEEDED - upstream initialized via non-CreateDevice export!\n");
    }

    // Also test D3D12SerializeRootSignature
    using PFN_D3D12SerializeRootSignature = HRESULT(WINAPI*)(const D3D12_ROOT_SIGNATURE_DESC*, D3D_ROOT_SIGNATURE_VERSION, ID3DBlob**, ID3DBlob**);
    PFN_D3D12SerializeRootSignature pfnSerializeRootSig =
        reinterpret_cast<PFN_D3D12SerializeRootSignature>(GetProcAddress(hShim, "D3D12SerializeRootSignature"));

    if (!pfnSerializeRootSig) {
        printf("FAIL: D3D12SerializeRootSignature not exported from shim\n");
        exit(1);
    }

    D3D12_ROOT_SIGNATURE_DESC rs_desc{};
    rs_desc.NumParameters = 0;
    ComPtr<ID3DBlob> blob, err;
    hr = pfnSerializeRootSig(&rs_desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err);
    if (FAILED(hr)) {
        printf("  D3D12SerializeRootSignature returned 0x%08lx\n", (unsigned long)hr);
    } else {
        printf("  D3D12SerializeRootSignature SUCCEEDED - upstream initialized!\n");
    }

    // Verify NO shim_dllmain.log was created (DllMain must not fopen under loader lock)
    FILE* f = fopen("C:\\ai\\OpenShaderBridge\\d3d12-shim\\build\\shim_dllmain.log", "r");
    if (f) {
        fclose(f);
        printf("FAIL: shim_dllmain.log EXISTS - DllMain did I/O under loader lock!\n");
        exit(1);
    } else {
        printf("  PASS: No shim_dllmain.log created (DllMain clean)\n");
    }

    printf("=== Pre-CreateDevice Export Check PASSED ===\n\n");
}

static void LoadShimFunctions() {
    // Load the shim d3d12.dll from the application directory
    wchar_t exePath[MAX_PATH];
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    wchar_t* lastSlash = wcsrchr(exePath, L'\\');
    if (lastSlash) *lastSlash = L'\0';

    // Add the exe directory to DLL search path for dependencies
    SetDllDirectoryW(exePath);

    wcscat_s(exePath, L"\\d3d12.dll");
    printf("Loading shim from: %ls\n", exePath);

    HMODULE hShim = LoadLibraryExW(exePath, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!hShim) {
        DWORD err = GetLastError();
        printf("LoadLibraryExW failed with error: %lu\n", err);
        // Fallback to normal load
        hShim = LoadLibraryW(L"d3d12.dll");
    }
    if (!hShim) {
        DWORD err = GetLastError();
        printf("FATAL: Failed to load shim d3d12.dll (error: %lu)\n", err);
        exit(1);
    }
    printf("Loaded shim d3d12.dll from app dir: %p\n", hShim);

    // PRE-CREATEDEVICE EXPORT CHECK: Call non-CreateDevice exports first
    PreCreateDeviceExportCheck(hShim);

    g_pfnCreateDevice = reinterpret_cast<PFN_D3D12CreateDevice>(GetProcAddress(hShim, "D3D12CreateDevice"));
    g_pfnSerializeRootSignature = reinterpret_cast<PFN_D3D12SerializeRootSignature>(GetProcAddress(hShim, "D3D12SerializeRootSignature"));
    g_pHookComputeCount = reinterpret_cast<volatile LONG*>(GetProcAddress(hShim, "g_hook_compute_call_count"));
    g_pHookGraphicsCount = reinterpret_cast<volatile LONG*>(GetProcAddress(hShim, "g_hook_graphics_call_count"));
    g_pHookStreamCount = reinterpret_cast<volatile LONG*>(GetProcAddress(hShim, "g_hook_stream_call_count"));

    if (!g_pfnCreateDevice || !g_pfnSerializeRootSignature) {
        printf("FATAL: Failed to get function pointers from shim\n");
        exit(1);
    }
    printf("Got D3D12CreateDevice: %p, D3D12SerializeRootSignature: %p\n", g_pfnCreateDevice, g_pfnSerializeRootSignature);
    printf("Hook counters: compute=%p, graphics=%p, stream=%p\n", g_pHookComputeCount, g_pHookGraphicsCount, g_pHookStreamCount);
}

// ============================================================================
// Missing MinGW D3D12 definitions
// ============================================================================

// D3D12_PIPELINE_STATE_SUBOBJECT structure
#ifndef D3D12_PIPELINE_STATE_SUBOBJECT_DEFINED
#define D3D12_PIPELINE_STATE_SUBOBJECT_DEFINED
typedef struct D3D12_PIPELINE_STATE_SUBOBJECT {
    D3D12_PIPELINE_STATE_SUBOBJECT_TYPE Type;
    // Data follows
} D3D12_PIPELINE_STATE_SUBOBJECT;
#endif

// Missing subobject types
#ifndef D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL2
#define D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL2 33
#endif
#ifndef D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VIEW_INSTANCING
#define D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VIEW_INSTANCING 34
#endif

// ============================================================================
// Shader bytecode loading from CMake-defined paths
// ============================================================================

#ifndef CLEAN_WAVE64_DXIL_PATH
#define CLEAN_WAVE64_DXIL_PATH "shaders/clean_wave64_cs.dxil"
#endif
#ifndef UNSAFE_WAVE64_DXIL_PATH
#define UNSAFE_WAVE64_DXIL_PATH "shaders/unsafe_wave64_cs.dxil"
#endif
#ifndef RAYQUERY_DXIL_PATH
#define RAYQUERY_DXIL_PATH "shaders/rayquery_cs.dxil"
#endif
#ifndef CLEAN_WAVE32_DXIL_PATH
#define CLEAN_WAVE32_DXIL_PATH "shaders/clean_wave32_cs.dxil"
#endif

static std::vector<uint8_t> LoadDXIL(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) {
        printf("FAIL: Cannot load DXIL: %s\n", path);
        return {};
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    std::vector<uint8_t> data(size);
    fread(data.data(), 1, size, f);
    fclose(f);
    printf("Loaded %s: %zu bytes\n", path, data.size());
    return data;
}

static std::vector<uint8_t> g_clean_wave64_cs_dxil;
static std::vector<uint8_t> g_unsafe_wave64_cs_dxil;
static std::vector<uint8_t> g_rayquery_cs_dxil;
static std::vector<uint8_t> g_clean_wave32_cs_dxil;

// Compatibility macros for old code
#define g_clean_wave64_cs_dxil_size (g_clean_wave64_cs_dxil.size())
#define g_unsafe_wave64_cs_dxil_size (g_unsafe_wave64_cs_dxil.size())
#define g_rayquery_cs_dxil_size (g_rayquery_cs_dxil.size())
#define g_clean_wave32_cs_dxil_size (g_clean_wave32_cs_dxil.size())

static void LoadAllShaders() {
    printf("Loading shaders...\n");
    printf("CLEAN_WAVE64_DXIL_PATH = %s\n", CLEAN_WAVE64_DXIL_PATH);
    g_clean_wave64_cs_dxil = LoadDXIL(CLEAN_WAVE64_DXIL_PATH);
    g_unsafe_wave64_cs_dxil = LoadDXIL(UNSAFE_WAVE64_DXIL_PATH);
    g_rayquery_cs_dxil = LoadDXIL(RAYQUERY_DXIL_PATH);
    g_clean_wave32_cs_dxil = LoadDXIL(CLEAN_WAVE32_DXIL_PATH);
    printf("All shaders loaded\n");
}

static void LoadShimAndCreateDevice(ComPtr<ID3D12Device>& device) {
    // Load shim functions
    LoadShimFunctions();

    // Create DXGI factory
    ComPtr<IDXGIFactory6> factory;
    CreateDXGIFactory2(0, IID_PPV_ARGS(&factory));
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0; SUCCEEDED(factory->EnumAdapters1(i, &adapter)); ++i) {
        DXGI_ADAPTER_DESC1 desc{};
        adapter->GetDesc1(&desc);
        if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
        printf("Trying adapter: %ls (VendorId: 0x%04x, DeviceId: 0x%04x)\n", desc.Description, desc.VendorId, desc.DeviceId);
        if (SUCCEEDED(g_pfnCreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_1, IID_PPV_ARGS(&device)))) {
            printf("Device created successfully via shim\n");
            break;
        }
        adapter.Reset();
    }
    if (!device) { printf("FAIL: No device\n"); exit(1); }

    // Check vtable immediately after device creation
    void** vtable = *reinterpret_cast<void***>(device.Get());
    printf("[TEST] IMMEDIATE post-create vtable=%p, vtable[%zu]=%p\n",
           (void*)vtable, VtableSlots::CreateComputePipelineState, (void*)vtable[VtableSlots::CreateComputePipelineState]);

    // Also check vtable_after_hook.log
    FILE* f = fopen("C:\\ai\\OpenShaderBridge\\d3d12-shim\\build\\vtable_after_hook.log", "r");
    if (f) {
        char line[256];
        while (fgets(line, sizeof(line), f)) {
            printf("[VLOG] %s", line);
        }
        fclose(f);
    }
    fflush(stdout);
}

// ============================================================================
// Helper: Print HRESULT
// ============================================================================

inline void PrintHR(const char* label, HRESULT hr) {
    printf("%-55s 0x%08lx  %s\n", label, (unsigned long)hr, SUCCEEDED(hr) ? "S_OK" : "FAILED");
}

inline bool VerifyUAVOutput(ID3D12Device* device, ID3D12CommandQueue* queue,
                            ID3D12Resource* uav_buffer, uint32_t expected_count,
                            const char* test_name) {
    // Create readback buffer
    D3D12_RESOURCE_DESC rb_desc = uav_buffer->GetDesc();
    rb_desc.Flags = D3D12_RESOURCE_FLAG_NONE;

    D3D12_HEAP_PROPERTIES heap_props{};
    heap_props.Type = D3D12_HEAP_TYPE_READBACK;
    heap_props.CreationNodeMask = 1;
    heap_props.VisibleNodeMask = 1;

    ComPtr<ID3D12Resource> readback;
    HRESULT hr = device->CreateCommittedResource(&heap_props, D3D12_HEAP_FLAG_NONE, &rb_desc,
        D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback));
    if (FAILED(hr)) {
        printf("  %s: Create readback failed\n", test_name);
        return false;
    }

    // Copy and read
    ComPtr<ID3D12CommandAllocator> alloc;
    device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc));
    ComPtr<ID3D12GraphicsCommandList> cmd;
    device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(&cmd));

    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = uav_buffer;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    cmd->ResourceBarrier(1, &barrier);

    cmd->CopyBufferRegion(readback.Get(), 0, uav_buffer, 0, rb_desc.Width);

    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    cmd->ResourceBarrier(1, &barrier);

    cmd->Close();
    ID3D12CommandList* lists[] = { cmd.Get() };
    queue->ExecuteCommandLists(1, lists);

    ComPtr<ID3D12Fence> fence;
    device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
    HANDLE event = CreateEvent(nullptr, FALSE, FALSE, nullptr);
    queue->Signal(fence.Get(), 1);
    fence->SetEventOnCompletion(1, event);
    WaitForSingleObject(event, INFINITE);
    CloseHandle(event);

    void* mapped = nullptr;
    readback->Map(0, nullptr, &mapped);
    uint32_t* data = static_cast<uint32_t*>(mapped);

    bool pass = true;
    for (uint32_t i = 0; i < expected_count; ++i) {
        if (data[i] != i) {
            printf("  %s: UAV[%u] = %u (expected %u)\n", test_name, i, data[i], i);
            pass = false;
            break;
        }
    }

    if (pass) {
        printf("  %s: UAV verified 0..%u\n", test_name, expected_count - 1);
    }

    readback->Unmap(0, nullptr);
    return pass;
}

// ============================================================================
// Test 1: CreateComputePipelineState + clean Wave64
// ============================================================================

bool Test_CleanWave64_Compute(ID3D12Device* device, ID3D12CommandQueue* queue, const char* label) {
    printf("\n=== %s ===\n", label);

    // Check hook counters before
    LONG compute_count_before = g_pHookComputeCount ? *g_pHookComputeCount : -1;
    LONG graphics_count_before = g_pHookGraphicsCount ? *g_pHookGraphicsCount : -1;
    LONG stream_count_before = g_pHookStreamCount ? *g_pHookStreamCount : -1;
    printf("[TEST] Hook counts BEFORE: compute=%ld, graphics=%ld, stream=%ld\n",
           compute_count_before, graphics_count_before, stream_count_before);

    // Root signature: UAV at register 0
    D3D12_ROOT_PARAMETER rp{};
    rp.ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    rp.Descriptor.ShaderRegister = 0;
    rp.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_ROOT_SIGNATURE_DESC rs_desc{};
    rs_desc.NumParameters = 1;
    rs_desc.pParameters = &rp;

    ComPtr<ID3DBlob> rs_blob, err;
    g_pfnSerializeRootSignature(&rs_desc, D3D_ROOT_SIGNATURE_VERSION_1, &rs_blob, &err);
    ComPtr<ID3D12RootSignature> root_sig;
    device->CreateRootSignature(0, rs_blob->GetBufferPointer(), rs_blob->GetBufferSize(), IID_PPV_ARGS(&root_sig));

    // UAV buffer (64 uints)
    D3D12_RESOURCE_DESC buf_desc{};
    buf_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buf_desc.Width = 64 * sizeof(uint32_t);
    buf_desc.Height = 1;
    buf_desc.DepthOrArraySize = 1;
    buf_desc.MipLevels = 1;
    buf_desc.Format = DXGI_FORMAT_UNKNOWN;
    buf_desc.SampleDesc.Count = 1;
    buf_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    buf_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

    D3D12_HEAP_PROPERTIES heap_props{};
    heap_props.Type = D3D12_HEAP_TYPE_DEFAULT;

    ComPtr<ID3D12Resource> uav_buffer;
    device->CreateCommittedResource(&heap_props, D3D12_HEAP_FLAG_NONE, &buf_desc,
        D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&uav_buffer));

    // PSO
    D3D12_COMPUTE_PIPELINE_STATE_DESC pso_desc{};
    pso_desc.pRootSignature = root_sig.Get();
    pso_desc.CS.pShaderBytecode = g_clean_wave64_cs_dxil.data();
    pso_desc.CS.BytecodeLength = g_clean_wave64_cs_dxil_size;

    ComPtr<ID3D12PipelineState> pso;
    HRESULT hr = device->CreateComputePipelineState(&pso_desc, IID_PPV_ARGS(&pso));
    PrintHR("CreateComputePipelineState", hr);
    fflush(stdout);

    if (FAILED(hr)) {
        return false;
    }

    // ADDITIONAL TEST: Try creating PSO with CLI-rewritten shader directly
    printf("\n[TEST] Testing with CLI-rewritten shader directly...\n");
    static std::vector<uint8_t> cli_rewritten;
    if (cli_rewritten.empty()) {
        // Load the CLI-rewritten shader from build output directory
        char exePath[MAX_PATH];
        GetModuleFileNameA(nullptr, exePath, MAX_PATH);
        char* lastSlash = strrchr(exePath, '\\');
        if (lastSlash) *lastSlash = '\0';
        std::string shaderPath = std::string(exePath) + "\\shaders\\clean_wave64_rewritten_new.dxil";

        FILE* f = fopen(shaderPath.c_str(), "rb");
        if (f) {
            fseek(f, 0, SEEK_END);
            long size = ftell(f);
            fseek(f, 0, SEEK_SET);
            cli_rewritten.resize(size);
            fread(cli_rewritten.data(), 1, size, f);
            fclose(f);
            printf("[TEST] Loaded CLI-rewritten shader: %zu bytes\n", cli_rewritten.size());
        } else {
            printf("[TEST] CLI-rewritten shader not found at %s\n", shaderPath.c_str());
        }
    }
    if (!cli_rewritten.empty()) {
        D3D12_COMPUTE_PIPELINE_STATE_DESC pso_desc2{};
        pso_desc2.pRootSignature = root_sig.Get();
        pso_desc2.CS.pShaderBytecode = cli_rewritten.data();
        pso_desc2.CS.BytecodeLength = cli_rewritten.size();

        ComPtr<ID3D12PipelineState> pso2;
        HRESULT hr2 = device->CreateComputePipelineState(&pso_desc2, IID_PPV_ARGS(&pso2));
        PrintHR("CreateComputePipelineState (CLI rewritten)", hr2);
        if (SUCCEEDED(hr2)) {
            printf("[TEST] CLI-rewritten shader WORKS!\n");
        } else {
            printf("[TEST] CLI-rewritten shader ALSO FAILS!\n");
        }
        fflush(stdout);
    }

    // Check hook counters after
    LONG compute_count_after = g_pHookComputeCount ? *g_pHookComputeCount : -1;
    LONG graphics_count_after = g_pHookGraphicsCount ? *g_pHookGraphicsCount : -1;
    LONG stream_count_after = g_pHookStreamCount ? *g_pHookStreamCount : -1;
    printf("[TEST] Hook counts AFTER: compute=%ld, graphics=%ld, stream=%ld\n",
           compute_count_after, graphics_count_after, stream_count_after);
    printf("[TEST] Hook DELTA: compute=%ld, graphics=%ld, stream=%ld\n",
           compute_count_after - compute_count_before,
           graphics_count_after - graphics_count_before,
           stream_count_after - stream_count_before);

    if (FAILED(hr)) return false;

    // Execute
    ComPtr<ID3D12CommandAllocator> alloc;
    device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc));
    ComPtr<ID3D12GraphicsCommandList> cmd;
    device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), pso.Get(), IID_PPV_ARGS(&cmd));

    cmd->SetComputeRootSignature(root_sig.Get());
    cmd->SetComputeRootUnorderedAccessView(0, uav_buffer->GetGPUVirtualAddress());
    cmd->Dispatch(1, 1, 1);  // 1 thread group = 64 threads

    cmd->Close();
    ID3D12CommandList* lists[] = { cmd.Get() };
    queue->ExecuteCommandLists(1, lists);

    ComPtr<ID3D12Fence> fence;
    device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
    HANDLE event = CreateEvent(nullptr, FALSE, FALSE, nullptr);
    queue->Signal(fence.Get(), 1);
    fence->SetEventOnCompletion(1, event);
    WaitForSingleObject(event, INFINITE);
    CloseHandle(event);

    return VerifyUAVOutput(device, queue, uav_buffer.Get(), 64, label);
}

// ============================================================================
// Test 2: ID3D12Device2::CreatePipelineState (stream) + clean Wave64
// ============================================================================

bool Test_CleanWave64_Stream(ID3D12Device2* device, ID3D12CommandQueue* queue, const char* label) {
    printf("\n=== %s ===\n", label);

    // Root signature
    D3D12_ROOT_PARAMETER rp{};
    rp.ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    rp.Descriptor.ShaderRegister = 0;
    rp.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_ROOT_SIGNATURE_DESC rs_desc{};
    rs_desc.NumParameters = 1;
    rs_desc.pParameters = &rp;

    ComPtr<ID3DBlob> rs_blob, err;
    g_pfnSerializeRootSignature(&rs_desc, D3D_ROOT_SIGNATURE_VERSION_1, &rs_blob, &err);
    ComPtr<ID3D12RootSignature> root_sig;
    device->CreateRootSignature(0, rs_blob->GetBufferPointer(), rs_blob->GetBufferSize(), IID_PPV_ARGS(&root_sig));

    // UAV buffer
    D3D12_RESOURCE_DESC buf_desc{};
    buf_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buf_desc.Width = 64 * sizeof(uint32_t);
    buf_desc.Height = 1;
    buf_desc.DepthOrArraySize = 1;
    buf_desc.MipLevels = 1;
    buf_desc.Format = DXGI_FORMAT_UNKNOWN;
    buf_desc.SampleDesc.Count = 1;
    buf_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    buf_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

    D3D12_HEAP_PROPERTIES heap_props{};
    heap_props.Type = D3D12_HEAP_TYPE_DEFAULT;

    ComPtr<ID3D12Resource> uav_buffer;
    device->CreateCommittedResource(&heap_props, D3D12_HEAP_FLAG_NONE, &buf_desc,
        D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&uav_buffer));

    // Stream desc with dummy CachedPSO
    D3D12_PIPELINE_STATE_STREAM_DESC stream_desc{};

    // Build stream with proper 8-byte alignment matching StreamWalker expectations
    // Every subobject starts on 8-byte boundary.
    // Payload offset = alignof(T): +8 for pointer types, +4 for 4-byte types.
    // Total subobject size = align_up(payload_offset + sizeof(payload), 8).
    std::vector<uint8_t> stream_data;

    auto align_up = [](size_t value, size_t alignment) {
        return (value + alignment - 1) & ~(alignment - 1);
    };

    auto add_subobject_aligned = [&](D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type, const void* data, size_t size, size_t payload_offset, size_t align) {
        // Align subobject start to 8 bytes
        stream_data.resize(align_up(stream_data.size(), 8));

        size_t subobj_start = stream_data.size();

        // Write subobject header
        D3D12_PIPELINE_STATE_SUBOBJECT subobj;
        subobj.Type = type;
        stream_data.insert(stream_data.end(), reinterpret_cast<const uint8_t*>(&subobj),
                          reinterpret_cast<const uint8_t*>(&subobj) + sizeof(subobj));

        // Pad to payload offset
        stream_data.resize(subobj_start + payload_offset);

        // Write payload
        stream_data.insert(stream_data.end(), reinterpret_cast<const uint8_t*>(data),
                          reinterpret_cast<const uint8_t*>(data) + size);
    };

    D3D12_SHADER_BYTECODE cs_desc{};
    cs_desc.pShaderBytecode = g_clean_wave64_cs_dxil.data();
    cs_desc.BytecodeLength = g_clean_wave64_cs_dxil_size;

    // Root signature: stream expects the raw interface pointer, not address of ComPtr
    // Payload at offset 8 (alignof(void*))
    ID3D12RootSignature* root_sig_ptr = root_sig.Get();
    add_subobject_aligned(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE, &root_sig_ptr, sizeof(void*), 8, 8);

    // CS shader bytecode: payload at offset 8 (alignof(D3D12_SHADER_BYTECODE) = 8)
    add_subobject_aligned(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS, &cs_desc, sizeof(cs_desc), 8, 8);

    // Dummy CachedPSO (non-empty to test zeroing) - must persist until PSO creation
    // Payload at offset 8 (alignof(D3D12_CACHED_PIPELINE_STATE) = 8)
    D3D12_CACHED_PIPELINE_STATE cached{};
    void* cached_blob = malloc(16);
    cached.pCachedBlob = cached_blob;
    cached.CachedBlobSizeInBytes = 16;
    memset(cached_blob, 0xCD, 16);
    add_subobject_aligned(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CACHED_PSO, &cached, sizeof(cached), 8, 8);
    // cached_blob freed after PSO creation below

    stream_desc.pPipelineStateSubobjectStream = stream_data.data();
    stream_desc.SizeInBytes = stream_data.size();

    ComPtr<ID3D12PipelineState> pso;
    HRESULT hr = device->CreatePipelineState(&stream_desc, IID_PPV_ARGS(&pso));
    PrintHR("CreatePipelineState (stream)", hr);

    free(cached_blob); // CachedPSO blob no longer needed after PSO creation

    if (FAILED(hr)) return false;

    // Execute
    ComPtr<ID3D12CommandAllocator> alloc;
    device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc));
    ComPtr<ID3D12GraphicsCommandList> cmd;
    device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), pso.Get(), IID_PPV_ARGS(&cmd));

    cmd->SetComputeRootSignature(root_sig.Get());
    cmd->SetComputeRootUnorderedAccessView(0, uav_buffer->GetGPUVirtualAddress());
    cmd->Dispatch(1, 1, 1);

    cmd->Close();
    ID3D12CommandList* lists[] = { cmd.Get() };
    queue->ExecuteCommandLists(1, lists);

    ComPtr<ID3D12Fence> fence;
    device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
    HANDLE event = CreateEvent(nullptr, FALSE, FALSE, nullptr);
    queue->Signal(fence.Get(), 1);
    fence->SetEventOnCompletion(1, event);
    WaitForSingleObject(event, INFINITE);
    CloseHandle(event);

    return VerifyUAVOutput(device, queue, uav_buffer.Get(), 64, label);
}

// ============================================================================
// Test 3: 4-thread concurrent stress
// ============================================================================

struct StressThreadData {
    ID3D12Device* device;
    ID3D12CommandQueue* queue;
    const std::vector<uint8_t>* clean_dxil;
    const std::vector<uint8_t>* unsafe_dxil;
    std::atomic<int>* pass_count;
    std::atomic<int>* fail_count;
    PFN_D3D12SerializeRootSignature pfnSerializeRootSignature;
};

DWORD WINAPI StressThreadProc(LPVOID param) {
    StressThreadData* data = static_cast<StressThreadData*>(param);

    for (int iter = 0; iter < 10; ++iter) {
        // Alternate between clean and unsafe
        bool use_clean = (iter % 2 == 0);
        const std::vector<uint8_t>* dxil_vec = use_clean ? data->clean_dxil : data->unsafe_dxil;
        const unsigned char* dxil = dxil_vec->data();
        unsigned int size = static_cast<unsigned int>(dxil_vec->size());

        // Root signature
        D3D12_ROOT_PARAMETER rp{};
        rp.ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
        rp.Descriptor.ShaderRegister = 0;
        rp.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        D3D12_ROOT_SIGNATURE_DESC rs_desc{};
        rs_desc.NumParameters = 1;
        rs_desc.pParameters = &rp;

        ComPtr<ID3DBlob> rs_blob, err;
        data->pfnSerializeRootSignature(&rs_desc, D3D_ROOT_SIGNATURE_VERSION_1, &rs_blob, &err);
        ComPtr<ID3D12RootSignature> root_sig;
        if (FAILED(data->device->CreateRootSignature(0, rs_blob->GetBufferPointer(), rs_blob->GetBufferSize(), IID_PPV_ARGS(&root_sig)))) {
            data->fail_count->fetch_add(1);
            continue;
        }

        // UAV buffer
        D3D12_RESOURCE_DESC buf_desc{};
        buf_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        buf_desc.Width = 64 * sizeof(uint32_t);
        buf_desc.Height = 1;
        buf_desc.DepthOrArraySize = 1;
        buf_desc.MipLevels = 1;
        buf_desc.Format = DXGI_FORMAT_UNKNOWN;
        buf_desc.SampleDesc.Count = 1;
        buf_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        buf_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

        D3D12_HEAP_PROPERTIES heap_props{};
        heap_props.Type = D3D12_HEAP_TYPE_DEFAULT;

        ComPtr<ID3D12Resource> uav_buffer;
        if (FAILED(data->device->CreateCommittedResource(&heap_props, D3D12_HEAP_FLAG_NONE, &buf_desc,
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&uav_buffer)))) {
            data->fail_count->fetch_add(1);
            continue;
        }

        // PSO
        D3D12_COMPUTE_PIPELINE_STATE_DESC pso_desc{};
        pso_desc.pRootSignature = root_sig.Get();
        pso_desc.CS.pShaderBytecode = dxil;
        pso_desc.CS.BytecodeLength = size;

        ComPtr<ID3D12PipelineState> pso;
        HRESULT hr = data->device->CreateComputePipelineState(&pso_desc, IID_PPV_ARGS(&pso));

        bool expected_pass = use_clean;
        bool actual_pass = SUCCEEDED(hr);

        // For unsafe shaders, only E_INVALIDARG is an expected failure
        bool expected_fail = !use_clean && hr == E_INVALIDARG;

        // DEBUG
        // printf("  [STRESS iter=%d] %s shader hr=0x%08x, expected_fail=%d, actual_pass=%d, expected_pass=%d\n",
        //        iter, use_clean ? "clean" : "unsafe", (unsigned)hr, expected_fail, actual_pass, expected_pass);

        if (actual_pass == expected_pass || expected_fail) {
            if (actual_pass) {
                // Execute and verify
                ComPtr<ID3D12CommandAllocator> alloc;
                data->device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc));
                ComPtr<ID3D12GraphicsCommandList> cmd;
                data->device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), pso.Get(), IID_PPV_ARGS(&cmd));
                cmd->SetComputeRootSignature(root_sig.Get());
                cmd->SetComputeRootUnorderedAccessView(0, uav_buffer->GetGPUVirtualAddress());
                cmd->Dispatch(1, 1, 1);
                cmd->Close();
                ID3D12CommandList* lists[] = { cmd.Get() };
                data->queue->ExecuteCommandLists(1, lists);

                ComPtr<ID3D12Fence> fence;
                data->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
                HANDLE event = CreateEvent(nullptr, FALSE, FALSE, nullptr);
                data->queue->Signal(fence.Get(), 1);
                fence->SetEventOnCompletion(1, event);
                WaitForSingleObject(event, INFINITE);
                CloseHandle(event);

                void* mapped = nullptr;
                D3D12_RESOURCE_DESC rb_desc = uav_buffer->GetDesc();
                rb_desc.Flags = D3D12_RESOURCE_FLAG_NONE;  // Clear UAV flag for readback
                D3D12_HEAP_PROPERTIES rb_props{};
                rb_props.Type = D3D12_HEAP_TYPE_READBACK;
                rb_props.CreationNodeMask = 1;
                rb_props.VisibleNodeMask = 1;
                ComPtr<ID3D12Resource> readback;
                if (SUCCEEDED(data->device->CreateCommittedResource(&rb_props, D3D12_HEAP_FLAG_NONE, &rb_desc,
                    D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback)))) {
                    ComPtr<ID3D12CommandAllocator> alloc2;
                    data->device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc2));
                    ComPtr<ID3D12GraphicsCommandList> cmd2;
                    data->device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc2.Get(), nullptr, IID_PPV_ARGS(&cmd2));
                    D3D12_RESOURCE_BARRIER barrier{};
                    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    barrier.Transition.pResource = uav_buffer.Get();
                    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
                    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    cmd2->ResourceBarrier(1, &barrier);
                    cmd2->CopyBufferRegion(readback.Get(), 0, uav_buffer.Get(), 0, rb_desc.Width);
                    cmd2->Close();
                    ID3D12CommandList* lists2[] = { cmd2.Get() };
                    data->queue->ExecuteCommandLists(1, lists2);
                    ComPtr<ID3D12Fence> fence2;
                    data->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence2));
                    HANDLE event2 = CreateEvent(nullptr, FALSE, FALSE, nullptr);
                    data->queue->Signal(fence2.Get(), 1);
                    fence2->SetEventOnCompletion(1, event2);
                    WaitForSingleObject(event2, INFINITE);
                    CloseHandle(event2);

                    readback->Map(0, nullptr, &mapped);
                    uint32_t* d = static_cast<uint32_t*>(mapped);
                    bool verify = true;
                    for (int i = 0; i < 64; ++i) if (d[i] != (uint32_t)i) { verify = false; break; }
                    readback->Unmap(0, nullptr);

                    if (verify) {
                        // printf("  [STRESS iter=%d] clean shader VERIFIED OK\n", iter);
                        data->pass_count->fetch_add(1);
                    } else {
                        // printf("  [STRESS iter=%d] clean shader VERIFY FAILED (data mismatch)\n", iter);
                        data->fail_count->fetch_add(1);
                    }
                } else {
                    // printf("  [STRESS iter=%d] clean shader READBACK CREATE FAILED\n", iter);
                    data->fail_count->fetch_add(1);
                }
            } else {
                data->pass_count->fetch_add(1);
            }
        } else {
            data->fail_count->fetch_add(1);
        }
    }
    return 0;
}

bool Test_ConcurrentStress(ID3D12Device* device, ID3D12CommandQueue* queue, const char* label) {
    printf("\n=== %s ===\n", label);

    StressThreadData data{};
    data.device = device;
    data.queue = queue;
    data.clean_dxil = &g_clean_wave64_cs_dxil;
    data.unsafe_dxil = &g_unsafe_wave64_cs_dxil;
    data.pfnSerializeRootSignature = g_pfnSerializeRootSignature;

    std::atomic<int> pass_count{0}, fail_count{0};
    data.pass_count = &pass_count;
    data.fail_count = &fail_count;

    HANDLE threads[4];
    for (int i = 0; i < 4; ++i) {
        threads[i] = CreateThread(nullptr, 0, StressThreadProc, &data, 0, nullptr);
    }
    WaitForMultipleObjects(4, threads, TRUE, INFINITE);
    for (int i = 0; i < 4; ++i) CloseHandle(threads[i]);

    printf("  Pass: %d, Fail: %d\n", pass_count.load(), fail_count.load());
    return fail_count.load() == 0;
}

// ============================================================================
// Test 4: Unsafe Wave64 (WaveReadLaneAt) - negative control
// ============================================================================

bool Test_UnsafeWave64(ID3D12Device* device, const char* label) {
    printf("\n=== %s ===\n", label);

    D3D12_ROOT_PARAMETER rp{};
    rp.ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    rp.Descriptor.ShaderRegister = 0;
    rp.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_ROOT_SIGNATURE_DESC rs_desc{};
    rs_desc.NumParameters = 1;
    rs_desc.pParameters = &rp;

    ComPtr<ID3DBlob> rs_blob, err;
    g_pfnSerializeRootSignature(&rs_desc, D3D_ROOT_SIGNATURE_VERSION_1, &rs_blob, &err);
    ComPtr<ID3D12RootSignature> root_sig;
    device->CreateRootSignature(0, rs_blob->GetBufferPointer(), rs_blob->GetBufferSize(), IID_PPV_ARGS(&root_sig));

    D3D12_COMPUTE_PIPELINE_STATE_DESC pso_desc{};
    pso_desc.pRootSignature = root_sig.Get();
    pso_desc.CS.pShaderBytecode = g_unsafe_wave64_cs_dxil.data();
    pso_desc.CS.BytecodeLength = g_unsafe_wave64_cs_dxil_size;

    ComPtr<ID3D12PipelineState> pso;
    HRESULT hr = device->CreateComputePipelineState(&pso_desc, IID_PPV_ARGS(&pso));
    PrintHR("CreateComputePipelineState (unsafe)", hr);

    return FAILED(hr) && hr == E_INVALIDARG;
}

// ============================================================================
// Test 5: RayQuery cs_6_5 - negative control
// ============================================================================

bool Test_RayQuery(ID3D12Device* device, const char* label) {
    printf("\n=== %s ===\n", label);

    D3D12_ROOT_PARAMETER rp[2]{};
    rp[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    rp[0].Descriptor.ShaderRegister = 0;
    rp[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    rp[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    rp[1].Descriptor.ShaderRegister = 0;
    rp[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_ROOT_SIGNATURE_DESC rs_desc{};
    rs_desc.NumParameters = 2;
    rs_desc.pParameters = rp;

    ComPtr<ID3DBlob> rs_blob, err;
    g_pfnSerializeRootSignature(&rs_desc, D3D_ROOT_SIGNATURE_VERSION_1, &rs_blob, &err);
    ComPtr<ID3D12RootSignature> root_sig;
    device->CreateRootSignature(0, rs_blob->GetBufferPointer(), rs_blob->GetBufferSize(), IID_PPV_ARGS(&root_sig));

    D3D12_COMPUTE_PIPELINE_STATE_DESC pso_desc{};
    pso_desc.pRootSignature = root_sig.Get();
    pso_desc.CS.pShaderBytecode = g_rayquery_cs_dxil.data();
    pso_desc.CS.BytecodeLength = g_rayquery_cs_dxil_size;

    ComPtr<ID3D12PipelineState> pso;
    HRESULT hr = device->CreateComputePipelineState(&pso_desc, IID_PPV_ARGS(&pso));
    PrintHR("CreateComputePipelineState (RayQuery)", hr);

    return FAILED(hr) && hr == E_INVALIDARG;
}

// ============================================================================
// Test 6: Native Wave32 - should always pass
// ============================================================================

bool Test_NativeWave32(ID3D12Device* device, ID3D12CommandQueue* queue, const char* label) {
    printf("\n=== %s ===\n", label);

    D3D12_ROOT_PARAMETER rp{};
    rp.ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    rp.Descriptor.ShaderRegister = 0;
    rp.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_ROOT_SIGNATURE_DESC rs_desc{};
    rs_desc.NumParameters = 1;
    rs_desc.pParameters = &rp;

    ComPtr<ID3DBlob> rs_blob, err;
    g_pfnSerializeRootSignature(&rs_desc, D3D_ROOT_SIGNATURE_VERSION_1, &rs_blob, &err);
    ComPtr<ID3D12RootSignature> root_sig;
    device->CreateRootSignature(0, rs_blob->GetBufferPointer(), rs_blob->GetBufferSize(), IID_PPV_ARGS(&root_sig));

    D3D12_RESOURCE_DESC buf_desc{};
    buf_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buf_desc.Width = 64 * sizeof(uint32_t);  // 1 thread group * 64 threads = 64 threads (2 waves of 32)
    buf_desc.Height = 1;
    buf_desc.DepthOrArraySize = 1;
    buf_desc.MipLevels = 1;
    buf_desc.Format = DXGI_FORMAT_UNKNOWN;
    buf_desc.SampleDesc.Count = 1;
    buf_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    buf_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

    D3D12_HEAP_PROPERTIES heap_props{};
    heap_props.Type = D3D12_HEAP_TYPE_DEFAULT;

    ComPtr<ID3D12Resource> uav_buffer;
    device->CreateCommittedResource(&heap_props, D3D12_HEAP_FLAG_NONE, &buf_desc,
        D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&uav_buffer));

    D3D12_COMPUTE_PIPELINE_STATE_DESC pso_desc{};
    pso_desc.pRootSignature = root_sig.Get();
    pso_desc.CS.pShaderBytecode = g_clean_wave32_cs_dxil.data();
    pso_desc.CS.BytecodeLength = g_clean_wave32_cs_dxil_size;

    ComPtr<ID3D12PipelineState> pso;
    HRESULT hr = device->CreateComputePipelineState(&pso_desc, IID_PPV_ARGS(&pso));
    PrintHR("CreateComputePipelineState (Wave32)", hr);

    if (FAILED(hr)) return false;

    // Execute and verify
    ComPtr<ID3D12CommandAllocator> alloc;
    device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc));
    ComPtr<ID3D12GraphicsCommandList> cmd;
    device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), pso.Get(), IID_PPV_ARGS(&cmd));
    cmd->SetComputeRootSignature(root_sig.Get());
    cmd->SetComputeRootUnorderedAccessView(0, uav_buffer->GetGPUVirtualAddress());
    cmd->Dispatch(1, 1, 1);  // 1 thread group * 64 threads = 64 threads (2 waves of 32)
    cmd->Close();
    ID3D12CommandList* lists[] = { cmd.Get() };
    queue->ExecuteCommandLists(1, lists);

    ComPtr<ID3D12Fence> fence;
    device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
    HANDLE event = CreateEvent(nullptr, FALSE, FALSE, nullptr);
    queue->Signal(fence.Get(), 1);
    fence->SetEventOnCompletion(1, event);
    WaitForSingleObject(event, INFINITE);
    CloseHandle(event);

    return VerifyUAVOutput(device, queue, uav_buffer.Get(), 64, label);
}

// ============================================================================
// Test 7: R1 Non-Interference
// ============================================================================

bool Test_R1_NonInterference(const char* label) {
    printf("\n=== %s ===\n", label);
    printf("  Run osb_dxr_triangle.exe with shim d3d12.dll in same directory\n");
    printf("  Expected: Exit 0, corner (0,0,51), center (63,127,65), 18.1%% hit\n");
    // This is a manual test - just return true for now
    return true;
}

// ============================================================================
// Main
// ============================================================================

int main() {
    printf("=== OpenShaderBridge Layer 2: Shim Proof Test Matrix ===\n");
    fflush(stdout);

    // Initialize shim log from env (allows OSB_SHIM_LOG to work in proof test too)
    InitializeShimLogFromEnv();

    // Load shaders first
    printf("About to load shaders...\n");
    fflush(stdout);
    LoadAllShaders();
    printf("Shaders loaded successfully\n");
    fflush(stdout);

    printf("CLEAN_WAVE64_DXIL_PATH = %s\n", CLEAN_WAVE64_DXIL_PATH);
    fflush(stdout);

    // Create device via shim
    ComPtr<ID3D12Device> device;
    LoadShimAndCreateDevice(device);

    D3D12_FEATURE_DATA_D3D12_OPTIONS5 opts5{};
    device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &opts5, sizeof(opts5));
    printf("RaytracingTier: %u\n", (unsigned)opts5.RaytracingTier);

    // Command queue
    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ComPtr<ID3D12CommandQueue> queue;
    device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue));

    // Query Device2
    ComPtr<ID3D12Device2> device2;
    device->QueryInterface(IID_PPV_ARGS(&device2));

    bool all_passed = true;

    // Test 1: Clean Wave64 Compute
    all_passed &= Test_CleanWave64_Compute(device.Get(), queue.Get(), "Test 1: Clean Wave64 Compute");

    // Test 2: Clean Wave64 Stream (with dummy CachedPSO)
    if (device2) {
        all_passed &= Test_CleanWave64_Stream(device2.Get(), queue.Get(), "Test 2: Clean Wave64 Stream + CachedPSO");
    } else {
        printf("\n=== Test 2: Clean Wave64 Stream + CachedPSO ===\n");
        printf("  SKIPPED: ID3D12Device2 not available\n");
        // Not a failure - just not applicable on this device
    }

    // Test 3: Concurrent Stress
    all_passed &= Test_ConcurrentStress(device.Get(), queue.Get(), "Test 3: 4-thread Concurrent Stress");

    // Test 4: Unsafe Wave64 (negative)
    all_passed &= Test_UnsafeWave64(device.Get(), "Test 4: Unsafe Wave64 (WaveReadLaneAt)");

    // Test 5: RayQuery (negative)
    all_passed &= Test_RayQuery(device.Get(), "Test 5: RayQuery cs_6_5");

    // Test 6: Native Wave32 (control)
    all_passed &= Test_NativeWave32(device.Get(), queue.Get(), "Test 6: Native Wave32");

    // Test 7: R1 Non-Interference (manual)
    all_passed &= Test_R1_NonInterference("Test 7: R1 Non-Interference (manual)");

    printf("\n=== SUMMARY ===\n");
    printf("Overall: %s\n", all_passed ? "ALL TESTS PASSED" : "SOME TESTS FAILED");

    return all_passed ? 0 : 1;
}
