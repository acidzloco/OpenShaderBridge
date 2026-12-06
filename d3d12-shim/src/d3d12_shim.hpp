#pragma once

// OpenShaderBridge Layer 2: d3d12.dll Shim
// Clean-room drop-in d3d12.dll runtime proxy for WaveSize 64->32 rewrite on Pascal (GTX 1080 Ti)

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <windows.h>
#include <mutex>
#include <shared_mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <string>
#include <vector>
#include <cstdint>
#include <optional>
#include <chrono>
#include <thread>

// ============================================================================
// Missing MinGW D3D12 definitions (Windows 10 SDK 10.0.26100.0 parity)
// ============================================================================

// NT_SUCCESS macro
#ifndef NT_SUCCESS
#define NT_SUCCESS(Status) (((NTSTATUS)(Status)) >= 0)
#endif

// D3D12_PIPELINE_STATE_SUBOBJECT structure
#if !defined(_MSC_VER) && !defined(D3D12_PIPELINE_STATE_SUBOBJECT_DEFINED)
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

// D3D12_DEPTH_STENCIL_DESC2
#if !defined(_MSC_VER) && !defined(D3D12_DEPTH_STENCIL_DESC2_DEFINED)
#define D3D12_DEPTH_STENCIL_DESC2_DEFINED
typedef struct D3D12_DEPTH_STENCIL_DESC2 {
    BOOL DepthEnable;
    D3D12_DEPTH_WRITE_MASK DepthWriteMask;
    D3D12_COMPARISON_FUNC DepthFunc;
    BOOL StencilEnable;
    UINT8 StencilReadMask;
    UINT8 StencilWriteMask;
    D3D12_DEPTH_STENCILOP_DESC FrontFace;
    D3D12_DEPTH_STENCILOP_DESC BackFace;
    BOOL DepthBoundsTestEnable;
} D3D12_DEPTH_STENCIL_DESC2;
#endif


// CachedPSO fields in PSO descs (added in later SDK)
#ifndef D3D12_GRAPHICS_PIPELINE_STATE_DESC_CACHED_PSO
#define D3D12_GRAPHICS_PIPELINE_STATE_DESC_CACHED_PSO
// These fields exist in Windows 10 SDK but not MinGW
// We'll add them via extension if needed
#endif

// Amplification/Mesh shader stages (shader model 6.5+)
#ifndef D3D12_SHADER_VISIBILITY_AMPLIFICATION
#define D3D12_SHADER_VISIBILITY_AMPLIFICATION 5
#endif
#ifndef D3D12_SHADER_VISIBILITY_MESH
#define D3D12_SHADER_VISIBILITY_MESH 6
#endif

using Microsoft::WRL::ComPtr;

// ============================================================================
// Configuration Constants
// ============================================================================

constexpr char kRewriterVersion[] = "osb-l1-v1";
constexpr uint32_t kTargetWaveSize = 32;
constexpr size_t kCacheMaxMB = 256;
constexpr double kCacheEvictRatio = 0.8;

// ============================================================================
// Forward Declarations
// ============================================================================

struct RewriteDecision;
struct CacheEntry;
class DxilRewriterWrapper;
class ShimCache;
class ShimLog;

// ============================================================================
// Rewrite Decision Enum (for logging)
// ============================================================================

enum class RewriteDecisionType : uint8_t {
    REWRITTEN,
    CACHE_HIT,
    REFUSED_WAVEOP,
    ERR_VALVER_NEWER,
    NO_TAG,
    WRONG_SHAPE,
    SKIP_NON_DXIL,
    SKIP_PSV32,
    ERR_DXC,
    FAST_PATH_OK,
    FAST_PATH_OTHER_ERR,
};

struct RewriteDecision {
    RewriteDecisionType type;
    std::string sha256_16hex;
    HRESULT orig_hr = 0;
    HRESULT retry_hr = 0;
    uint64_t elapsed_us = 0;
    std::string details;
};

// ============================================================================
// Upstream Module Resolution (Agility Loader Protocol)
// ============================================================================

struct UpstreamModule {
    HMODULE hModule = nullptr;
    bool is_d3d12core = false;  // true if loaded from D3D12Core.dll

