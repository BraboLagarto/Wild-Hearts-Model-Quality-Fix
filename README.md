# WILD HEARTS Model Quality Fix

A tiny standalone fix for **WILD HEARTS** that keeps static field objects — trees, staircases, railings, piles of rubble and similar props — at their full model quality instead of dropping to tiny low-poly proxy LODs, popping in/out, or disappearing at near/mid distances.

Shipped as a single **`winmm.dll`** proxy. No `dxgi.dll` replacement, no D3D12 hooks, no overlays, no ReShade/OptiScaler conflicts, no required config file.

**v1.1** adds optional exposure of the other `CGameHardwareDependentGraphicsConfig` fields found alongside `modelQualityID` (quality IDs, feature toggles, shadow/field clip-distance scales, LOD distance scale, `RLRSampleScale`) via an optional `WildHeartsModelQualityFix.ini` next to `winmm.dll`.

## The problem

WILD HEARTS stores its per-preset graphics settings in `CGameHardwareDependentGraphicsConfig` (0x78-byte row, loaded by `WILD HEARTS.exe` 1.0.3.3 RVA `0x38cf3c0`). The hardware-default / Low rows load `modelQualityID` (`+0x28`) = 2, which makes static field meshes collapse to tiny proxy LODs close to the camera. Raising that field to **3** (the High-preset value) keeps the proper field-object LOD behavior.

## How it works

- `winmm.dll` is a proxy for the system `winmm.dll`: all 181 exports are forwarded by name/ordinal to `%SystemRoot%\System32\winmm.dll` (resolved lazily on first use).
- On startup it hooks the game's graphics-config row loader (`WILD HEARTS.exe` 1.0.3.3 Steam, RVA `0x38cf3c0`) with a prologue-validated MinHook detour.
- After each row loads, `modelQualityID` (`+0x28`) is floored to **3** by default. The check runs every time the game loads its graphics config, so it survives in-game graphics changes and "restore defaults".
- Optional explicit overrides from `WildHeartsModelQualityFix.ini` are applied after the floor (so `cfg_model_quality_id=2` can deliberately lower it for testing).
- **Fail-closed:** if the executable build / prologue bytes do not match, no hook is installed and nothing changes.
- No game installation files are modified. No anti-cheat / DRM bypass. No other modules are hooked.

## Install

1. Open the WILD HEARTS game folder: **Steam → WILD HEARTS → Manage → Browse local files → `00_game\target_origin\ex\`** (the folder containing `WILD HEARTS.exe`).
2. Copy **`winmm.dll`** into that folder.
3. Launch the game normally.

No other files are required. If another mod already places a `winmm.dll` in that folder, only one can be used. The fix is independent of `dxgi.dll`, so OptiScaler, ReShade, DLSS/FSR mods and other `dxgi.dll`-based tools can be used alongside it.

## Optional config: `WildHeartsModelQualityFix.ini`

Copy `WildHeartsModelQualityFix.ini.example` to `WildHeartsModelQualityFix.ini` next to `winmm.dll` and uncomment the keys you want. With no file, defaults are: `model_quality_floor=3`, all overrides off.

Flat `key=value`, `#`/`;` comments. All offsets verified from the 1.0.3.3 row loader (`0x1438cf3c0`). Overrides are in memory after each row load; the game may save them into its own settings on exit.

| Key | Offset | Type | Notes |
|---|---|---|---|
| `model_quality_floor` | `+0x28` | int 0..3 | Default 3. 0 disables the floor. |
| `cfg_preset_id` | `+0x24` | int | configPresetID (0=lowest, 2=hardware-default, 3=High, 4=low/custom). |
| `cfg_model_quality_id` | `+0x28` | int | modelQualityID override applied after the floor (2 = vanilla LOD bug). |
| `cfg_texture_filtering_id` | `+0x2c` | int | textureFilteringID (0..2). |
| `cfg_shadow_quality_id` | `+0x30` | int | shadowQualityID quality tier (0..2). |
| `cfg_reflection_quality_id` | `+0x34` | int | reflectionQualityID (0..2). |
| `cfg_gi_id` | `+0x38` | int | globalIlluminationID (0..2). |
| `cfg_cloud_quality_id` | `+0x3c` | int | cloudQualityID (0..2). |
| `cfg_particle_visible_id` | `+0x48` | int | particleVisibleNumType (0..2). |
| `cfg_procedural_density_id` | `+0x4c` | int | proceduralDensityID (0..2). |
| `cfg_enable_hdr` | `+0x59` | 0/1 | enableHDR. |
| `cfg_enable_motion_blur` | `+0x5a` | 0/1 | enableMotionBlur. |
| `cfg_enable_ao` | `+0x5b` | 0/1 | enableAmbientOcclusion. |
| `cfg_enable_dof` | `+0x5c` | 0/1 | enableDOF. |
| `cfg_rlr_sample_scale` | `+0x68` | float | `RLRSampleScale` — sampling scale for the engine's RLR (ray-marched reflection) system; default 1.0 (some low rows 0). Pre-existing value was 4.0 in one user row from an early experiment. |
| `cfg_shadow_clip_scale` | `+0x6c` | float | `shadowClipDistScale` — shadow clip / draw distance scale; default 1.0. **Effect untested.** |
| `cfg_field_clip_scale` | `+0x70` | float | `fieldObjectClipDistScale` — field-object clip / draw distance scale; default 1.0. **Untested.** |
| `cfg_field_lod_scale` | `+0x74` | float | `fieldObjectLODDistScale` — field-object LOD distance scale; default 1.0. 4.0 did **not** fix proxy LODs when `modelQualityID=2`. |

### What is `RLRSampleScale`?

`RLRSampleScale` (`+0x68`) is not related to LODs or shadows. KTGL strings and shader bindings show **RLR** is the engine's ray-marched reflection pipeline: `MergeRLRPass`, `MergeRLR2Pass`, `CPhysicallyBasedMergeRLRShader`, `CPhysicallyBased2MergeRLRShader`, `RLRMaxRaySamples`, `RLRSampleFadeStart`, `RLRPixelsPerStep`, `RLRRayMarchType`, `RLRReflectFarPlaneType`, `RLRContactHardeningType`, `RLRAvoidPenetrationType`, `RLRResolution`, `RLRSkipMaskThreshold`, `RLRWeightSourceLevelLimit`, `RLRLODCollectionStartWeight`, and `sRLR` + `sDist` textures read by the deferred ambient lighting pass. `RLRSampleScale` is therefore a scalar multiplier for the RLR reflection ray-march sampling; the exact acronym expansion is not printed in the binary. Changing it 1.0 ↔ 4.0 had no effect on the field-object LOD bug.

## Verify / uninstall

- Log: `%LOCALAPPDATA%\WildHeartsModelQualityFix\fix.log`
  - `config: loaded ...` and per-key `config: <key>=...` lines when the ini is present
  - `hook: installed base=... rva=0x38cf3c0 floor=3`
  - `cfgfix: row=... modelQualityID(+0x28) 2 -> 3`
  - `cfgsweep: row=... <field>(+0x...) old -> new` for each applied override
  - `hook: prologue mismatch ... skipped` means the game build is not the verified one (1.0.3.3 Steam).
- Uninstall: delete `winmm.dll` (and optional ini) from the game folder.
- Note: the game saves its own graphics settings; after removing the fix/overrides, raised values may persist until graphics settings are reset to defaults (or clear the saved row).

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
