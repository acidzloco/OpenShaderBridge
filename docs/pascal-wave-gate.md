# D3D12 `[WaveSize(64)]` Refusals on Pascal (GP102): Measurements, Metadata Rewrite Mechanics, and UE5 Field Telemetry

Measured on a retail GTX 1080 Ti (GP102) running Windows 10.0.26300, driver 582.78, Windows SDK 10.0.26100 (dxc / dxil.dll 1.8).

## Summary

GP102 warps are physically 32 lanes wide, and the device reports `WaveLaneCountMin = Max = 32`.
Per the SM 6.6/6.8 wave-size rules this makes a fixed `[WaveSize(64)]` declaration out of range
(64 ∉ [32,32]) and the PSO is refused with `E_INVALIDARG (0x80070057)` — correct behaviour, not
an artificial limit. `[WaveSize(16,64)]` is accepted for the same reason the fixed form is
refused: the device's 32 lanes fall inside the declared range.

The useful observation is orthogonal to that: several real shipping UE5 compute shaders declare
`[WaveSize(64)]` while containing **no `@dx.op.wave*` intrinsics at all** — they only use
`NumThreads`, groupshared memory, and explicit `@dx.op.barrier`. Narrowing just the declared
wave-size metadata 64 → 32, leaving `NumThreads` untouched and re-signing the container, lets
Pascal run them as ordinary 2×32-lane thread groups.

This document records the measurements, the method, and the limits of the claim.

## Hardware capabilities (D3D12 CheckFeatureSupport)

| Property | Value |
|---|---|
| ResourceBindingTier | Tier_3 |
| WaveOps | supported |
| WaveLaneCountMin / Max | 32 / 32 |
| TotalLaneCount | 3584 |
| HighestShaderModel | 6.8 |
| RaytracingTier | 1.0 |
| MeshShaderTier | 0 |
| SamplerFeedback | 0 |
| VariableShadingRate | 0 |

CUDA SM 6.1 is a different axis and is deliberately not conflated with D3D12 shader model
capability here.

## The oracle

The only trustworthy test is the driver call itself:

```cpp
D3D12_COMPUTE_PIPELINE_STATE_DESC d = {};
d.pRootSignature = rootSig;          // root UAV at u0 matching the shader's binding
d.CS = { bytecode, bytecodeSize };
HRESULT hr = device->CreateComputePipelineState(&d, IID_PPV_ARGS(&pso));
```

A static scanner cannot substitute for this: an early version of our scanner reported
"ready" for the exact shader the driver refuses.

### WaveSize forms

| Shader | Metadata | PSO result |
|---|---|---|
| `[WaveSize(64)]` | tag 11, `!{i32 64}` | `0x80070057` refused |
| `[WaveSize(16,64)]` | tag 23, `!{i32 16, i32 64, i32 0}` | `0x00000000` accepted |
| `[WaveSize(64,128)]` | tag 23, `!{i32 64, i32 128, i32 0}` | `0x80070057` refused |
| rewritten 64→32, re-signed | tag 11, `!{i32 32}` | `0x00000000` accepted |
| native `[WaveSize(32)]` | tag 11 | `0x00000000` accepted |

The range form is accepted because 32 ∈ [16,64]; the fixed 64 is refused because 64 ∉ [32,32].
Both follow the documented rule, so neither is evidence of a gate that could be relaxed by
policy. What matters for retargeting is whether the shader depends on lane count at all — which
the next section addresses.

### Correctness after rewrite

A compute shader with `NumThreads(64,1,1)` and a 64-element UAV (`g_out[dtid.x] = dtid.x`)
was rewritten 64 → 32 and re-signed, then dispatched:

```
CreateComputePipelineState: 0x00000000 ACCEPTED
UAV contents == 0..63: YES
```

`NumThreads` remains `(64,1,1)` — a 64-thread group on a 32-lane device is two waves, which
is legal and is what the correct rewrite must preserve. Wave size and thread-group size are
independent; deriving one from the other is a defect, not a fix.

## Container mechanics worth knowing

