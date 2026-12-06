// OpenShaderBridge Layer 2: PSO Hook Implementations
#include "d3d12_shim.hpp"
#include <chrono>

// ============================================================================
// Common Rewrite Logic
// ============================================================================

struct RewriteContext {
    std::vector<std::pair<const void*, SIZE_T>> original_shaders;
    std::vector<std::vector<uint8_t>> rewritten_blobs;  // Own the rewritten data
    std::vector<std::pair<const void*, SIZE_T>> rewritten_shader_ptrs;  // Pointers into rewritten_blobs
    bool any_changed = false;
    std::string combined_sha256;
    RewriteDecision decision;
    uint64_t start_time = 0;
};

static void StartTiming(RewriteContext& ctx) {
    ctx.start_time = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::high_resolution_clock::now().time_since_epoch()).count();
}

static uint64_t EndTiming(RewriteContext& ctx) {
    uint64_t end = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::high_resolution_clock::now().time_since_epoch()).count();
    return end - ctx.start_time;
}

static bool TryRewriteShaders(RewriteContext& ctx) {
    ctx.any_changed = false;
    ctx.rewritten_blobs.clear();
    ctx.rewritten_shader_ptrs.clear();

    for (const auto& shader : ctx.original_shaders) {
        auto result = RewriteDXIL(shader.first, shader.second);

        if (result.success) {
            // Store the rewritten blob to keep it alive
            ctx.rewritten_blobs.push_back(std::move(result.rewritten_blob));
            // Point to the stored blob
            const auto& stored_blob = ctx.rewritten_blobs.back();
            ctx.rewritten_shader_ptrs.push_back({stored_blob.data(), stored_blob.size()});
            ctx.any_changed = true;
            ctx.decision.type = result.decision;
            ctx.decision.sha256_16hex = result.sha256_16hex;
            ctx.decision.details = result.details;
        } else {
            // Failed to rewrite - keep original
            ctx.rewritten_shader_ptrs.push_back(shader);
            ctx.decision.type = result.decision;
            ctx.decision.sha256_16hex = result.sha256_16hex;
            ctx.decision.details = result.details;
            if (result.decision != RewriteDecisionType::SKIP_NON_DXIL &&
                result.decision != RewriteDecisionType::SKIP_PSV32) {
                // This shader blocked the rewrite
                return false;
            }
        }
    }

    return true;
}

static HRESULT RetryWithRewrittenShaders(
    ID3D12Device* pDevice,
    const D3D12_GRAPHICS_PIPELINE_STATE_DESC* pOriginalDesc,
    const std::vector<uint8_t>& cloned_desc,
    const std::vector<std::pair<const void*, SIZE_T>>& rewritten_shaders,
    REFIID riid,
    void** ppPipelineState
) {
    // Substitute shaders in cloned desc
    D3D12_GRAPHICS_PIPELINE_STATE_DESC* pDesc =
        const_cast<D3D12_GRAPHICS_PIPELINE_STATE_DESC*>(reinterpret_cast<const D3D12_GRAPHICS_PIPELINE_STATE_DESC*>(cloned_desc.data()));

    ZeroCachedPSO(pDesc);
    SubstituteShaderBytecode(pDesc, rewritten_shaders);

    // Get original CreateGraphicsPipelineState from vtable
    void** vtable = *reinterpret_cast<void***>(pDevice);
    void* orig_fn = g_vtable_hooks.GetOriginal(vtable, VtableSlots::CreateGraphicsPipelineState);
    if (!orig_fn) return E_FAIL;

    using PFN_CreateGraphicsPipelineState = HRESULT(WINAPI*)(ID3D12Device*, const D3D12_GRAPHICS_PIPELINE_STATE_DESC*, REFIID, void**);
    PFN_CreateGraphicsPipelineState orig = reinterpret_cast<PFN_CreateGraphicsPipelineState>(orig_fn);
    if (!orig) return E_FAIL;

    return orig(pDevice, pDesc, riid, ppPipelineState);
}

