#include "dxil_rewriter.hpp"
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <fstream>
#include <iostream>

void PrintUsage(const char* prog) {
    printf("OpenShaderBridge dxil-rewriter - DXIL container WaveSize rewriter for Pascal (FL 12_1)\n\n");
    printf("Usage: %s <command> [options]\n\n", prog);
    printf("Commands:\n");
    printf("  validate <input.dxil>           - No-op validator round-trip (B1)\n");
    printf("  scan <input.dxil>               - Scan for unsafe wave ops (B2)\n");
    printf("  rewrite <input.dxil> <output.dxil>  - Rewrite WaveSize 64->32 (B3)\n");
    printf("  full <input.dxil> <output.dxil>     - Scan + rewrite (B2+B3)\n");
    printf("  disassemble <input.dxil>        - Print disassembled LLVM IR (debug)\n\n");
    printf("Options:\n");
    printf("  --dxil-dll <path>               - Path to dxil.dll (default: Windows SDK)\n");
    printf("  --dxcompiler-dll <path>         - Path to dxcompiler.dll (default: Windows SDK)\n");
    printf("  --target-wave-size <32|64>      - Target wave size (default: 32)\n");
    printf("  --enable-deny-list              - Enable deny-list gate (default: on)\n");
    printf("  --disable-deny-list             - Disable deny-list gate\n");
    printf("  --debug                         - Enable debug output\n");
    printf("  --help                          - Show this help\n");
}

struct CliOptions {
    std::string command;
    std::string input_path;
    std::string output_path;
    std::string dxil_dll_path = "C:/Program Files (x86)/Windows Kits/10/bin/10.0.26100.0/x64/dxil.dll";
    std::string dxcompiler_dll_path = "C:/Program Files (x86)/Windows Kits/10/bin/10.0.26100.0/x64/dxcompiler.dll";
    uint32_t target_wave_size = 32;
    bool enable_deny_list = true;
    bool debug = false;
};

bool ParseArgs(int argc, char* argv[], CliOptions& opts) {
    if (argc < 2) return false;

    opts.command = argv[1];

    for (int i = 2; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            return false;
        } else if (arg == "--dxil-dll" && i + 1 < argc) {
            opts.dxil_dll_path = argv[++i];
        } else if (arg == "--dxcompiler-dll" && i + 1 < argc) {
            opts.dxcompiler_dll_path = argv[++i];
        } else if (arg == "--target-wave-size" && i + 1 < argc) {
            opts.target_wave_size = static_cast<uint32_t>(std::stoi(argv[++i]));
        } else if (arg == "--enable-deny-list") {
            opts.enable_deny_list = true;
        } else if (arg == "--disable-deny-list") {
            opts.enable_deny_list = false;
        } else if (arg == "--debug") {
            opts.debug = true;
        } else if (arg[0] != '-') {
            if (opts.input_path.empty()) {
                opts.input_path = arg;
            } else if (opts.output_path.empty()) {
                opts.output_path = arg;
            }
        }
    }

    return true;
}

