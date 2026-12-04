# OpenShaderBridge Architecture

## System Overview

```
┌─────────────────────────────────────────────────────────────────────┐
│                      OpenShaderBridge Pipeline                      │
├─────────────────────────────────────────────────────────────────────┤
│                                                                     │
│  ┌─────────────────┐    ┌─────────────────┐    ┌─────────────────┐ │
│  │  Milestone 1    │    │  Milestone 2    │    │  Milestone 3    │ │
│  │  shader-        │    │  syscall-stubs  │    │  dx12-test-     │ │
│  │  inspector      │───▶│  (C++20 ABI)    │───▶│  harness        │ │
│  │  (Rust CLI)     │    │                 │    │  (C++20 D3D12)  │ │
│  └────────┬────────┘    └────────┬────────┘    └────────┬────────┘ │
│           │                      │                      │          │
│           ▼                      ▼                      ▼          │
│  ┌─────────────────────────────────────────────────────────────┐   │
│  │                    Validation Targets                        │   │
│  │  • DXIL/SPIR-V disassembly  • CBV layout (256-byte align)   │   │
│  │  • Pascal compat rules      • FL 12_1 enforcement           │   │
│  │  • False-negative audit     • Runtime GPU execution         │   │
│  └─────────────────────────────────────────────────────────────┘   │
│                                                                     │
└─────────────────────────────────────────────────────────────────────┘
```

## Component Details

### 1. shader-inspector (Rust)

**Purpose**: Static analysis of shader bytecode disassembly for Pascal compatibility.

**Input**: DXIL (`.dxil.txt`) and SPIR-V (`.spv.txt`) disassembly text files.

**Output**: `ScanReport` with `FileReport[]` containing `Issue[]` categorized by:
- **Severity**: `Critical` | `Warning` | `Info`
- **Category**: `wave` | `mesh` | `dxr` | `vrs` | `sampler_feedback` | `workgraph` | `bindless` | `sm66` | `precision`

**Core Data Structures**:

```rust
struct CompatibilityRule {
    pattern: String,           // Literal or regex pattern
    feature_name: String,      // Human-readable name
    severity: Severity,        // Critical/Warning/Info
    pascal_fix: String,        // Remediation guidance
    category: String,          // Category for filtering
    is_regex: bool,            // Pattern type
}

struct Issue {
    rule: CompatibilityRule,
    line: usize,               // 1-indexed line in source
    column: usize,             // 1-indexed column in source
    matched_text: String,      // Actual matched substring
}

struct ScanReport {
    files_scanned: usize,      // Successfully parsed files
    files_skipped: usize,      // Binary/non-UTF8 files skipped
    file_reports: Vec<FileReport>,
}
```

**Matching Engine**:
- **Normalization**: `normalize_line()` lowercases + collapses punctuation/whitespace
- **Literal mode**: Case-insensitive substring search on normalized text
- **Regex mode**: `regex::Regex` on normalized text
- **Offset mapping**: Normalized match offsets → original line char boundaries (safe slicing)

**CLI Interface**:
```bash
shader-inspector [PATH] [OPTIONS]
  --format json|text           # Output format (default: text)
  --min-severity info|warning|critical  # Minimum severity to report
  --category <name>            # Filter by category
  --recursive                  # Recursive directory scan (default)
  --fail-on-issues             # Exit 1 if any issues at/above min-severity
```

### 2. syscall-stubs (C++20)

**Purpose**: Compile-time and runtime ABI verification for constant buffer layout.

**Key Type**: `FrameConstantsABI` (in `include/os_bridge.hpp`)

```cpp
struct FrameConstantsABI {
    // 16-byte register packing per HLSL cbuffer rules
    float  view_proj[16];     // 64 bytes, offset 0  — row-major float4x4
    float  camera_pos[3];     // 12 bytes, offset 64 — float3 (no padding to float4)
    float  time_seconds;      // 4 bytes,  offset 76
    float  sun_dir[3];        // 12 bytes, offset 80 — float3
    uint32_t frame_index;     // 4 bytes,  offset 92
    uint32_t flags;           // 4 bytes,  offset 96
    uint32_t _pad0[3];        // 12 bytes, offset 100 — explicit pad to 112 (16-byte aligned)
}; // Total: 112 bytes, alignof = 16
```