    // Core function pointers
    using PFN_D3D12CreateDevice = HRESULT(WINAPI*)(IUnknown*, D3D_FEATURE_LEVEL, REFIID, void**);
    using PFN_D3D12GetInterface = HRESULT(WINAPI*)(REFCLSID, REFIID, void**);
    using PFN_D3D12GetDebugInterface = HRESULT(WINAPI*)(REFIID, void**);
    // D3D12_LAYERED_DEVICE_CONFIG not in MinGW headers - use opaque void*
    using PFN_D3D12CoreCreateLayeredDevice = HRESULT(WINAPI*)(IUnknown*, D3D_FEATURE_LEVEL, UINT, const void*, REFIID, void**);
    using PFN_D3D12CoreGetLayeredDeviceSize = HRESULT(WINAPI*)(IUnknown*, D3D_FEATURE_LEVEL, UINT, const void*, SIZE_T*);
    using PFN_D3D12CoreRegisterLayers = HRESULT(WINAPI*)(UINT, const void*, IUnknown**);
    using PFN_D3D12SerializeRootSignature = HRESULT(WINAPI*)(const D3D12_ROOT_SIGNATURE_DESC*, D3D_ROOT_SIGNATURE_VERSION, ID3DBlob**, ID3DBlob**);
    using PFN_D3D12SerializeVersionedRootSignature = HRESULT(WINAPI*)(const D3D12_VERSIONED_ROOT_SIGNATURE_DESC*, ID3DBlob**, ID3DBlob**);
    using PFN_D3D12CreateRootSignatureDeserializer = HRESULT(WINAPI*)(const void*, SIZE_T, REFIID, void**);
    using PFN_D3D12CreateVersionedRootSignatureDeserializer = HRESULT(WINAPI*)(const void*, SIZE_T, REFIID, void**);
    using PFN_D3D12EnableExperimentalFeatures = HRESULT(WINAPI*)(UINT, const IID*, const void**, UINT*);
    using PFN_D3D12DeviceRemovedExtendedData = HRESULT(WINAPI*)(REFIID, void**);
    using PFN_D3D12PIXEventsReplaceBlock = HRESULT(WINAPI*)(UINT64, const void*, UINT);
    using PFN_D3D12PIXGetThreadInfo = HRESULT(WINAPI*)(UINT32*, UINT32*, UINT64*, UINT64*);
    using PFN_D3D12PIXNotifyWakeFromFenceSignal = HRESULT(WINAPI*)(UINT64);
    using PFN_D3D12PIXReportCounter = HRESULT(WINAPI*)(UINT64);
    using PFN_GetBehaviorValue = HRESULT(WINAPI*)(UINT32, void*, UINT32);
    using PFN_SetAppCompatStringPointer = HRESULT(WINAPI*)(const wchar_t*);

    PFN_D3D12CreateDevice pfnCreateDevice = nullptr;
    PFN_D3D12GetInterface pfnGetInterface = nullptr;
    PFN_D3D12GetDebugInterface pfnGetDebugInterface = nullptr;
    PFN_D3D12CoreCreateLayeredDevice pfnCoreCreateLayeredDevice = nullptr;
    PFN_D3D12CoreGetLayeredDeviceSize pfnCoreGetLayeredDeviceSize = nullptr;
    PFN_D3D12CoreRegisterLayers pfnCoreRegisterLayers = nullptr;
    PFN_D3D12SerializeRootSignature pfnSerializeRootSignature = nullptr;
    PFN_D3D12SerializeVersionedRootSignature pfnSerializeVersionedRootSignature = nullptr;
    PFN_D3D12CreateRootSignatureDeserializer pfnCreateRootSignatureDeserializer = nullptr;
    PFN_D3D12CreateVersionedRootSignatureDeserializer pfnCreateVersionedRootSignatureDeserializer = nullptr;
    PFN_D3D12EnableExperimentalFeatures pfnEnableExperimentalFeatures = nullptr;
    PFN_D3D12DeviceRemovedExtendedData pfnDeviceRemovedExtendedData = nullptr;
    PFN_D3D12PIXEventsReplaceBlock pfnPIXEventsReplaceBlock = nullptr;
    PFN_D3D12PIXGetThreadInfo pfnPIXGetThreadInfo = nullptr;
    PFN_D3D12PIXNotifyWakeFromFenceSignal pfnPIXNotifyWakeFromFenceSignal = nullptr;
    PFN_D3D12PIXReportCounter pfnPIXReportCounter = nullptr;
    PFN_GetBehaviorValue pfnGetBehaviorValue = nullptr;
    PFN_SetAppCompatStringPointer pfnSetAppCompatStringPointer = nullptr;
};

