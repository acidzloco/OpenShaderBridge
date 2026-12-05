#include "dxil_rewriter.hpp"
#include <cstdio>
#include <vector>
#include <string>

// Test B2: Static deny-list gate
// Scans for unsafe wave ops and fails closed if found

static bool RunTest(const char* test_name, const char* input_path, dxil::DxilRewriter& rewriter, bool expect_clean) {
    printf("\n=== Test: %s ===\n", test_name);
    printf("Input: %s\n", input_path);

    FILE* f = fopen(input_path, "rb");
    if (!f) {
        printf("FAIL: Could not open input file\n");
        return false;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);

    std::vector<uint8_t> container(size);
    size_t read = fread(container.data(), 1, size, f);
    fclose(f);

    if (read != static_cast<size_t>(size)) {
        printf("FAIL: Short read\n");
        return false;
    }

    printf("Container size: %zu bytes\n", read);

    // CRITICAL: Copy container AFTER Initialize to avoid heap corruption from dxcompiler.dll
    std::vector<uint8_t> container_copy = container;

    // Scan for unsafe wave ops
    dxil::WaveOpScanResult scan = rewriter.ScanForUnsafeWaveOps(container_copy);
    printf("Scan: has_unsafe_wave_ops: %s\n", scan.has_unsafe_wave_ops ? "YES" : "NO");
    for (const auto& op : scan.unsafe_ops_found) {
        printf("  - %s\n", op.c_str());
    }

    if (expect_clean) {
        if (scan.has_unsafe_wave_ops) {
            printf("FAIL: Expected CLEAN but found unsafe ops\n");
            return false;
        }
        printf("OK: Scan CLEAN as expected\n");

        // Rewrite should succeed or be no-op (NoWaveSizeTag is OK for already-clean containers)
        dxil::ValidationResult result = rewriter.RewriteWaveSizeInMemory(std::move(container_copy));
        if (result.result != dxil::RewriteResult::Success && result.result != dxil::RewriteResult::NoWaveSizeTag) {
            printf("FAIL: Rewrite failed: %d - %s\n", static_cast<int>(result.result), result.error_message.c_str());
            return false;
        }
        if (result.result == dxil::RewriteResult::NoWaveSizeTag) {
            printf("OK: No WaveSize tag to rewrite (already clean)\n");
        } else {
            printf("OK: Rewrite succeeded\n");
        }
        return true;
    } else {
        // Expect unsafe - deny-list should reject
        if (!scan.has_unsafe_wave_ops) {
            printf("FAIL: Expected UNSAFE but scan was CLEAN\n");
            return false;
        }
        printf("OK: Scan UNSAFE as expected\n");

        // Rewrite should fail with UnsupportedWaveOp
        dxil::ValidationResult result = rewriter.RewriteWaveSizeInMemory(std::move(container_copy));
        if (result.result != dxil::RewriteResult::UnsupportedWaveOp) {
            printf("FAIL: Expected UnsupportedWaveOp, got %d - %s\n", static_cast<int>(result.result), result.error_message.c_str());
            return false;
        }
        printf("OK: Deny-list correctly rejected with UnsupportedWaveOp\n");
        return true;
    }
}

int main(int argc, char* argv[]) {
    const char* dxil_dll_path = argc > 1 ? argv[1] : "C:/Program Files (x86)/Windows Kits/10/bin/10.0.26100.0/x64/dxil.dll";

    printf("=== OpenShaderBridge dxil-rewriter B2: Deny-List Gate ===\n");

    // Create rewriter with deny-list enabled
    dxil::RewriteOptions opts;
    opts.dxil_dll_path = dxil_dll_path;
    opts.enable_deny_list = true;
    dxil::DxilRewriter rewriter(opts);

    dxil::RewriteResult init_result = rewriter.Initialize();
    if (init_result != dxil::RewriteResult::Success) {
        printf("FAIL: Initialize failed with code %d\n", static_cast<int>(init_result));
        return 1;
    }
    printf("OK: Initialized\n");

    bool all_passed = true;

    // Test 1: Clean container (wave64_uav_test.dxil) - should pass deny-list and rewrite
    all_passed &= RunTest("CLEAN wave64_uav_test.dxil", "test/fixtures/wave64_uav_test.dxil", rewriter, true);

    // Test 2: Unsafe container (wave64_unsafe_test.dxil) - should be rejected by deny-list
    all_passed &= RunTest("UNSAFE wave64_unsafe_test.dxil", "test/fixtures/wave64_unsafe_test.dxil", rewriter, false);

    // Test 3: wave32.dxil - should pass deny-list (no WaveSize tag to rewrite)
    all_passed &= RunTest("CLEAN simple_wave32.dxil", "test/fixtures/simple_wave32.dxil", rewriter, true);

    if (all_passed) {
        printf("\n=== B2 PASSED ===\n");
        return 0;
    } else {
        printf("\n=== B2 FAILED ===\n");
        return 1;
    }
}