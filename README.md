# WILD HEARTS Model Quality Fix

A tiny standalone fix for **WILD HEARTS** that keeps static field objects — trees, staircases, railings, piles of rubble and similar props — at their full model quality instead of dropping to tiny low-poly proxy LODs, popping in/out, or disappearing at near/mid distances.

Shipped as a single **`winmm.dll`** proxy. No `dxgi.dll` replacement, no D3D12 hooks, no overlays, no ReShade/OptiScaler conflicts, no required config file.

**v1.2** adds optional exposure of the other `CGameHardwareDependentGraphicsConfig` fields found alongside `modelQualityID` (quality IDs, feature toggles, shadow/field clip-distance scales, LOD distance scale, `RLRSampleScale`) via `WHLodFix.ini`, plus **hotkey live reload** (default `F2`).

## The problem

WILD HEARTS stores its per-preset graphics settings in `CGameHardwareDependentGraphicsConfig` (0x78-byte row, loaded by `WILD HEARTS.exe` 1.0.3.3 RVA `0x38cf3c0`). The hardware-default / Low rows load `modelQualityID` (`+0x28`) = 2, which makes static field meshes collapse to tiny proxy LODs close to the camera. Raising that field to **3** (the High-preset value) keeps the proper field-object LOD behavior.

## How it works

- `winmm.dll` is a proxy for the system `winmm.dll`: all 181 exports are forwarded by name/ordinal to `%SystemRoot%\System32\winmm.dll` (resolved lazily on first use).
- On startup it hooks the game's graphics-config row loader (`WILD HEARTS.exe` 1.0.3.3 Steam, RVA `0x38cf3c0`) with a prologue-validated MinHook detour.
- After each row loads, `modelQualityID` (`+0x28`) is floored to **3** by default. The check runs every time the game loads its graphics config, so it survives in-game graphics changes and "restore defaults".
- `modelQualityID` has only one config control: `model_quality_floor` (0 restores the original row value).
- **Hotkey reload:** a thread registers `reload_key` (default **F2**, `RegisterHotKey`) and on press re-reads `WHLodFix.ini`, applies the new overrides to every tracked loaded row in memory, and restores fields whose keys were removed. Deleting the file and pressing the key restores defaults (`floor=3`, no overrides).
- **Fail-closed:** if the executable build / prologue bytes do not match, no hook is installed and nothing changes.
- No game installation files are modified. No anti-cheat / DRM bypass. No other modules are hooked.

## Install

1. Open the WILD HEARTS game folder: **Steam → WILD HEARTS → Manage → Browse local files → `00_game\target_origin\ex\`** (the folder containing `WILD HEARTS.exe`).
2. Copy **`winmm.dll`** into that folder.
3. Launch the game normally.

No other files are required. If another mod already places a `winmm.dll` in that folder, only one can be used. The fix is independent of `dxgi.dll`, so OptiScaler, ReShade, DLSS/FSR mods and other `dxgi.dll`-based tools can be used alongside it.

## Optional config: `WHLodFix.ini`

Copy `WHLodFix.ini.example` to `WHLodFix.ini` next to `winmm.dll` and uncomment the keys you want. With no file, defaults are: `model_quality_floor=3`, all overrides off.

Flat `key=value`, `#`/`;` comments. All offsets verified from the 1.0.3.3 row loader (`0x1438cf3c0`). Overrides are in memory after each row load; the game may save them into its own settings on exit.

Value parsing: integer keys are clamped by the proxy to `0..31` as a safety guard only - **this is not an engine-verified range**. The engine stores these fields as 32-bit integers; the only values confirmed to work are the observed ones listed per key (quality IDs `0..2`, `configPresetID` `0`, `2`, `3`, `4`, toggles `0`/`1`). Values outside the observed ranges are untested and may select invalid tiers/resources or break rendering. Negative values, missing keys, or commented lines disable the override (restoring the row's original pre-mod value); byte toggles normalize any nonzero value to `1`; float keys accept `0..1000` (invalid, negative, NaN, or >1000 values are logged and ignored, restoring the row's original value).

