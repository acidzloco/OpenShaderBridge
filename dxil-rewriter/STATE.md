# dxil-rewriter Ground Truth (Verified on w64.dxil / w32.dxil controlled pair)

- **Hardware Gate:** `CreateComputePipelineState` returns `0x80070057` on `WaveSize(64)` and `0x00000000 (S_OK)` on `WaveSize(32)` with UAV root signature bound at u0.
- **DXBC ContainerHeader:** `fourcc` at 0x00, `hash` at 0x04, `version` at 0x14, `total_size` at 0x18, `num_parts` at 0x1C, `part_offsets[]` array starts at 0x20.
- **PartHeader on-disk:** 8 bytes `{fourcc, size}`. Payload starts at `part_offset + 8`.
- **PSV0 Payload Offsets (DO NOT GUESS):**
  - `+0x14`: `MinimumExpectedWaveLaneCount` (`64 -> 32`) — PATCH
  - `+0x18`: `MaximumExpectedWaveLaneCount` (`64 -> 32`) — PATCH
  - `+0x28..+0x30`: `NumThreads = (64, 1, 1)` — DO NOT PATCH
  - `+0x34`: `EntryFunctionName` string offset (`1` = `"main"`) — DO NOT PATCH
- **DXIL Part Structure:** `DxilProgramHeader` (24 bytes) at payload start. `BitcodeOffset` at `+0x10`. **Bitcode (LLVM bitstream magic `0xDEC04342`) at `payload + 0x18`**. Never scan globally — STAT has decoy `0xDEC04342` at 0xFC.
- **LLVM Bitstream Top-Level:** `parent_abbrev_width = 2`. First block `MODULE_BLOCK (8)` with `abbrev_id = 1`. Then `CONSTANTS_BLOCK (11)` and `METADATA_BLOCK (15)` inside module.
- **WaveSize Metadata:** Tag 11 (`WaveOps`) in METADATA_BLOCK contains `!{i32 64}` → patch to `!{i32 32}` via constant index remap.
- **NumThreads Metadata:** Tag 10 in METADATA_BLOCK — DO NOT TOUCH.
- **Both sites in one pass or not at all:** PSV0 patch alone causes validator mismatch `WaveSize=64 vs 32`. If bitcode edit fails, refuse.
- **Re-sign is mandatory:** Container hash enforced at PSO time. B1 (no-op round-trip) is load-bearing.
- **Part table rebuild required:** Wave size change can change DXIL part size. Must rebuild offsets/sizes and re-sign, not patch in place.