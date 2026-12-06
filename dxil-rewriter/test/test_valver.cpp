#include "dxil_rewriter.hpp"
#include <cstdio>
#include <cassert>

// Pure string unit test for dxil::ParseDxValVer - zero DXC dependency

int main() {
    int passed = 0, failed = 0;

    // Test 1: Indirected form: !dx.valver = !{!2}\n!2 = !{i32 1, i32 8} -> {1, 8}
    {
        const char* llvm_ir = "; ModuleID = 'test'\n"
                              "!dx.valver = !{!2}\n"
                              "!2 = !{i32 1, i32 8}\n";
        auto [maj, min] = dxil::ParseDxValVer(llvm_ir);
        if (maj == 1 && min == 8) {
            printf("PASS: indirected form -> {1, 8}\n");
            passed++;
        } else {
            printf("FAIL: indirected form -> {%u, %u} (expected {1, 8})\n", maj, min);
            failed++;
        }
    }

    // Test 2: Direct form: !dx.valver = !{i32 1, i32 8} -> {1, 8}
    {
        const char* llvm_ir = "; ModuleID = 'test'\n"
                              "!dx.valver = !{i32 1, i32 8}\n";
        auto [maj, min] = dxil::ParseDxValVer(llvm_ir);
        if (maj == 1 && min == 8) {
            printf("PASS: direct form -> {1, 8}\n");
            passed++;
        } else {
            printf("FAIL: direct form -> {%u, %u} (expected {1, 8})\n", maj, min);
            failed++;
        }
    }

    // Test 3: Synthetic newer form: !dx.valver = !{!2}\n!2 = !{i32 1, i32 9} -> {1, 9}
    // Asserting (s_maj > 1 || (s_maj == 1 && s_min > 8)) triggers ValVerNewer
    {
        const char* llvm_ir = "; ModuleID = 'test'\n"
                              "!dx.valver = !{!2}\n"
                              "!2 = !{i32 1, i32 9}\n";
        auto [maj, min] = dxil::ParseDxValVer(llvm_ir);
        bool triggers_newer = (maj > 1) || (maj == 1 && min > 8);
        if (maj == 1 && min == 9 && triggers_newer) {
            printf("PASS: synthetic newer form -> {1, 9} triggers ValVerNewer\n");
            passed++;
        } else {
            printf("FAIL: synthetic newer form -> {%u, %u}, triggers_newer=%d (expected {1, 9}, true)\n", maj, min, triggers_newer);
            failed++;
        }
    }

    // Test 4: Missing !dx.valver -> {0, 0}
    {
        const char* llvm_ir = "; ModuleID = 'test'\n"
                              "!other = !{i32 1}\n";
        auto [maj, min] = dxil::ParseDxValVer(llvm_ir);
        if (maj == 0 && min == 0) {
            printf("PASS: missing dx.valver -> {0, 0}\n");
            passed++;
        } else {
            printf("FAIL: missing dx.valver -> {%u, %u} (expected {0, 0})\n", maj, min);
            failed++;
        }
    }

    // Test 5: Malformed (no closing brace) -> {0, 0}
    {
        const char* llvm_ir = "; ModuleID = 'test'\n"
                              "!dx.valver = !{i32 1, i32 8\n";
        auto [maj, min] = dxil::ParseDxValVer(llvm_ir);
        if (maj == 0 && min == 0) {
            printf("PASS: malformed -> {0, 0}\n");
            passed++;
        } else {
            printf("FAIL: malformed -> {%u, %u} (expected {0, 0})\n", maj, min);
            failed++;
        }
    }

    // Test 6: Indirected with missing node -> {0, 0}
    {
        const char* llvm_ir = "; ModuleID = 'test'\n"
                              "!dx.valver = !{!999}\n";
        auto [maj, min] = dxil::ParseDxValVer(llvm_ir);
        if (maj == 0 && min == 0) {
            printf("PASS: indirected missing node -> {0, 0}\n");
            passed++;
        } else {
            printf("FAIL: indirected missing node -> {%u, %u} (expected {0, 0})\n", maj, min);
            failed++;
        }
    }

    printf("\n=== Results: %d passed, %d failed ===\n", passed, failed);
    return failed == 0 ? 0 : 1;
}