int RunValidate(const CliOptions& opts) {
    const char* input_path = opts.input_path.c_str();
    const char* dxil_dll_path = opts.dxil_dll_path.c_str();
    const char* dxcompiler_dll_path = opts.dxcompiler_dll_path.c_str();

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
    dxil::RewriteOptions rw_opts;
    rw_opts.dxil_dll_path = dxil_dll_path;
    rw_opts.dxcompiler_dll_path = dxcompiler_dll_path;
    rw_opts.enable_deny_list = true;
    dxil::DxilRewriter rewriter(rw_opts);

    // Initialize (loads dxcompiler.dll, creates validator)
    dxil::RewriteResult init_result = rewriter.Initialize();
    if (init_result != dxil::RewriteResult::Success) {
        printf("FAIL: Initialize failed with code %d\n", static_cast<int>(init_result));
        return 1;
    }
    printf("OK: dxcompiler.dll loaded, IDxcValidator created\n");

    // Step B1: No-op validator round-trip
    dxil::ValidationResult val_result = rewriter.ValidateRoundTrip(container);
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

int RunScan(const CliOptions& opts) {
    printf("=== dxil-rewriter: Scan (B2) ===\n");
    printf("Input: %s\n", opts.input_path.c_str());

    FILE* f = fopen(opts.input_path.c_str(), "rb");
    if (!f) {
        printf("ERROR: Could not open input file\n");
        return 1;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);

    std::vector<uint8_t> container(size);
    size_t read = fread(container.data(), 1, size, f);
    fclose(f);

    printf("Container read: %zu bytes\n", read);

    dxil::RewriteOptions rw_opts;
    rw_opts.dxil_dll_path = opts.dxil_dll_path;
    rw_opts.dxcompiler_dll_path = opts.dxcompiler_dll_path;
    rw_opts.enable_deny_list = opts.enable_deny_list;
    dxil::DxilRewriter rewriter(rw_opts);

    dxil::RewriteResult init = rewriter.Initialize();
    if (init != dxil::RewriteResult::Success) {
        printf("ERROR: Initialize failed: %d\n", static_cast<int>(init));
        return 1;
    }

    // CRITICAL: Copy container AFTER Initialize to avoid heap corruption from dxcompiler.dll
    std::vector<uint8_t> container_copy = container;

    dxil::WaveOpScanResult scan = rewriter.ScanForUnsafeWaveOps(container_copy);
    printf("Has unsafe wave ops: %s\n", scan.has_unsafe_wave_ops ? "YES" : "NO");
    for (const auto& op : scan.unsafe_ops_found) {
        printf("  - %s\n", op.c_str());
    }

    if (scan.has_unsafe_wave_ops) {
        printf("SCAN RESULT: UNSAFE (deny-list would reject)\n");
        return 1;  // Non-zero exit for unsafe
    } else {
        printf("SCAN RESULT: CLEAN\n");
        return 0;
    }
}

int RunRewrite(const CliOptions& opts) {
    printf("=== dxil-rewriter: Rewrite (B3) ===\n");
    printf("Input: %s\n", opts.input_path.c_str());
    printf("Output: %s\n", opts.output_path.c_str());
    printf("Target wave size: %u\n", opts.target_wave_size);
    printf("Deny-list: %s\n", opts.enable_deny_list ? "enabled" : "disabled");

    FILE* f = fopen(opts.input_path.c_str(), "rb");
    if (!f) {
        printf("ERROR: Could not open input file\n");
        return 1;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);

    std::vector<uint8_t> container(size);
    size_t read = fread(container.data(), 1, size, f);
    fclose(f);

    printf("Container read: %zu bytes\n", read);

    dxil::RewriteOptions rw_opts;
    rw_opts.dxil_dll_path = opts.dxil_dll_path;
    rw_opts.enable_deny_list = opts.enable_deny_list;
    rw_opts.target_wave_size = opts.target_wave_size;
    dxil::DxilRewriter rewriter(rw_opts);

    dxil::RewriteResult init = rewriter.Initialize();
    if (init != dxil::RewriteResult::Success) {
        printf("ERROR: Initialize failed: %d\n", static_cast<int>(init));
        return 1;
    }

    // CRITICAL: Copy container AFTER Initialize to avoid heap corruption from dxcompiler.dll
    std::vector<uint8_t> container_copy = container;

    dxil::ValidationResult result = rewriter.RewriteWaveSizeInMemory(std::move(container_copy));
    if (result.result == dxil::RewriteResult::NoOpAlreadyCompatible) {
        printf("OK: NoOpAlreadyCompatible - shader already at target WaveSize %u\n", opts.target_wave_size);
        printf("  (honest no-op: empty validated_blob, no file written)\n");
        printf("\n=== REWRITE PASSED (NoOp) ===\n");
        return 0;
    }
    if (result.result != dxil::RewriteResult::Success) {
        printf("ERROR: Rewrite failed: %s\n", result.error_message.c_str());
        return 1;
    }

    f = fopen(opts.output_path.c_str(), "wb");
    if (!f) {
        printf("ERROR: Could not open output file\n");
        return 1;
    }
    fwrite(result.validated_blob.data(), 1, result.validated_blob.size(), f);
    fclose(f);

    printf("SUCCESS: Rewritten container written to %s\n", opts.output_path.c_str());
    printf("Size: %zu bytes\n", result.validated_blob.size());
    return 0;
}

int RunFull(const CliOptions& opts) {
    printf("=== dxil-rewriter: Full Pipeline (B2+B3) ===\n");
    printf("Input: %s\n", opts.input_path.c_str());
    printf("Output: %s\n", opts.output_path.c_str());

    FILE* f = fopen(opts.input_path.c_str(), "rb");
    if (!f) {
        printf("ERROR: Could not open input file\n");
        return 1;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);

    std::vector<uint8_t> container(size);
    size_t read = fread(container.data(), 1, size, f);
    fclose(f);

    printf("Container read: %zu bytes\n", read);

    dxil::RewriteOptions rw_opts;
    rw_opts.dxil_dll_path = opts.dxil_dll_path;
    rw_opts.enable_deny_list = opts.enable_deny_list;
    rw_opts.target_wave_size = opts.target_wave_size;
    dxil::DxilRewriter rewriter(rw_opts);

    dxil::RewriteResult init = rewriter.Initialize();
    if (init != dxil::RewriteResult::Success) {
        printf("ERROR: Initialize failed: %d\n", static_cast<int>(init));
        return 1;
    }

    // CRITICAL: Copy container AFTER Initialize to avoid heap corruption from dxcompiler.dll
    std::vector<uint8_t> container_copy = container;

    // Step B2: Scan
    dxil::WaveOpScanResult scan = rewriter.ScanForUnsafeWaveOps(container_copy);
    printf("Scan: Has unsafe wave ops: %s\n", scan.has_unsafe_wave_ops ? "YES" : "NO");
    for (const auto& op : scan.unsafe_ops_found) {
        printf("  - %s\n", op.c_str());
    }

    if (opts.enable_deny_list && scan.has_unsafe_wave_ops) {
        printf("FAIL: Deny-list rejected (use --disable-deny-list to force rewrite)\n");
        return 1;
    }

    // Step B3: Rewrite
    dxil::ValidationResult result = rewriter.RewriteWaveSizeInMemory(std::move(container_copy));
    if (result.result == dxil::RewriteResult::NoOpAlreadyCompatible) {
        printf("OK: NoOpAlreadyCompatible - shader already at target WaveSize %u\n", opts.target_wave_size);
        printf("  (honest no-op: empty validated_blob, no file written)\n");
        printf("\n=== FULL PIPELINE PASSED (NoOp) ===\n");
        return 0;
    }
    if (result.result != dxil::RewriteResult::Success) {
        printf("ERROR: Rewrite failed: %s\n", result.error_message.c_str());
        return 1;
    }

    f = fopen(opts.output_path.c_str(), "wb");
    if (!f) {
        printf("ERROR: Could not open output file\n");
        return 1;
    }
    fwrite(result.validated_blob.data(), 1, result.validated_blob.size(), f);
    fclose(f);

    printf("SUCCESS: Full pipeline completed\n");
    printf("Output: %s (%zu bytes)\n", opts.output_path.c_str(), result.validated_blob.size());
    return 0;
}

int RunDisassemble(const CliOptions& opts) {
    printf("=== dxil-rewriter: Disassemble (Debug) ===\n");
    printf("Input: %s\n", opts.input_path.c_str());

    FILE* f = fopen(opts.input_path.c_str(), "rb");
    if (!f) {
        printf("ERROR: Could not open input file\n");
        return 1;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);

    std::vector<uint8_t> container(size);
    size_t read = fread(container.data(), 1, size, f);
    fclose(f);

    printf("Container read: %zu bytes\n", read);

    dxil::RewriteOptions rw_opts;
    rw_opts.dxil_dll_path = opts.dxil_dll_path;
    rw_opts.dxcompiler_dll_path = opts.dxcompiler_dll_path;
    rw_opts.enable_deny_list = opts.enable_deny_list;
    rw_opts.target_wave_size = opts.target_wave_size;
    dxil::DxilRewriter rewriter(rw_opts);

    dxil::RewriteResult init = rewriter.Initialize();
    if (init != dxil::RewriteResult::Success) {
        printf("ERROR: Initialize failed: %d\n", static_cast<int>(init));
        return 1;
    }

    // CRITICAL: Copy container AFTER Initialize to avoid heap corruption from dxcompiler.dll
    std::vector<uint8_t> container_copy = container;

    // Disassemble using the public API
    std::string llvm_ir = rewriter.Disassemble(container_copy);
    if (llvm_ir.empty()) {
        printf("ERROR: Disassemble failed or empty output\n");
        return 1;
    }

    printf("LLVM IR (%zu bytes):\n", llvm_ir.size());
    printf("%s\n", llvm_ir.c_str());

    return 0;
}

int main(int argc, char* argv[]) {
    CliOptions opts;
    if (!ParseArgs(argc, argv, opts)) {
        PrintUsage(argv[0]);
        return 1;
    }

    if (opts.command == "validate") {
        if (opts.input_path.empty()) {
            printf("ERROR: validate requires <input.dxil>\n");
            return 1;
        }
        return RunValidate(opts);
    } else if (opts.command == "scan") {
        if (opts.input_path.empty()) {
            printf("ERROR: scan requires <input.dxil>\n");
            return 1;
        }
        return RunScan(opts);
    } else if (opts.command == "rewrite") {
        if (opts.input_path.empty() || opts.output_path.empty()) {
            printf("ERROR: rewrite requires <input.dxil> <output.dxil>\n");
            return 1;
        }
        return RunRewrite(opts);
    } else if (opts.command == "full") {
        if (opts.input_path.empty() || opts.output_path.empty()) {
            printf("ERROR: full requires <input.dxil> <output.dxil>\n");
            return 1;
        }
        return RunFull(opts);
    } else if (opts.command == "disassemble") {
        if (opts.input_path.empty()) {
            printf("ERROR: disassemble requires <input.dxil>\n");
            return 1;
        }
        return RunDisassemble(opts);
    } else {
        printf("ERROR: Unknown command '%s'\n", opts.command.c_str());
        PrintUsage(argv[0]);
        return 1;
    }
}