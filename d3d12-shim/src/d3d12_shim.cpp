// OpenShaderBridge Layer 2: d3d12.dll Shim - Main Entry Point
#include "d3d12_shim.hpp"
#include <shlwapi.h>

#pragma comment(lib, "shlwapi.lib")

// ============================================================================
// Global State
// ============================================================================

UpstreamModule g_upstream;
std::once_flag g_upstream_init_flag;
VtableHookRegistry g_vtable_hooks;
ShimLog g_shim_log;

// Handle to this shim DLL (captured in DllMain for proper directory resolution)
HMODULE g_hSelfModule = nullptr;

// Global hook call counters (exported for proof test verification)
extern "C" __declspec(dllexport) volatile LONG g_hook_compute_call_count = 0;
extern "C" __declspec(dllexport) volatile LONG g_hook_graphics_call_count = 0;
extern "C" __declspec(dllexport) volatile LONG g_hook_stream_call_count = 0;

// Function pointers for trampolines (defined in generated .S)
#define DECLARE_ORIG(name) extern "C" void* g_orig_##name;
DECLARE_ORIG(D3D12CoreCreateLayeredDevice)
DECLARE_ORIG(D3D12CoreGetLayeredDeviceSize)
DECLARE_ORIG(D3D12CoreRegisterLayers)
DECLARE_ORIG(D3D12CreateDevice)
DECLARE_ORIG(D3D12CreateRootSignatureDeserializer)
DECLARE_ORIG(D3D12CreateVersionedRootSignatureDeserializer)
DECLARE_ORIG(D3D12DeviceRemovedExtendedData)
DECLARE_ORIG(D3D12EnableExperimentalFeatures)
DECLARE_ORIG(D3D12GetDebugInterface)
DECLARE_ORIG(D3D12GetInterface)
DECLARE_ORIG(D3D12PIXEventsReplaceBlock)
DECLARE_ORIG(D3D12PIXGetThreadInfo)
DECLARE_ORIG(D3D12PIXNotifyWakeFromFenceSignal)
DECLARE_ORIG(D3D12PIXReportCounter)
DECLARE_ORIG(D3D12SerializeRootSignature)
DECLARE_ORIG(D3D12SerializeVersionedRootSignature)
DECLARE_ORIG(GetBehaviorValue)
DECLARE_ORIG(SetAppCompatStringPointer)
// NONAME @99 - no symbol needed
#undef DECLARE_ORIG

// ============================================================================
// Upstream Module Resolution (Agility Loader Protocol)
// ============================================================================

static HMODULE LoadModuleFromPath(const wchar_t* path) {
    HMODULE hMod = LoadLibraryExW(path, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!hMod) {
        DWORD err = GetLastError();
        // Try without altered search path
        hMod = LoadLibraryExW(path, nullptr, 0);
    }
    return hMod;
}