// Global upstream module (resolved once via call_once)
extern UpstreamModule g_upstream;
extern std::once_flag g_upstream_init_flag;

void InitializeUpstreamModule();

// Lazy upstream initialization (called from export trampolines on first use)
extern "C" void EnsureUpstreamInitialized();

// Global hook call counters (exported for proof test verification)
extern "C" __declspec(dllexport) volatile LONG g_hook_compute_call_count;
extern "C" __declspec(dllexport) volatile LONG g_hook_graphics_call_count;
extern "C" __declspec(dllexport) volatile LONG g_hook_stream_call_count;

// Handle to this shim DLL (captured in DllMain for proper directory resolution)
extern HMODULE g_hSelfModule;

// ============================================================================
// Vtable Hook Registry (thread-safe, per-vtable-slot)
// ============================================================================

struct VtableHookKey {
    void** vtable_ptr;
    size_t slot;

    bool operator==(const VtableHookKey& other) const {
        return vtable_ptr == other.vtable_ptr && slot == other.slot;
    }
};

struct VtableHookKeyHash {
    size_t operator()(const VtableHookKey& k) const noexcept {
        return (reinterpret_cast<uintptr_t>(k.vtable_ptr) * 31) ^ k.slot;
    }
};

class VtableHookRegistry {
public:
    // Hook a vtable slot if not already hooked
    // Returns true if newly hooked, false if already hooked
    bool TryHook(void** vtable_ptr, size_t slot, void* new_fn, void** out_orig_fn);

    // Get original function pointer for a hooked slot
    void* GetOriginal(void** vtable_ptr, size_t slot) const;

    // Check if a slot is already hooked
    bool IsHooked(void** vtable_ptr, size_t slot) const;

private:
    mutable std::shared_mutex mutex_;
    std::unordered_map<VtableHookKey, void*, VtableHookKeyHash> hooks_;
};

extern VtableHookRegistry g_vtable_hooks;

// Vtable slot indices (from d3d12.h) - MUST match exactly
// ID3D12Device:  CreateGraphicsPipelineState=10, CreateComputePipelineState=11
// ID3D12Device2: CreatePipelineState=47
// ID3D12Device1: CreatePipelineLibrary=44
namespace VtableSlots {
    // ID3D12Device
    constexpr size_t CreateGraphicsPipelineState = 10;
    constexpr size_t CreateComputePipelineState = 11;

    // ID3D12Device2 (inherits from ID3D12Device)
    constexpr size_t CreatePipelineState = 47;  // After Device1 methods

    // ID3D12Device1
    constexpr size_t CreatePipelineLibrary = 44;  // After Device methods

    // We'll also handle ID3D12Device5 and ID3D12Device12
} // namespace VtableSlots

// ============================================================================
// PSO Hook Functions
// Use extern "C" to prevent C++ name mangling for assembly trampolines
// ============================================================================

extern "C" HRESULT WINAPI Hook_CreateGraphicsPipelineState(
    ID3D12Device* pDevice,
    const D3D12_GRAPHICS_PIPELINE_STATE_DESC* pDesc,
    REFIID riid,
    void** ppPipelineState
);

extern "C" HRESULT WINAPI Hook_CreateComputePipelineState(
    ID3D12Device* pDevice,
    const D3D12_COMPUTE_PIPELINE_STATE_DESC* pDesc,
    REFIID riid,
    void** ppPipelineState
);

extern "C" HRESULT WINAPI Hook_CreatePipelineState(
    ID3D12Device2* pDevice,
    const D3D12_PIPELINE_STATE_STREAM_DESC* pDesc,
    REFIID riid,
    void** ppPipelineState
);

extern "C" HRESULT WINAPI Hook_CreatePipelineLibrary(
    ID3D12Device1* pDevice,
    const void* pLibraryBlob,
    SIZE_T LibraryBlobSize,
    REFIID riid,
    void** ppPipelineLibrary
);