static HRESULT RetryWithRewrittenShaders(
    ID3D12Device* pDevice,
    const D3D12_COMPUTE_PIPELINE_STATE_DESC* pOriginalDesc,
    const std::vector<uint8_t>& cloned_desc,
    const std::vector<std::pair<const void*, SIZE_T>>& rewritten_shaders,
    REFIID riid,
    void** ppPipelineState
) {
    D3D12_COMPUTE_PIPELINE_STATE_DESC* pDesc =
        const_cast<D3D12_COMPUTE_PIPELINE_STATE_DESC*>(reinterpret_cast<const D3D12_COMPUTE_PIPELINE_STATE_DESC*>(cloned_desc.data()));

    ZeroCachedPSO(pDesc);
    SubstituteShaderBytecode(pDesc, rewritten_shaders);

    void** vtable = *reinterpret_cast<void***>(pDevice);
    void* orig_fn = g_vtable_hooks.GetOriginal(vtable, VtableSlots::CreateComputePipelineState);

    if (!orig_fn) return E_FAIL;

    using PFN_CreateComputePipelineState = HRESULT(WINAPI*)(ID3D12Device*, const D3D12_COMPUTE_PIPELINE_STATE_DESC*, REFIID, void**);
    PFN_CreateComputePipelineState orig = reinterpret_cast<PFN_CreateComputePipelineState>(orig_fn);
    if (!orig) return E_FAIL;

    return orig(pDevice, pDesc, riid, ppPipelineState);
}

static HRESULT RetryWithRewrittenShadersStream(
    ID3D12Device2* pDevice,
    const D3D12_PIPELINE_STATE_STREAM_DESC* pOriginalDesc,
    const std::vector<uint8_t>& cloned_stream,
    const std::vector<std::pair<const void*, SIZE_T>>& rewritten_shaders,
    REFIID riid,
    void** ppPipelineState
) {
    std::vector<uint8_t> stream_copy = cloned_stream;
    ZeroCachedPSOInStream(stream_copy);
    SubstituteShaderBytecodeInStream(stream_copy, rewritten_shaders);

    D3D12_PIPELINE_STATE_STREAM_DESC desc = *pOriginalDesc;
    desc.pPipelineStateSubobjectStream = stream_copy.data();
    desc.SizeInBytes = stream_copy.size();

    void** vtable = *reinterpret_cast<void***>(pDevice);
    void* orig_fn = g_vtable_hooks.GetOriginal(vtable, VtableSlots::CreatePipelineState);
    if (!orig_fn) return E_FAIL;

    using PFN_CreatePipelineState = HRESULT(WINAPI*)(ID3D12Device2*, const D3D12_PIPELINE_STATE_STREAM_DESC*, REFIID, void**);
    PFN_CreatePipelineState orig = reinterpret_cast<PFN_CreatePipelineState>(orig_fn);
    if (!orig) return E_FAIL;

    return orig(pDevice, &desc, riid, ppPipelineState);
}

// ============================================================================
// Hook: CreateGraphicsPipelineState
// ============================================================================