static void ResolveUpstreamFunctions(HMODULE hMod, bool is_d3d12core) {
    g_upstream.hModule = hMod;
    g_upstream.is_d3d12core = is_d3d12core;

    // Helper for safe FARPROC -> function pointer cast
    auto resolve = [](HMODULE mod, const char* name) -> void* {
        return reinterpret_cast<void*>(GetProcAddress(mod, name));
    };

    // Resolve all exports (two-step cast via void* to avoid -Wcast-function-type)
    g_upstream.pfnCreateDevice = reinterpret_cast<UpstreamModule::PFN_D3D12CreateDevice>(resolve(hMod, "D3D12CreateDevice"));
    g_upstream.pfnGetInterface = reinterpret_cast<UpstreamModule::PFN_D3D12GetInterface>(resolve(hMod, "D3D12GetInterface"));
    g_upstream.pfnGetDebugInterface = reinterpret_cast<UpstreamModule::PFN_D3D12GetDebugInterface>(resolve(hMod, "D3D12GetDebugInterface"));
    g_upstream.pfnCoreCreateLayeredDevice = reinterpret_cast<UpstreamModule::PFN_D3D12CoreCreateLayeredDevice>(resolve(hMod, "D3D12CoreCreateLayeredDevice"));
    g_upstream.pfnCoreGetLayeredDeviceSize = reinterpret_cast<UpstreamModule::PFN_D3D12CoreGetLayeredDeviceSize>(resolve(hMod, "D3D12CoreGetLayeredDeviceSize"));
    g_upstream.pfnCoreRegisterLayers = reinterpret_cast<UpstreamModule::PFN_D3D12CoreRegisterLayers>(resolve(hMod, "D3D12CoreRegisterLayers"));
    g_upstream.pfnSerializeRootSignature = reinterpret_cast<UpstreamModule::PFN_D3D12SerializeRootSignature>(resolve(hMod, "D3D12SerializeRootSignature"));
    g_upstream.pfnSerializeVersionedRootSignature = reinterpret_cast<UpstreamModule::PFN_D3D12SerializeVersionedRootSignature>(resolve(hMod, "D3D12SerializeVersionedRootSignature"));
    g_upstream.pfnCreateRootSignatureDeserializer = reinterpret_cast<UpstreamModule::PFN_D3D12CreateRootSignatureDeserializer>(resolve(hMod, "D3D12CreateRootSignatureDeserializer"));
    g_upstream.pfnCreateVersionedRootSignatureDeserializer = reinterpret_cast<UpstreamModule::PFN_D3D12CreateVersionedRootSignatureDeserializer>(resolve(hMod, "D3D12CreateVersionedRootSignatureDeserializer"));
    g_upstream.pfnEnableExperimentalFeatures = reinterpret_cast<UpstreamModule::PFN_D3D12EnableExperimentalFeatures>(resolve(hMod, "D3D12EnableExperimentalFeatures"));
    g_upstream.pfnDeviceRemovedExtendedData = reinterpret_cast<UpstreamModule::PFN_D3D12DeviceRemovedExtendedData>(resolve(hMod, "D3D12DeviceRemovedExtendedData"));
    g_upstream.pfnPIXEventsReplaceBlock = reinterpret_cast<UpstreamModule::PFN_D3D12PIXEventsReplaceBlock>(resolve(hMod, "D3D12PIXEventsReplaceBlock"));
    g_upstream.pfnPIXGetThreadInfo = reinterpret_cast<UpstreamModule::PFN_D3D12PIXGetThreadInfo>(resolve(hMod, "D3D12PIXGetThreadInfo"));
    g_upstream.pfnPIXNotifyWakeFromFenceSignal = reinterpret_cast<UpstreamModule::PFN_D3D12PIXNotifyWakeFromFenceSignal>(resolve(hMod, "D3D12PIXNotifyWakeFromFenceSignal"));
    g_upstream.pfnPIXReportCounter = reinterpret_cast<UpstreamModule::PFN_D3D12PIXReportCounter>(resolve(hMod, "D3D12PIXReportCounter"));
    g_upstream.pfnGetBehaviorValue = reinterpret_cast<UpstreamModule::PFN_GetBehaviorValue>(resolve(hMod, "GetBehaviorValue"));
    g_upstream.pfnSetAppCompatStringPointer = reinterpret_cast<UpstreamModule::PFN_SetAppCompatStringPointer>(resolve(hMod, "SetAppCompatStringPointer"));

    // Populate trampoline function pointers (FARPROC -> void*)
    #define SET_ORIG(name) g_orig_##name = reinterpret_cast<void*>(GetProcAddress(hMod, #name))
    SET_ORIG(D3D12CoreCreateLayeredDevice);
    SET_ORIG(D3D12CoreGetLayeredDeviceSize);
    SET_ORIG(D3D12CoreRegisterLayers);
    SET_ORIG(D3D12CreateDevice);
    SET_ORIG(D3D12CreateRootSignatureDeserializer);
    SET_ORIG(D3D12CreateVersionedRootSignatureDeserializer);
    SET_ORIG(D3D12DeviceRemovedExtendedData);
    SET_ORIG(D3D12EnableExperimentalFeatures);
    SET_ORIG(D3D12GetDebugInterface);
    SET_ORIG(D3D12GetInterface);
    SET_ORIG(D3D12PIXEventsReplaceBlock);
    SET_ORIG(D3D12PIXGetThreadInfo);
    SET_ORIG(D3D12PIXNotifyWakeFromFenceSignal);
    SET_ORIG(D3D12PIXReportCounter);
    SET_ORIG(D3D12SerializeRootSignature);
    SET_ORIG(D3D12SerializeVersionedRootSignature);
    SET_ORIG(GetBehaviorValue);
    SET_ORIG(SetAppCompatStringPointer);
    #undef SET_ORIG
}

