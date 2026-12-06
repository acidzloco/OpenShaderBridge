# d3d12-shim installer — requirements (for the installer lead)

Derived from what actually went wrong during the Black Myth: Wukong field test on a trading PC.
Every item below exists because we hit the problem, not because it sounds prudent.

## Scope the installer must state, in the UI, before it does anything

- Local, offline, single-player use only. Not for anti-cheat, multiplayer, or protected titles.
- It installs exactly one file (`d3d12.dll`) into one application's directory. Nothing global.

## Hard refusals (fail before touching disk)

1. Target directory is `%SystemRoot%`, `%SystemRoot%\System32`, or any directory on `PATH`.
   A proxy named `d3d12.dll` anywhere global hijacks every D3D12 process on the machine.
2. Target exe is 32-bit. The shipped shim is x64; read the PE header, do not guess.
3. Known anti-cheat markers in the target tree: `EasyAntiCheat`, `BattlEye`, `vgc`/`vgk.sys`
   references, `ricochet`, `Denuvo`, `mhyprot`. Check directory contents and the exe's import
   table; refuse with a plain-language reason, not a warning the user can click past.
4. The application is currently running (lock the DLL path check, not the whole folder).

## Must detect and handle correctly

5. **App-local D3D12 core.** UE5 titles ship `…\Binaries\Win64\D3D12\D3D12Core.dll`. The shim must
   route through it, so the installer must *not* touch, replace, or delete that file — and should
   report that it found one, because that is the path the shim will use.
6. **PSO precache.** UE5 writes `D3DDriverByteCodeBlob_*.ushaderprecache`. We learned this the hard
   way: a run with the shim bakes rewritten PSOs into that blob, and later "stock" runs silently
   reuse them — a comparison that looks clean is not. Installer must offer "clear PSO cache on
   install" and "clear PSO cache on uninstall", and say why.
7. **Logging.** Do not `setx` a permanent `OSB_SHIM_LOG` — it changes behaviour for every future
   process. Provide a launcher shortcut that sets the variable for that process only, or ship a
   documented opt-in. Our field bug: a log opened exclusively was unreadable while the game ran.
8. **Compiler availability.** The shim loads `dxcompiler.dll` / `dxil.dll` at runtime from
   `OSB_DXC_DIR`, then the shim directory, then the installed Windows SDK. If none is found it
   degrades to pass-through, silently. The installer must check and warn, because "nothing
   happened" is the worst failure mode to debug.

## Backup, verify, rollback

9. If `d3d12.dll` already exists in the target directory, back it up with its hash recorded in a
   manifest before replacing. Never overwrite without a copy.
10. Record in the manifest: target exe path, its PE machine type, the DLL hash installed, timestamp,
    installer version, whether a precache was cleared.
11. Uninstall restores the backup byte-for-byte and verifies the hash. If the backup is missing,
    say so and stop — do not delete and leave the app broken.
12. Post-install self-check: confirm the installed DLL's exports match the system `d3d12.dll`
    export set (names and ordinals), because a partial forwarding table is a guaranteed crash.

## What the installer must never ship

13. No game shaders, no rewritten DXIL containers, no SDK binaries (`dxcompiler.dll`, `dxil.dll`).
    Third-party shader bytecode is not ours; SDK DLLs are not redistributable without a license.
14. No configuration that interacts with anti-cheat, telemetry, or network traffic. The shim
    touches pipeline-state creation and nothing else.

## Verification the release must carry

15. The installer is only worth shipping if it can be tested without a specific game: point it at a
    throwaway x64 D3D12 exe (the bundled `osb_shim_proof.exe` works), install, run, uninstall,
    verify the hash of the restored file.
16. Document the honest limitation in the installer UI or readme: this makes shaders the GPU can
    already execute run; it does not add hardware features. On our test title the rewrites changed
    nothing visible, and that outcome must not be presented as a failure to the user.

## Non-goals

- No bundling of the game, no patching of game executables, no DRM circumvention of any kind.
- No per-frame hooking, no overlay, no frame capture, no input injection.
