# OpenShaderBridge

**Clean-room DirectX 12 diagnostic toolkit** targeting NVIDIA Pascal (GTX 1080 Ti / D3D_FEATURE_LEVEL_12_1) as the baseline hardware.

## Overview

OpenShaderBridge is a multi-milestone project that validates DirectX 12 compatibility on Pascal-class hardware without bundling SDK binaries or copyrighted game shaders. Every component is built from public specifications and clean-room implementations; Microsoft's compiler and validator are loaded at runtime from the installed SDK, never vendored.

> "Never leave an old-school OG behind" — this toolkit exists to keep Pascal-era GPUs relevant in modern D3D12 workflows.

Built by one human and three AI agents with deliberately separated roles — whoever writes the code
does not sign off on the measurements. See [CONTRIBUTORS.md](CONTRIBUTORS.md).

## Milestones

| Milestone | Component | Language | Status |
|-----------|-----------|----------|--------|
| 1 | **shader-inspector** | Rust | 🟡 Beta |
| 2 | **syscall-stubs** | C++20 | ✅ Complete |
| 3 | **dx12-test-harness** | C++20 | ✅ Complete |
| 4 | **dxil-rewriter** (Layer 1) | C++20 | ✅ Complete |
| 5 | **dxr-test-harness** (R1/R2 — DXR Tier 1.0 + gate probes) | C++20 | ✅ Complete |
| 6 | **d3d12-shim** (Layer 2 — runtime PSO proxy) | C++20 | ✅ Complete |

Measured findings live in [`docs/pascal-wave-gate.md`](docs/pascal-wave-gate.md): what a GTX 1080 Ti
actually does with `[WaveSize(64)]` compute shaders, the container mechanics, and field telemetry
from a shipping Unreal Engine 5 title.