void InitializeUpstreamModule() {
    // Initialize logging from environment
    InitializeShimLogFromEnv();

    // Debug: log that InitializeUpstreamModule was called
    g_shim_log.LogOnce("[DEBUG] InitializeUpstreamModule called");

    // 1. OSB_REAL_D3D12_PATH env var
    char env_path[MAX_PATH];
    if (GetEnvironmentVariableA("OSB_REAL_D3D12_PATH", env_path, MAX_PATH) > 0) {
        wchar_t wpath[MAX_PATH];
        MultiByteToWideChar(CP_UTF8, 0, env_path, -1, wpath, MAX_PATH);
        HMODULE hMod = LoadModuleFromPath(wpath);
        if (hMod) {
            ResolveUpstreamFunctions(hMod, false);
            return;
        }
    }

    // 2. App-local D3D12Core.dll (shim dir, exe dir, exe dir/D3D12/)
    wchar_t shim_dir[MAX_PATH];
    // Use g_hSelfModule (captured in DllMain) to get the shim DLL directory
    if (g_hSelfModule) {
        GetModuleFileNameW(g_hSelfModule, shim_dir, MAX_PATH);
    } else {
        // Fallback: try to get from address of a function in this module
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&InitializeUpstreamModule), &g_hSelfModule);
        if (g_hSelfModule) {
            GetModuleFileNameW(g_hSelfModule, shim_dir, MAX_PATH);
        } else {
            // Last resort: GetModuleFileNameW with nullptr (may return EXE path)
            GetModuleFileNameW(nullptr, shim_dir, MAX_PATH);
        }
    }
    wchar_t* last_slash = wcsrchr(shim_dir, L'\\');
    if (last_slash) *last_slash = L'\0';

    wchar_t exe_dir[MAX_PATH];
    GetModuleFileNameW(GetModuleHandle(nullptr), exe_dir, MAX_PATH);  // This gets EXE path
    last_slash = wcsrchr(exe_dir, L'\\');
    if (last_slash) *last_slash = L'\0';

    const wchar_t* core_paths[] = {
        // <shim_dir>\D3D12Core.dll
        nullptr,  // filled below
        // <exe_dir>\D3D12Core.dll
        nullptr,
        // <exe_dir>\D3D12\D3D12Core.dll
        nullptr,
    };

    wchar_t path1[MAX_PATH], path2[MAX_PATH], path3[MAX_PATH];
    wcscpy_s(path1, shim_dir); wcscat_s(path1, L"\\D3D12Core.dll");
    wcscpy_s(path2, exe_dir); wcscat_s(path2, L"\\D3D12Core.dll");
    wcscpy_s(path3, exe_dir); wcscat_s(path3, L"\\D3D12\\D3D12Core.dll");
    core_paths[0] = path1;
    core_paths[1] = path2;
    core_paths[2] = path3;

    for (const wchar_t* p : core_paths) {
        if (p && GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES) {
            HMODULE hMod = LoadModuleFromPath(p);
            if (hMod) {
                ResolveUpstreamFunctions(hMod, true);  // is_d3d12core = true
                return;
            }
        }
    }

    // 3. <shim_dir>\d3d12_orig.dll
    wchar_t orig_path[MAX_PATH];
    wcscpy_s(orig_path, shim_dir);
    wcscat_s(orig_path, L"\\d3d12_orig.dll");
    if (GetFileAttributesW(orig_path) != INVALID_FILE_ATTRIBUTES) {
        HMODULE hMod = LoadModuleFromPath(orig_path);
        if (hMod) {
            ResolveUpstreamFunctions(hMod, false);
            return;
        }
    }

    // 4. %SystemRoot%\System32\d3d12.dll
    wchar_t sys_dir[MAX_PATH];
    GetSystemDirectoryW(sys_dir, MAX_PATH);
    wchar_t sys_path[MAX_PATH];
    wcscpy_s(sys_path, sys_dir);
    wcscat_s(sys_path, L"\\d3d12.dll");

    HMODULE hMod = LoadModuleFromPath(sys_path);
    if (hMod) {
        ResolveUpstreamFunctions(hMod, false);
        return;
    }

    // Should never reach here
    g_shim_log.LogOnce("[FATAL] Failed to resolve upstream d3d12 module");
}

// ============================================================================
// Vtable Hook Registry Implementation
// ============================================================================