extern "C" HRESULT WINAPI Hook_CreateGraphicsPipelineState(
    ID3D12Device* pDevice,
    const D3D12_GRAPHICS_PIPELINE_STATE_DESC* pDesc,
    REFIID riid,
    void** ppPipelineState
) {
    InterlockedIncrement(&g_hook_graphics_call_count);

    g_shim_log.LogOnce("[OSB] Hook_CreateGraphicsPipelineState CALLED");

    void** vtable = *reinterpret_cast<void***>(pDevice);
    void* orig_fn = g_vtable_hooks.GetOriginal(vtable, VtableSlots::CreateGraphicsPipelineState);

    using PFN_CreateGraphicsPipelineState = HRESULT(WINAPI*)(ID3D12Device*, const D3D12_GRAPHICS_PIPELINE_STATE_DESC*, REFIID, void**);
    PFN_CreateGraphicsPipelineState orig = reinterpret_cast<PFN_CreateGraphicsPipelineState>(orig_fn);

    HRESULT hr = orig ? orig(pDevice, pDesc, riid, ppPipelineState) : E_FAIL;

    if (SUCCEEDED(hr) || hr != E_INVALIDARG) {
        // Fast path success or non-WaveSize error
        RewriteDecision decision;
        decision.type = SUCCEEDED(hr) ? RewriteDecisionType::FAST_PATH_OK : RewriteDecisionType::FAST_PATH_OTHER_ERR;
        decision.orig_hr = hr;
        decision.retry_hr = hr;
        decision.details = "CreateGraphicsPSO";
        g_shim_log.Log(decision);
        return hr;
    }

    // Slow path: WaveSize refusal - try rewrite
    RewriteContext ctx;
    StartTiming(ctx);

    // Clone desc
    std::vector<uint8_t> cloned = ClonePSODesc(pDesc);

    // Extract shaders
    ExtractShaderBytecode(pDesc, ctx.original_shaders);
    if (ctx.original_shaders.empty()) {
        // No shader bytecode at all (null/empty desc) - not a DXIL container, nothing to rewrite.
        ctx.decision.type = RewriteDecisionType::SKIP_NON_DXIL;
        ctx.decision.orig_hr = hr;
        ctx.decision.retry_hr = hr;
        ctx.decision.elapsed_us = EndTiming(ctx);
        ctx.decision.details = "CreateGraphicsPSO";
        g_shim_log.Log(ctx.decision);
        return hr;
    }

    // Try rewrite each shader
    bool rewrite_ok = TryRewriteShaders(ctx);

    if (!ctx.any_changed) {
        // Nothing to rewrite or all blocked
        ctx.decision.orig_hr = hr;
        ctx.decision.retry_hr = hr;
        ctx.decision.elapsed_us = EndTiming(ctx);
        ctx.decision.details = "CreateGraphicsPSO";
        g_shim_log.Log(ctx.decision);
        return hr;
    }

    // Cache positive results
    for (size_t i = 0; i < ctx.original_shaders.size(); ++i) {
        std::string sha256;
        if (ComputeSHA256(ctx.original_shaders[i].first, ctx.original_shaders[i].second, sha256)) {
            if (i < ctx.rewritten_shader_ptrs.size() &&
                ctx.rewritten_shader_ptrs[i].first != ctx.original_shaders[i].first) {
                ShimCache_Put(sha256, RewriteDecisionType::REWRITTEN,
                             std::vector<uint8_t>(
                                 static_cast<const uint8_t*>(ctx.rewritten_shader_ptrs[i].first),
                                 static_cast<const uint8_t*>(ctx.rewritten_shader_ptrs[i].first) + ctx.rewritten_shader_ptrs[i].second),
                             "CreateGraphicsPSO");
            }
        }
    }

    // Retry with rewritten shaders
    HRESULT retry_hr = RetryWithRewrittenShaders(pDevice, pDesc, cloned, ctx.rewritten_shader_ptrs, riid, ppPipelineState);

    ctx.decision.orig_hr = hr;
    ctx.decision.retry_hr = retry_hr;
    ctx.decision.elapsed_us = EndTiming(ctx);
    ctx.decision.details = "CreateGraphicsPSO";
    g_shim_log.Log(ctx.decision);

    return retry_hr;
}

// ============================================================================
// Hook: CreateComputePipelineState
// ============================================================================