// ============================================================================
// Device Creation Interception
// Use extern "C" to prevent C++ name mangling for assembly trampolines
// ============================================================================

extern "C" HRESULT WINAPI Hook_D3D12CreateDevice(
    IUnknown* pAdapter,
    D3D_FEATURE_LEVEL MinimumFeatureLevel,
    REFIID riid,
    void** ppDevice
);

// ============================================================================
// Simple Forwarding Hooks (non-PSO exports)
// Use extern "C" to prevent C++ name mangling for assembly trampolines
// ============================================================================

extern "C" HRESULT WINAPI Hook_D3D12CoreCreateLayeredDevice(
    IUnknown* pDevice,
    D3D_FEATURE_LEVEL Level,
    UINT NumLayers,
    const void* pLayerCreateConfig,
    REFIID riid,
    void** ppDevice
);

extern "C" HRESULT WINAPI Hook_D3D12CoreGetLayeredDeviceSize(
    IUnknown* pDevice,
    D3D_FEATURE_LEVEL Level,
    UINT NumLayers,
    const void* pLayerCreateConfig,
    SIZE_T* pSize
);

extern "C" HRESULT WINAPI Hook_D3D12CoreRegisterLayers(
    UINT NumLayers,
    const void* pLayerCreateConfig,
    IUnknown** ppLayers
);

extern "C" HRESULT WINAPI Hook_D3D12CreateRootSignatureDeserializer(
    const void* pSrcData,
    SIZE_T SrcDataSizeInBytes,
    REFIID riid,
    void** ppRootSignatureDeserializer
);

extern "C" HRESULT WINAPI Hook_D3D12CreateVersionedRootSignatureDeserializer(
    const void* pSrcData,
    SIZE_T SrcDataSizeInBytes,
    REFIID riid,
    void** ppRootSignatureDeserializer
);

extern "C" HRESULT WINAPI Hook_D3D12DeviceRemovedExtendedData(
    REFIID riid,
    void** ppDeviceRemovedExtendedData
);

extern "C" HRESULT WINAPI Hook_D3D12EnableExperimentalFeatures(
    UINT NumFeatures,
    const IID* pIIDs,
    const void** pConfigurationStructs,
    UINT* pConfigurationStructSizes
);

extern "C" HRESULT WINAPI Hook_D3D12GetDebugInterface(
    REFIID riid,
    void** ppvDebug
);

extern "C" HRESULT WINAPI Hook_D3D12GetInterface(
    REFCLSID rclsid,
    REFIID riid,
    void** ppv
);

extern "C" HRESULT WINAPI Hook_D3D12PIXEventsReplaceBlock(
    UINT64 GpuVirtualAddress,
    const void* pData,
    UINT DataSize
);

extern "C" HRESULT WINAPI Hook_D3D12PIXGetThreadInfo(
    UINT32* pThreadId,
    UINT32* pContextId,
    UINT64* pGpuVirtualAddressStart,
    UINT64* pGpuVirtualAddressEnd
);

extern "C" HRESULT WINAPI Hook_D3D12PIXNotifyWakeFromFenceSignal(
    UINT64 FenceValue
);

extern "C" HRESULT WINAPI Hook_D3D12PIXReportCounter(
    UINT64 CounterValue
);

extern "C" HRESULT WINAPI Hook_D3D12SerializeRootSignature(
    const D3D12_ROOT_SIGNATURE_DESC* pRootSignatureDesc,
    D3D_ROOT_SIGNATURE_VERSION Version,
    ID3DBlob** ppBlob,
    ID3DBlob** ppErrorBlob
);

extern "C" HRESULT WINAPI Hook_D3D12SerializeVersionedRootSignature(
    const D3D12_VERSIONED_ROOT_SIGNATURE_DESC* pRootSignatureDesc,
    ID3DBlob** ppBlob,
    ID3DBlob** ppErrorBlob
);

extern "C" HRESULT WINAPI Hook_GetBehaviorValue(
    UINT32 BehaviorId,
    void* pValue,
    UINT32 ValueSize
);

extern "C" HRESULT WINAPI Hook_SetAppCompatStringPointer(
    const wchar_t* pString
);

// ============================================================================
// Utility Functions
// ============================================================================

