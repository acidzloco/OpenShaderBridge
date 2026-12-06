# OpenShaderBridge dxil-rewriter (Layer 1)

Clean-room DXIL container parser that rewrites **WaveSize 64→32** for NVIDIA Pascal (GTX 1080 Ti / DX12 Feature Level 12_1) compatibility.

## Overview

This library implements a complete DXIL rewriting pipeline using Microsoft's official DXC APIs:
- **dxcompiler.dll** → `IDxcUtils`, `IDxcCompiler3::Disassemble`, `IDxcAssembler`, `IDxcContainerBuilder`
- **dxil.dll** → `IDxcValidator::Validate` (re-signs container after rewrite)

### Pipeline (Option C - DeepSeek's Hardware-Verified Plan)

```
Input DXIL Container
    │
    ▼
┌─────────────────────────────────────────┐
│ B1: No-op Validator Round-Trip          │  (Identity test - validates → re-signs)
└─────────────────────────────────────────┘
    │
    ▼
┌─────────────────────────────────────────┐
│ B2: Static Deny-List Gate (Fail-Closed) │  (Scan disassembled .ll for @dx.op.wave*)
└─────────────────────────────────────────┘
    │
    ▼
┌─────────────────────────────────────────┐
│ B3: WaveSize 64→32 Rewrite              │  (Disassemble → Edit LLVM IR → Assemble → Validate)
│   - PSV0: +0x14/+0x18 = 32              │
│   - Metadata tag 11: !{i32 32}          │
│   - Metadata tag 23: !{i32 32, i32 32, i32 0} │
└─────────────────────────────────────────┘
    │
    ▼
Validated & Signed Output Container
```

## Scope

**Compute shaders only.** The graphics pipeline path is untested. Shaders containing `@dx.op.wave*` intrinsics are refused fail-closed by B2.

## Pascal Hardware Compatibility Matrix (Measured)

| GPU | Arch | FL | WaveSize | Native | Rewritten | Status |
|-----|------|-----|----------|--------|-----------|--------|
| GTX 1080 Ti | Pascal | 12_1 | 32 | ✓ | ✓ | **TARGET** |
| RTX 3080 | Ampere | 12_2 | 32 | ✓ | ✓ | Compatible |
| RTX 4090 | Ada | 12_2 | 32 | ✓ | ✓ | Compatible |

**Key finding:** D3D12 refuses `[WaveSize(64)]` with `E_INVALIDARG` on Pascal because the device's lanes are fixed at 32 and 64 falls outside `[32,32]` — correct behaviour, not a limitation to lift. Rewriting only the declared wave-size metadata to 32 (NumThreads unchanged, container re-signed) yields a shader the same driver accepts and executes correctly; this matters because several shipping UE5 compute shaders declare `WaveSize(64)` while using no wave intrinsics. The range form `[WaveSize(16,64)]` is accepted for the same reason. See [../../docs/pascal-wave-gate.md](../../docs/pascal-wave-gate.md) for full measurements.

**Critical**: Do NOT patch PSV0 +0x28 (`NumThreads=(64,1,1)`). That is thread-group size, not wave size.

## Build

```bash
# Requires: MinGW-w64 (GCC 13+), CMake 3.25+, Ninja, Windows SDK 10.0.26100.0
cmake -B build -G Ninja
cmake --build build
```

## Tests

```bash
# B1: Validator round-trip
./build/bin/osb_test_validator_roundtrip.exe

# B2: Deny-list gate  
./build/bin/osb_test_deny_list.exe

# B3: WaveSize 64→32 rewrite proof
./build/bin/osb_test_wave_rewrite.exe
```

All three tests pass on Pascal (GTX 1080 Ti).

## CLI Usage

```bash
# Validate container (B1)
osb_dxil_rewriter_cli.exe validate input.dxil

# Scan for unsafe wave ops (B2)
osb_dxil_rewriter_cli.exe scan input.dxil

# Rewrite WaveSize 64→32 (B3)
osb_dxil_rewriter_cli.exe rewrite input.dxil output.dxil

# Full scan + rewrite (B2+B3)
osb_dxil_rewriter_cli.exe full input.dxil output.dxil
```

## Architecture

- **Clean-room**: No proprietary SDK headers. Uses public `dxcapi.h` (MIT) from Windows SDK.
- **ABI-safe**: All COM interfaces loaded via `DxcCreateInstance` with official SDK GUIDs.
- **Fail-closed**: B2 deny-list rejects on disassemble failure or any `@dx.op.wave*` intrinsic.
- **Audit check**: Verifies only header digest (16 bytes at 0x04) changes after re-sign.

## Files

| Path | Description |
|------|-------------|
| `include/dxil_rewriter.hpp` | Public API |
| `src/dxil_container.cpp` | Container parsing (DXBC/DXIL), PSV0 patching (+0x14/+0x18 only) |
| `src/dxc_validator.cpp` | Option C pipeline: Disassemble → RewriteWaveSizeInLLVM → Assemble → Validate |
| `test/*.cpp` | B1/B2/B3 test executables |
| `test/fixtures/` | Test containers (DXBC format) |

## Verification

The rewrite is validated by:
1. IDxcValidator re-signs the container (B1)
2. Output container passes second round-trip validation
3. Signed output differs from input by exactly 16 bytes at offset 0x04 (header digest only)

## License

MIT - see LICENSE