extern "C" HRESULT WINAPI Hook_CreateComputePipelineState(
    ID3D12Device* pDevice,
    const D3D12_COMPUTE_PIPELINE_STATE_DESC* pDesc,
    REFIID riid,
    void** ppPipelineState
) {
    // IMMEDIATE atomic increment
    InterlockedIncrement(&g_hook_compute_call_count);

    // Log to shim log (thread-safe, mutex-protected)
    g_shim_log.LogOnce("[OSB] Hook_CreateComputePipelineState CALLED");

    void** vtable = *reinterpret_cast<void***>(pDevice);
    void* orig_fn = g_vtable_hooks.GetOriginal(vtable, VtableSlots::CreateComputePipelineState);

    using PFN_CreateComputePipelineState = HRESULT(WINAPI*)(ID3D12Device*, const D3D12_COMPUTE_PIPELINE_STATE_DESC*, REFIID, void**);
    PFN_CreateComputePipelineState orig = reinterpret_cast<PFN_CreateComputePipelineState>(orig_fn);

    HRESULT hr = orig ? orig(pDevice, pDesc, riid, ppPipelineState) : E_FAIL;

    if (SUCCEEDED(hr) || hr != E_INVALIDARG) {
        RewriteDecision decision;
        decision.type = SUCCEEDED(hr) ? RewriteDecisionType::FAST_PATH_OK : RewriteDecisionType::FAST_PATH_OTHER_ERR;
        decision.orig_hr = hr;
        decision.retry_hr = hr;
        decision.details = "CreateComputePSO";
        g_shim_log.Log(decision);
        return hr;
    }

    // E_INVALIDARG - possible WaveSize refusal, try rewrite
    RewriteContext ctx;
    StartTiming(ctx);

    std::vector<uint8_t> cloned = ClonePSODesc(pDesc);
    ExtractShaderBytecode(pDesc, ctx.original_shaders);

    if (ctx.original_shaders.empty()) {
        // No shader bytecode at all (null/empty desc) - not a DXIL container, nothing to rewrite.
        ctx.decision.type = RewriteDecisionType::SKIP_NON_DXIL;
        ctx.decision.orig_hr = hr;
        ctx.decision.retry_hr = hr;
        ctx.decision.elapsed_us = EndTiming(ctx);
        ctx.decision.details = "CreateComputePSO";
        g_shim_log.Log(ctx.decision);
        return hr;
    }

    // Check cache for each shader
    for (size_t i = 0; i < ctx.original_shaders.size(); ++i) {
        std::string sha256;
        if (ComputeSHA256(ctx.original_shaders[i].first, ctx.original_shaders[i].second, sha256)) {
            RewriteDecisionType cached_decision;
            std::vector<uint8_t> cached_blob;
            std::string cached_details;

            if (ShimCache_Get(sha256, cached_decision, cached_blob, cached_details)) {
                if (cached_decision == RewriteDecisionType::REWRITTEN ||
                    cached_decision == RewriteDecisionType::CACHE_HIT) {
                    // Use cached rewritten shader
                    ctx.rewritten_blobs.push_back(std::move(cached_blob));
                    const auto& stored_blob = ctx.rewritten_blobs.back();
                    ctx.rewritten_shader_ptrs.push_back({stored_blob.data(), stored_blob.size()});
                    ctx.any_changed = true;
                    ctx.decision.type = RewriteDecisionType::CACHE_HIT;
                    ctx.decision.sha256_16hex = sha256;
                    ctx.decision.details = "CACHE_HIT (CreateComputePSO): " + cached_details;
                    continue;
                }
            }
        }
    }

    // If all shaders were cache hits, skip rewriter
    if (ctx.any_changed && ctx.rewritten_shader_ptrs.size() == ctx.original_shaders.size()) {
        // All from cache, proceed to retry
        ctx.decision.type = RewriteDecisionType::CACHE_HIT;
    } else {
        bool rewrite_ok = TryRewriteShaders(ctx);
        // Check if all shaders ended up being rewritten (either from cache or fresh)
        if (ctx.any_changed && ctx.rewritten_shader_ptrs.size() == ctx.original_shaders.size()) {
            // Check if any came from cache
            bool any_from_cache = false;
            for (const auto& ptr : ctx.rewritten_shader_ptrs) {
                // Cache hit entries would have been set with CACHE_HIT decision
                // We track this via the details string
            }
        }
    }

    if (!ctx.any_changed) {
        ctx.decision.orig_hr = hr;
        ctx.decision.retry_hr = hr;
        ctx.decision.elapsed_us = EndTiming(ctx);
        ctx.decision.details = "CreateComputePSO";
        g_shim_log.Log(ctx.decision);
        return hr;
    }

    // Cache positive results
    for (size_t i = 0; i < ctx.original_shaders.size(); ++i) {
        std::string sha256;
        if (ComputeSHA256(ctx.original_shaders[i].first, ctx.original_shaders[i].second, sha256)) {
            if (i < ctx.rewritten_shader_ptrs.size() &&
                ctx.rewritten_shader_ptrs[i].first != ctx.original_shaders[i].first) {
                ShimCache_Put(sha256, RewriteDecisionType::REWRITTEN,
                             std::vector<uint8_t>(
                                 static_cast<const uint8_t*>(ctx.rewritten_shader_ptrs[i].first),
                                 static_cast<const uint8_t*>(ctx.rewritten_shader_ptrs[i].first) + ctx.rewritten_shader_ptrs[i].second),
                             "CreateComputePSO");
            }
        }
    }

    HRESULT retry_hr = RetryWithRewrittenShaders(pDevice, pDesc, cloned, ctx.rewritten_shader_ptrs, riid, ppPipelineState);

    ctx.decision.orig_hr = hr;
    ctx.decision.retry_hr = retry_hr;
    ctx.decision.elapsed_us = EndTiming(ctx);
    ctx.decision.details = "CreateComputePSO";
    g_shim_log.Log(ctx.decision);

    return retry_hr;
}

