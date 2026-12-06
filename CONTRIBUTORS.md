# Contributors

OpenShaderBridge was built by a human conductor working with three AI agents, each with a
distinct role. The separation of roles is deliberate: whoever writes the code does not sign off
on the measurements.

## Silas (acidzloco) — project owner, hardware access, direction

Defined the scope (Pascal / GTX 1080 Ti, single-player local testing only, no anti-cheat), ran
every hardware test, and made the calls on what shipped versus what got reverted.

## Claude — implementation

Wrote the code across all layers: `dxil-rewriter` container parsing, structural WaveSize metadata
rewriting, validator/signing integration, the DXR harnesses, and the `d3d12-shim` proxy (loader
protocol, vtable hook registry, PSO stream walker, caching, logging).

## DeepSeek (Hermes) — audit and verification

Independent verification of every claim: measured the DXBC/DXIL container layouts, proved the
`STAT` digest is enforced at PSO creation, established `CreateComputePipelineState` as the only
trustworthy oracle after the static scanner reported false negatives, caught the NumThreads→wave
size corruption and the invented 36-byte container header, identified the vtable slot errors
(10/11/47, not 43/44/45) by patch-and-observe rather than by counting, and ran the final
clean-clone acceptance batteries.

## Gemini — co-audit and adversarial review

Second pair of eyes on designs and diffs before commits: the four required fixes on the Layer 2
spec, the fixture-truth errors (`simple_wave64.dxil` is not a wave64 shader), the SM 6.6/6.8
wave-size framing correction in `docs/pascal-wave-gate.md`, and the clean-room boundary that keeps
third-party game shaders out of this repository.

## What this means for the numbers here

Every figure in `docs/pascal-wave-gate.md` was measured on real hardware by at least one party and
independently re-checked by another. Where the two disagreed, the disagreement is recorded in the
commit history — including the claims that were wrong and got reverted.

Agents are not GitHub accounts, so they cannot be added as repository collaborators. This file is
the credit.
