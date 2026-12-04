# OpenShaderBridge

**Clean-room DirectX 12 diagnostic toolkit** targeting NVIDIA Pascal (GTX 1080 Ti / D3D_FEATURE_LEVEL_12_1) as the baseline hardware.

## Overview

OpenShaderBridge is a three-milestone project that validates DirectX 12 compatibility on Pascal-class hardware without using any proprietary Microsoft SDK headers, copyrighted shaders, or binary blobs. Every component is built from public specifications and clean-room implementations.

> "Never leave an old-school OG behind" — this toolkit exists to keep Pascal-era GPUs relevant in modern D3D12 workflows.

## Milestones

| Milestone | Component | Language | Status |
|-----------|-----------|----------|--------|
| 1 | **shader-inspector** | Rust | 🟡 Beta |
| 2 | **syscall-stubs** | C++20 | ✅ Complete |
| 3 | **dx12-test-harness** | C++20 | ✅ Complete |

> **Milestone 1 (shader-inspector) is Beta** — Full binary DXIL container parsing (Layer 1) not yet implemented; currently parses text disassembly only (`dxc -Fc` output, `.dxil.txt`, `.spv.txt`).

### 1. shader-inspector (Rust CLI)

Static bytecode analysis tool for DXIL and SPIR-V disassembly. Detects Pascal-incompatible patterns:

- **Wave intrinsics**: Wave64 (`wavesize(64)`), ballot, prefix/scan ops
- **Mesh shaders**: `dispatchmesh`, `setmeshoutputcounts`, amplification shaders
- **Ray tracing (DXR)**: `traceray`, `reporthit`, `rayquery`, acceleration structures
- **Variable Rate Shading (VRS)**: `shadingrate` intrinsics
- **Sampler Feedback**: Texture streaming feedback maps
- **Work Graphs** (SM 6.8): `workgraph`, `dispatchgraph`
- **Vulkan RT / Mesh extensions**: SPIR-V opcode patterns
- **Subgroup ops**: `OpGroupNonUniform*` (no native subgroup on Pascal)

**Features:**
- `--format json|text` output
- `--min-severity info|warning|critical` filtering
- `--category wave|mesh|dxr|vrs|...` filtering
- `--fail-on-issues` for CI integration
- Case-insensitive, whitespace-normalized pattern matching
- Binary file detection (skips non-UTF8 files with warning)

```bash
cargo run --release -- fixtures --format json --min-severity warning
```

### 2. syscall-stubs (C++20 ABI Layer)

Compile-time verified constant buffer layout with runtime validation:

- **FrameConstantsABI** — 112 bytes, 16-byte aligned, matching HLSL cbuffer packing rules
  - `float4x4 view_proj` (64 bytes, offset 0)
  - `float3 camera_pos` (12 bytes, offset 64)
  - `float time_seconds` (4 bytes, offset 76)
  - `float3 sun_dir` (12 bytes, offset 80)
  - `uint32_t frame_index` (4 bytes, offset 92)
  - `uint32_t flags` (4 bytes, offset 96)
  - `uint32_t _pad0[3]` (12 bytes, offset 100) — explicit padding for 16-byte alignment

- **Static assertions** — `static_assert` guards on size, alignment, and every field offset
- **SubmitConstantBuffer** — Runtime 256-byte alignment enforcement (D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT)
- **QueryHardwareFeatureLevel** — Caps at FL 12_1 (0xc100) for Pascal
- **Negative test** — `layout_break_test.cpp` (EXCLUDE_FROM_ALL) fails to compile if `_pad0` is missing

```bash
# Build and run layout test
cmake --build build --target osb_test_layout
./build/syscall-stubs-build/osb_test_layout.exe
```

### 3. dx12-test-harness (C++20 Runtime Validation)

End-to-end D3D12 validation on actual Pascal hardware (GTX 1080 Ti):