// ============================================================================
// Hook: CreatePipelineState (ID3D12Device2 stream)
// ============================================================================

extern "C" HRESULT WINAPI Hook_CreatePipelineState(
    ID3D12Device2* pDevice,
    const D3D12_PIPELINE_STATE_STREAM_DESC* pDesc,
    REFIID riid,
    void** ppPipelineState
) {
    InterlockedIncrement(&g_hook_stream_call_count);

    g_shim_log.LogOnce("[OSB] Hook_CreatePipelineState CALLED");

    void** vtable = *reinterpret_cast<void***>(pDevice);
    void* orig_fn = g_vtable_hooks.GetOriginal(vtable, VtableSlots::CreatePipelineState);

    using PFN_CreatePipelineState = HRESULT(WINAPI*)(ID3D12Device2*, const D3D12_PIPELINE_STATE_STREAM_DESC*, REFIID, void**);
    PFN_CreatePipelineState orig = reinterpret_cast<PFN_CreatePipelineState>(orig_fn);

    HRESULT hr = orig ? orig(pDevice, pDesc, riid, ppPipelineState) : E_FAIL;

    if (SUCCEEDED(hr) || hr != E_INVALIDARG) {
        RewriteDecision decision;
        decision.type = SUCCEEDED(hr) ? RewriteDecisionType::FAST_PATH_OK : RewriteDecisionType::FAST_PATH_OTHER_ERR;
        decision.orig_hr = hr;
        decision.retry_hr = hr;
        decision.details = "CreatePSOStream";
        g_shim_log.Log(decision);
        return hr;
    }

    RewriteContext ctx;
    StartTiming(ctx);

    std::vector<uint8_t> cloned_stream;
    ExtractShaderBytecodeFromStream(pDesc, ctx.original_shaders, cloned_stream);

    if (ctx.original_shaders.empty()) {
        // No shader bytecode at all (null/empty desc) - not a DXIL container, nothing to rewrite.
        ctx.decision.type = RewriteDecisionType::SKIP_NON_DXIL;
        ctx.decision.orig_hr = hr;
        ctx.decision.retry_hr = hr;
        ctx.decision.elapsed_us = EndTiming(ctx);
        ctx.decision.details = "CreatePSOStream";
        g_shim_log.Log(ctx.decision);
        return hr;
    }

    // Check cache for each shader (like compute hook)
    for (size_t i = 0; i < ctx.original_shaders.size(); ++i) {
        std::string sha256;
        if (ComputeSHA256(ctx.original_shaders[i].first, ctx.original_shaders[i].second, sha256)) {
            RewriteDecisionType cached_decision;
            std::vector<uint8_t> cached_blob;
            std::string cached_details;

            if (ShimCache_Get(sha256, cached_decision, cached_blob, cached_details)) {
                if (cached_decision == RewriteDecisionType::REWRITTEN ||
                    cached_decision == RewriteDecisionType::CACHE_HIT) {
                    // Use cached rewritten shader
                    ctx.rewritten_blobs.push_back(std::move(cached_blob));
                    const auto& stored_blob = ctx.rewritten_blobs.back();
                    ctx.rewritten_shader_ptrs.push_back({stored_blob.data(), stored_blob.size()});
                    ctx.any_changed = true;
                    ctx.decision.type = RewriteDecisionType::CACHE_HIT;
                    ctx.decision.sha256_16hex = sha256;
                    ctx.decision.details = "CACHE_HIT (CreatePSOStream): " + cached_details;
                    continue;
                } else if (cached_decision != RewriteDecisionType::SKIP_NON_DXIL &&
                           cached_decision != RewriteDecisionType::SKIP_PSV32) {
                    // Negative cache hit - blocked
                    ctx.decision.type = cached_decision;
                    ctx.decision.sha256_16hex = sha256;
                    ctx.decision.details = "CACHE_HIT (blocked, CreatePSOStream): " + cached_details;
                    ctx.decision.orig_hr = hr;
                    ctx.decision.retry_hr = hr;
                    ctx.decision.elapsed_us = EndTiming(ctx);
                    g_shim_log.Log(ctx.decision);
                    return hr;
                }
            }
        }
    }

    // If all shaders were cache hits, skip rewriter
    if (ctx.any_changed && ctx.rewritten_shader_ptrs.size() == ctx.original_shaders.size()) {
        // All from cache, proceed to retry
    } else {
        bool rewrite_ok = TryRewriteShaders(ctx);
    }

    if (!ctx.any_changed) {
        ctx.decision.orig_hr = hr;
        ctx.decision.retry_hr = hr;
        ctx.decision.elapsed_us = EndTiming(ctx);
        ctx.decision.details = "CreatePSOStream";
        g_shim_log.Log(ctx.decision);
        return hr;
    }

    for (size_t i = 0; i < ctx.original_shaders.size(); ++i) {
        std::string sha256;
        if (ComputeSHA256(ctx.original_shaders[i].first, ctx.original_shaders[i].second, sha256)) {
            if (i < ctx.rewritten_shader_ptrs.size() &&
                ctx.rewritten_shader_ptrs[i].first != ctx.original_shaders[i].first) {
                ShimCache_Put(sha256, RewriteDecisionType::REWRITTEN,
                             std::vector<uint8_t>(
                                 static_cast<const uint8_t*>(ctx.rewritten_shader_ptrs[i].first),
                                 static_cast<const uint8_t*>(ctx.rewritten_shader_ptrs[i].first) + ctx.rewritten_shader_ptrs[i].second),
                             "CreatePSOStream");
            }
        }
    }

    HRESULT retry_hr = RetryWithRewrittenShadersStream(pDevice, pDesc, cloned_stream, ctx.rewritten_shader_ptrs, riid, ppPipelineState);

    ctx.decision.orig_hr = hr;
    ctx.decision.retry_hr = retry_hr;
    ctx.decision.elapsed_us = EndTiming(ctx);
    ctx.decision.details = "CreatePSOStream";
    g_shim_log.Log(ctx.decision);

    return retry_hr;
}