**Static Assertions** (compile-time gate):
```cpp
static_assert(sizeof(FrameConstantsABI) == 112);
static_assert(alignof(FrameConstantsABI) == 16);
static_assert(offsetof(FrameConstantsABI, view_proj) == 0);
static_assert(offsetof(FrameConstantsABI, camera_pos) == 64);
static_assert(offsetof(FrameConstantsABI, time_seconds) == 76);
static_assert(offsetof(FrameConstantsABI, sun_dir) == 80);
static_assert(offsetof(FrameConstantsABI, frame_index) == 92);
static_assert(offsetof(FrameConstantsABI, flags) == 96);
static_assert(offsetof(FrameConstantsABI, _pad0) == 100);
```

**Runtime API** (`src/os_bridge.cpp`):

```cpp
enum class StubStatus {
    Ok,
    InvalidAlignment,
    InvalidSize,
    FeatureUnsupportedOnPascal,
};

StubStatus SubmitConstantBuffer(const void* data, size_t byte_size) noexcept {
    // Enforces D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT (256 bytes)
    // and 16-byte register granularity
}

StubStatus QueryHardwareFeatureLevel(uint32_t requested_fl, uint32_t* out_supported_fl) noexcept {
    // Caps at D3D_FEATURE_LEVEL_12_1 (0xc100)
}
```

**Negative Test**: `test/layout_break_test.cpp` (EXCLUDE_FROM_ALL)
- Defines `BrokenFrameConstants` without `_pad0[3]`
- Links against `osb_syscall_stubs` → compile fails on `static_assert`

### 3. dx12-test-harness (C++20)

**Purpose**: End-to-end D3D12 validation on Pascal hardware.

**Class**: `Dx12TestHarness` (`include/harness.hpp`)

```cpp
struct Config {
    uint32_t width = 1024;
    uint32_t height = 1024;
    bool enable_debug_layer = false;
    bool enable_renderdoc_capture = false;
    static Config Default() { return {}; }
};

struct FrameResult {
    HRESULT hr;
    uint64_t fence_value;
    std::vector<uint8_t> readback_data;  // RGBA8, width*height*4 bytes
};
```

**Initialization Sequence** (`src/harness.cpp`):

1. **Device**: `D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_1, ...)`
   - Debug layer gated behind `_DEBUG` macro
2. **Command Queue**: `D3D12_COMMAND_LIST_TYPE_DIRECT`
3. **Fence**: `CreateFence(0, D3D12_FENCE_FLAG_NONE)`
4. **Root Signature**: 1 descriptor range → CBV at `register(b0)`
5. **Pipeline State**: Embedded HLSL → `D3DCompile` → `vs_5_1`/`ps_5_1`
   - Vertex shader: `float4 VSMain(VSInput) : SV_Position`
   - Pixel shader: `float4 PSMain(PSInput) : SV_Target`
6. **Render Target**: `R8G8B8A8_UNORM`, 256-byte aligned
7. **Constant Buffer**: Upload heap, 256-byte aligned, validated via `osb::SubmitConstantBuffer`
8. **Vertex Buffer**: Triangle vertices, upload via `CopyBufferRegion` + state transition

**Frame Execution** (`RunFrame`):

```cpp
FrameResult RunFrame(const FrameConstantsABI& constants) {
    // 1. Reset allocator + command list
    // 2. Map/upload constant buffer (256-byte aligned)
    // 3. Set root signature, PSO, viewport, scissor
    // 4. IASetVertexBuffers, IASetPrimitiveTopology
    // 5. DrawInstanced(3, 1, 0, 0)
    // 6. Transition RT: RENDER_TARGET → COPY_SOURCE
    // 7. CopyTextureRegion to readback buffer
    // 8. Close + ExecuteCommandLists
    // 9. Signal fence, CPU wait
    // 10. Map readback, copy to vector<uint8_t>
    // 11. Transition RT: COPY_SOURCE → RENDER_TARGET (for next frame)
}
```

**Manual D3DX12 Replacements** (no Windows SDK dependency):

```cpp
// Heap properties
static D3D12_HEAP_PROPERTIES MakeHeapProperties(D3D12_HEAP_TYPE type) { ... }

// Resource barriers
static D3D12_RESOURCE_BARRIER MakeTransitionBarrier(
    ID3D12Resource* resource,
    D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after,
    UINT subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES) { ... }

// Copy locations
static D3D12_TEXTURE_COPY_LOCATION MakeTextureCopyLocation(
    ID3D12Resource* resource, UINT subresource) { ... }
static D3D12_BUFFER_COPY_LOCATION MakeBufferCopyLocation(
    ID3D12Resource* resource, UINT64 offset) { ... }
```