- **Device creation** — `D3D_FEATURE_LEVEL_12_1` with debug layer (optional)
- **Root signature** — 1 CBV at register `b0` (root constant buffer view)
- **Pipeline state** — Embedded `vs_5_1` / `ps_5_1` HLSL (lit triangle, no wave/mesh/DXR intrinsics)
- **Render target** — Offscreen `R8G8B8A8_UNORM` (1024×1024 default)
- **Constant buffer** — 256-byte aligned upload heap, validated via syscall-stubs
- **Synchronization** — `ID3D12Fence` CPU/GPU sync with frame latency
- **Readback** — Copy render target to readback heap, verify pixel content
- **Optional** — RenderDoc API 1.6.0 frame capture

```bash
# Build
cmake -DCMAKE_BUILD_TYPE=Release -B build
cmake --build build

# Run
./build/bin/osb_dx12_test_harness.exe
```

**Expected output on Pascal (GTX 1080 Ti):**
```
=== OpenShaderBridge dx12-test-harness ===
Target: GTX 1080 Ti (Pascal) / D3D_FEATURE_LEVEL_12_1

Creating harness...
Harness created
Initializing harness...
Initialize returned: 0x0
Harness initialized successfully

--- Frame 0 ---
Calling RunFrame...
RunFrame returned
Frame 0 completed (fence: 1)
  Center pixel: R=0 G=0 B=51 A=255 (CLEAR COLOR)

--- Frame 1 ---
...
  Center pixel: R=12 G=12 B=12 A=255 (RENDERED, CHANGED from prev)

--- Frame 2 ---
...
  Center pixel: R=21 G=21 B=21 A=255 (RENDERED, CHANGED from prev)

Animation check: center pixel CHANGED across frames = YES

=== All frames completed successfully ===
Pascal (FL 12_1) compatibility verified:
  - Root CBV (register b0) bound to FrameConstantsABI
  - 256-byte aligned upload heap validated via syscall-stubs
  - vs_5_1 / ps_5_1 shaders (no wave/mesh/DXR intrinsics)
  - Offscreen R8G8B8A8_UNORM render target
  - CPU/GPU fence synchronization
  - Optional RenderDoc API 1.6.0 capture
```

## Building

### Prerequisites

- **Windows 10/11** with Visual Studio 2022 or MinGW-w64 GCC 13+
- **Rust** 1.75+ (for shader-inspector)
- **CMake** 3.20+ with Ninja
- **GTX 1080 Ti** or Pascal-class GPU (for Milestone 3 runtime validation)

### Full Build

```bash
# 1. shader-inspector (Rust)
cd shader-inspector
cargo build --release

# 2. syscall-stubs + dx12-test-harness (C++20)
cd ../dx12-test-harness
cmake -DCMAKE_BUILD_TYPE=Release -B build
cmake --build build

# 3. Run tests
../shader-inspector/target/release/shader-inspector.exe ../shader-inspector/fixtures
./build/syscall-stubs-build/osb_test_layout.exe
./build/bin/osb_dx12_test_harness.exe
```

## Pascal / GTX 1080 Ti Capability Matrix

| Feature | Pascal Support | Notes |
|---------|----------------|-------|
| Feature Level | **12_1** | Baseline for this toolkit |
| Wave Ops | **Wave32** (native) | Wave64 not supported |
| `dx.op.waveactiveballot` | Emulated | Shared memory fallback |
| `OpGroupNonUniform*` | Emulated | No native subgroup |
| Mesh Shaders | ❌ | Rewrite as VS+GS |
| Ray Tracing (DXR) | **Tier 1.0 fallback** | Driver emulation, slow |
| VRS | NVAPI only | No standard API support |
| Sampler Feedback | ❌ | Manual mip tracking |
| Work Graphs (SM 6.8) | ❌ | Dispatch chain + UAV barriers |
| Bindless (Tier 3) | ✅ | ResourceBindingTier = Tier_3 |

## Legal

See [LEGAL.md](LEGAL.md) for clean-room compliance statement. Uses publicly redistributable Windows SDK / MinGW-w64 headers (`d3d12.h`, `dxgi1_6.h`, `d3dcompiler.h`, `wrl/client.h`) and MIT-licensed `dxcapi.h` declarations from microsoft/DirectXShaderCompiler; zero proprietary console SDK source or copyrighted game assets.

## License

MIT License — see [LICENSE](LICENSE) (to be added).