- DXBC/DXIL container header is **32 bytes**: `fourcc@0x00`, `hash[16]@0x04`, `version@0x14`,
  `total_size@0x18`, `num_parts@0x1C`, `part_offsets[]@0x20`. Part headers are 8 bytes
  `{fourcc, size}`.
- PSV0 mirrors the wave size: `min@payload+0x14`, `max@payload+0x18`; thread-group size at
  `+0x28/+0x2C/+0x30`.
- Patching PSV0 alone is rejected by the validator (`PSVRuntimeInfo` mismatch) — the bitcode
  metadata is authoritative.
- The `STAT` digest is enforced at PSO creation: flipping one byte inside `STAT` changes an
  accepted PSO to `0x80070057`. **Any container mutation requires re-signing** via `dxil.dll`.

## Method

1. Disassemble the DXIL container (SDK `dxcompiler`), keeping the full container bytes.
2. Structurally walk `!dx.entryPoints` → properties → tag 11 or tag 23 and rewrite the value.
   Never perform a global numeric replacement — it corrupts `!{i32 64, i32 1, i32 1}`.
3. Refuse shaders containing `@dx.op.wave*` intrinsics (lane-count dependent, unsafe to retarget).
4. Assemble, validate and sign with `dxil.dll`, then hand the result to the driver.
5. Fail closed on any error: no output is written unless the result validates.

## Field result: shipping Unreal Engine 5 title

Black Myth: Wukong Benchmark (UE5, Agility SDK, app-local `D3D12Core.dll`), 4K / Medium / FSR:

| Decision | Count |
|---|---|
| fast path (no action) | 8,373 |
| rewritten and accepted | 9 |
| PSV0 unbounded or ≤32 (skipped, non-WaveSize refusal) | 10 |
| refused for unsafe wave intrinsics | 2 |
| empty/non-DXIL compute desc (5 µs) | 1 |

- All nine rewrites returned `0x00000000` on retry, 35–213 ms each, spread across 5 worker
  threads on a single device vtable, with no crash.
- All nine rewritten containers pass `dxil.dll` validation independently (9/9).
- Shipping shaders are compute passes with `NumThreads` 8,8,1 / 4,4,4 / 16,4,1 / 32,8,1 /
  256,1,1; three use groupshared memory with explicit barriers rather than relying on lockstep.
- Measure of visual effect: at these settings, removing the rewrite layer produced the same
  picture and the same performance band. The nine shaders are therefore optional in that title
  — UE5 ships or selects fallbacks.

## Limits of this work

- Compute shaders only; the graphics pipeline path was not exercised in the field.
- Lane-count-dependent intrinsics (`WaveReadLaneAt`, ballots, prefix ops) cannot be retargeted
  safely and are refused rather than guessed at.
- PSO acceptance is not proof of identical output; correctness was demonstrated on controlled
  shaders (exact UAV contents), not on every rewritten shipping shader.
- No claim is made about anti-cheat, multiplayer, or protected titles. Scope is single-player
  and local testing.

## Why this matters for driver work

Not because the refusal is wrong — it isn't. `[WaveSize(64)]` on a 32-lane part is out of range
by spec, and any driver must refuse it. The open question is narrower and answerable:

> Does `D3D12Core.dll` enforce the wave-size range check before calling the UMD's
> `CreatePipelineState`, or does the UMD reject it?

The answer decides whether this is a driver concern at all. If the UMD rejects it, a driver could
inspect a declaration whose shader contains no `@dx.op.wave*` intrinsics and offer a supported
path for it, while remaining fail-closed for anything lane-count dependent. If the runtime
enforces it, no driver change is possible and this stays a user-mode rewrite concern. Either
answer is useful; guessing at it is not.

## Reproduction

The harness used here (`dxil-rewriter` + a PSO probe) is in this repository. The essential
steps are: compile the shader twice from the same source (once `[WaveSize(64)]`, once
`[WaveSize(32)]`), assert the PSO HRESULTs differ, then rewrite the first container's
metadata, re-sign, and assert acceptance plus exact UAV contents.