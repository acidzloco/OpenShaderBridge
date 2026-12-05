#include "dxil_rewriter.hpp"
#include <cstring>

namespace dxil {

// WaveRewriter - combines deny-list scan + rewrite
// This is a helper class that encapsulates the B2 + B3 steps

struct WaveRewriter {
    DxilRewriter& rewriter_;

    explicit WaveRewriter(DxilRewriter& rewriter) : rewriter_(rewriter) {}

    // Step B2: Scan for unsafe wave ops (fail closed)
    WaveOpScanResult Scan(const std::vector<uint8_t>& dxil_container) {
        return rewriter_.ScanForUnsafeWaveOps(dxil_container);
    }

    // Step B3: Rewrite WaveSize 64 -> 32 in PSV0 + metadata, then re-validate
    ValidationResult Rewrite(std::vector<uint8_t> dxil_container) {
        return rewriter_.RewriteWaveSizeInMemory(std::move(dxil_container));
    }

    // Full pipeline: scan -> if clean, rewrite
    ValidationResult ScanAndRewrite(std::vector<uint8_t> dxil_container) {
        // Scan needs a span, but we keep the vector alive
        WaveOpScanResult scan = Scan(dxil_container);
        if (scan.has_unsafe_wave_ops) {
            ValidationResult result;
            result.result = RewriteResult::UnsupportedWaveOp;
            result.error_message = "Unsafe wave ops detected: ";
            for (const auto& op : scan.unsafe_ops_found) {
                result.error_message += op + " ";
            }
            return result;
        }
        return Rewrite(std::move(dxil_container));
    }
};

} // namespace dxil