### Live reload: `reload_key=F2`

Edit and save `WHLodFix.ini`, then press `reload_key` in-game (default **F2**). Names: `F1..F24`, `INSERT/DELETE/HOME/END/PGUP/PGDN/PAUSE/SCROLLLOCK/SPACE/TAB/BACKSPACE/ENTER`, or a virtual-key code like `0x71`. Changing `reload_key` takes effect after the next reload (press the old key once, then the new key).

**Live vs restart-required**
- `[live]` float scale keys (`cfg_shadow_clip_scale`, `cfg_field_clip_scale`, `cfg_field_lod_scale`, `cfg_rlr_sample_scale`) and post-process feature toggles (`cfg_enable_motion_blur`, `cfg_enable_ao`, `cfg_enable_dof`): read per-frame/per-pass; F2 applies them immediately. All three post-process toggles were confirmed live in-game (toggled at runtime via F2 with immediate visual effect).
- `[restart-required]` `model_quality_floor`, `cfg_enable_hdr`, config preset/quality IDs: cached by the engine at startup / graphics-config apply. Editing them live updates row memory but may have no effect or produce inconsistent rendering — confirmed `shadowQualityID=2` changed live broke lighting except at a narrow camera angle, and live `modelQualityID` changes did not change the cached field-LOD behavior. **Set these before launching the game.**

### Keys

