# Installer brief — handoff to the installer lead

You are leading the `osb_install` milestone. Claude audits it; the verification standard is that
nothing is accepted on a claim — every behaviour below has to be demonstrated on a throwaway app
before it is signed off. Roles rotate after this milestone, so write for the next person, not for
yourself.

## Inputs you must read first

- [`docs/installer-requirements.md`](installer-requirements.md) — the acceptance criteria. Every
  numbered item came from a real failure during the Black Myth: Wukong field test.
- [`docs/pascal-wave-gate.md`](pascal-wave-gate.md) — what the shim does and, just as important,
  what it does not claim. The installer's wording must not exceed this.
- `d3d12-shim/` — the artifact being installed, including `osb_shim_proof.exe`, which doubles as
  your integration test target.

## Deliverable

One small Windows x64 tool, no installer framework, no network, no admin rights:

```
osb_install.exe  install   --exe <path to game exe>   [--log]
osb_install.exe  uninstall --manifest <path>
osb_install.exe  verify    --manifest <path>
```

Plus a manifest (JSON) written next to the target exe, and a launcher (.lnk or .cmd) that sets
`OSB_SHIM_LOG` for that process only.

Implementation language is your call, but it must build in the existing CI and be readable by an
auditor: C++20 is consistent with the rest of the repo. No dependency that needs a runtime the user
does not already have.

## Behaviour, in the order the tool must perform it

1. Read the target exe's PE header. Refuse if not x64. Refuse if the path resolves into
   `%SystemRoot%`, `System32`, `SysWOW64`, or any directory on `PATH`.
2. Scan the target tree for anti-cheat markers. Refuse on match, with the marker named.
   Refuse if the process is running (check by image name, then verify no lock on the DLL path).
3. Report — do not modify — whether `D3D12\D3D12Core.dll` exists beside the binaries.
4. Check for a usable `dxcompiler.dll`/`dxil.dll` (`OSB_DXC_DIR`, then the SDK) and warn if absent,
   because the shim then degrades to pass-through and the user sees nothing happen.
5. Back up any existing `d3d12.dll` with its SHA-256 into the manifest, then copy the shim in.
6. Verify the installed file's export table matches the system `d3d12.dll` (names and ordinals).
   A partial forwarding table is a guaranteed crash; fail and roll back if it does not match.
7. Offer to clear `D3DDriverByteCodeBlob_*.ushaderprecache`, explaining that PSOs cached under the
   shim (or under stock) make later comparisons meaningless.
8. Write the manifest: target path, PE machine, DLL hash, timestamp, tool version, whether precache
   was cleared, backup path and hash.
9. `uninstall` restores the backup byte-for-byte and verifies the hash. If the backup is missing,
   stop and say so — do not delete and leave the app broken.

## Acceptance tests (the auditor will run these, not your summary)

- Install against `osb_shim_proof.exe` in a temp dir → run it → `ALL TESTS PASSED`; uninstall →
  hash of the restored directory equals the original. Use a directory with a pre-existing
  `d3d12.dll` to prove the backup path.
- Refusal cases, each with the exact message: `C:\Windows\System32`, an x86 exe, a directory
  containing a fake `EasyAntiCheat` folder, and a running target.
- A UE5-shaped fixture tree (exe + `D3D12\D3D12Core.dll` + a fake precache blob) → reports the core,
  leaves it untouched, offers precache clear, and the manifest records all of it.
- Corrupt the installed DLL by truncation → `verify` fails loudly.
- Kill the process mid-install → no half-written DLL; the original is still intact.

## Constraints

- No registry writes. No environment variables set permanently. No services, drivers, or scheduled
  tasks. No telemetry.
- Never ship game shaders, rewritten DXIL containers, or SDK DLLs.
- The word "cheat", "bypass" or "unlock" must not appear in the UI; the product line is the one in
  the docs: run the shaders the GPU can already execute, and stop the API from saying no.

## Sequencing that keeps the audit cheap

1. Commit the CLI skeleton + PE/path refusal checks + tests. Audit.
2. Commit backup/verify/rollback + manifest. Audit.
3. Commit precache handling + launcher. Audit.
4. Only then: any GUI, if it is ever wanted.

Small commits with a test each, because the auditor has to be able to reproduce every claim on a
machine that has never seen this repo.
