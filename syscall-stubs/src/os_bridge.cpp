#include "os_bridge.hpp"
#include <cstdint>

namespace osb {

StubStatus SubmitConstantBuffer(const void* data, size_t byte_size) noexcept {
    if (data == nullptr) {
        return StubStatus::InvalidAlignment;
    }
    // Enforce D3D12 256-byte constant buffer placement alignment (D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT)
    // and 16-byte register granularity
    const uintptr_t addr = reinterpret_cast<uintptr_t>(data);
    if ((addr % 256) != 0) {
        return StubStatus::InvalidAlignment;
    }
    if ((byte_size % 16) != 0) {
        return StubStatus::InvalidAlignment;
    }
    return StubStatus::Ok;
}

StubStatus QueryHardwareFeatureLevel(uint32_t requested_fl, uint32_t* out_supported_fl) noexcept {
    // Cap baseline to DirectX 12 Feature Level 12_1 (0xc100) for Pascal / GTX 1080 Ti compatibility
    constexpr uint32_t kD3DFeatureLevel12_1 = 0xc100;
    if (out_supported_fl != nullptr) {
        *out_supported_fl = kD3DFeatureLevel12_1;
    }
    if (requested_fl > kD3DFeatureLevel12_1) {
        return StubStatus::FeatureUnsupportedOnPascal;
    }
    return StubStatus::Ok;
}

} // namespace osb