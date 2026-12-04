# OpenShaderBridge — Legal & Clean-Room Compliance

## Clean-Room Statement

**OpenShaderBridge is a clean-room implementation.** No component of this project was derived from, references, or incorporates:

- Microsoft DirectX SDK headers (`d3d12.h`, `dxgi.h`, `d3dx12.h`, etc.) — *manually re-declared only*
- Microsoft shader compiler (`dxc`, `fxc`) binaries or source — *dynamically loaded at runtime only*
- Copyrighted HLSL shader bytecode or disassembly
- Proprietary NVIDIA/AMD/Intel GPU documentation beyond public specifications
- Any third-party licensed code, assets, or data
- Zero proprietary console SDK source or copyrighted game assets

All code was written from **publicly available specifications only**.

**Uses publicly redistributable Windows SDK / MinGW-w64 headers (`d3d12.h`, `dxgi1_6.h`, `d3dcompiler.h`, `wrl/client.h`) and MIT-licensed `dxcapi.h` declarations from microsoft/DirectXShaderCompiler; zero proprietary console SDK source or copyrighted game assets.**
- [DirectX 12 Specification](https://microsoft.github.io/DirectX-Specs/d3d/)
- [D3D12 Reference (Microsoft Learn)](https://learn.microsoft.com/en-us/windows/win32/direct3d12/)
- [SPIR-V Specification](https://registry.khronos.org/SPIR-V/specs/unified1/SPIRV.html)
- [Vulkan Ray Tracing Extension](https://registry.khronos.org/vulkan/specs/1.3-extensions/man/html/VK_KHR_ray_tracing.html)
- [Vulkan Mesh Shader Extension](https://registry.khronos.org/vulkan/specs/1.3-extensions/man/html/VK_EXT_mesh_shader.html)
- [HLSL Reference](https://learn.microsoft.com/en-us/windows/win32/direct3dhlsl/dx-graphics-hlsl-reference)
- NVIDIA Pascal architecture whitepapers (public)

## What This Project Does NOT Contain

| Category | Excluded Items |
|----------|----------------|
| SDK Headers | No `d3d12.h`, `dxgi.h`, `d3dcompiler.h`, `d3dx12.h` — manual struct definitions only |
| Compiler Binaries | No `dxc.exe`, `fxc.exe`, `dxil.dll` — shader-inspector parses text disassembly only |
| Shader Bytecode | No `.cso`, `.dxil` binaries — fixtures are synthetic text `.dxil.txt`/`.spv.txt` |
| Vendor Docs | No NDA/GPU-Open/AMD GPUOpen internal docs — public whitepapers only |
| Runtime Redist | No `D3D12Core.dll`, `D3D12SDKLayers.dll` — links against system `d3d12.dll`/`dxgi.dll` |

## What This Project DOES Contain

### Original Implementation (Clean-Room)

1. **shader-inspector** (Rust)
   - Pattern matching engine for DXIL/SPIR-V text disassembly
   - 54+ compatibility rules derived from public Pascal capability docs
   - 17 synthetic test fixtures (hand-written DXIL/SPIR-V text)

2. **syscall-stubs** (C++20)
   - `FrameConstantsABI` struct with manual HLSL cbuffer packing rules
   - `static_assert` compile-time layout verification
   - `SubmitConstantBuffer` / `QueryHardwareFeatureLevel` runtime API
   - Manual D3D12 constant buffer alignment constants (256-byte = `D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT`)

3. **dx12-test-harness** (C++20)
   - Full D3D12 device/command queue/pipeline setup from scratch
   - Embedded HLSL source (string literals) for `vs_5_1`/`ps_5_1` lit triangle
   - Manual `D3D12_HEAP_PROPERTIES`, `D3D12_RESOURCE_BARRIER`, `D3D12_TEXTURE_COPY_LOCATION` initialization
   - Custom `Mat4` math (row-major, matching HLSL cbuffer layout)
   - Optional RenderDoc API 1.6.0 dynamic loading (no static link)

### Public Constants Used (No License Restriction)

| Constant | Value | Source |
|----------|-------|--------|
| `D3D_FEATURE_LEVEL_12_1` | `0xc100` | [D3D_FEATURE_LEVEL enum](https://learn.microsoft.com/en-us/windows/win32/api/d3dcommon/ne-d3dcommon-d3d_feature_level) |
| `D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT` | `256` | [D3D12 Constants](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ns-d3d12-d3d12_constant_buffer_view_desc) |
| `D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT` | `65536` | [D3D12 Constants](https://learn.microsoft.com/en-us/windows/win32/direct3d12/d3d12-constants) |
| `DXGI_FORMAT_R8G8B8A8_UNORM` | `28` | [DXGI_FORMAT enum](https://learn.microsoft.com/en-us/windows/win32/api/dxgiformat/ne-dxgiformat-dxgi_format) |

These are **public API constants** documented by Microsoft — not proprietary information.

## Fixture Corpus — Synthetic Test Data

All 17 files in `shader-inspector/fixtures/` are **hand-authored synthetic text**:

| File | Content Type | Origin |
|------|--------------|--------|
| `basic_triangle.dxil.txt` | Minimal VS/PS DXIL | Written from spec |
| `wave64_basic.dxil.txt` | Wave64 ops (`wavesize(64)`) | Written from spec |
| `wave_intrinsics_nested.dxil.txt` | Wave ballot/prefix/scan | Written from spec |
| `mesh_shader_basic.dxil.txt` | `dispatchmesh`, `setmeshoutputcounts` | Written from spec |
| `dxr_raytrace_basic.dxil.txt` | `traceray`, `reporthit`, `rayquery` | Written from spec |
| `vrs_shading_rate.dxil.txt` | `shadingrate` intrinsic | Written from spec |
| `sampler_feedback.dxil.txt` | `samplerfeedback` ops | Written from spec |
| `workgraph_basic.dxil.txt` | `workgraph`, `dispatchgraph` | Written from spec |
| `spirv_ray_tracing.spv.txt` | SPIR-V RT opcodes (`OpTraceRayKHR`) | Written from SPIR-V spec |
| `spirv_mesh_shader.spv.txt` | SPIR-V Mesh opcodes (`OpSetMeshOutputsEXT`) | Written from SPIR-V spec |
| `spirv_subgroup.spv.txt` | SPIR-V `OpGroupNonUniform*` | Written from SPIR-V spec |
| `precision_fp16.dxil.txt` | `min16float`, `f16tof32` | Written from spec |
| `bindless_descriptor.dxil.txt` | `NonUniformResourceIndex` | Written from spec |
| `case_sensitivity_test.dxil.txt` | Mixed-case/whitespace variants | Written for normalization test |
| `whitespace_test.dxil.txt` | Extra spaces/tabs/newlines | Written for normalization test |
| `pascal_compatible.hlsl` | Clean HLSL (no Pascal-breaking patterns) | Written from spec |
| `binary.dxil` | Invalid UTF-8 binary blob | Generated for skip test |

**No fixture was produced by compiling real HLSL with dxc/fxc.** All are text authored to match public opcode specifications.

## Dependency Licenses

| Dependency | License | Use |
|------------|---------|-----|
| `anyhow` | MIT/Apache-2.0 | Error handling |
| `clap` | MIT/Apache-2.0 | CLI parsing |
| `serde` / `serde_json` | MIT/Apache-2.0 | JSON serialization |
| `walkdir` | MIT/Apache-2.0 | Directory traversal |
| `regex` | MIT/Apache-2.0 | Pattern matching |
| C++ Standard Library | LLVM Exception / Apache-2.0 | C++20 implementation |

All Rust/C++ dependencies are permissively licensed (MIT/Apache-2.0 or equivalent).

## System Dependencies (Runtime)

| Library | Provided By | License |
|---------|-------------|---------|
| `d3d12.dll` | Windows OS | Microsoft EULA (system component) |
| `dxgi.dll` | Windows OS | Microsoft EULA (system component) |
| `d3dcompiler_47.dll` | Windows OS / Windows SDK | Microsoft EULA (system component) |
| `renderdoc.dll` (optional) | User-installed | MIT (RenderDoc) |

**No redistribution of system DLLs.** The harness links dynamically against Windows system libraries.

## Trademarks

- **DirectX**, **Direct3D**, **DXGI**, **HLSL** — Trademarks of Microsoft Corporation
- **Pascal**, **GTX 1080 Ti**, **GeForce** — Trademarks of NVIDIA Corporation
- **Vulkan**, **SPIR-V** — Trademarks of Khronos Group
- **RenderDoc** — Trademark of Baldur Karlsson

Used nominatively for compatibility description only. No endorsement implied.

## Export Control

This project contains **no encryption, no military technology, no restricted algorithms**. It is a graphics API diagnostic toolkit for commodity GPU hardware validation.

## Warranty Disclaimer

> THIS SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

## License

**MIT License** — see [LICENSE](LICENSE) (to be added).

Copyright (c) 2026 OpenShaderBridge Contributors

Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files (the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.