// ============================================================================
// Hook: CreatePipelineLibrary (optional logging)
// ============================================================================

extern "C" HRESULT WINAPI Hook_CreatePipelineLibrary(
    ID3D12Device1* pDevice,
    const void* pLibraryBlob,
    SIZE_T LibraryBlobSize,
    REFIID riid,
    void** ppPipelineLibrary
) {
    // Check for bypass env
    char bypass[16];
    if (GetEnvironmentVariableA("OSB_BYPASS_PSO_LIBRARY", bypass, 16) > 0) {
        if (strcmp(bypass, "1") == 0 || strcmp(bypass, "true") == 0) {
            g_shim_log.LogOnce("[info] OSB_BYPASS_PSO_LIBRARY=1 -> returning DXGI_ERROR_UNSUPPORTED");
            return DXGI_ERROR_UNSUPPORTED;
        }
    }

    // Log if OSB_SHIM_LOG is set
    char log_path[MAX_PATH];
    if (GetEnvironmentVariableA("OSB_SHIM_LOG", log_path, MAX_PATH) > 0) {
        g_shim_log.LogOnce("[info] CreatePipelineLibrary called");
    }

    void** vtable = *reinterpret_cast<void***>(pDevice);
    void* orig_fn = g_vtable_hooks.GetOriginal(vtable, VtableSlots::CreatePipelineLibrary);

    using PFN_CreatePipelineLibrary = HRESULT(WINAPI*)(ID3D12Device1*, const void*, SIZE_T, REFIID, void**);
    PFN_CreatePipelineLibrary orig = reinterpret_cast<PFN_CreatePipelineLibrary>(orig_fn);

    return orig ? orig(pDevice, pLibraryBlob, LibraryBlobSize, riid, ppPipelineLibrary) : E_FAIL;
}