**Related work:** the measurements were submitted as
[nvdriver-windows issue #5](https://github.com/nvdriver/nvdriver-windows/issues/5) — an open-source
WDDM driver project that is the only place the runtime-vs-UMD question can be answered properly.
See also [`nvdriver/nvdriver`](https://github.com/nvdriver/nvdriver) (Linux) and
[`nvdriver/nvdriver-windows`](https://github.com/nvdriver/nvdriver-windows) (Windows).

> **Milestone 1 (shader-inspector) is Beta** — Full binary DXIL container parsing (Layer 1) now implemented in dxil-rewriter; shader-inspector parses text disassembly only (`dxc -Fc` output, `.dxil.txt`, `.spv.txt`).

### 1. shader-inspector (Rust CLI)

Static bytecode analysis tool for DXIL and SPIR-V disassembly. Detects Pascal-incompatible patterns:

- **Wave intrinsics**: Wave64 (`wavesize(64)`), ballot, prefix/scan ops
- **Mesh shaders**: `dispatchmesh`, `setmeshoutputcounts`, amplification shaders
- **Ray tracing (DXR)**: `traceray`, `reporthit`, `rayquery`, acceleration structures
- **Variable Rate Shading (VRS)**: `shadingrate` intrinsics
- **Sampler Feedback**: Texture streaming feedback maps
- **Work Graphs** (SM 6.8): `workgraph`, `dispatchgraph`
- **Vulkan RT / Mesh extensions**: SPIR-V opcode patterns
- **Subgroup ops**: `OpGroupNonUniform*` — Pascal reports `WaveOps = TRUE` at 32 lanes, so these are flagged for lane-count assumptions, not for absence of support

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

# 3. dxil-rewriter (Layer 1: DXIL WaveSize 64→32 rewrite)
cd ../dxil-rewriter
cmake -DCMAKE_BUILD_TYPE=Release -B build
cmake --build build

# 4. Run tests
../shader-inspector/target/release/shader-inspector.exe ../shader-inspector/fixtures
./build/syscall-stubs-build/osb_test_layout.exe
./build/bin/osb_dx12_test_harness.exe
./build/bin/osb_test_validator_roundtrip.exe
./build/bin/osb_test_deny_list.exe
./build/bin/osb_test_wave_rewrite.exe
```

### dxil-rewriter CLI (Layer 1)

```bash
# Validate container (B1: no-op validator round-trip)
./build/bin/osb_dxil_rewriter_cli.exe validate input.dxil

# Scan for unsafe wave ops (B2: deny-list gate)
./build/bin/osb_dxil_rewriter_cli.exe scan input.dxil

# Rewrite WaveSize 64→32 (B3)
./build/bin/osb_dxil_rewriter_cli.exe rewrite input.dxil output.dxil

# Full pipeline: scan + rewrite (B2+B3)
./build/bin/osb_dxil_rewriter_cli.exe full input.dxil output.dxil
```

**Scope:** `dxil-rewriter` fixes WaveSize declaration mismatches (PSV0 +0x14/+0x18 and LLVM metadata tags 11/23) for **compute shaders only**. Shaders containing `@dx.op.wave*` intrinsics are refused fail-closed by the B2 deny-list gate — they are **not emulated**. Embedded `RTS0` root signatures are not currently preserved in rewritten containers. The graphics pipeline path is untested.

## Pascal / GTX 1080 Ti Capability Matrix (Measured via `ID3D12Device::CheckFeatureSupport`)

| Feature | Pascal Support | Notes |
|---------|----------------|-------|
| Feature Level | **12_1** | Baseline for this toolkit |
| **WaveOps (D3D12_FEATURE_DATA_D3D12_OPTIONS1)** | **TRUE, MinWaveSize=32, MaxWaveSize=32** | Hardware native Wave32; `[WaveSize(64)]` correctly refused per SM 6.6/6.8 range rule (64 ∉ [32,32]); wave-op-free shaders retargetable 64→32 |
| **HighestShaderModel (D3D12_FEATURE_DATA_SHADER_MODEL)** | **6.8** | Shader Model 6.8 supported |
| `dx.op.waveactiveballot` | Supported (WaveOps = TRUE; native-vs-emulated not exposed by D3D12 API) | Ballot available on Pascal Wave32 |
| `OpGroupNonUniform*` | Not measured here (Vulkan/SPIR-V path) | SPIR-V subgroup ops; no D3D12 equivalent |
| Mesh Shaders | ❌ | Rewrite as VS+GS |
| Ray Tracing (DXR) | **Tier 1.0 fallback** | Driver emulation, slow |
| VRS | NVAPI only | No standard API support |
| Sampler Feedback | ❌ | Manual mip tracking |
| Work Graphs (SM 6.8) | ❌ | Dispatch chain + UAV barriers |
| Bindless (Tier 3) | ✅ | ResourceBindingTier = Tier_3 |

**Key finding:** D3D12 refuses `[WaveSize(64)]` compute shaders with `E_INVALIDARG` on Pascal, because the device's lanes are fixed at 32 and 64 falls outside `[32,32]` — correct behaviour, not a limitation to lift. The same container with only the declared wave-size metadata narrowed to 32 (NumThreads unchanged, re-signed) is accepted and executes correctly, which matters because several shipping UE5 compute shaders declare `WaveSize(64)` while using no wave intrinsics at all. The range form `[WaveSize(16,64)]` is accepted for the same reason. See [docs/pascal-wave-gate.md](docs/pascal-wave-gate.md) for full measurements.

## Legal

See [LEGAL.md](LEGAL.md) for clean-room compliance statement. Uses publicly redistributable Windows SDK / MinGW-w64 headers (`d3d12.h`, `dxgi1_6.h`, `d3dcompiler.h`, `wrl/client.h`) and MIT-licensed `dxcapi.h` declarations from microsoft/DirectXShaderCompiler; zero proprietary console SDK source or copyrighted game assets.

## License

MIT License — see [LICENSE](LICENSE).