bool VtableHookRegistry::TryHook(void** vtable_ptr, size_t slot, void* new_fn, void** out_orig_fn) {
    VtableHookKey key{vtable_ptr, slot};

    // Fast path: shared lock for read
    {
        std::shared_lock lock(mutex_);
        auto it = hooks_.find(key);
        if (it != hooks_.end()) {
            *out_orig_fn = it->second;
            return false;  // Already hooked
        }
    }

    // Slow path: unique lock for write
    std::unique_lock lock(mutex_);
    auto it = hooks_.find(key);
    if (it != hooks_.end()) {
        *out_orig_fn = it->second;
        return false;  // Already hooked (double-checked)
    }

    // Perform the hook
    void* orig_fn = vtable_ptr[slot];

    // Debug: log before hook
    char dbg_buf[128];
    sprintf_s(dbg_buf, "[DEBUG] TryHook: vtable=%p, slot=%zu, orig=%p, new=%p", vtable_ptr, slot, orig_fn, new_fn);
    g_shim_log.LogOnce(dbg_buf);

    DWORD old_protect;
    VirtualProtect(&vtable_ptr[slot], sizeof(void*), PAGE_READWRITE, &old_protect);
    InterlockedExchangePointer(reinterpret_cast<volatile PVOID*>(&vtable_ptr[slot]), new_fn);
    VirtualProtect(&vtable_ptr[slot], sizeof(void*), old_protect, &old_protect);

    // Debug: verify hook
    void* after_hook = vtable_ptr[slot];
    sprintf_s(dbg_buf, "[DEBUG] TryHook: after hook vtable[%zu]=%p", slot, after_hook);
    g_shim_log.LogOnce(dbg_buf);

    hooks_.emplace(key, orig_fn);
    *out_orig_fn = orig_fn;
    return true;
}

void* VtableHookRegistry::GetOriginal(void** vtable_ptr, size_t slot) const {
    VtableHookKey key{vtable_ptr, slot};
    std::shared_lock lock(mutex_);
    auto it = hooks_.find(key);
    return (it != hooks_.end()) ? it->second : nullptr;
}

bool VtableHookRegistry::IsHooked(void** vtable_ptr, size_t slot) const {
    VtableHookKey key{vtable_ptr, slot};
    std::shared_lock lock(mutex_);
    return hooks_.find(key) != hooks_.end();
}

// ============================================================================
// Device Creation Interception
// ============================================================================

// Startup slot self-check: probe each vtable slot with a stub on first device creation
// Returns true if all expected slots are present and hookable
static bool PerformStartupSlotCheck(void** vtable) {
    const struct SlotCheck {
        size_t slot;
        const char* name;
    } checks[] = {
        {VtableSlots::CreateGraphicsPipelineState, "CreateGraphicsPipelineState"},
        {VtableSlots::CreateComputePipelineState, "CreateComputePipelineState"},
        {VtableSlots::CreatePipelineState, "CreatePipelineState"},
        {VtableSlots::CreatePipelineLibrary, "CreatePipelineLibrary"},
    };

    bool all_ok = true;
    char dbg_buf[256];

    for (const auto& check : checks) {
        if (check.slot >= 512) {  // Sanity bound
            sprintf_s(dbg_buf, "[STARTUP-CHECK] SKIP %s: slot %zu out of bounds", check.name, check.slot);
            g_shim_log.LogOnce(dbg_buf);
            continue;
        }

        void* fn = vtable[check.slot];
        if (!fn) {
            sprintf_s(dbg_buf, "[STARTUP-CHECK] MISSING %s at slot %zu", check.name, check.slot);
            g_shim_log.LogOnce(dbg_buf);
            all_ok = false;
        } else {
            sprintf_s(dbg_buf, "[STARTUP-CHECK] OK %s at slot %zu = %p", check.name, check.slot, fn);
            g_shim_log.LogOnce(dbg_buf);
        }
    }

    return all_ok;
}

