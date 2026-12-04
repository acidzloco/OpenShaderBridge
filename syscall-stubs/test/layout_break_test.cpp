// This test DELIBERATELY breaks the ABI layout to verify static_assert catches it
// Should FAIL to compile if static assertions are working

#include "os_bridge.hpp"

// Corrupt the layout - remove the explicit padding
struct BrokenFrameConstantsABI {
    float view_proj[16];        // 0..63
    float camera_pos[3];        // 64..75
    float time_seconds;         // 76..79
    float sun_dir[3];           // 80..91
    uint32_t frame_index;       // 92..95
    uint32_t flags;             // 96..99
    // MISSING: uint32_t _pad0[3];  // 100..111 - this makes size 100, not 112!
};

static_assert(sizeof(BrokenFrameConstantsABI) == 112, "Total cbuffer size must be a multiple of 16 bytes");

int main() { return 0; }