**Vertex Buffer Upload Order** (critical fix):
```cpp
// 1. CopyBufferRegion (buffer starts in COMMON, implicitly → COPY_DEST)
// 2. Barrier: COPY_DEST → VERTEX_AND_CONSTANT_BUFFER
// NOT: Barrier first → CopyBufferRegion (wrong state for copy source)
```

**RenderDoc Integration** (optional, API 1.6.0):
- Dynamic load: `LoadLibrary("renderdoc.dll")`
- Function pointers: `RENDERDOC_GetAPI`, `StartFrameCapture`, `EndFrameCapture`
- Triggered via `TriggerRenderDocCapture()` on last frame

## Data Flow

```
┌──────────────┐     ┌──────────────────┐     ┌────────────────────┐
│  HLSL Source │     │  FrameConstants  │     │  GPU Constant      │
│  (embedded)  │────▶│  ABI (C++ struct)│────▶│  Buffer (256-byte  │
└──────────────┘     └──────────────────┘     │  aligned upload)   │
                        │                      └─────────┬──────────┘
                        │                                │
                        ▼                                ▼
               ┌──────────────────┐            ┌────────────────────┐
               │ static_assert    │            │  vs_5_1 cbuffer    │
               │ (compile-time)   │            │  register(b0)      │
               └──────────────────┘            └────────────────────┘
                        │                                │
                        ▼                                ▼
               ┌──────────────────┐            ┌────────────────────┐
               │ osb::SubmitConst │            │  GPU reads         │
               │ Buffer (runtime) │            │  FrameConstants    │
               └──────────────────┘            └────────────────────┘
```

## Pascal-Specific Constraints

| Constraint | Value | Enforcement |
|------------|-------|-------------|
| Feature Level | 12_1 (0xc100) | `QueryHardwareFeatureLevel`, device creation |
| Wave Lane Count | 32 | Shader rule: `wavegetlanecount == 64` = Critical |
| CBV Alignment | 256 bytes | `SubmitConstantBuffer` runtime check |
| Register Packing | 16-byte | `static_assert` on struct layout |
| Shader Model | 5.1 (vs_5_1/ps_5_1) | Embedded HLSL target profile |
| DXR | Tier 1.0 fallback | Rules downgraded to Warning with note |

## Build System

```
OpenShaderBridge/
├── .gitignore
├── README.md
├── ARCHITECTURE.md       ← this file
├── LEGAL.md
├── shader-inspector/     # Rust crate
│   ├── Cargo.toml
│   ├── Cargo.lock        # Tracked (binary crate)
│   ├── src/main.rs
│   └── fixtures/         # 17 synthetic test files
├── syscall-stubs/        # C++20 static lib + tests
│   ├── CMakeLists.txt
│   ├── include/os_bridge.hpp
│   ├── src/os_bridge.cpp
│   └── test/
│       ├── layout_test.cpp
│       └── layout_break_test.cpp (EXCLUDE_FROM_ALL)
└── dx12-test-harness/    # C++20 executable
    ├── CMakeLists.txt
    ├── include/harness.hpp
    ├── src/harness.cpp
    ├── src/main.cpp
    └── build/            # CMake output (gitignored)
```

## Testing Strategy

| Test | Purpose | Pass Criteria |
|------|---------|---------------|
| `shader-inspector fixtures` | Regression on 17 fixtures | 225 issues, 0 false negatives on known patterns |
| `shader-inspector --min-severity critical` | CI gate | Only Critical issues shown |
| `osb_test_layout` | ABI runtime verification | All `[PASS]`, exit code 0 |
| `osb_test_layout_break` | Compile-time guard | Build fails (static_assert) |
| `osb_dx12_test_harness` | GPU execution | 3 frames, center pixel animates, exit 0 |

## Extensibility Points

1. **New Compatibility Rules** → Add to `build_rules()` in `shader-inspector/src/main.rs`
2. **New CBV Fields** → Update `FrameConstantsABI` + all `static_assert` + HLSL cbuffer
3. **New Shader Profiles** → Extend `Dx12TestHarness` PSO creation with additional shaders
4. **New Feature Level** → Update `QueryHardwareFeatureLevel` cap + device creation