| Key | Offset | Live? | Notes |
|---|---|---|---|
| `reload_key` | — | hotkey | Hotkey that re-reads `WHLodFix.ini` and reapplies all overrides (default `F2`). Accepts `F1`..`F24`, `INSERT`/`INS`, `DELETE`/`DEL`, `HOME`, `END`, `PAGEUP`/`PGUP`, `PAGEDOWN`/`PGDN`, `PAUSE`, `SCROLLLOCK`, `SPACE`, `TAB`, `BACKSPACE`, `ENTER`, or a virtual-key code `1..254` in decimal or hex (for example `0x71`). Invalid names/values are logged and ignored (the key falls back to `F2`). Registered with `RegisterHotKey`; a change takes effect after the next reload triggered by the old key. If registration fails (key already owned by another process), the reload hotkey is unavailable until the game restarts. |
| `model_quality_floor` | `+0x28` | **restart** | Integer `0..3`, clamped; default `3`. The only control for `modelQualityID` (`+0x28`): raises only rows whose original value is lower than the floor; never lowers a higher original value. `3` is the High-preset value that fixes static field-object proxies; `2` or `1` is a lower floor; `0` disables the floor and restores each row's original value (vanilla proxy-LOD bug returns). Applied when the game loads/configures a graphics row. Changing it live updates row memory only; the game caches field-LOD state at startup/graphics-config apply (confirmed: live edit had no visual effect). Logs `cfgfix` on load and `reapply` after F2. |
| `cfg_preset_id` | `+0x24` | **restart** | Integer stored in an int32 field; **the proxy clamps to `0..31` as a guard, not an engine-verified range** (`configPresetID`). Verified/observed values are only those listed below; other values are untested. Negative/omitted disables the override (restoring the row's original value if previously overridden). Observed values: `0` = lowest, `2` = hardware-default row, `3` = High preset, `4` = low/custom row. Overrides only this field; it does not rewrite the other quality IDs. Cached at startup/graphics-config apply — set before launch. |
| `cfg_texture_filtering_id` | `+0x2c` | **restart** | Integer stored in an int32 field; **the proxy clamps to `0..31` as a guard, not an engine-verified range** (`textureFilteringID`). Verified/observed values are only those listed below; other values are untested. Negative/omitted disables the override (restoring the row's original value if previously overridden). Observed tiers `0` = lowest, `1` = hardware-default/low, `2` = High. Set before launch; engine caches texture setup at graphics-config apply. |
| `cfg_shadow_quality_id` | `+0x30` | **restart** | Integer stored in an int32 field; **the proxy clamps to `0..31` as a guard, not an engine-verified range** (`shadowQualityID`). Verified/observed values are only those listed below; other values are untested. Negative/omitted disables the override (restoring the row's original value if previously overridden). Observed tiers `0` = lowest, `1` = hardware-default/low, `2` = High. Controls shadow quality tier/resolution/cascades, not shadow draw distance (use `cfg_shadow_clip_scale`). **Set before launch:** changing it live to `2` updated row memory but broke lighting except at a narrow camera angle. |
| `cfg_reflection_quality_id` | `+0x34` | **restart** | Integer stored in an int32 field; **the proxy clamps to `0..31` as a guard, not an engine-verified range** (`reflectionQualityID`). Verified/observed values are only those listed below; other values are untested. Negative/omitted disables the override (restoring the row's original value if previously overridden). Observed tiers `0` = lowest, `1` = hardware-default/low, `2` = High. Restart-required because the reflection pipeline is configured from the row at graphics-config apply; distinct from `cfg_rlr_sample_scale` (RLR sample density/quality). |
| `cfg_gi_id` | `+0x38` | **restart** | Integer stored in an int32 field; **the proxy clamps to `0..31` as a guard, not an engine-verified range** (`globalIlluminationID`). Verified/observed values are only those listed below; other values are untested. Negative/omitted disables the override (restoring the row's original value if previously overridden). Observed tiers `0` = lowest, `1` = hardware-default/low, `2` = High. Restart-required: global-illumination resources/settings are cached at graphics-config apply. |
| `cfg_cloud_quality_id` | `+0x3c` | **restart** | Integer stored in an int32 field; **the proxy clamps to `0..31` as a guard, not an engine-verified range** (`cloudQualityID`). Verified/observed values are only those listed below; other values are untested. Negative/omitted disables the override (restoring the row's original value if previously overridden). Observed tiers `0` = lowest, `1` = hardware-default/low, `2` = High. Restart-required: cloud/sky quality tier is read when graphics config is applied. |
| `cfg_particle_visible_id` | `+0x48` | **restart** | Integer stored in an int32 field; **the proxy clamps to `0..31` as a guard, not an engine-verified range** (`particleVisibleNumType`). Verified/observed values are only those listed below; other values are untested. Negative/omitted disables the override (restoring the row's original value if previously overridden). Observed tiers `0` = lowest, `1` = hardware-default/low, `2` = High; controls the particle visibility count/tier field. Restart-required: particle settings are cached at graphics-config apply. |
| `cfg_procedural_density_id` | `+0x4c` | **restart** | Integer stored in an int32 field; **the proxy clamps to `0..31` as a guard, not an engine-verified range** (`proceduralDensityID`). Verified/observed values are only those listed below; other values are untested. Negative/omitted disables the override (restoring the row's original value if previously overridden). Observed tiers `0` = lowest, `1` = hardware-default/low, `2` = High; procedural density tier. Restart-required: cached at graphics-config apply. |
| `cfg_enable_hdr` | `+0x59` | **restart** | Byte toggle `0`/`1` (`enableHDR`); any nonzero value is normalized to `1`; omitted/negative disables the override (restoring the row's original value if previously overridden). Restart-required: HDR output/swapchain color-space selection runs through the startup/graphics-config apply path, not through a raw row write; set before launch. |
| `cfg_enable_motion_blur` | `+0x5a` | **live** | Byte toggle `0`/`1` (`enableMotionBlur`); any nonzero value is normalized to `1`; omitted/negative disables the override (restoring the row's original value if previously overridden). **Live (confirmed in-game):** changing this row byte with F2 toggled motion blur at runtime with immediate visual effect; the pass reads the flag per frame rather than caching it at graphics-config apply. |
| `cfg_enable_ao` | `+0x5b` | **live** | Byte toggle `0`/`1` (`enableAmbientOcclusion`); any nonzero value is normalized to `1`; omitted/negative disables the override (restoring the row's original value if previously overridden). **Live (confirmed in-game):** changing this row byte with F2 toggled the effect at runtime with immediate visual effect; the pass reads the flag per frame rather than caching it at graphics-config apply. |
| `cfg_enable_dof` | `+0x5c` | **live** | Byte toggle `0`/`1` (`enableDOF`); any nonzero value is normalized to `1`; omitted/negative disables the override (restoring the row's original value if previously overridden). **Live (confirmed in-game):** changing this row byte with F2 toggled the effect at runtime with immediate visual effect; the pass reads the flag per frame rather than caching it at graphics-config apply. |
| `cfg_rlr_sample_scale` | `+0x68` | **live** | Float `0..1000` (`RLRSampleScale`); default `1.0` in most rows, some low rows use `0`. Invalid, negative, NaN, or >1000 values are logged and ignored, restoring the row's original value. **Live:** re-read per render pass; F2 applies immediately. Multiplier on sample density/quality for KTGL's RLR ray-marched reflection pipeline (`MergeRLRPass`, `MergeRLR2Pass`, `RLRMaxRaySamples`, `sRLR`/`sDist`); `>1` = denser/higher-quality reflection samples with more GPU cost, `<1` = sparser/cheaper, `0` may minimize/disable depending on engine handling (not visually characterized). Not related to field-object LOD or shadows; tested 1.0 vs 4.0 had no effect on the LOD bug. |
| `cfg_shadow_clip_scale` | `+0x6c` | **live** | Float `0..1000` (`shadowClipDistScale`); default `1.0`; invalid/out-of-range values are ignored and restore the original. **Live:** F2 applies immediately. Multiplier on the shadow clip/draw distance relative to the row value: `>1` keeps shadow-casting geometry/clip distance farther from the camera, `<1` pulls shadow range in. Does not change shadow resolution, cascade count, or quality tier (those are `shadowQualityID`, restart-required). Tested live at `0.5`, `1`, `2`, `4`, `6` with visible range changes, and up to `10`: values >1 brought in more distant shadow casters and improved nearby shadow detail, but models beyond the scene's shadow-cascade coverage still did not cast shadows. This field scales per-model shadow clip distance (`ShadowClipDistance`, property of `TypeInfo::Object::3D::Displayset::Model`); camera cascade/far limits (`ShadowCascadeStart`/`2Start`/`3Start`, `ShadowEraseFarStart`/`End` on `Camera::Perspective`) and per-light caster limits (`MaxShadowCasterNum` on `Light::Parallel`) are separate scene/engine properties, not in the hardware config row. Testing live with `cfg_field_clip_scale` / `cfg_field_lod_scale` raised as well still did not make the far models cast shadows, confirming the remaining limit is outside this config row. |
| `cfg_field_clip_scale` | `+0x70` | **live** | Float `0..1000` (`fieldObjectClipDistScale`); default `1.0`; invalid/out-of-range values are ignored and restore the original. **Live:** F2 applies immediately. Multiplier on field-object clip/draw distance (trees, rocks, props, etc.): `>1` keeps field objects present farther from the camera, `<1` culls them sooner. Independent of `model_quality_floor` (does not change model quality tier). Tested live at `1`, `2`, `4`. |
| `cfg_field_lod_scale` | `+0x74` | **live** | Float `0..1000` (`fieldObjectLODDistScale`); default `1.0`; invalid/out-of-range values are ignored and restore the original. **Live:** F2 applies immediately. Multiplier on the distance at which field objects switch LODs: `>1` delays LOD downgrades (keeps higher-detail meshes farther out, more geometry/GPU cost), `<1` switches to lower-detail proxies sooner. Tested live at `0.1`, `0.4`, `1`, `2`, `3`, `4`. **Does not replace `modelQualityID=3`:** with `modelQualityID=2`, `4.0` still collapsed to proxies. |

### Float scale keys in detail

- **`cfg_shadow_clip_scale` (`shadowClipDistScale`, `+0x6c`)** — shadow draw/clip distance multiplier relative to the row default `1.0`. Higher values keep shadow casters/clip distance farther from the camera; lower values pull shadow range in. It does not change shadow resolution, cascade count or quality tier (those belong to restart-only `shadowQualityID`). Verified live at 0.5/1/2/4/6, and tested up to 10. At 10, more far casters received shadows and near shadow detail improved, but distant models beyond the scene's shadow-cascade range still lacked shadows. Limits outside this config row: per-model `ShadowClipDistance` on `TypeInfo::Object::3D::Displayset::Model` is scaled by this value, while camera cascade/far settings (`ShadowCascadeStart`/`2Start`/`3Start`, `ShadowEraseFarStart`/`End` on `Camera::Perspective`) and per-light caster limits (`MaxShadowCasterNum` on `Light::Parallel`) cap shadow coverage independently. Raising `cfg_field_clip_scale` / `cfg_field_lod_scale` live as well did not make the remaining far models cast shadows, so the residual limit is outside the hardware-config row.
- **`cfg_field_clip_scale` (`fieldObjectClipDistScale`, `+0x70`)** — field-object clip/draw distance multiplier (trees, rocks, props). `>1` keeps field objects present farther; `<1` culls them closer. Verified live at 1/2/4.
- **`cfg_field_lod_scale` (`fieldObjectLODDistScale`, `+0x74`)** — multiplier on distance at which field objects switch LODs. `>1` keeps higher-detail models farther out (delays LOD downgrade, higher geometry cost); `<1` drops to lower-detail proxies sooner. Verified live 0.1/0.4/1/2/3/4. With `modelQualityID=2`, setting it to 4.0 did not prevent proxy collapse.
- **`cfg_rlr_sample_scale` (`RLRSampleScale`, `+0x68`)** — not LOD or shadow related. KTGL strings/shaders show RLR is the engine's ray-marched reflection pipeline (`MergeRLRPass`, `MergeRLR2Pass`, `CPhysicallyBasedMergeRLRShader`, `CPhysicallyBased2MergeRLRShader`, `RLRMaxRaySamples`, `RLRSampleFadeStart`, `RLRPixelsPerStep`, `RLRRayMarchType`, `RLRReflectFarPlaneType`, `RLRContactHardeningType`, `RLRAvoidPenetrationType`, `RLRResolution`, `RLRSkipMaskThreshold`, `RLRWeightSourceLevelLimit`, `RLRLODCollectionStartWeight`; `sRLR` + `sDist` textures are read by deferred ambient lighting). `RLRSampleScale` is a scalar multiplier for reflection ray-march sampling: `>1` = denser/higher-quality reflection samples with more GPU cost, `<1` = sparser/cheaper. Exact acronym expansion and formula are not printed in the binary; visual quality range not characterized yet. Changing it 1.0 ↔ 4.0 had no effect on the field-object LOD bug.

## Verify / uninstall

- Log: `%LOCALAPPDATA%\WildHeartsModelQualityFix\fix.log`
  - `config: loaded WHLodFix.ini ...` and per-key `config: <key>=... [live|restart-required]`
  - `hook: installed base=... rva=0x38cf3c0 floor=3 hotkey_reload=1`
  - `rowload: idx=... ptr=... raw_modelQualityID=...` (startup row tracking)
  - `cfgfix: row=... modelQualityID(+0x28) 2 -> 3`
  - `hotkey: key VK=0x71 pressed -> reloading WHLodFix.ini`, `hotkey: applied ...`, optional `hotkey: NOTE restart-required keys changed ...`
  - `reapply: row=... <field>(+0x...) old -> new` for live row updates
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
- Resulting DLL depends only on `KERNEL32.dll` and `USER32.dll`.

## Credits / license

- MIT License (see `LICENSE`).
- [MinHook](https://github.com/TsudaKageyu/minhook) (BSD 2-Clause) is vendored under `third_party\minhook`.

Not affiliated with Koei Tecmo or Electronic Arts. Use at your own risk.
