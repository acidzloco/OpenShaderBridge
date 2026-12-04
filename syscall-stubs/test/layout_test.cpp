#include "os_bridge.hpp"
#include <cstdint>
#include <iostream>
#include <cstdlib>
#include <cstring>
#include <malloc.h> // for _aligned_malloc / _aligned_free on Windows

int main() {
    // Runtime verification of ABI layout (compile-time assertions already fire at build)
    constexpr size_t kExpectedSize = 112;
    constexpr size_t kExpectedAlign = 16;
    bool all_passed = true;

    auto check = [&](bool condition, const char* desc) {
        if (condition) {
            std::cout << "  [PASS] " << desc << "\n";
        } else {
            std::cout << "  [FAIL] " << desc << "\n";
            all_passed = false;
        }
    };

    std::cout << "=== OpenShaderBridge syscall-stubs ABI Layout Test ===\n";
    check(sizeof(osb::FrameConstantsABI) == kExpectedSize,
          "FrameConstantsABI size == 112");
    check(alignof(osb::FrameConstantsABI) == kExpectedAlign,
          "FrameConstantsABI align == 16");
    std::cout << "FrameConstantsABI size: " << sizeof(osb::FrameConstantsABI) << " bytes (expected " << kExpectedSize << ")\n";
    std::cout << "FrameConstantsABI align: " << alignof(osb::FrameConstantsABI) << " bytes (expected " << kExpectedAlign << ")\n";

    // Offset verification
    check(offsetof(osb::FrameConstantsABI, view_proj) == 0, "view_proj offset == 0");
    check(offsetof(osb::FrameConstantsABI, camera_pos) == 64, "camera_pos offset == 64");
    check(offsetof(osb::FrameConstantsABI, time_seconds) == 76, "time_seconds offset == 76");
    check(offsetof(osb::FrameConstantsABI, sun_dir) == 80, "sun_dir offset == 80");
    check(offsetof(osb::FrameConstantsABI, frame_index) == 92, "frame_index offset == 92");
    check(offsetof(osb::FrameConstantsABI, flags) == 96, "flags offset == 96");
    check(offsetof(osb::FrameConstantsABI, _pad0) == 100, "_pad0 offset == 100");

    std::cout << "Offset view_proj:      " << offsetof(osb::FrameConstantsABI, view_proj) << " (expected 0)\n";
    std::cout << "Offset camera_pos:     " << offsetof(osb::FrameConstantsABI, camera_pos) << " (expected 64)\n";
    std::cout << "Offset time_seconds:   " << offsetof(osb::FrameConstantsABI, time_seconds) << " (expected 76)\n";
    std::cout << "Offset sun_dir:        " << offsetof(osb::FrameConstantsABI, sun_dir) << " (expected 80)\n";
    std::cout << "Offset frame_index:    " << offsetof(osb::FrameConstantsABI, frame_index) << " (expected 92)\n";
    std::cout << "Offset flags:          " << offsetof(osb::FrameConstantsABI, flags) << " (expected 96)\n";
    std::cout << "Offset _pad0:          " << offsetof(osb::FrameConstantsABI, _pad0) << " (expected 100)\n";

    // Verify field sizes
    check(sizeof(osb::FrameConstantsABI::view_proj) == 64, "view_proj size == 64");
    check(sizeof(osb::FrameConstantsABI::camera_pos) == 12, "camera_pos size == 12");
    check(sizeof(osb::FrameConstantsABI::time_seconds) == 4, "time_seconds size == 4");
    check(sizeof(osb::FrameConstantsABI::sun_dir) == 12, "sun_dir size == 12");
    check(sizeof(osb::FrameConstantsABI::frame_index) == 4, "frame_index size == 4");
    check(sizeof(osb::FrameConstantsABI::flags) == 4, "flags size == 4");
    check(sizeof(osb::FrameConstantsABI::_pad0) == 12, "_pad0 size == 12");

    std::cout << "Size view_proj:        " << sizeof(osb::FrameConstantsABI::view_proj) << " (expected 64)\n";
    std::cout << "Size camera_pos:       " << sizeof(osb::FrameConstantsABI::camera_pos) << " (expected 12)\n";
    std::cout << "Size time_seconds:     " << sizeof(osb::FrameConstantsABI::time_seconds) << " (expected 4)\n";
    std::cout << "Size sun_dir:          " << sizeof(osb::FrameConstantsABI::sun_dir) << " (expected 12)\n";
    std::cout << "Size frame_index:      " << sizeof(osb::FrameConstantsABI::frame_index) << " (expected 4)\n";
    std::cout << "Size flags:            " << sizeof(osb::FrameConstantsABI::flags) << " (expected 4)\n";
    std::cout << "Size _pad0:            " << sizeof(osb::FrameConstantsABI::_pad0) << " (expected 12)\n";

    // Runtime alignment check (simulating SubmitConstantBuffer validation)
    osb::FrameConstantsABI test_data{};
    const void* ptr = &test_data;
    const uintptr_t addr = reinterpret_cast<uintptr_t>(ptr);

    std::cout << "\nRuntime alignment check:\n";
    check(addr % 16 == 0, "Stack address 16-byte aligned");
    check(sizeof(test_data) % 16 == 0, "Size multiple of 16");
    std::cout << "  Address: 0x" << std::hex << addr << std::dec << "\n";
    std::cout << "  16-byte aligned: " << ((addr % 16 == 0) ? "YES" : "NO") << "\n";
    std::cout << "  Size multiple of 16: " << ((sizeof(test_data) % 16 == 0) ? "YES" : "NO") << "\n";

    // Test SubmitConstantBuffer with 256-byte aligned buffer (simulating D3D12 upload heap)
    // Stack allocation is only 16-byte aligned; use _aligned_malloc for 256-byte alignment
    osb::StubStatus status;
    void* aligned_buf = _aligned_malloc(256, 256);
    if (aligned_buf) {
        std::memcpy(aligned_buf, &test_data, sizeof(test_data));
        status = osb::SubmitConstantBuffer(aligned_buf, sizeof(test_data));
        check(status == osb::StubStatus::Ok, "SubmitConstantBuffer (256-byte aligned) == Ok");
        std::cout << "  SubmitConstantBuffer (256-byte aligned): " << (status == osb::StubStatus::Ok ? "OK" : "FAILED") << "\n";
        _aligned_free(aligned_buf);
    } else {
        std::cout << "  SubmitConstantBuffer: SKIPPED (_aligned_malloc failed)\n";
        all_passed = false;
    }

    // Also test with unaligned buffer (should fail) - only 16-byte aligned
    // Allocate 512 bytes with 16-byte alignment to guarantee address is NOT 256-byte aligned
    void* unaligned_buf = _aligned_malloc(512, 16);
    if (unaligned_buf) {
        uintptr_t unaligned_addr = reinterpret_cast<uintptr_t>(unaligned_buf);
        // Verify it's 16-byte aligned but NOT 256-byte aligned
        if ((unaligned_addr % 16 == 0) && (unaligned_addr % 256 != 0)) {
            std::memcpy(unaligned_buf, &test_data, sizeof(test_data));
            status = osb::SubmitConstantBuffer(unaligned_buf, sizeof(test_data));
            check(status == osb::StubStatus::InvalidAlignment, "SubmitConstantBuffer (16-byte aligned only) == InvalidAlignment (correctly rejected)");
            std::cout << "  SubmitConstantBuffer (16-byte aligned only): " << (status == osb::StubStatus::InvalidAlignment ? "CORRECTLY REJECTED" : "UNEXPECTED PASS") << "\n";
        } else {
            std::cout << "  SubmitConstantBuffer (16-byte): SKIPPED (address happened to be 256-byte aligned)\n";
            all_passed = false;
        }
        _aligned_free(unaligned_buf);
    } else {
        std::cout << "  SubmitConstantBuffer (16-byte): SKIPPED (_aligned_malloc failed)\n";
        all_passed = false;
    }

    // Test feature level query
    uint32_t supported_fl = 0;
    status = osb::QueryHardwareFeatureLevel(0xc100, &supported_fl); // FL 12_1
    check(status == osb::StubStatus::Ok, "Query FL 12_1 == Ok");
    std::cout << "  Query FL 12_1: " << (status == osb::StubStatus::Ok ? "OK" : "FAILED") << " (supported: 0x" << std::hex << supported_fl << std::dec << ")\n";

    status = osb::QueryHardwareFeatureLevel(0xc200, &supported_fl); // FL 12_2 (unsupported on Pascal)
    check(status == osb::StubStatus::FeatureUnsupportedOnPascal, "Query FL 12_2 == FeatureUnsupportedOnPascal");
    std::cout << "  Query FL 12_2: " << (status == osb::StubStatus::FeatureUnsupportedOnPascal ? "CORRECTLY REJECTED" : "UNEXPECTED") << "\n";

    if (all_passed) {
        std::cout << "\n=== ALL TESTS PASSED ===\n";
        return 0;
    } else {
        std::cout << "\n=== SOME TESTS FAILED ===\n";
        return 1;
    }
}