// ============================================================================
// Simple forwarding hooks for non-PSO exports
// These just forward to the upstream d3d12.dll
// Use extern "C" to prevent C++ name mangling for assembly trampolines
// ============================================================================

extern "C" HRESULT WINAPI Hook_D3D12CoreCreateLayeredDevice(
    IUnknown* pDevice,
    D3D_FEATURE_LEVEL Level,
    UINT NumLayers,
    const void* pLayerCreateConfig,
    REFIID riid,
    void** ppDevice
) {
    EnsureUpstreamInitialized();
    if (!g_upstream.pfnCoreCreateLayeredDevice) return E_FAIL;
    return g_upstream.pfnCoreCreateLayeredDevice(pDevice, Level, NumLayers, pLayerCreateConfig, riid, ppDevice);
}

extern "C" HRESULT WINAPI Hook_D3D12CoreGetLayeredDeviceSize(
    IUnknown* pDevice,
    D3D_FEATURE_LEVEL Level,
    UINT NumLayers,
    const void* pLayerCreateConfig,
    SIZE_T* pSize
) {
    EnsureUpstreamInitialized();
    if (!g_upstream.pfnCoreGetLayeredDeviceSize) return E_FAIL;
    return g_upstream.pfnCoreGetLayeredDeviceSize(pDevice, Level, NumLayers, pLayerCreateConfig, pSize);
}

extern "C" HRESULT WINAPI Hook_D3D12CoreRegisterLayers(
    UINT NumLayers,
    const void* pLayerCreateConfig,
    IUnknown** ppLayers
) {
    EnsureUpstreamInitialized();
    if (!g_upstream.pfnCoreRegisterLayers) return E_FAIL;
    return g_upstream.pfnCoreRegisterLayers(NumLayers, pLayerCreateConfig, ppLayers);
}

extern "C" HRESULT WINAPI Hook_D3D12CreateRootSignatureDeserializer(
    const void* pSrcData,
    SIZE_T SrcDataSizeInBytes,
    REFIID riid,
    void** ppRootSignatureDeserializer
) {
    EnsureUpstreamInitialized();
    if (!g_upstream.pfnCreateRootSignatureDeserializer) return E_FAIL;
    return g_upstream.pfnCreateRootSignatureDeserializer(pSrcData, SrcDataSizeInBytes, riid, ppRootSignatureDeserializer);
}

extern "C" HRESULT WINAPI Hook_D3D12CreateVersionedRootSignatureDeserializer(
    const void* pSrcData,
    SIZE_T SrcDataSizeInBytes,
    REFIID riid,
    void** ppRootSignatureDeserializer
) {
    EnsureUpstreamInitialized();
    if (!g_upstream.pfnCreateVersionedRootSignatureDeserializer) return E_FAIL;
    return g_upstream.pfnCreateVersionedRootSignatureDeserializer(pSrcData, SrcDataSizeInBytes, riid, ppRootSignatureDeserializer);
}

extern "C" HRESULT WINAPI Hook_D3D12DeviceRemovedExtendedData(
    REFIID riid,
    void** ppDeviceRemovedExtendedData
) {
    EnsureUpstreamInitialized();
    if (!g_upstream.pfnDeviceRemovedExtendedData) return E_FAIL;
    return g_upstream.pfnDeviceRemovedExtendedData(riid, ppDeviceRemovedExtendedData);
}

extern "C" HRESULT WINAPI Hook_D3D12EnableExperimentalFeatures(
    UINT NumFeatures,
    const IID* pIIDs,
    const void** pConfigurationStructs,
    UINT* pConfigurationStructSizes
) {
    EnsureUpstreamInitialized();
    if (!g_upstream.pfnEnableExperimentalFeatures) return E_FAIL;
    return g_upstream.pfnEnableExperimentalFeatures(NumFeatures, pIIDs, pConfigurationStructs, pConfigurationStructSizes);
}

