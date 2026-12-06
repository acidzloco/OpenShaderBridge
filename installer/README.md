# osb_install — GUI installer for the d3d12 shim

A single self-contained Windows x64 executable (WinForms on .NET Framework 4.8, present on every
Windows 10/11 install — no runtime to download). The shim DLL is embedded as a resource, so the
installer is one file you can move anywhere.

```
installer/build.cmd              builds both exes (needs d3d12-shim/build/d3d12.dll)
installer/osb_install.exe        GUI: pick the game exe, Check, Install
installer/osb_install_c.exe      same source, console target — for --selftest and CI, so results
                                 land on stdout instead of a log path nobody can predict
```

## Headless modes (used by tests and CI, because a GUI cannot be audited automatically)

```
osb_install_c.exe --selftest                  # 12 checks, prints PASS/FAIL to stdout
osb_install.exe --check     <game.exe>          # runs every refusal check, changes nothing
osb_install.exe --install   <game.exe> [--clear-precache]
osb_install.exe --uninstall <manifest.json> [--clear-precache]
```

Each headless run writes `%TEMP%\osb_install.log` and returns 0 only on success.

## What it refuses (hard stops, nothing written)

| Check | Why |
|---|---|
| Target not x64 | the shim is x64 only |
| Directory is `%SystemRoot%`, `System32`, `SysWOW64`, `Sysnative`, or on `PATH` | a proxy `d3d12.dll` there is loaded by unrelated processes |
| Anti-cheat markers in the target tree | out of scope by design, and a ban risk for the user |
| Target process running | the DLL cannot be replaced reliably while loaded |

Note on case: Windows paths are case-insensitive. An earlier revision compared with a
case-sensitive `StartsWith` and accepted `C:\Windows\System32` when written with different casing —
the self-test now pins that specific case.

## What it installs and records

- Backs up an existing `d3d12.dll` to `d3d12.dll.osb_backup` and records its SHA-256.
- Copies the embedded shim in, then verifies the installed DLL's export set is a superset of the
  system `d3d12.dll`'s (a partial forwarding table is a guaranteed crash) — this is where a broken
  build stops.
- Optionally clears `D3DDriverByteCodeBlob_*.ushaderprecache`. This matters: PSOs cached under the
  shim get reused by later "stock" runs, which silently invalidates any A/B comparison.
- Writes `osb_install_manifest.json` beside the exe: target, PE machine, hashes, timestamp, whether
  the precache was cleared.
- Reports — and never touches — an app-local `D3D12\D3D12Core.dll` (UE5 titles): that is the core
  the shim routes through.

`--uninstall` restores the backup and verifies its hash. If the backup is missing or modified it
refuses and says so rather than deleting the installed DLL and leaving the application broken.

## Scope, stated in the UI

Local, offline, single-player. Not for anti-cheat, multiplayer or protected titles. The shim makes
shaders the GPU can already execute run; it does not add hardware features, and on the title we
measured it changed nothing visible — the installer says so rather than promising a rescue.
