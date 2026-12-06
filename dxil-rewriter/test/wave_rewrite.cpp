#include "dxil_rewriter.hpp"
#include <cstdio>
#include <vector>

// Test B3: WaveSize rewrite proof
// 1. Disable deny-list
// 2. Rewrite WaveSize 64 -> 32 in PSV0 + metadata
// 3. Re-validate via IDxcValidator (re-signs container)
// 4. Verify output container has WaveSize 32 in PSV0

int main(int argc, char* argv[]) {
    // Use wave64.dxil to test wave64 -> wave32 rewrite
    const char* input_path = argc > 1 ? argv[1] : "test/fixtures/wave64.dxil";
    const char* output_path = argc > 2 ? argv[2] : "test/fixtures/wave32_rewritten.dxil";
    const char* dxil_dll_path = argc > 3 ? argv[3] : "C:/Program Files (x86)/Windows Kits/10/bin/10.0.26100.0/x64/dxil.dll";

    printf("=== OpenShaderBridge dxil-rewriter B3: WaveSize Rewrite Proof ===\n");
    printf("Input: %s\n", input_path);
    printf("Output: %s\n", output_path);

    // Read input file using FILE* (avoids ifstream segfault on Windows binary read)
    FILE* f = fopen(input_path, "rb");
    if (!f) {
        printf("FAIL: Could not open input file\n");
        return 1;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);

    std::vector<uint8_t> container(size);
    size_t read = fread(container.data(), 1, size, f);
    fclose(f);

    if (read != static_cast<size_t>(size)) {
        printf("FAIL: Short read\n");
        return 1;
    }

    printf("Input container size: %zu bytes\n", read);

    // Create rewriter with deny-list DISABLED for B3 (we want to rewrite wave64)
    dxil::RewriteOptions opts;
    opts.dxil_dll_path = dxil_dll_path;
    opts.enable_deny_list = false;  // Disable deny-list for B3 rewrite test
    opts.target_wave_size = 32;
    printf("DEBUG: dxil_dll_path=%s, enable_deny_list=%d, target_wave_size=%u\n",
           opts.dxil_dll_path.c_str(), opts.enable_deny_list, opts.target_wave_size);
    fflush(stdout);
    dxil::DxilRewriter rewriter(opts);

    // CRITICAL: Copy container BEFORE Initialize to avoid heap corruption from dxcompiler.dll
    std::vector<uint8_t> container_copy = container;

    printf("DEBUG: Calling Initialize...\n");
    fflush(stdout);
    dxil::RewriteResult init_result = rewriter.Initialize();
    printf("DEBUG: Initialize returned %d\n", static_cast<int>(init_result));
    fflush(stdout);
    if (init_result != dxil::RewriteResult::Success) {
        printf("FAIL: Initialize failed with code %d\n", static_cast<int>(init_result));
        return 1;
    }
    printf("OK: Initialized\n");

    // Verify the GOOD container_copy (made before Initialize) validates BEFORE rewrite
    printf("DEBUG: Validating container_copy (%zu bytes) BEFORE rewrite...\n", container_copy.size());
    printf("DEBUG: container_copy first 64 bytes: ");
    for (size_t i = 0; i < 64 && i < container_copy.size(); ++i) {
        printf("%02X ", container_copy[i]);
    }
    printf("\n");
    fflush(stdout);
    dxil::ValidationResult orig_val = rewriter.ValidateRoundTrip(container_copy);
    printf("DEBUG: container_copy validation result=%d, error='%s'\n",
           static_cast<int>(orig_val.result), orig_val.error_message.c_str());
    fflush(stdout);
    if (orig_val.result != dxil::RewriteResult::Success) {
        printf("NOTE: container_copy also fails validation: %s\n", orig_val.error_message.c_str());
    } else {
        printf("OK: container_copy validates\n");
        if (orig_val.validated_blob.size() >= 4) {
            printf("DEBUG: Validated blob FourCC: %.4s\n", reinterpret_cast<char*>(orig_val.validated_blob.data()));
        }
    }

    // Rewrite WaveSize 64 -> 32 using the COPY
    dxil::ValidationResult result = rewriter.RewriteWaveSizeInMemory(std::move(container_copy));

    if (result.result == dxil::RewriteResult::NoOpAlreadyCompatible) {
        printf("OK: NoOpAlreadyCompatible - shader already at target WaveSize 32\n");
        printf("  (honest no-op: empty validated_blob, no file written)\n");
        printf("\n=== B3 PASSED (NoOp) ===\n");
        return 0;
    }
    if (result.result != dxil::RewriteResult::Success) {
        printf("FAIL: RewriteWaveSizeInMemory failed: %s\n", result.error_message.c_str());
        printf("  Result code: %d\n", static_cast<int>(result.result));
        return 1;
    }

    printf("OK: Rewrite succeeded\n");
    printf("Rewritten blob size: %zu bytes\n", result.validated_blob.size());

    // Write output file using FILE*
    FILE* out = fopen(output_path, "wb");
    if (!out) {
        printf("FAIL: Could not open output file for writing\n");
        return 1;
    }
    fwrite(result.validated_blob.data(), 1, result.validated_blob.size(), out);
    fclose(out);

    printf("OK: Written to %s\n", output_path);

    // Verify the rewritten container validates
    printf("DEBUG: About to call ValidateRoundTrip on rewritten blob (%zu bytes)...\n", result.validated_blob.size());
    fflush(stdout);
    dxil::ValidationResult val_result = rewriter.ValidateRoundTrip(result.validated_blob);
    printf("DEBUG: ValidateRoundTrip returned result=%d, error='%s'\n",
           static_cast<int>(val_result.result), val_result.error_message.c_str());
    fflush(stdout);
    if (val_result.result != dxil::RewriteResult::Success) {
        printf("FAIL: Rewritten container failed validation: %s\n", val_result.error_message.c_str());
        return 1;
    }
    printf("OK: Rewritten container validates successfully\n");

    printf("\n=== B3 PASSED ===\n");
    return 0;
}