extern "C" HRESULT WINAPI Hook_D3D12GetDebugInterface(
    REFIID riid,
    void** ppvDebug
) {
    EnsureUpstreamInitialized();
    if (!g_upstream.pfnGetDebugInterface) return E_FAIL;
    return g_upstream.pfnGetDebugInterface(riid, ppvDebug);
}

extern "C" HRESULT WINAPI Hook_D3D12GetInterface(
    REFCLSID rclsid,
    REFIID riid,
    void** ppv
) {
    EnsureUpstreamInitialized();
    if (!g_upstream.pfnGetInterface) return E_FAIL;
    return g_upstream.pfnGetInterface(rclsid, riid, ppv);
}

extern "C" HRESULT WINAPI Hook_D3D12PIXEventsReplaceBlock(
    UINT64 GpuVirtualAddress,
    const void* pData,
    UINT DataSize
) {
    EnsureUpstreamInitialized();
    if (!g_upstream.pfnPIXEventsReplaceBlock) return E_FAIL;
    return g_upstream.pfnPIXEventsReplaceBlock(GpuVirtualAddress, pData, DataSize);
}

extern "C" HRESULT WINAPI Hook_D3D12PIXGetThreadInfo(
    UINT32* pThreadId,
    UINT32* pContextId,
    UINT64* pGpuVirtualAddressStart,
    UINT64* pGpuVirtualAddressEnd
) {
    EnsureUpstreamInitialized();
    if (!g_upstream.pfnPIXGetThreadInfo) return E_FAIL;
    return g_upstream.pfnPIXGetThreadInfo(pThreadId, pContextId, pGpuVirtualAddressStart, pGpuVirtualAddressEnd);
}

extern "C" HRESULT WINAPI Hook_D3D12PIXNotifyWakeFromFenceSignal(
    UINT64 FenceValue
) {
    EnsureUpstreamInitialized();
    if (!g_upstream.pfnPIXNotifyWakeFromFenceSignal) return E_FAIL;
    return g_upstream.pfnPIXNotifyWakeFromFenceSignal(FenceValue);
}

extern "C" HRESULT WINAPI Hook_D3D12PIXReportCounter(
    UINT64 CounterValue
) {
    EnsureUpstreamInitialized();
    if (!g_upstream.pfnPIXReportCounter) return E_FAIL;
    return g_upstream.pfnPIXReportCounter(CounterValue);
}

extern "C" HRESULT WINAPI Hook_D3D12SerializeRootSignature(
    const D3D12_ROOT_SIGNATURE_DESC* pRootSignatureDesc,
    D3D_ROOT_SIGNATURE_VERSION Version,
    ID3DBlob** ppBlob,
    ID3DBlob** ppErrorBlob
) {
    EnsureUpstreamInitialized();
    if (!g_upstream.pfnSerializeRootSignature) return E_FAIL;
    return g_upstream.pfnSerializeRootSignature(pRootSignatureDesc, Version, ppBlob, ppErrorBlob);
}

extern "C" HRESULT WINAPI Hook_D3D12SerializeVersionedRootSignature(
    const D3D12_VERSIONED_ROOT_SIGNATURE_DESC* pRootSignatureDesc,
    ID3DBlob** ppBlob,
    ID3DBlob** ppErrorBlob
) {
    EnsureUpstreamInitialized();
    if (!g_upstream.pfnSerializeVersionedRootSignature) return E_FAIL;
    return g_upstream.pfnSerializeVersionedRootSignature(pRootSignatureDesc, ppBlob, ppErrorBlob);
}

extern "C" HRESULT WINAPI Hook_GetBehaviorValue(
    UINT32 BehaviorId,
    void* pValue,
    UINT32 ValueSize
) {
    EnsureUpstreamInitialized();
    if (!g_upstream.pfnGetBehaviorValue) return E_FAIL;
    return g_upstream.pfnGetBehaviorValue(BehaviorId, pValue, ValueSize);
}

extern "C" HRESULT WINAPI Hook_SetAppCompatStringPointer(
    const wchar_t* pString
) {
    EnsureUpstreamInitialized();
    if (!g_upstream.pfnSetAppCompatStringPointer) return E_FAIL;
    return g_upstream.pfnSetAppCompatStringPointer(pString);
}
