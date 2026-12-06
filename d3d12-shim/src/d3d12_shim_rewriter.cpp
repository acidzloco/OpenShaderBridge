// OpenShaderBridge Layer 2: DXIL Rewriter Wrapper
#include "d3d12_shim.hpp"
#include <dxil_rewriter.hpp>
#include <mutex>
#include <string>
#include <vector>
#include <chrono>
#include <span>
#include <filesystem>

// Avoid namespace pollution - use dxil:: prefix explicitly

// ============================================================================
// DXIL Rewriter Wrapper (holds DXC COM objects, thread-safe)
// ============================================================================

static std::string GetShimDirectory() {
    wchar_t path[MAX_PATH];
    HMODULE hMod = g_hSelfModule;

    // If g_hSelfModule not set yet, try to get it from this function's address
    if (!hMod) {
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&GetShimDirectory), &hMod);
    }

    if (hMod && GetModuleFileNameW(hMod, path, MAX_PATH) > 0) {
        wchar_t* last_slash = wcsrchr(path, L'\\');
        if (last_slash) *last_slash = L'\0';

        // Convert to UTF-8 string
        int len = WideCharToMultiByte(CP_UTF8, 0, path, -1, nullptr, 0, nullptr, nullptr);
        if (len > 0) {
            std::string result(len - 1, '\0');
            WideCharToMultiByte(CP_UTF8, 0, path, -1, result.data(), len, nullptr, nullptr);
            return result;
        }
    }
    return "";
}