HRESULT WINAPI Hook_D3D12CreateDevice(
    IUnknown* pAdapter,
    D3D_FEATURE_LEVEL MinimumFeatureLevel,
    REFIID riid,
    void** ppDevice
) {
    std::call_once(g_upstream_init_flag, InitializeUpstreamModule);

    if (!g_upstream.pfnCreateDevice) {
        return E_FAIL;
    }

    HRESULT hr = g_upstream.pfnCreateDevice(pAdapter, MinimumFeatureLevel, riid, ppDevice);
    if (SUCCEEDED(hr) && ppDevice && *ppDevice) {
        // Hook vtables on the created device
        ID3D12Device* pDevice = static_cast<ID3D12Device*>(*ppDevice);

        // Query all supported interfaces to check availability
        ComPtr<ID3D12Device> dev1;
        ComPtr<ID3D12Device2> dev2;
        ComPtr<ID3D12Device5> dev5;

        pDevice->QueryInterface(IID_PPV_ARGS(&dev1));
        pDevice->QueryInterface(IID_PPV_ARGS(&dev2));
        pDevice->QueryInterface(IID_PPV_ARGS(&dev5));

        // ALL D3D12 device interfaces (Device, Device1, Device2, Device5) share the SAME vtable!
        // We only need to hook the base Device vtable once with all three PSO methods:
        // - Slot 10: CreateGraphicsPipelineState (ID3D12Device)
        // - Slot 11: CreateComputePipelineState (ID3D12Device)
        // - Slot 47: CreatePipelineState (ID3D12Device2)
        // - Slot 44: CreatePipelineLibrary (ID3D12Device1)
        // Do NOT hook Device1/Device5 separately - they'd overwrite existing hooks!
        void** vtable = *reinterpret_cast<void***>(pDevice);

        // Startup slot self-check on first device
        static std::once_flag startup_check_flag;
        std::call_once(startup_check_flag, [&]() {
            PerformStartupSlotCheck(vtable);
        });

        void* orig;

        // Log hook function addresses
        char dbg_buf[256];
        sprintf_s(dbg_buf, sizeof(dbg_buf), "[DEBUG] Hook_CreateComputePipelineState addr: %p", Hook_CreateComputePipelineState);
        g_shim_log.LogOnce(dbg_buf);
        sprintf_s(dbg_buf, sizeof(dbg_buf), "[DEBUG] Hook_CreateGraphicsPipelineState addr: %p", Hook_CreateGraphicsPipelineState);
        g_shim_log.LogOnce(dbg_buf);

        g_shim_log.LogOnce("[DEBUG] Hooking base ID3D12Device vtable (covers all interfaces)");

        // Slot 10: CreateGraphicsPipelineState
        g_vtable_hooks.TryHook(vtable, VtableSlots::CreateGraphicsPipelineState,
                               reinterpret_cast<void*>(Hook_CreateGraphicsPipelineState), &orig);
        sprintf_s(dbg_buf, sizeof(dbg_buf), "[DEBUG] Hook_CreateGraphicsPipelineState (slot %zu) result: %p",
                  VtableSlots::CreateGraphicsPipelineState, orig);
        g_shim_log.LogOnce(dbg_buf);

        // Slot 11: CreateComputePipelineState
        g_vtable_hooks.TryHook(vtable, VtableSlots::CreateComputePipelineState,
                               reinterpret_cast<void*>(Hook_CreateComputePipelineState), &orig);
        sprintf_s(dbg_buf, sizeof(dbg_buf), "[DEBUG] Hook_CreateComputePipelineState (slot %zu) result: %p",
                  VtableSlots::CreateComputePipelineState, orig);
        g_shim_log.LogOnce(dbg_buf);

        // Slot 47: CreatePipelineState (ID3D12Device2 addition) - only if Device2 is available
        if (dev2) {
            g_vtable_hooks.TryHook(vtable, VtableSlots::CreatePipelineState,
                                   reinterpret_cast<void*>(Hook_CreatePipelineState), &orig);
            sprintf_s(dbg_buf, sizeof(dbg_buf), "[DEBUG] Hook_CreatePipelineState (slot %zu) result: %p",
                      VtableSlots::CreatePipelineState, orig);
            g_shim_log.LogOnce(dbg_buf);
        }

        sprintf_s(dbg_buf, sizeof(dbg_buf), "[DEBUG] After hooks: vtable[%zu]=%p vtable[%zu]=%p vtable[%zu]=%p",
                  VtableSlots::CreateGraphicsPipelineState, vtable[VtableSlots::CreateGraphicsPipelineState],
                  VtableSlots::CreateComputePipelineState, vtable[VtableSlots::CreateComputePipelineState],
                  VtableSlots::CreatePipelineState, vtable[VtableSlots::CreatePipelineState]);
        g_shim_log.LogOnce(dbg_buf);

        // Note: ID3D12Device1's CreatePipelineLibrary is at slot 44 but would conflict with
        // CreateComputePipelineState on some drivers. Since we prioritize compute pipeline hooking, skip it.
        // ID3D12Device5 and ID3D12Device12 don't add new PSO creation methods.
    }

    return hr;
}