// Deep copy PSO desc (handles both regular and stream descs)
std::vector<uint8_t> ClonePSODesc(const D3D12_GRAPHICS_PIPELINE_STATE_DESC* pDesc);
std::vector<uint8_t> ClonePSODesc(const D3D12_COMPUTE_PIPELINE_STATE_DESC* pDesc);
std::vector<uint8_t> ClonePSOStreamDesc(const D3D12_PIPELINE_STATE_STREAM_DESC* pDesc);

// Extract shader bytecode from PSO descs
bool ExtractShaderBytecode(const D3D12_GRAPHICS_PIPELINE_STATE_DESC* pDesc, std::vector<std::pair<const void*, SIZE_T>>& out_shaders);
bool ExtractShaderBytecode(const D3D12_COMPUTE_PIPELINE_STATE_DESC* pDesc, std::vector<std::pair<const void*, SIZE_T>>& out_shaders);
bool ExtractShaderBytecodeFromStream(const D3D12_PIPELINE_STATE_STREAM_DESC* pDesc, std::vector<std::pair<const void*, SIZE_T>>& out_shaders, std::vector<uint8_t>& out_cloned_stream);

// Substitute rewritten bytecode back into cloned desc
bool SubstituteShaderBytecode(D3D12_GRAPHICS_PIPELINE_STATE_DESC* pDesc, const std::vector<std::pair<const void*, SIZE_T>>& rewritten_shaders);
bool SubstituteShaderBytecode(D3D12_COMPUTE_PIPELINE_STATE_DESC* pDesc, const std::vector<std::pair<const void*, SIZE_T>>& rewritten_shaders);
bool SubstituteShaderBytecodeInStream(std::vector<uint8_t>& stream_data, const std::vector<std::pair<const void*, SIZE_T>>& rewritten_shaders);

// Zero CachedPSO in cloned desc
void ZeroCachedPSO(D3D12_GRAPHICS_PIPELINE_STATE_DESC* pDesc);
void ZeroCachedPSO(D3D12_COMPUTE_PIPELINE_STATE_DESC* pDesc);
void ZeroCachedPSOInStream(std::vector<uint8_t>& stream_data);

// PSV0 Gate (microsecond DXBC/PSV0 parse)
enum class Psv0GateResult {
    SKIP_NON_DXIL,
    SKIP_PSV32,
    PROCEED_TO_REWRITE,
};

Psv0GateResult CheckPSV0Gate(const void* dxil_data, SIZE_T dxil_size);

// SHA-256 via bcrypt.dll
bool ComputeSHA256(const void* data, size_t size, std::string& out_hex);

// ============================================================================
// Cache API
// ============================================================================

void ShimCache_SetDisabled(bool disabled);
void ShimCache_SetMaxSizeMB(size_t mb);
void ShimCache_SetCacheDir(const std::string& dir);

bool ShimCache_Get(const std::string& sha256_16hex,
                   RewriteDecisionType& out_decision,
                   std::vector<uint8_t>& out_blob,
                   std::string& out_details);

void ShimCache_Put(const std::string& sha256_16hex,
                   RewriteDecisionType decision,
                   const std::vector<uint8_t>& blob,
                   const std::string& details);

// ============================================================================
// Rewriter API
// ============================================================================

bool InitializeRewriter();

struct RewriteResult {
    bool success = false;
    RewriteDecisionType decision = RewriteDecisionType::ERR_DXC;
    std::vector<uint8_t> rewritten_blob;
    std::string sha256_16hex;
    std::string details;
};

RewriteResult RewriteDXIL(const void* dxil_data, SIZE_T dxil_size);

// ============================================================================
// Log API
// ============================================================================

#if defined(OSB_SHIM_EXPORTS)
#define OSB_SHIM_API __declspec(dllexport)
#else
#define OSB_SHIM_API __declspec(dllimport)
#endif

extern "C" OSB_SHIM_API void InitializeShimLogFromEnv();

// ============================================================================
// Exported ShimLog instance
// ============================================================================

class ShimLog {
public:
    void SetLogFile(const char* path);
    void Log(const RewriteDecision& decision);
    void LogOnce(const char* msg);

private:
    mutable std::mutex mutex_;
    FILE* log_file_ = nullptr;
    bool logged_dxc_missing_ = false;
    std::set<std::string> logged_once_msgs_;   // makes LogOnce actually once
};

extern ShimLog g_shim_log;