static std::string ResolveDxcDllPath(const char* dll_name) {
    // 1. Check OSB_DXC_DIR environment variable
    char env_dir[MAX_PATH];
    if (GetEnvironmentVariableA("OSB_DXC_DIR", env_dir, MAX_PATH) > 0) {
        std::string path = env_dir;
        if (!path.empty() && path.back() != '\\' && path.back() != '/') {
            path += "\\";
        }
        path += dll_name;
        if (GetFileAttributesA(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
            return path;
        }
    }

    // 2. Check shim directory (where d3d12.dll shim lives)
    std::string shim_dir = GetShimDirectory();
    if (!shim_dir.empty()) {
        std::string path = shim_dir + "\\" + dll_name;
        if (GetFileAttributesA(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
            return path;
        }
    }

    // 3. Fallback to Windows SDK default location
    std::string sdk_path = "C:/Program Files (x86)/Windows Kits/10/bin/10.0.26100.0/x64/";
    sdk_path += dll_name;
    return sdk_path;
}

class DxilRewriterWrapper {
public:
    DxilRewriterWrapper() : initialized_(false) {}

    bool Initialize() {
        std::lock_guard<std::mutex> lock(init_mutex_);
        if (initialized_) return true;

        dxil::RewriteOptions opts;
        opts.target_wave_size = kTargetWaveSize;
        opts.enable_deny_list = true;

        // Resolve DXC DLL paths: OSB_DXC_DIR -> shim_dir -> Windows SDK
        opts.dxcompiler_dll_path = ResolveDxcDllPath("dxcompiler.dll");
        opts.dxil_dll_path = ResolveDxcDllPath("dxil.dll");

        rewriter_ = std::make_unique<dxil::DxilRewriter>(opts);

        // Initialize - Initialize() returns dxil::RewriteResult
        auto init_result = rewriter_->Initialize();

        if (init_result != dxil::RewriteResult::Success) {
            rewriter_.reset();
            return false;
        }

        initialized_ = true;
        return true;
    }

    // Rewrite WaveSize 64->32 in memory
    // Returns the public RewriteResult struct from d3d12_shim.hpp
    RewriteResult Rewrite(const void* dxil_data, SIZE_T dxil_size) {
        RewriteResult result;

        if (!ComputeSHA256(dxil_data, dxil_size, result.sha256_16hex)) {
            result.decision = RewriteDecisionType::ERR_DXC;
            result.details = "SHA256 failed";
            return result;
        }

        // Fast path: PSV0 gate
        auto psv0_result = CheckPSV0Gate(dxil_data, dxil_size);

        if (psv0_result == Psv0GateResult::SKIP_NON_DXIL) {
            result.decision = RewriteDecisionType::SKIP_NON_DXIL;
            return result;
        }
        if (psv0_result == Psv0GateResult::SKIP_PSV32) {
            result.decision = RewriteDecisionType::SKIP_PSV32;
            return result;
        }

        // Check cache first (done by caller)
        // Proceed to rewrite

        std::lock_guard<std::mutex> lock(rewrite_mutex_);  // DXC COM objects not reentrant

        if (!initialized_ && !Initialize()) {
            result.decision = RewriteDecisionType::ERR_DXC;
            result.details = "Rewriter init failed";
            return result;
        }

        // Use the rewriter's in-memory rewrite (takes vector<uint8_t>)
        std::vector<uint8_t> dxil_vec(static_cast<const uint8_t*>(dxil_data),
                                       static_cast<const uint8_t*>(dxil_data) + dxil_size);
        dxil::ValidationResult vr = rewriter_->RewriteWaveSizeInMemory(std::move(dxil_vec));

        if (vr.result != dxil::RewriteResult::Success) {
            // CRITICAL: Branch on vr.result FIRST (ValVerNewer, NoOpAlreadyCompatible, etc.) before
            // checking wave_size_outcome which defaults to NoWaveSizeTag and would mask them
            if (vr.result == dxil::RewriteResult::ValVerNewer) {
                result.decision = RewriteDecisionType::ERR_VALVER_NEWER;
                result.details = vr.error_message.empty() ? "Validator version newer than baseline" : vr.error_message;
            } else if (vr.result == dxil::RewriteResult::NoOpAlreadyCompatible) {
                result.decision = RewriteDecisionType::SKIP_PSV32;
                result.details = "already compatible (rewriter no-op)";
            } else if (vr.result == dxil::RewriteResult::NoWaveSizeTag) {
                result.decision = RewriteDecisionType::NO_TAG;
                result.details = "No WaveSize metadata found";
            } else if (vr.result == dxil::RewriteResult::WrongShape) {
                result.decision = RewriteDecisionType::WRONG_SHAPE;
                result.details = "Wrong WaveSize metadata shape";
            } else {
                // Check for unsafe wave ops as secondary
                dxil::WaveOpScanResult scan_result = rewriter_->ScanForUnsafeWaveOps(
                    std::span<const uint8_t>(static_cast<const uint8_t*>(dxil_data), dxil_size));

                if (scan_result.has_unsafe_wave_ops) {
                    result.decision = RewriteDecisionType::REFUSED_WAVEOP;
                    result.details = "Unsafe wave ops: " + scan_result.unsafe_ops_found.front();
                } else {
                    result.decision = RewriteDecisionType::ERR_DXC;
                    result.details = vr.error_message.empty() ? "Rewrite failed" : vr.error_message;
                }
            }
            return result;
        }

        // Successful rewrite - vr.validated_blob contains the rewritten container
        result.rewritten_blob = std::move(vr.validated_blob);
        result.success = true;
        result.decision = RewriteDecisionType::REWRITTEN;
        return result;
    }

    bool IsInitialized() const { return initialized_; }

private:
    mutable std::mutex init_mutex_;
    mutable std::mutex rewrite_mutex_;  // Protects entire DXC pipeline
    std::unique_ptr<dxil::DxilRewriter> rewriter_;
    bool initialized_;
};

// Global rewriter instance - immortal heap allocation to avoid DLL-detach crash
static DxilRewriterWrapper* g_rewriter = nullptr;
static std::once_flag g_rewriter_init_flag;

// ============================================================================
// Public API
// ============================================================================

bool InitializeRewriter() {
    std::call_once(g_rewriter_init_flag, []() {
        g_rewriter = new DxilRewriterWrapper();
    });
    return g_rewriter->Initialize();
}

// The public API return type is declared in d3d12_shim.hpp
RewriteResult RewriteDXIL(const void* dxil_data, SIZE_T dxil_size) {
    // Ensure rewriter is initialized (lazy init)
    std::call_once(g_rewriter_init_flag, []() {
        g_rewriter = new DxilRewriterWrapper();
    });
    return g_rewriter->Rewrite(dxil_data, dxil_size);
}