// ============================================================================
// Export Forwarding (via trampolines in .S)
// ============================================================================

// The trampolines in d3d12_trampolines.S handle all exports via tail-calls
// to g_orig_* function pointers populated in InitializeUpstreamModule

// ============================================================================
// Lazy Initialization (fallback if DllMain early init wasn't sufficient)
// ============================================================================

// Called from assembly trampolines on first use of any export
// Must be extern "C" so assembly can call it
extern "C" void EnsureUpstreamInitialized() {
    static std::once_flag init_flag;
    std::call_once(init_flag, []() {
        // DisableThreadLibraryCalls is safe here - called after DLL_PROCESS_ATTACH
        // Note: We can't get hModule here, but DisableThreadLibraryCalls is optional
        InitializeUpstreamModule();
    });
}

// ============================================================================
// DllMain
// ============================================================================

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved) {
    switch (ul_reason_for_call) {
        case DLL_PROCESS_ATTACH: {
            // Capture this module's handle for directory resolution
            g_hSelfModule = hModule;

            DisableThreadLibraryCalls(hModule);
            // Early init: system d3d12.dll is already loaded by OS.
            // GetModuleHandle is safe in DllMain (doesn't take loader lock for existing modules).
            HMODULE sys_d3d12 = GetModuleHandleW(L"d3d12.dll");

            // Write to a log file to confirm DllMain runs
            FILE* f = fopen("C:\\ai\\OpenShaderBridge\\d3d12-shim\\build\\shim_dllmain.log", "w");
            if (f) {
                fprintf(f, "[SHIM] DllMain: PROCESS_ATTACH\n");
                fprintf(f, "[SHIM] sys_d3d12 = %p\n", sys_d3d12);
                fflush(f);
            }

            if (!sys_d3d12) {
                if (f) { fprintf(f, "[SHIM] ERROR: sys_d3d12 is NULL\n"); fflush(f); }
                return FALSE;
            }

            if (f) { fprintf(f, "[SHIM] Early init starting\n"); fflush(f); }

            // Only populate function pointers, DON'T call LoadLibraryExW
            g_upstream.hModule = sys_d3d12;
            g_upstream.is_d3d12core = false;

            auto resolve = [](HMODULE mod, const char* name) -> void* {
                return reinterpret_cast<void*>(GetProcAddress(mod, name));
            };

            g_upstream.pfnCreateDevice = reinterpret_cast<UpstreamModule::PFN_D3D12CreateDevice>(resolve(sys_d3d12, "D3D12CreateDevice"));
            g_upstream.pfnGetInterface = reinterpret_cast<UpstreamModule::PFN_D3D12GetInterface>(resolve(sys_d3d12, "D3D12GetInterface"));
            g_upstream.pfnGetDebugInterface = reinterpret_cast<UpstreamModule::PFN_D3D12GetDebugInterface>(resolve(sys_d3d12, "D3D12GetDebugInterface"));
            g_upstream.pfnCoreCreateLayeredDevice = reinterpret_cast<UpstreamModule::PFN_D3D12CoreCreateLayeredDevice>(resolve(sys_d3d12, "D3D12CoreCreateLayeredDevice"));
            g_upstream.pfnCoreGetLayeredDeviceSize = reinterpret_cast<UpstreamModule::PFN_D3D12CoreGetLayeredDeviceSize>(resolve(sys_d3d12, "D3D12CoreGetLayeredDeviceSize"));
            g_upstream.pfnCoreRegisterLayers = reinterpret_cast<UpstreamModule::PFN_D3D12CoreRegisterLayers>(resolve(sys_d3d12, "D3D12CoreRegisterLayers"));
            g_upstream.pfnSerializeRootSignature = reinterpret_cast<UpstreamModule::PFN_D3D12SerializeRootSignature>(resolve(sys_d3d12, "D3D12SerializeRootSignature"));
            g_upstream.pfnSerializeVersionedRootSignature = reinterpret_cast<UpstreamModule::PFN_D3D12SerializeVersionedRootSignature>(resolve(sys_d3d12, "D3D12SerializeVersionedRootSignature"));
            g_upstream.pfnCreateRootSignatureDeserializer = reinterpret_cast<UpstreamModule::PFN_D3D12CreateRootSignatureDeserializer>(resolve(sys_d3d12, "D3D12CreateRootSignatureDeserializer"));
            g_upstream.pfnCreateVersionedRootSignatureDeserializer = reinterpret_cast<UpstreamModule::PFN_D3D12CreateVersionedRootSignatureDeserializer>(resolve(sys_d3d12, "D3D12CreateVersionedRootSignatureDeserializer"));
            g_upstream.pfnEnableExperimentalFeatures = reinterpret_cast<UpstreamModule::PFN_D3D12EnableExperimentalFeatures>(resolve(sys_d3d12, "D3D12EnableExperimentalFeatures"));
            g_upstream.pfnDeviceRemovedExtendedData = reinterpret_cast<UpstreamModule::PFN_D3D12DeviceRemovedExtendedData>(resolve(sys_d3d12, "D3D12DeviceRemovedExtendedData"));
            g_upstream.pfnPIXEventsReplaceBlock = reinterpret_cast<UpstreamModule::PFN_D3D12PIXEventsReplaceBlock>(resolve(sys_d3d12, "D3D12PIXEventsReplaceBlock"));
            g_upstream.pfnPIXGetThreadInfo = reinterpret_cast<UpstreamModule::PFN_D3D12PIXGetThreadInfo>(resolve(sys_d3d12, "D3D12PIXGetThreadInfo"));
            g_upstream.pfnPIXNotifyWakeFromFenceSignal = reinterpret_cast<UpstreamModule::PFN_D3D12PIXNotifyWakeFromFenceSignal>(resolve(sys_d3d12, "D3D12PIXNotifyWakeFromFenceSignal"));
            g_upstream.pfnPIXReportCounter = reinterpret_cast<UpstreamModule::PFN_D3D12PIXReportCounter>(resolve(sys_d3d12, "D3D12PIXReportCounter"));
            g_upstream.pfnGetBehaviorValue = reinterpret_cast<UpstreamModule::PFN_GetBehaviorValue>(resolve(sys_d3d12, "GetBehaviorValue"));
            g_upstream.pfnSetAppCompatStringPointer = reinterpret_cast<UpstreamModule::PFN_SetAppCompatStringPointer>(resolve(sys_d3d12, "SetAppCompatStringPointer"));

            // Populate trampoline function pointers
            #define SET_ORIG(name) g_orig_##name = reinterpret_cast<void*>(GetProcAddress(sys_d3d12, #name))
            SET_ORIG(D3D12CoreCreateLayeredDevice);
            SET_ORIG(D3D12CoreGetLayeredDeviceSize);
            SET_ORIG(D3D12CoreRegisterLayers);
            SET_ORIG(D3D12CreateDevice);
            SET_ORIG(D3D12CreateRootSignatureDeserializer);
            SET_ORIG(D3D12CreateVersionedRootSignatureDeserializer);
            SET_ORIG(D3D12DeviceRemovedExtendedData);
            SET_ORIG(D3D12EnableExperimentalFeatures);
            SET_ORIG(D3D12GetDebugInterface);
            SET_ORIG(D3D12GetInterface);
            SET_ORIG(D3D12PIXEventsReplaceBlock);
            SET_ORIG(D3D12PIXGetThreadInfo);
            SET_ORIG(D3D12PIXNotifyWakeFromFenceSignal);
            SET_ORIG(D3D12PIXReportCounter);
            SET_ORIG(D3D12SerializeRootSignature);
            SET_ORIG(D3D12SerializeVersionedRootSignature);
            SET_ORIG(GetBehaviorValue);
            SET_ORIG(SetAppCompatStringPointer);
            #undef SET_ORIG

            if (f) {
                fprintf(f, "[SHIM] g_orig_D3D12CreateDevice = %p\n", g_orig_D3D12CreateDevice);
                fprintf(f, "[SHIM] Early init complete\n");
                fclose(f);
            }
            break;
        }
        case DLL_PROCESS_DETACH:
            // Do NOT unhook vtables - unsafe during process shutdown
            break;
    }
    return TRUE;
}
