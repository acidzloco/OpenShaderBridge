#pragma once
#include <cstdint>
#include <cstddef>
#include <type_traits>

namespace osb {

// Clean-room ABI representation of a translated graphics frame uniform buffer.
// Enforces strict 16-byte (128-bit) HLSL cbuffer register packing rules.
struct alignas(16) FrameConstantsABI {
    float view_proj[16];        // Bytes 0..63   (4 x float4 registers)
    float camera_pos[3];        // Bytes 64..75  (float3)
    float time_seconds;         // Bytes 76..79  (packs into remaining 4 bytes of register 4!)
    float sun_dir[3];           // Bytes 80..91  (float3 starts cleanly on 16-byte boundary)
    uint32_t frame_index;       // Bytes 92..95  (packs into remaining 4 bytes of register 5!)
    uint32_t flags;             // Bytes 96..99  (starts register 6)
    uint32_t _pad0[3];          // Bytes 100..111 (explicit 16-byte tail padding so array/cbuffer size is a multiple of 16)
};

// Compile-time ABI guardrails (catches shifted offsets before GPU execution)
static_assert(std::is_standard_layout_v<FrameConstantsABI>, "ABI struct must be standard layout");
static_assert(alignof(FrameConstantsABI) == 16, "HLSL cbuffer requires 16-byte alignment");
static_assert(sizeof(FrameConstantsABI) == 112, "Total cbuffer size must be a multiple of 16 bytes");
static_assert(offsetof(FrameConstantsABI, camera_pos) == 64, "camera_pos offset mismatch");
static_assert(offsetof(FrameConstantsABI, time_seconds) == 76, "time_seconds failed to pack into float3 tail");
static_assert(offsetof(FrameConstantsABI, sun_dir) == 80, "sun_dir must align to 16-byte boundary");
static_assert(offsetof(FrameConstantsABI, flags) == 96, "flags offset mismatch");

// Clean-room runtime stub status codes
enum class StubStatus : int32_t {
    Ok = 0,
    NotImplemented = -1,
    InvalidAlignment = -2,
    FeatureUnsupportedOnPascal = -3
};

// Clean-room OS/runtime shim entry points
StubStatus SubmitConstantBuffer(const void* data, size_t byte_size) noexcept;
StubStatus QueryHardwareFeatureLevel(uint32_t requested_fl, uint32_t* out_supported_fl) noexcept;

} // namespace osb