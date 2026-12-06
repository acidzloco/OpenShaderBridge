// OpenShaderBridge Layer 2: Structured Diagnostics Log
#include "d3d12_shim.hpp"
#include <share.h>
#include <chrono>
#include <mutex>
#include <cstdio>

void ShimLog::SetLogFile(const char* path) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (log_file_) {
        fclose(log_file_);
        log_file_ = nullptr;
    }
    if (path && path[0]) {
        // Shared so the log can be tailed while a game is running (fopen_s denies readers).
        log_file_ = _fsopen(path, "a", _SH_DENYNO);
    }
}

void ShimLog::Log(const RewriteDecision& decision) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!log_file_) return;

    auto now = std::chrono::system_clock::now();
    auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
    auto now_s = now_ms / 1000;
    auto ms = now_ms % 1000;

    time_t t = static_cast<time_t>(now_s);
    tm tm_buf;
    localtime_s(&tm_buf, &t);

    char ts[32];
    strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tm_buf);

    const char* decision_str = "UNKNOWN";
    switch (decision.type) {
        case RewriteDecisionType::REWRITTEN: decision_str = "REWRITTEN"; break;
        case RewriteDecisionType::CACHE_HIT: decision_str = "CACHE_HIT"; break;
        case RewriteDecisionType::REFUSED_WAVEOP: decision_str = "REFUSED_WAVEOP"; break;
        case RewriteDecisionType::ERR_VALVER_NEWER: decision_str = "ERR_VALVER_NEWER"; break;
        case RewriteDecisionType::NO_TAG: decision_str = "NO_TAG"; break;
        case RewriteDecisionType::WRONG_SHAPE: decision_str = "WRONG_SHAPE"; break;
        case RewriteDecisionType::SKIP_NON_DXIL: decision_str = "SKIP_NON_DXIL"; break;
        case RewriteDecisionType::SKIP_PSV32: decision_str = "SKIP_PSV32"; break;
        case RewriteDecisionType::ERR_DXC: decision_str = "ERR_DXC"; break;
        case RewriteDecisionType::FAST_PATH_OK: decision_str = "FAST_PATH_OK"; break;
        case RewriteDecisionType::FAST_PATH_OTHER_ERR: decision_str = "FAST_PATH_OTHER_ERR"; break;
    }

    // Determine API name from decision details or context
    const char* api_name = "unknown";
    if (decision.details.find("CreateGraphicsPSO") != std::string::npos) {
        api_name = "CreateGraphicsPSO";
    } else if (decision.details.find("CreateComputePSO") != std::string::npos) {
        api_name = "CreateComputePSO";
    } else if (decision.details.find("CreatePSOStream") != std::string::npos) {
        api_name = "CreatePSOStream";
    } else if (decision.type == RewriteDecisionType::FAST_PATH_OK ||
               decision.type == RewriteDecisionType::FAST_PATH_OTHER_ERR) {
        // Check original HR context
        api_name = "PSO";
    } else if (decision.details.find("CACHE_HIT") != std::string::npos) {
        // Try to infer from existing decision type (checked last since details may contain "CACHE_HIT (CreateComputePSO)")
        if (decision.type == RewriteDecisionType::CACHE_HIT) {
            api_name = "PSO";
        }
    }

    fprintf(log_file_, "[%s.%03lld] [tid=%lu] [api=%s] sha256=%s decision=%s orig_hr=0x%08lx retry_hr=0x%08lx us=%llu %s\n",
            ts, ms, GetCurrentThreadId(),
            api_name,
            decision.sha256_16hex.c_str(),
            decision_str,
            static_cast<unsigned long>(decision.orig_hr),
            static_cast<unsigned long>(decision.retry_hr),
            static_cast<unsigned long long>(decision.elapsed_us),
            decision.details.empty() ? "" : decision.details.c_str());
    fflush(log_file_);
}

void ShimLog::LogOnce(const char* msg) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!log_file_ || !msg) return;
    // One line per distinct message per process, not one per call: a shipping game creates
    // thousands of PSOs and the hook-entry chatter otherwise dominates the log.
    if (!logged_once_msgs_.insert(msg).second) return;
    fprintf(log_file_, "%s\n", msg);
    fflush(log_file_);
}

// ============================================================================
// Environment-based log initialization
// ============================================================================

extern "C" OSB_SHIM_API void InitializeShimLogFromEnv() {
    char log_path[MAX_PATH];
    if (GetEnvironmentVariableA("OSB_SHIM_LOG", log_path, MAX_PATH) > 0) {
        g_shim_log.SetLogFile(log_path);
    }

    char cache_disable[16];
    if (GetEnvironmentVariableA("OSB_CACHE_DISABLE", cache_disable, 16) > 0) {
        if (strcmp(cache_disable, "1") == 0 || strcmp(cache_disable, "true") == 0) {
            ShimCache_SetDisabled(true);
        }
    }

    char cache_max_mb[32];
    if (GetEnvironmentVariableA("OSB_CACHE_MAX_MB", cache_max_mb, 32) > 0) {
        int mb = atoi(cache_max_mb);
        if (mb > 0) ShimCache_SetMaxSizeMB(static_cast<size_t>(mb));
    }

    char cache_dir[MAX_PATH];
    if (GetEnvironmentVariableA("OSB_CACHE_DIR", cache_dir, MAX_PATH) > 0) {
        ShimCache_SetCacheDir(cache_dir);
    }

    char bypass_lib[16];
    if (GetEnvironmentVariableA("OSB_BYPASS_PSO_LIBRARY", bypass_lib, 16) > 0) {
        // Handled in Hook_CreatePipelineLibrary
    }
}
