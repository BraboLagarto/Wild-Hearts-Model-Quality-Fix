# WILD HEARTS Model Quality Fix

A tiny standalone fix for **WILD HEARTS** that keeps static field objects — trees, staircases, railings, piles of rubble and similar props — at their full model quality instead of dropping to tiny low-poly proxy LODs, popping in/out, or disappearing at near/mid distances.

Shipped as a single **`winmm.dll`** proxy. No `dxgi.dll` replacement, no D3D12 hooks, no overlays, no ReShade/OptiScaler conflicts, no config file.

## The problem

WILD HEARTS stores its per-preset graphics settings in `CGameHardwareDependentGraphicsConfig.modelQualityID` (struct offset `+0x28`). The hardware-default / Low rows load `modelQualityID = 2`, which makes static field meshes collapse to tiny proxy LODs close to the camera. Raising that field to **3** (the High-preset value) keeps the proper field-object LOD behavior.

## How it works

- `winmm.dll` is a proxy for the system `winmm.dll`: all 181 exports are forwarded by name/ordinal to `%SystemRoot%\System32\winmm.dll` (resolved lazily on first use).
- On startup it hooks the game's graphics-config row loader (`WILD HEARTS.exe` 1.0.3.3 Steam, RVA `0x38cf3c0`) with a prologue-validated MinHook detour.
- After each row loads, `modelQualityID` (`+0x28`) is floored to **3**. The check runs every time the game loads its graphics config, so it survives in-game graphics changes and "restore defaults".
- **Fail-closed:** if the executable build / prologue bytes do not match, no hook is installed and nothing changes.
- No game installation files are modified. No anti-cheat / DRM bypass. No other modules are hooked.

## Install

1. Open the WILD HEARTS game folder: **Steam → WILD HEARTS → Manage → Browse local files → `00_game\target_origin\ex\`** (the folder containing `WILD HEARTS.exe`).
2. Copy **`winmm.dll`** into that folder.
3. Launch the game normally.

No other files are required. If another mod already places a `winmm.dll` in that folder, only one can be used.

The fix is independent of `dxgi.dll`, so OptiScaler, ReShade, DLSS/FSR mods and other `dxgi.dll`-based tools can be used alongside it.

## Verify / uninstall

- Log: `%LOCALAPPDATA%\WildHeartsModelQualityFix\fix.log`
  - `hook: installed base=... rva=0x38cf3c0 floor=3`
  - `cfgfix: row=... modelQualityID(+0x28) 2 -> 3`
  - `hook: prologue mismatch ... skipped` means the game build is not the verified one (1.0.3.3 Steam).
- Uninstall: delete `winmm.dll` from the game folder.
- Note: the game saves its own graphics settings; after removing the fix, the raised value may persist until graphics settings are reset to defaults.

## Build

Requirements: Visual Studio Build Tools (MSVC x64 + MASM) and Python 3.

```powershell
powershell -ExecutionPolicy Bypass -File build.ps1
```

- Generates the winmm forwarding stubs from the local `System32\winmm.dll` export table (names + ordinals).
- Compiles `src\winmm_fix.cpp` with static CRT (`/MT`) and statically links vendored MinHook.
- Output: `build\proxy\winmm.dll` (also copied to `winmm.dll` in the repository root).
- Resulting DLL depends only on `KERNEL32.dll`.

## Credits / license

- MIT License (see `LICENSE`).
- [MinHook](https://github.com/TsudaKageyu/minhook) (BSD 2-Clause) is vendored under `third_party\minhook`.

Not affiliated with Koei Tecmo or Electronic Arts. Use at your own risk.
