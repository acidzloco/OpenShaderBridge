#include "dxil_rewriter.hpp"
#include <cstdio>
#include <vector>

// Test B1: No-op validator round-trip on wave64.dxil
// Loads dxil.dll dynamically, creates IDxcValidator, validates the container

int main(int argc, char* argv[]) {
    const char* input_path = argc > 1 ? argv[1] : "test/fixtures/wave64.dxil";
    const char* dxil_dll_path = argc > 2 ? argv[2] : "C:/Program Files (x86)/Windows Kits/10/bin/10.0.26100.0/x64/dxil.dll";

    printf("=== OpenShaderBridge dxil-rewriter B1: Validator Round-Trip ===\n");
    printf("Input: %s\n", input_path);
    printf("dxil.dll: %s\n", dxil_dll_path);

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

    printf("Container size: %zu bytes\n", read);

    // Create rewriter
    printf("Creating rewriter...\n");
    dxil::RewriteOptions opts;
    opts.dxil_dll_path = dxil_dll_path;
    opts.enable_deny_list = true;
    dxil::DxilRewriter rewriter(opts);
    printf("Rewriter created\n");

    // Initialize (loads dxcompiler.dll, creates validator)
    printf("DEBUG: dxil_dll_path=%s\n", opts.dxil_dll_path.c_str());
    printf("DEBUG: dxcompiler_dll_path=%s\n", opts.dxcompiler_dll_path.c_str());
    printf("DEBUG: Calling Initialize...\n");
    fflush(stdout);
    dxil::RewriteResult init_result = rewriter.Initialize();
    printf("DEBUG: Initialize returned %d\n", static_cast<int>(init_result));
    fflush(stdout);
    if (init_result != dxil::RewriteResult::Success) {
        printf("FAIL: Initialize failed with code %d\n", static_cast<int>(init_result));
        return 1;
    }
    printf("OK: dxcompiler.dll loaded, IDxcValidator created\n");

    // Step B1: No-op validator round-trip
    printf("DEBUG: About to call ValidateRoundTrip...\n");
    dxil::ValidationResult val_result = rewriter.ValidateRoundTrip(container);
    printf("DEBUG: ValidateRoundTrip returned result=%d\n", static_cast<int>(val_result.result));
    if (val_result.result != dxil::RewriteResult::Success) {
        printf("FAIL: ValidateRoundTrip failed: %s\n", val_result.error_message.c_str());
        return 1;
    }

    printf("OK: Validator round-trip succeeded\n");
    printf("Validated blob size: %zu bytes\n", val_result.validated_blob.size());
    printf("FourCC: %.4s\n", reinterpret_cast<char*>(val_result.validated_blob.data()));

    // Verify the validated blob is also valid (second round-trip)
    dxil::ValidationResult val_result2 = rewriter.ValidateRoundTrip(val_result.validated_blob);
    if (val_result2.result != dxil::RewriteResult::Success) {
        printf("FAIL: Second round-trip failed: %s\n", val_result2.error_message.c_str());
        return 1;
    }

    printf("OK: Second round-trip succeeded (idempotent)\n");

    // Check container type
    const dxil::ContainerHeader* hdr = reinterpret_cast<const dxil::ContainerHeader*>(container.data());
    if (hdr->fourcc == dxil::kDxilFourCC) {
        printf("Container type: DXIL\n");
    } else if (hdr->fourcc == dxil::kDxbcFourCC) {
        printf("Container type: DXBC (legacy)\n");
    }

    printf("\n=== B1 PASSED ===\n");
    return 0;
}