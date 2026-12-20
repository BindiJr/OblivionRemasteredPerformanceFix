# What we measured, what we changed, what we left alone

This page is for the curious: how the fix was found, the evidence behind each change, and the many ideas that were tested
and *not* shipped, with the reason. The plain-language version is in the [README](../README.md) and
[how-it-works.md](how-it-works.md).

All fixes are on by default in 1.0.0-beta. `RdgParallelTranslate=2` selects automatically (off on cards under 9.5 GB or CPUs under 8 logical processors),
and `FrameGenPacingTuning=1` selects Tuning Set B. `FrameGenPacingTuning` and `FrameGenCameraInfo` act with AMD's
FSR 3.1.4 DLL and do nothing with the game's own FSR 3.1.0 DLL. `HitchLedger` is a diagnostic, off by default.

Function addresses (`exe+0x...`) refer to the Steam build 19115871 of `OblivionRemastered-Win64-Shipping.exe` (Unreal
Engine 5.3). The fix itself never uses them: it finds every piece of code by byte pattern and checks it before changing
anything.

## How we measured

- **Test PC:** AMD Ryzen 7 5800X (8 cores, 16 threads), AMD Radeon RX 9070 XT 16 GB, 32 GB RAM, Windows 11, game on an NVMe
  drive.

- **CPU-limited runs** used a small window (720p or 854x480, FSR Performance or no upscaler, frame generation off), so the
  CPU side decides the frame rate. **Real-world runs** used 4K with FSR Performance and frame generation, Ultra with Shadows High, hardware ray tracing, and a 60 fps cap where noted.

- **Per-thread CPU time** for every named engine thread (GameThread, RenderThread, RHIThread, the old engine's
  OblivionThread, task helpers), frame times from PresentMon, GPU busy time.

- **Stack sampling and call counting** inside the running game to find where a thread spends its time, and the public
  Unreal Engine 5.3 source to name the functions involved (none of that source is in this repository).

- **A benchmark harness** ([benchmark.md](benchmark.md)) that starts a new game, flies a camera through fixed scenes,
  walks through doors and fast-travels, and records all of the above per scene, plus reference images.

- **Rules we kept to:**
  - Comparisons use repeated or interleaved runs; each section states whether these share a running game or use fresh launches. Two identical runs can differ by up to ±10%
    (NPCs move, weather changes).
  - Steady-state comparisons exclude the first 2-3 minutes after launch; start-up measurements include them (see "Game behaviour worth knowing").
  - Every change gets image checks: frozen, 8-frame-averaged reference images with the fix on and off, compared
    automatically against the difference between two identical runs.
  - **The rendered picture and game results are preserved; `NpcCreationPacing` and `CellBufferPacedEvict` change timing only.** Hardware ray-traced Lumen stays at
    `r.Lumen.HardwareRayTracing.LightingMode 3`.

## The bottleneck chain in Cheydinhal

Cheydinhal runs at 30-40 fps on a fast PC while Task Manager shows the CPU about 30% busy. The game runs two engines: the
2006 engine runs the world (AI, scripts, cells) on its own thread, and Unreal Engine 5 draws it. Each frame passes through
a chain of threads, and the slowest one sets the frame rate. Removing one limit exposes the next:

| Step | Limiting thread | What it was spending time on | Fixes |
|---|---|---|---|
| 1 | RenderThread, ~89% busy | copying bone matrices (a third of its time), rebuilding the sun every frame | `BoneUploadStores`, `AtmosphereDirtyFilter`, `AtmosphereLightFastPath` |
| 2 | RHIThread, 90-95% busy, while the helper threads were 60-88% idle | turning the frame's draw commands into DirectX 12 commands, alone | `RdgParallelTranslate`, `RdgSubmitBatch` |
| 3 | GameThread, 78-86% busy | the game's own logic: NPC perception and movement, animation, cloth, waiting for the old engine | `ClothConfigCache`; the rest is real game work |

Other changes target individual stalls and bugs: `PrepareCollisionBehindLoadingScreen` prepares collision before the picture returns, `DisplayModeCache` and `MenuScreenshotFilter` shorten menu opens, `NameLookupCrashGuard` guards a crash, and `RestoreFsrAfterAltTab` restores FSR after focus changes.

The following two result tables were measured with an earlier build. The 720p Cheydinhal table uses `BoneUploadStores`, `AtmosphereDirtyFilter`, `AtmosphereLightFastPath` and `RdgParallelTranslate`, with FSR Performance and frame generation off:

| View | Before | After | |
|---|---|---|---|
| Canal, noon | 30.6 fps | 42.7 fps | +40% |
| Chapel square, noon | 44.7 fps | 56.6 fps | +27% |
| Bridge Inn front | 53.3 fps | 64.9 fps | +22% |
| Canal, dusk | 32.2 fps | 43.9 fps | +36% |
| Canal, night | 34.1 fps | 48.6 fps | +43% |

RenderThread time per frame -21..-45%, RHIThread -35..-47%, 1% lows +30..+46% at 720p.

The broader comparison against the game without the DLL used the rendering, door, menu and alt-tab changes, at 4K (FSR Performance, frame generation, ray
tracing, Ultra with Shadows High) and CPU-limited at 720p; 2-4 runs per side, each a fresh game launch:

| What you notice | Stock game | With the fix | Change |
|---|---|---|---|
| Cheydinhal at 4K, average fps on screen (3 city views at noon, frame generation on) | 64 fps | 91 fps | +43% |
| Cheydinhal at 4K, 1% low fps (same views) | 50 fps | 68 fps | +35% |
| Cheydinhal when the CPU is the limit (720p, FSR Performance, no frame generation) | 45 fps (1% low 32) | 57 fps (1% low 40) | +25% |
| Stepping out of a door at 4K: worst frame after the loading screen (12 exits, median) | 187 ms | 95 ms | half as long |
| Stepping out of a door when the CPU is the limit: time lost to hitches in the first 5 s (6 exits, mean) | 0.63 s | 0.15 s | -77% |
| Opening the menu on the Graphics settings page at 4K | 0.74 s | 0.43 s | -43% |
| Opening the pause menu or the inventory at 4K | 0.35-0.36 s | 0.19-0.21 s | -45% |
| Alt-tab after using the inventory, map or character menu | FSR and frame generation stay off | back on at once | fixed |

CPU time per rendered frame at 4K (GameThread / RenderThread / RHIThread, ms): canal 16.2 / 18.8 / 14.3 stock,
17.5 / 12.5 / 9.1 with the fix; chapel square 14.5 / 18.4 / 12.9 -> 14.9 / 10.6 / 7.7; inn front 12.1 / 14.2 / 11.8 ->
12.3 / 10.3 / 6.8. Stock is held back by the render and RHI threads; with the fix the GameThread is the limit. The door
loading itself is unchanged (arrival 2.7-3.1 s after the door is used, both).

## Rendering: the CPU side of each frame

<a id="boneuploadstores"></a>

### Bone upload (`BoneUploadStores`)

[Explanation](how-it-works.md#boneuploadstores).

- **Found:** 32.7% of the RenderThread's samples were in one loop, the AVX2 variant of Unreal's ISPC
  `UpdateBoneData_CopyBones` (`exe+0x5C7550`). It copies the skeletons of every animated character into a GPU upload
  buffer: ~146 calls and ~7,200 bones per frame at the Cheydinhal chapel.

- **Why it was slow:** each bone's last 16 bytes were written with a masked store (`vmaskmovps`). The destination is
  write-combined memory (GPU upload heap, page protection `PAGE_WRITECOMBINE`). Masked stores defeat write combining
  there and are extremely slow.

- **The change:** the mask constant is `{-1,-1,-1,-1,0,0,0,0}`, i.e. "write exactly the low 16 bytes". A plain 16-byte
  store (`vmovups xmm`) writes the same bytes. This covers five sites: the AVX2, AVX and AVX-512 variants, chosen by the
  CPU. Each site's mask is verified at runtime before patching.

- **Result:** the loop went from 32.7% to 1.1% of the RenderThread, and 1% lows rose from 38.6 to 45.4 fps. The GPU
  receives byte-identical data.

<a id="atmospheredirtyfilter"></a>

### Atmosphere dirty filter (`AtmosphereDirtyFilter`)

[Explanation](how-it-works.md#atmospheredirtyfilter).

- **Found:** the sun light was fully removed from and re-added to the scene every frame. Each re-add loops over all
  ~13,000 primitives to build light interactions (`FLightSceneInfo::AddToScene`, `exe+0x1F1E890`).

- **Cause:** the game's weather and time-of-day plugin (`AtmosphericToolRuntime`) applies its values through reflection
  accessors. It calls `Set` and then **always** `PostSet` (`exe+0x4574080`), which calls
  `UActorComponent::MarkRenderStateDirty`, whether the value changed or not. That came to about 3,700 rebuild requests a
  second across the sun, moon, height fog, sky atmosphere and sky light.

- **The change:** the 15 accessor vtables are wrapped. The fix compares the object's bytes before and after `Set` and
  skips `PostSet` when nothing changed. Unreal's own setters behave this way: they dirty an object only when a value
  changes.

- **Result:**
  - `MarkRenderStateDirty` went from ~3,700/s to ~10/s, and sun re-adds from one per frame to zero.
  - The RenderThread became 13-20 percentage points less busy.
  - The frame rate didn't change yet, because the RHIThread was the next limit.

<a id="atmospherelightfastpath"></a>

### Light updates (`AtmosphereLightFastPath`, `AtmosphereLightCloudPath`)

[Explanation](how-it-works.md#atmospherelightfastpath).

- **Found:** from afternoon to sunset, the sun's Intensity, Temperature and IndirectLightingIntensity change a little
  every frame, so `AtmosphereDirtyFilter` alone still rebuilt the sun every frame for much of the day.

- **The change:** when only Intensity, Temperature, IndirectLightingIntensity or VolumetricScatteringIntensity changed on
  a non-static light, the fix calls `ULightComponent::UpdateColorAndBrightness` (`exe+0x304C150`), the call the stock
  setters for those four values make, instead of a full rebuild.

- **Result:**
  - `FScene::AddLight` went from 49.8/s to 0, and the RenderThread dropped 11.5 percentage points.
  - Screenshots taken while toggling the fix during a sunset show a smooth brightness curve with no step. The difference
    maps show only water ripples and swaying plants.

- **The cloud path (`AtmosphereLightCloudPath`).**
  - **Found (Echo Mine -> Brotch Camp):** the render thread re-added the sun every few frames
    (`FScene::AddLightSceneInfo_RenderThread` exe+0x2262080 -> `AddToScene`, ~9% of its samples on the walk). A
    probe of the forwarded Sets: Altar's weather blend changes the directional light's `CloudShadowOnSurfaceStrength`
    (+0x4BC) and `CloudScatteredLuminanceScale` (+0x4D0) (~2,000 changes a minute on the walk). UE 5.3 has no setter
    for either; they live in `FDirectionalLightSceneProxy` (copied in its constructor) and only the renderer reads them,
    for the atmosphere lights.
  - **The change:** when a Set changed only these two (and `AtmosphereLightFastPath`'s fields) on a movable directional light with a
    proxy, the game thread leaves the values for that proxy and skips PostSet; a wrapper of the proxy vtable's
    `SetAtmosphereRelatedProperties` (slot +0x118 of exe+0x75E9400, setter exe+0x3043800), which
    `FDeferredShadingSceneRenderer::Render` calls on the render thread for each atmosphere light every frame before
    anything reads the cloud values, writes them into the proxy (+0x2C8, +0x2D8) after the renderer's own values.
    Offsets from the constructor's copies (exe+0x301A92A); the component's proxy pointer (+0x3A8) found on first use.
    Values not picked up within 250 ms go the stock way (the next Set rebuilds the light); a light without a proxy
    (hidden: the moon by day) has nothing to update. At most one frame earlier than the rebuild.
  - **Result:** walk (480p, uncapped, one game, 5 on / 4 off taken in turn): render thread 8.3-10.1 -> 6.3-8.2 ms per
    frame (medians 8.6 -> 7.0), samples in the re-add 8.4-8.7% -> 0; game thread the same (11.2-13.3 vs 11.4-13.6 ms).
    The DLL's own check: before each change the sun's proxy held the light's previous values 2,021 of 2,021 times in a
    walk minute (0 out of step; mismatches only while loading, when no world frame is drawn). A static view where the
    clouds hold still (0 changes), switched every 10 s: 67.7 vs 67.4 fps.

**Weather transitions.** During a rain-to-clear blend below Echo Mine (480p, 60 fps cap, three runs each, taken in turn), handing over the sun's additional render-side fields reduced render-thread time from 6.9-7.9 to 5.5-6.4 ms. About 270 rebuilds every five seconds became none; before every update, the rendered sun held the expected previous values. The twelve-field path is limited to recently rendered sun and moon lights; other lights rebuild as before.

**The sky's light choice (1.1.0, issue #1 "Flickering Cloud Layer"; a bug in OblivionPerfFix 1.0.0-beta, not in the game).**
- **Found:** the game has three directional lights, all `bAtmosphereSunLight`: the sun (`DirectionalLight`, index 0),
  `Thunder` on the same actor (index 0, `bAffectsWorld` 0 at rest) and `DirectionalLight_Moon` (index 1).
  `FScene::AtmosphereLights[i]` (sky, sun disc, cloud lighting) is chosen in `ProcessAtmosphereLightAddition` only when a
  light is added (the brightest at that index; removal re-picks among the others). Stock, every weather light is
  re-added every frame (PostSet), so the choice follows the brightness. The filter and the fast path (and stock UE's own
  `UpdateLightColorAndBrightness`) do not re-pick, so a flash that took index 0 kept it while dimming.
- **Reproduced (2026-10-18, 480p, cloudy noon at Hircine's Shrine, Thunder made to affect the world and set 5000 -> 2
  -> 0 through its stock setter):** filter on: screen luma 75 -> 169 -> 22-27 (sky and clouds dark) -> 86; filter off
  (stock): 75 -> 168 -> 78/75 -> 75. The reporter's log shows a lit directional light that was not the sky light
  (8 per minute "not drawn as sky lights") at the shrine, i.e. Thunder lit.
- **The change:** on every Set of a light component the DLL notes whether it has a directional proxy and its
  `AtmosphereSunLightIndex` (offset from the property tables, 0x49C); while another lit directional light at the same
  index was Set in the last 2 s, or the light has a proxy but was not drawn as a sky light in the last 100 ms, its
  PostSets go through (rebuilt every frame, as stock), which re-picks the brightest. Afterwards: 72.6/69.7 (fix) vs
  73.0/70.4 (stock); the check counted only during the flashes and while the world loaded; 0 in normal play.
- **Also:** cloud values left for a proxy carry their component; they are dropped when the light is rebuilt or found
  without a proxy, and the render side writes them only into a proxy whose `LightComponent` is that component (a
  removed proxy's address reused by a later one got the old values before).

<a id="rdgparalleltranslate"></a>

### Parallel command translation (`RdgParallelTranslate`)

[Explanation](how-it-works.md#rdgparalleltranslate).

- **Found:** about 55% of the RHIThread's time went to replaying command lists that the render graph had already recorded
  in parallel on helper threads.

- **Cause:** in UE 5.3 only pass sets flagged `ParallelTranslate` (in practice, Nanite's raster passes) are translated on
  helpers. `FRDGBuilder::Execute` picks `Normal` or `Disabled` priority with a `setne r8b`. UE 5.5 changed the default to
  translate every such command list in parallel (`r.RHICmd.ParallelTranslate.Enable`).

- **The change:** one 4-byte write (`setne r8b` becomes `mov r8b,1`) sends every render-graph pass set down the parallel
  path that 5.3 already uses for Nanite. Ray-tracing commands (shader bindings, acceleration-structure builds, ray
  dispatches) are issued on the immediate command list, so they stay on the RHIThread in their original order. We checked
  this in captures at three locations.

- **A crash found and fixed on the way:** an Unreal 5.3 bug ended the game with
  `D3D12DescriptorCache.cpp:772 Unable to reserve slot`. A brand-new command context can ask the shader-visible
  descriptor heap for a slot (a structured-buffer UAV clear) before it has a descriptor block. More parallel translation
  creates more fresh contexts, so this happened, mostly when the fix was switched on during a full-screen video. The fix
  wraps the heap's `GetTotalSize` so that a context without a block gets one first, exactly as opening its command list
  would. Without this guard, parallel translation stays off.

- **Buffer safety (UE-217692):** a view created while its buffer moves can miss the rename notification and retain a resource freed a frame later. One crash in five launches occurred two seconds after an area load in `FD3D12ContextCommon::UpdateResidency`. The stock engine has this race too. Parallel translation also needs frame-start moves to finish before commands are translated, or writes may target the old copy. With `ViewRenameGuard` on, a frame fence orders frame start before translation and buffer defragmentation stays enabled. Otherwise buffer tidying pauses before translation is enabled (250 ms safety interval), is re-paused if an Engine.ini value enables it, and resumes one second after translation stops. Translation stays off if the safety variable cannot be found. Texture tidying is left alone; it moves about one texture a second.
- **Safety evidence:** about 50 further area loads in 11 launches, some moving 32 times more memory per frame, did not reproduce the rare crash without the pause. A probe found no stale view. With the pause, there were no crashes or stale views in 42 million binds; fps across six scenes stayed within noise. Pausing cost +0.3 GB on average, up to +0.7 GB after several worldspace changes. Six 720p scenes averaged 8.04 GB stock, 8.70 GB with paused tidying, 8.33 GB with tidying running, and 7.88 GB with parallel translation off. Roughly half the extra 0.6-0.7 GB was the pause and half was translation's own command memory.

- **Memory range:** keeping GPU scene buffers in place reduced the pause's cost in one six-scene comparison (8.94 vs 8.99 GB, three fresh launches per side). Other routes measured 0.65-1 GB over stock; switching translation off saved 0.7-0.95 GB. Current automatic mode, `RdgParallelTranslate=2`, disables translation on cards under 9.5 GB: at an 8 GB card's ~7 GB budget, 1440p FSR Performance High, Rumare/road walk ran at 30/39 fps with translation, 48/55 without, against 39/46 stock. The extra command memory is 0.4-1 GB.
- **Result:**
  - The RHIThread went from 82-93% to 53-59% busy.
  - **+22% to +25% fps** where the CPU is the limit.
  - Reference images with the fix on and off match (SSIM 0.99, brightness within 0.6%).

<a id="rdgsubmitbatch"></a>

### Submission batching (`RdgSubmitBatch`)

[Explanation](how-it-works.md#rdgsubmitbatch).

- **Found:** with `RdgParallelTranslate`, each parallel chunk became its own GPU submission: ~115 per frame instead of ~5. The driver pays
  a fixed cost at each one: +2.4 ms of GPU time per frame. At 4K, where the GPU is the limit, `RdgParallelTranslate` alone cost about 5%
  fps.

- **The change:** finished chunks are held back briefly (never longer than 1 ms) and handed over in groups of up to 32.
  The engine's own payload merge then submits each group at once. Order is always kept, and anything that cannot be merged
  safely goes out alone as before.

- **Result:**
  - About 25 submissions per frame, and GPU time per frame 15.7 ms down to 12.2-12.6 ms at the canal.
  - In a GPU-limited test (render scale 200) it ran 38.5 fps, against 35.8 without batching and 34.0 with parallel
    translation off. So `RdgParallelTranslate` and `RdgSubmitBatch` together help also where the GPU is the limit.

<a id="gpusceneparallelupload"></a>

### Scene data uploaded on helper threads (`GpuSceneParallelUpload`)

[Explanation](how-it-works.md#gpusceneparallelupload).

**Measured:** Kvatch C, the arrival's worst frame 50-55 -> 38-43 ms (480p and 4K FSR Performance with frame generation); Imperial City flight -5.5 % ms over budget; same images.

<a id="clothconfigcache"></a>

### Cloth config cache (`ClothConfigCache`)

[Explanation](how-it-works.md#clothconfigcache).

- **Found:** `FClothSimulationProxy::Tick_GameThread` re-runs `FClothingSimulationConfig::Initialize` for every simulated
  cloth piece every frame. That is a deep copy of every level of detail's property collection (stiffness, damping, wind,
  collision thickness...). This is stock UE 5.3 behaviour and is unchanged up to 5.6. At the chapel square that was
  ~2,000 copies a second and 8% of the GameThread.

- **The change:** the call (`exe+0x53CEEFE`) is redirected. The copy is skipped when the five arrays the solver reads are
  already byte-identical. After every real copy the fix checks that copy and source compare equal; if that check ever
  fails, the fix switches itself off.

- **Result:**
  - The copies went from 2,056/s to 0.5/s (99.98% skipped; the real copies were all genuine flag changes).
  - GameThread time per frame went from 12.99 to 12.46 ms.
  - Frozen images on vs off: SSIM 0.992, the same as off vs off.

<a id="watercapture"></a>

### Water pictures redrawn without work nobody sees (`WaterCaptureFsrSkip`, `WaterCaptureNoRhiFlush`, `WaterCaptureNoOcclusionWait`, `WaterCaptureFastMeshScan`)

[Explanation](how-it-works.md#watercapture).

- **Found (2026-10-22, Imperial City flight, 4K at the test PC's play settings):** the stone-bridge and lake hitches were
  render-thread-bound frames. The render thread was in `UpdateWaterInfoRendering_RenderThread` (exe+0x42EEDA0, UE 5.3
  Water plugin): three standalone `FSceneRenderer`s (ground depth, water bodies, dilation) into a zone's 32 x 32 or
  256 x 256 water-info texture. Trigger: `AWaterZone::OnLevelChanged` / `AddWaterBodyComponent`, i.e. every World
  Partition level streamed in or out that holds a landscape proxy or a water body touching the zone. A timing probe
  counted about 155 zone updates per flight, none with the same inputs as the zone's previous update, so skipping
  updates is never identical.
- **What each update did that the result does not need:**
  (1) AMD's FSR3 FX system `PostRenderOpaque` (vtable slot exe+0x799AF18) re-creates its `FFXFSR3SceneColorPreAlpha`
  texture whenever a renderer's scene colour has another size: once at the water size, then again at full size for the
  next main view (97 % of the callback is `RHICreateTexture`). The copy is read only by FSR3's upscaler; the water views
  use no anti-aliasing method and are never upscaled, and the main view copies its whole scene colour over the texture
  before its upscaler reads it.
  (2) A scene renderer created on its own defaults to `bIsFirstSceneRenderer = true` (SceneRendering.cpp), so each water
  renderer calls `EndFlushResourcesRHI` (exe+0x26B77C0): the render thread waits until the RHI thread has translated
  everything queued. UE's own non-first view families of a frame skip that flush; the main renderer still flushes once
  per frame.
  (3) With the flush gone the wait moved to `FSceneRenderer::WaitOcclusionTests` (exe+0x22EC8E0): each renderer waits on
  the occlusion fence the previous renderer pushed. The fence protects reads of occlusion-query results, and every read
  goes through the view's `FSceneViewState`; the water views have none (WaterInfoRendering.cpp), so they read no results.
  The renderers still push their own fences, so the main view still waits on the latest one, which follows its own
  previous-frame queries in RHI order. A renderer with several view families switches the skip off for the session.
  (4) `FEnableWaterInfoMeshesScoped` (exe+0x42B0540) runs twice per update and reads every scene proxy's
  `PrimitiveComponentId` (a cache miss per heap object) to find the few in the view's `ShowOnlyPrimitives` set. `FScene`
  keeps the same ids packed index for index in `PrimitiveComponentIds`; both arrays change only together inside
  `FScene::UpdateAllPrimitiveSceneInfos`, and the constructor runs outside it.
- **The change:** the water-info render's entry is detoured to mark a thread-local scope. Inside it only: (1) the FSR3
  callback returns at once, (2) `EndFlushResourcesRHI` returns at once, (3) `WaitOcclusionTests` returns at once, and
  (4) the mesh scan reads the packed ids with the stock set lookup and runs the game's constructor on a stand-in scene
  that lists only the matching proxies, so the game's code does its own test, enable and append. Per call it falls back
  to the game's scan when the scene's two array getters are not as expected, the arrays differ in length, or the first
  or last packed id is not its proxy's own id. Each function is found through its single caller (or its unique body)
  and its first bytes are checked; any miss leaves that part off. Installed at start-up (version.dll route) when any of
  the four keys is on, then live.
- **Why identical:** reviewed independently from the UE 5.3 source for each key. A forced re-draw of every water zone
  with the keys off and on gave bit-identical raw texture values (10 zones, 32 x 32 and 256 x 256); the maintainers'
  check mode of the mesh scan compared every fast scan with the game's (no difference, no fallback); screenshots of
  the bridge and the lakes: the same within the run-to-run variation.
- **Results** (showcase flight, the test PC's play settings: 4K, FSR Performance, frame generation, 60 fps cap; one
  held game, keys switched live): `WaterCaptureFsrSkip` + `WaterCaptureNoRhiFlush`, A,B,A,B: render-thread-bound time
  over 16.7 ms 889 / 588 -> 411 / 368 ms per flight, frames of 33 ms or more 67 / 37 -> 37 / 28, all frames' time over
  16.7 ms 3,731 / 2,958 -> 2,886 / 2,558 ms; the water-info frames' share of the slow frames' excess 22-24 % -> 15 %.
  `WaterCaptureNoOcclusionWait` on top, A,B,A,A,B: render thread per water update 7.5 -> 5.1 ms (1,183 -> 799 ms per
  flight), render-thread-bound time over 16.7 ms 318 -> 223 ms; frame totals within the run-to-run noise.
  `WaterCaptureFastMeshScan`: the constructor's own time was measured with a timer on maintainer slices of this flight
  (not in the public benchmark), so no number is quoted here; it is small next to the three others.

<a id="raytracingbuildbatch"></a>

### New objects' ray-tracing structures built together (`RayTracingBuildBatch`)

[Explanation](how-it-works.md#raytracingbuildbatch).

- **Found (2026-10-21, Imperial City flight, 4K, DLSS Performance, RTX 4090):** the climb above the Niben has one frame
  (97.6 s into the flight) with 42-50 ms of GPU busy against ~14 ms around it, in every pass; no engine setting moved it
  (ray tracing of skinned meshes and landscape, skin cache, water, scalability groups). A PIX capture of that frame,
  replayed with timings: ~145 back-to-back acceleration-structure builds for newly loaded static meshes, each after its
  buffer uploads and followed by a UAV barrier, 65-350 us each whatever the size (12 to 7.6k triangles), no overlap.
  The flight's 41.2 s frame is the same pattern (a 35-build block).
- **Where:** `FRayTracingGeometry::InitRHI` (exe+0x26823C0) -> `CreateRayTracingGeometry` (exe+0x266FBA0, priority
  Normal) -> `RequestBuildAccelerationStructure` of the geometry manager (exe+0x26C47C0). With
  `r.RayTracing.Geometry.MaxBuiltPrimitivesPerFrame` <= 0 (the game: -1) or priority Immediate it builds at once on the
  immediate command list (its own scratch buffer, then a barrier); otherwise it queues the request, and
  `ProcessBuildRequests` (exe+0x26C2760) builds the queue as one batch at the start of the scene's ray-tracing update
  (exe+0x1D51E60, called by `FDeferredShadingSceneRenderer::Render`, exe+0x1D5BC90). A budget is not an option: with
  50000 the game hit DEVICE_HUNG in 3 of 3 runs.
- **The change:** `CreateRayTracingGeometry`'s call goes to a gate. While the switch is on, a Normal request from
  InitRHI, on the render thread outside a scene render, with the budget <= 0, for a geometry that is neither fast-build
  nor allow-update (the skin cache refits those before the batch would run), enters the request function past its
  "build at once" test, on its queue path; everything else calls the game's function. `Render`'s vtable slot holds a
  wrapper that, when requests are queued, first calls `ProcessBuildRequests` on the frame's command list. Checked
  before writing: the call site's shape, the request function's prologue and its budget test, the ray-tracing update's
  call to `ProcessBuildRequests`, `Render`'s single vtable slot in .rdata; anything else: not installed, one log line
  (the self-test changes one byte of the request function and checks that). Installed at start-up on the version.dll
  route; on the OBSE64 route (loaded after the game's code started) it stays off with one log line. Then live.
- **Why identical:** the same geometries get the same builds (inputs, flags, build mode), in the same frame, before the
  frame's ray-tracing gather; a geometry released while queued drops its request (the engine's `ReleaseRHI`). An
  offline D3D12 test with the frame's meshes: 71 builds one at a time 16.0 ms, as one batch (one barrier) 0.8 ms.
  Image check (`water-visual`: the climb flight, then two hovering views of the Niben; switch off twice and on twice,
  WaterRebuildSpread on in all four): the same as the off-versus-off floor (niben-bridge SSIM 0.99; niben-above 0.79
  against 0.78 between the two off runs, which differ by fine outlines along every edge of the frame).
- **Memory, and a cap:** with no scene render (a loading screen) the queue held a whole load for one call: 2,445
  builds and 1.23 GB of scratch at an Anvil dock exit, one 52-117 ms call on the render thread (measured by LTSharpe on
  an RX 9070 XT, where the video memory peak stayed 11.5-11.6 GB and the stock game ran those builds' GPU work in one
  frame as well, ~450 ms against ~55 ms batched). So a request that would take the queued builds' scratch past 64 MiB
  first has the queue built: in the gate, before it is queued (the request index Create stores in the geometry at
  +0x9C then stays the queued one), with the game's `ProcessBuildRequests` on the immediate command list that the
  "build at once" path uses there. The queue is the manager's own request array (count +0x30, free count +0x5C,
  entries +0x28 of 0x18 bytes with the geometry at +8, allocation bits +0x38 / +0x48, as the queue path writes them,
  checked at install): a request the engine drops is not counted. A batch's scratch is one buffer (the engine splits a
  batch only at 2 GB); stock makes one per build, each living until the GPU has finished. Not measured on an 8 GB card.
- **Results** (1.2.1 base + this switch only, stock Engine.ini, the runner's pinned runs, profile `promo-dlss`: 4K,
  DLSS Performance, ray tracing mode 3; RTX 4090): `showcase`, a fresh game per run, off / on, three rounds (the first
  side alternating; `tools\Run-Benchmark.ps1 -Scenario showcase -Profile promo-dlss -Pass perf -FixIni @{
  RayTracingBuildBatch = 0 }`, then `= 1`). GPU busy (PresentMon) of the 97.6 s frame 37.1 / 45.1 / 31.9 -> 18.8 /
  20.0 / 21.0 ms, of the 41.2 s frame 52.1 / 67.3 / 62.6 -> 22.1 / 20.4 / 23.9 ms; frames >= 33 ms 158 -> 133 per
  flight, hitches 47.7 -> 44.3, fps 54.5 -> 55.4, 1% low 25.9 -> 26.4. (In one on run PresentMon had no GPU data for
  30 frames at 99.2-99.8 s and then booked 320 ms on one 28 ms frame: left out.) In one game on the 28 s
  `showcase-climb` cut, three passes each (a build with this series' other switches on in both sides): the spike
  frame's GPU busy 51.7 / 50.3 / 36.8 -> at most 19.3 ms. With
  Lumen's hardware ray tracing off (profile `cpu-nort`) the game still builds these structures; the switch batches them
  (1,841 builds in the first minute, 13 batches, longest call 5.4 ms) without errors.

<a id="separableskinabove4k"></a>

### Magenta skin specks on wide renders (`SeparableSkinAbove4K`, game bug)

[Explanation](how-it-works.md#separableskinabove4k). It changes how skin is shaded on renders wider than 3840; on by
default since 1.2.4 (a game bug fix, user decision 2026-10-31).

- **The bug:** the contributor's clips of play (DLSS DLAA on a 5120-wide ultrawide): glowing magenta points with a bloom halo
  on a skirt's studs and a hand, in short bursts while the character moves in sneak, in sunlight; none in 20 DLSS
  Quality frames. Steam reports from April 2025 (the game's own DLSS 3.7) describe the same with DLAA, gone in Quality,
  "with a lower resolution" or "Effects below Ultra" (unmeasured claims).
- **Bisect** (in play at the spot, one change per restart, Engine.ini [SystemSettings]; checked in probe games
  that these lines beat the Effects group): Effects High, clean. Effects Ultra vs High differ
  in 16 variables. r.MaterialQualityLevel 1, purple. r.SSS.Quality -1 + r.SSS.HalfRes 1 + r.SSS.SampleSet 1, clean
  (flicker); without HalfRes, purple. r.SSS.Checkerboard.NeighborSSSValidation 1, purple; r.SSS.Checkerboard 1,
  purple. FSR Native AA instead of DLAA, purple (not DLSS). The stock game (no DLL), purple.
  r.SSS.Burley.Quality 0, **clean**. r.SSS.Burley.MinGenerateMipsTileCount 1000000, purple. NumSamplesOverride 64 +
  BilateralFilterKernelFunctionType 0 + EnableProfileIdCache 0 + r.SSS.Filter 0, purple. So Burley's own full-resolution
  sampling makes the specks; only half resolution or the separable method avoid them.
- **A GPU capture** (PIX) was tried to find the pass; the three frames caught
  had no specks (the weather had turned overcast), and a shader-level fix is out of reach anyway.
- **Cost and picture:** measured by the contributor (pull request #35); we have no display that wide.
- **100 % or width?** Every render with specks was 5120 wide (the contributor's ultrawide, and 5120x1440 in the Steam report); the
  clean ones 3413 (DLSS Quality) and 2560 (half-resolution skin scattering). That fits "100 %" and a width limit alike;
  not measured. A first build switched at r.ScreenPercentage 100; the width rule (wider than 3840) replaced it.
  Then a play session at 4K 16:9 with DLAA (3840x2160, a 100 % render): no specks (one session, by eye). So it is not
  "100 %"; something in the render's size. 3840x2160 has more pixels (8.3 MP) than the 5120x1440 of the Steam report
  (7.4 MP, specks), so the width rather than the pixel count fits, if that report is right; the cause inside Burley was
  not found (the PIX frames missed the specks). A 5120x1440 window on this PC would separate width from pixel count.
- **The option:** r.SSS.Burley.Quality set to 0 while the render width (the game window's client width x
  r.ScreenPercentage / 100) is over 3840, the replaced value back at or below it; read and written through the game's
  console manager (both copies of the int), once per second; the window found as the process's visible UnrealWindow.
  The 100 % build followed DLSS DLAA / Quality / Balanced / DLAA (0 / 1 / 1 / 0) in a probe game. Self-test: the switch
  logic against a fake variable, percentage and window width (8 checks).
<a id="hdrgamma22"></a>

### HDR shadows re-decoded as gamma 2.2 (`HdrGamma22`, trade-off, on)

[Explanation](how-it-works.md#hdrgamma22). Off by default (an optional tweak), HDR only: it changes the HDR picture on purpose.

- **The cause and the result, measured** by the contributor (window captures in FP16 scRGB, HDR vs SDR, before and
  after): pull request #36. We cannot switch HDR on in our hidden benchmark game, so we have not measured it.
- **Where the curve is.** An ACES-style tone scale:
  - Built at exe+0x26C03D0 on any HDR setting change, detected per frame at exe+0x37E52F0.
  - Kept in a 20-float block at exe+0x8DD9340: min point; mid point (4.8 nits, slope 1.55); max point;
    coefsLow[5] and coefsHigh[5] (quadratic B-spline, 3 segments each, log10); SceneColorMultiplier.
  - Copied by its one getter, exe+0x26C0790, to the DeviceEncodingOnly pass, a pass with the ACES shader parameters,
    and a shader next to the UI composite.
  - Only exe+0x26C03D0 writes the block. Read live, it matches the curve re-implemented here: input 0.18 gives the
    Mid-Tone, 15.000 nits.
- **The fit** (prototyped offline, the same in the DLL):
  - Least squares in log10 output for the target g(stock).
  - The floor, the peak and the mid join (value and slope) are constraints.
  - A grid search over the split points; the stock split leaves most of the low spline in invisible black, ±50 %.
  - Worst error from 0.1 % of W up: 5.8 % at Mid-Tone 15, 5.3 % at 20, 5.7 % at 10 with black floor -2. Under
    2.5 % from 0.5 % of W.
  - Monotonic. 68 ms per fit, on the monitor thread.
- **Cost:** an 80-byte compare per frame on the game thread; the fit only after a settings change. Not benchmarked.
- **Trade-off:** it changes the picture by design. On by default, since the stock HDR shadows sit 1.7-2.7x above SDR on
  a monitor; `HdrGamma22=0` gives the game's curve. SDR is never touched.

<a id="physanimnoemptylock"></a>

### No exclusive physics lock for animation parts with nothing to move (`PhysAnimNoEmptyLock`, 1.2.3)

- **What the game does:** each character's `UPhysicalAnimationComponent` ticks in TG_PrePhysics and calls
  `UpdateTargetActors` (exe+0x354EA80), which takes the physics scene's write lock, copies the mesh's bone-space
  transforms and loops over `DriveData` (the bodies a physical-animation profile drives). In ~600,000 calls (Brindle Home
  corral, its control spot, `actors-battle`) `DriveData` was always empty. At the corral the horses' Control Rig traces
  hold read locks on helper threads, so each empty call waited ~38-41 us (6 us elsewhere): ~0.9 ms per frame for 23
  components, and the waiting writer held up the helpers' next traces.
- **The fix:** return at once when `DriveData.Num() <= 0` and the mesh has no pending parallel animation task (the
  lambda's first call, `GetBoneSpaceTransforms`, would complete such a task; possible on the teleport path). Identical:
  without a pending task the skipped code only locks (a TLS recursion count and an SRW lock), fills and frees a
  temporary and loops zero times. Found by pattern (entry, the lambda's `DriveData` compare, the pending-task compare);
  any mismatch leaves it off with a log line. Start-up only (version.dll route), then live.
- **Measured** (1.2.3 candidate, Ryzen 7 5800X + RX 9070 XT, `playlog-spots` scene `brindle-corral-hold`): `small`, live
  A/B in one game: TG_PrePhysics -0.98 ms, frame -0.59 ms. 4K, FSR Performance, frame generation, 60 fps cap, together
  with `RigTraceReuse`, live ABBA x2: game-thread work 11.02 / 10.48 / 10.24 / 10.59 -> 9.68 / 8.85 / 8.79 / 9.36 ms
  (-1.41), period 16.99 -> 16.74 ms (excess over 16.7 ms 0.29 -> 0.04, 87 % removed). Riding among the horses was
  measured too, but without a public way to mount a horse in the benchmark yet, so we give no number.

<a id="rigtracereuse"></a>

### A horse's repeated ground traces answered once (`RigTraceReuse`, 1.2.3)

- **What the game does:** the horses' Control Rig runs `FRigUnit_SphereTraceByTraceChannel` (exe+0x4B83E90, a
  `SweepSingleByChannel` against the ground) as a pure node that the rig VM re-runs for each consumer of its result.
  At the corral each horse made 106 traces per frame, 91.5 % of them bit-identical repeats of an earlier trace of the
  same rig run, on the same thread, 20 us to 2 ms later (~9 distinct traces, each ~12 times): 6-10 ms of helper time
  per frame, each trace holding the scene's read lock.
- **The fix:** inside one `UControlRig::Execute` (exe+0x4AB6250; a per-thread generation bumped at its entry and exit),
  a trace whose inputs (rig context, owner component, owner actor, world, start, end, radius, channel and the
  rig-to-world transform) are bit-identical to an earlier one of the same run gets that trace's outputs (hit flag,
  location, normal). Anything else runs the game's trace; nothing is kept across runs.
- **Equivalent, not identical:** the repeat asks the same scene the same question microseconds later on the same
  thread; a different answer needs a body write from another thread in between, an interleaving the game does not
  order. One caveat: if such a write lands between a trace and its repeat, another trace made in between can already
  see the new state while the repeat keeps the old answer, a combination the game would not produce in that order;
  it is the same unordered race the game already varies from frame to frame. Verify mode (`RigTraceReuse=2`, the
  repeats run and are compared): 0 differences in ~536,000 repeats standing at the corral, ~960,000 riding among the
  horses and ~1.09 million with wolves and a troll fighting by them.
- **Measured** (`small`, live ABBA x2 at `brindle-corral-hold`, with `PhysAnimNoEmptyLock` on): standing -0.53 ms
  frame, -0.47 ms TG_PrePhysics; the game thread's scene-lock waits
  0.57-0.86 -> 0.08-0.13 ms per frame, the helpers' read-lock waits 2.0-2.9 -> 0.2-0.4 ms. The NPCs' rig trace (another
  unit) repeats 67-75 % in crowds too, but reusing it showed no measurable gain: not shipped.

<a id="chaosmaxpayloadsize"></a>

### Large collision shapes filed in the search tree (`ChaosMaxPayloadSize`, 1.2.3)

- **What the game does:** every Chaos scene query (`TAABBTree` sweep, overlap, raycast; game thread, helpers' rig
  traces, the physics thread's broad phase) first tests every element of the tree's `GlobalPayloads` list: elements whose
  bounds exceed `p.MaxPayloadSize` (100000 cm). This game's static tree holds ~730 of them (~713 columns with z exactly
  -80000..+80000 cm, 4-50 m wide, spread over the whole map, and a few boxes up to 8 km), so each query made ~730
  pre-filter calls and bounds tests before the tree found ~14 candidates: 117-154 thousand list tests per game-thread
  frame at the Imperial City Waterfront, Vilverin and the Skingrad forest, 95 % of all elements visited.
- **The fix:** `p.MaxPayloadSize` 100000 -> 10000000 at start-up, before the engine reads its settings and before any
  physics scene exists (both routes), only while it holds the game's 100000; an Engine.ini line is applied later and
  wins; the trees read the value when they are created. Found through the console variable's registration (found once,
  value in .data, read elsewhere in the code); otherwise off with a log line. The live value is logged.
- **Equivalent, not identical:** the list loop and the tree's leaves run the same pre-filter and the same bounds test on
  the same stored bounds and call the visitor with the same payload; tree nodes only skip elements whose bounds miss the
  query. So overlaps visit the same set and sweeps/raycasts keep the same closest hit; only the visit order changes
  (stock visits the big elements first). That matters only for an exact tie: a raycast starting inside a column and
  another body at once (distance 0) stops at the first one visited. The columns' distance-0 stops kept the same share of
  raycast visits (0.278 % stock vs 0.287 % with the fix, Vilverin + `sk-d`); ties among the tree's own bodies already
  depend on its shape, which the game varies as cells stream in. Overlap candidates per overlap query 2.766 vs 2.756.
- **Measured** (1.2.3 candidate, Ryzen 7 5800X + RX 9070 XT). `small`, live ABBA: game-thread ms per frame -0.65
  (`skingrad-spots` `sk-d`) and -0.72 (`ic-spots` `ic-vilverin-pass`); query time on the game thread 3.07 -> 1.32 ms per
  frame, elements per query 385 -> 14. 4K, FSR Performance, frame generation, 60 fps cap, start-up key A/B/A over three
  launches: game-thread tick work 9.36 / 9.81 / 9.37 / 10.14 -> 8.11 / 8.85 ms (`sk-d`, -1.19) and 8.60 / 8.72 / 8.99 /
  9.02 -> 7.60 / 7.61 ms (Vilverin, -1.22); time over 16.7 ms per frame 0.51 -> 0.25 (-50 %) and 0.83 -> 0.56 (-32 %).
  Doors (tree rebuilds with the extra leaves), `small`, A/B/A: no added hitch. End screenshots: same positions within 1 cm.

<a id="lumenscancull"></a>

### Lumen's object check reads only what can change (`LumenScanCull`, 1.4.0)

[Explanation](how-it-works.md#lumenscancull).

- **What the game does:** every frame the surface-cache update runs `FLumenSurfaceCacheUpdatePrimitivesTask` over every
  allocated primitive group (`exe+0x1FBF320`, the UE 5.3 task unchanged): distance from the view origins to the group's
  box and a resolution estimate decide whether a group without cards gets an add request or a group with cards a remove
  request. With one group per instance this is 1.5-2.0 million 80-byte groups in the open world; outdoors only 2-4 % of
  them are in a 64-group block that can emit anything.
- **The fix:** blocks of 64 group indices with a summary (box over the card candidates, largest extent, flags for
  cards, recent adds, merged, far-field and broken groups); a block is skipped only when it is not dirty and every
  candidate provably fails this frame's test (bounds with a 1e-4 margin over the stock's float rounding); every other
  block runs the game's own task body over its range on the same task object, so requests come in the same order. Dirty
  comes from `PrimitiveGroupIndicesToUpdateInBuffer`, read at the scan's start and at the lists' reset. The approach is
  Epic's (UE 5.6.0, two-level culling of this scan); the block form and the hooks are ours.
- **Checked:** the whole task body is the byte pattern. In the whole `.text`, the functions that write group fields
  (remove / add of mesh cards, and the scene-primitive update) are called only from the 5.3 call sites, and the list is
  the engine's own only channel for keeping the GPU copy of the same fields current. Check mode (`LumenScanCull=2`, both
  ways every frame, the game gets the stock result): 0 differences, more than 170 million tasks with the public build
  (91 million on the Chalman ride and the Old Bridge, 80 million at the close-up test view `tdv-bravil-road`, both
  `small`), and over 450 million in lab builds (doors, fast travel, save load, graphics changes, live switching).
  Images (`td-visual`, `small`, key on vs off from start): 6 of 7 views within run-to-run variation. At the seventh, a
  close-up of a gate in shadow (`tdv-bravil-road`), the screenshots differ between key on and key off (no light, colour
  or sharpness change; the shift is parallax, about 0.5 px on the far ground to 1.9 px on the near ground). Worker
  `viewdiag` traced it to the test camera: the spectator camera follows the pawn, which settles 0.2-0.5 cm sideways
  differently after each teleport (1 cm = about 3.6 px on the near ground); camera rotation and field of view were
  identical in every shot. A fresh key-on run whose landing pose matched a key-off run's matched it as closely as two
  key-off runs match each other (mean MAD 2.6 against 2.1 within one state, shift at most 0.2 px) and differed from the
  two earlier key-on runs (6.0-6.4). No difference attributable to the fix was found and none was noticed in play. The
  in-place comparison (one parked game, key switched live, camera pose held still) was not run. We do not claim
  identical pictures.
- **Measured** (a first measurement, and the size depends on the place: one run off, three on; one game, the key
  switched live; `bravil-road`, `native-cap60`: 4K, FSR performance, frame generation, 60 fps cap): the scan's processor time 37-44 -> 3.0-3.7 ms per frame;
  background helper threads 4.16 -> 2.65 cores, foreground helpers 1.50 -> 1.03, the old engine's thread 0.27 -> 0.17
  cores; frames >= 18 ms 13.8 % -> 10.7-11.4 %, time over 16.7 ms per frame 0.73 -> 0.60-0.68 ms. The frame-time gain
  grows where the processor is the limit.

## Travelling: memory and threads

<a id="lumenkeeparraycapacity"></a>

### Lumen's object lists keep their memory (`LumenKeepArrayCapacity`)

[Explanation](how-it-works.md#lumenkeeparraycapacity).

- **Found:** while travelling (a forest route north and south at running speed, 854x480, CPU-limited) slow frames
  repeat at the same places. A stack sampler covering every game thread (`tools/FastSampler.cs`) shows the render thread
  waiting 25-37 ms in Lumen's scene update for a helper that is copying memory.

- **Cause:** `FLumenSceneData::ResetAndConsolidate` (`exe+0x1F8B990`, once per frame in the Lumen scene-update task the
  render thread waits for) consolidates five `TSparseSpanArray`s. Consolidating calls `SetNum` with shrinking allowed,
  so when streaming frees entries at the end of an array, the whole array is reallocated to fit exactly; the next
  addition past the end grows it again by 37.5%. The primitive-group array has an 80-byte entry for every unmerged
  instance Lumen tracks, so each of these copies a large array into freshly committed memory (in 5.3 the allocator
  also holds its global lock around the OS allocation and release). Four such copies on the route, each a visible hitch.

- **The change:** the consolidate step's two `RemoveAt` calls get "don't shrink" and its three `ResizeShrink` calls
  are skipped (calls redirected to stubs; found by the shrink-call pattern, each target checked to be `RemoveAt` or
  `ResizeShrink`). The arrays hold the same entries; only unused capacity stays reserved, up to the largest size
  needed so far.

- **Grow policy (same fix):** the primitive-group array reaches 1.5-2.1 million entries (120-170 MB). It only grows at
  one place, the inlined `AddSpan` in `UpdateLumenScenePrimitives` (`exe+0x1F97902` -> `ResizeGrow` `exe+0xE79870`).
  That call is redirected: the game's `ResizeGrow` sizes the block from `Num`, so the hook lets it size it from a larger
  number and puts `Num` back (capacity only). Policy: at least double; and a new Lumen scene (each exterior arrival
  starts from an empty one) that reaches an eighth of the session's peak entry count goes straight to the peak + 1/4.
  Result: no grow copies on the route in a fresh session (stock: one of 44-48 ms right at the NPC burst), one instead of
  four at a door exit (9 ms of copying instead of 64 ms).

- **Size prior (`LumenGroupsPrior`, same fix, next release):** in a session's first dense exterior there is no peak
  yet, so the doubling runs 15-17 times and its last steps copy 50 MB (629k -> 1.26M entries) and 100 MB (1.26M ->
  2.5M) inside `UpdateLumenScenePrimitives`; the render thread waits 20-63 ms for it at the start of `UpdateLumenScene`
  (the Imperial City flight's worst frame, 3.6 s in). The stock game makes the same kind of copies, more of them
  (+37.5 % per grow, and again after each shrink). Peak entry counts in 507 of our session logs: median 1.15M, 99th
  percentile 1.89M, largest 2.40M; so the prior is 2.6M entries (198 MiB). Once a scene holds 1/32 of it
  (81k entries) the grow goes straight to it (a ~6.5 MB copy); it never gives a smaller block than the doubling, and a
  grow past it doubles as before. The block is committed at once but its pages take RAM only as entries are written;
  it is taken only while the memory monitor's last sample shows commit room (available + page file growth) of the
  block + 2 GB (twice MemoryRelief's commit level) and the block available without page file growth (Windows never
  grows the page file inside the Lumen task), else that grow doubles; the decision is logged. Result (8 fresh
  games, A B B A twice, bridge scene at 4K with frame generation): the 20-63 ms wait gone in every run with it, the bridge
  frame 33-86 ms (mean 57) -> 30-42 ms (mean 36); pictures the same within run-to-run variation.

- **Result:** the Lumen spots disappear (hitch time per spot, stock / fix: 73 / 0, 22 / 0 ms; mixed spot 64 / 34);
  no visible change (visual pass, four scenes).

#### Cheydinhal fade trace and the instance reserve experiment (2026-12-19)

One hidden diagnostic run on build 19115871 with the 2.0.2 proxy, 9850X3D and RTX 4070 SUPER, profile small.
DoorDiag, HitchLedger and call stack sampling were enabled. Sampling perturbs frame time. Each interval below
starts within -50 to +250 ms of the end of the texture wait. The sync column is the time inside frame-end
synchronization in the slowest overlapping game-thread frame. Shadow pool is the timed lookup or allocation
of `Shadow.Virtual.PhysicalPagePool` on the render thread. The timers overlap and cannot be added.

| Transition | Worst present (ms) | Game thread sync (ms) | Shadow pool (ms) |
|---|---:|---:|---:|
| Inn entry | 72.3 | 46.1 | 20.05 |
| Inn exit | 121.5 | 69.9 | 22.06 |
| Chapel entry | 64.1 | 47.3 | 21.13 |
| Chapel exit | 134.5 | 86.7 | 22.66 |
| West gate enter | 172.1 | 105.0 | 23.41 |
| West gate exit | 154.5 | 99.6 | 23.93 |

The gate exit recorded a 12 to 192 MiB instance reserve at about +58 ms and a shrink to 48 MiB at +65 ms.
That gap is between log messages. It does not measure the two resizes. Samples on this leg also show the render
thread waiting at exe+0x1FE2C20 from about +69 to +99 ms before UpdateLumenMeshCards. Work on other threads could
overlap any saving. Only this leg had regular 2 ms samples throughout. In the other legs many samples came in
pairs separated by about 15 ms. The west gate weather drifted slightly towards cloudy.

The old logs show the chosen capacities but omit the initial request. A request of one quarter of the session
peak would grow to the peak (over one eighth) then immediately shrink if repeated, unless the instance floor
holds it. This card's 11229 MiB budget left the floor off. The experimental `GpuSceneAvoidPeakShrink` reuses the
shrink decision to avoid such promotions and logs the request and chosen size. A half-peak request followed by
a quarter-peak request can also produce the old pattern and is intentionally unchanged.

**Off/on/off result** (`gpu-peak-20261219-101719`, build 2.0.4, same PC and profile, fresh games,
`CollisionPrepareEarly=0`, CPU-only PresentMon, no stack sampling). Both controls requested 1,048,576 slots,
reserved 4,194,304 and shrank back 7 ms later on the west-gate exit. With the experiment on, the same request
went directly to 1,048,576 slots. This avoids 144 MiB of temporary capacity for that buffer and one resize.
The game still needed 192 MiB earlier in the run. Peak VRAM savings were not measured.

| West gate exit | Off A1 | On B | Off A2 |
|---|---:|---:|---:|
| Instance reserve (MiB) | 12 to 192 to 48 | 12 to 48 | 12 to 192 to 48 |
| Worst present near fade (ms) | 135.6 | 139.1 | 137.8 |
| Frame-end sync (ms) | 83.6 | 83.2 | 84.7 |
| Shadow pool call (ms) | 21.85 | 24.79 | 24.20 |

The later chapel-square teleport also skipped that resize. Its worst present in the same window was
119.9 / 128.2 / 130.3 ms. Both static image checks passed against the A1/A2 difference. The B run had more
background CPU activity and system-wide page-ins, and its slower gate entry preceded the first avoided allocation.
With only one B run, there is no demonstrated fade improvement or reliable attribution of a slowdown. Leave
the experiment off by default.

### Loading shadow pages (`LoadingShadowPoolKeep`, experiment)

In the Cheydinhal trace of 2026-12-19, a west-gate outdoor loading preview had a 256 MiB physical page pool
allocation. At fade the pool grew by another 256 MiB net and the call took 23.93 ms. The same wrapper address
can be recycled. It cannot establish that the underlying allocation survived. The two controls above also spent
over 20 ms in the page pool call. Those times are on the render thread and can overlap other work.

The experiment holds a reference to the most recent ordinary world texture, since the manager may be gone
by the time the game thread detects the freeze. The reference bridges the loading preview and is released
before the first non-capture setup after the fade counter advances. The engine still handles size mismatches,
page clears and cache invalidation. An old depth pyramid can affect visibility and is never retained here.
The ordinary reference expires after four missed frames. During loading the limit is five seconds at a frame
check. A memory relief request or insufficient budget disables retention on the next monitor update.

A matching address is a clue. Check the setup time, the physical page pool events and the frame times together
using the [benchmark procedure](benchmark.md).

**Cheydinhal off/on/off, 2026-12-19** (`shadow-load-20261219-105234`, build 2.0.5, fresh games, small
profile, CPU-side PresentMon, no frame generation). The physical page pool logged a miss in all 12 control
windows and reuse in all six B windows. Each B texture matched the offered 512 MiB address after a hold of
1.28 to 2.89 s. Setup time and frame-end sync are overlapping measurements. Each row below averages six
transitions. The worst present is selected separately per transition, from 50 ms before to 250 ms after
the end of the blocking stream call.

| Measurement (ms) | Off A1 | On B | Off A2 | Mean of controls minus B |
|---|---:|---:|---:|---:|
| First world shadow setup | 26.08 | 0.86 | 22.99 | 23.67 |
| Frame-end sync on the slowest overlapping game frame | 81.40 | 53.90 | 73.05 | 23.33 |
| Worst present near fade | 126.87 | 97.53 | 115.92 | 23.86 |

Every B fade peak was lower than either corresponding control, though west-gate entry beat A2 by only
1.1 ms. Other stalls remain. On west-gate exit the worst present over the entire post-arrival interval
was 174.1 / 156.6 / 148.8 ms. Both static image comparisons passed their A1/A2 thresholds. The visual
run recorded just one matching reuse, so transient shadow correctness still needs inspection.

Keep this opt-in pending a repeat. Chapel Square recorded 92.4 / 83.1 / 102.7 FPS and 0 / 528 / 0 ms of
hitches. B's first present above 33 ms began 11.89 s into that view, about 21 s after shadow setup.
Other processes reached roughly six CPU cores during that burst and system page-ins peaked at 96,924/s
in the scene. The game recorded zero hard faults/s and the memory monitor logged no time over budget.
These observations cannot isolate the cause. Repeat with low background activity, checking the whole
post-arrival interval and the static scenes separately from fade peaks.

**Reverse confirmation** (`shadow-confirm-20261219-115718`, same build and settings, on/off/on).
The separate sampled run is excluded throughout. Each timing is the mean over the same six transitions.

| Measurement (ms) | On B1 | Off A | On B2 |
|---|---:|---:|---:|
| First world shadow setup | 0.86 | 24.30 | 0.85 |
| Frame-end sync | 50.60 | 69.98 | 54.17 |
| Worst present near fade | 95.83 | 122.12 | 97.55 |

Across both orders there were three fresh games per setting. The 18 patched fades all showed matching
addresses and reuse, and all 18 controls recorded a miss. Mean setup fell from 24.46 to 0.86 ms, sync
from 74.81 to 52.89 ms, and the mean fade peak from 121.63 to 96.97 ms. West-gate entry remains
inconsistent (152.5 / 145.6 / 163.1 ms in the reverse test). Excluding both gate legs, the inn and
chapel improved in both orders. The four reverse visual comparisons passed the fixed thresholds,
with one matching reuse per patched visual run. This does not test the first visible frame.

Chapel Square recorded 97.9 / 96.4 / 93.9 FPS and 0 / 215.6 / 209.6 ms of hitches with low page-in
activity throughout. Long sync waits occur with either setting. West Road recorded 89.7 / 99.2 / 95.2
FPS. Keep the change opt-in pending normal-resolution play testing and investigation of the static stalls.

The separate trace shows a render-thread wait under the Lumen scene update (exe+0x1FE2C20 through
exe+0xF38571) on both outdoor exits from interiors and both gate legs. On gate entry it appears in
samples around 74, 90 and 105 ms into the slow present. The samples came in clusters about 15 ms apart.
They establish neither a continuous wait duration nor which task was outstanding. The original runner
did not collect static stacks, so the 163.9 ms Chapel Square present has no stack evidence in this trace.
The [worker trace](benchmark.md) adds task workers and static sampling for follow-up.

**Combined pool-retention A-B-A** (`comb-20261219-132303`, experimental 2.0.5 `shadow-load` DLL, `cheydinhal`,
`inn-door`/`chapel-door`/`west-gate`/`west-road-noon`/`chapel-square-noon`, profile `small`, reversed ON/OFF/ON
plus frozen visual ON/OFF). ON enables `LoadingShadowPoolKeep=1` with stock UE5 CVars
`r.bFlushRenderTargetsOnWorldCleanup=0` and `r.RenderTargetPoolMin=2048`. All three perf runs had
`reversed_ts=False`, zero PresentMon errors, `availMin` 27.3-27.5 GB, and `7,700-7,701 MiB` startup spare VRAM.

| Metric | On B1 | Off A | On B2 |
|---|---:|---:|---:|
| Pool misses (new target) | 110 | 183 | 106 |
| Total pool-miss alloc (ms) | 216.0 | 470.2 | 196.2 |
| Pool flushes | 0 | 390 | 0 |
| `HZBPhysicalPagePool` misses (ms) | 3 (5.4) | 11 (24.5) | 3 (5.3) |
| `SkyLight` / `SkyAtmosphere` alloc (ms) | 19.6 | 42.1 | 11.9 |
| `Shadow.Virtual.PhysicalPagePool` misses (ms) | 10 (120.6) | 19 (335.8) | 10 (128.0) |
| `[loadshadow]` matched / eligible | 9/9 | 0/10 (off) | 8/8 |
| First world shadow init mean (ms) | 0.34 | 23.22 | 0.36 |
| Max RT pool memory (MiB) | 2,241 | 1,858 | 2,256 |
| Door `afterWorstMs` sum (6 transitions) | 756.0 | 847.9 | 651.6 |
| Door frames >50 ms / >100 ms | 30 / 21 | 32 / 20 | 28 / 20 |

Median per-door changes (ON vs OFF): `inn-door/enter` after worst 67.9 -> 39.0 ms (-42.6%), `inn-door/exit`
164.2 -> 133.6 ms (-18.6%, hitch 436 -> 282 ms), `chapel-door/exit` 187.8 -> 152.1 ms (-19.0%, hitch
520 -> 313 ms), `west-gate/enter` 221.7 -> 169.9 ms (-23.4%, 1% low 51.0 -> 64.5), `west-gate/exit`
144.2 -> 127.0 ms (-12.0%, fps 91.8 -> 97.3), `chapel-door/enter` 62.1 -> 82.3 ms (B1 134.5, B2 30.1).
`chapel-square-noon` worst frame fell from 139.6 to 55.6 ms (-60.2%). The frozen visual pass passed both
scenes (`west-road-noon` SSIM 0.9885, MAD 1.46, changed 0.3%, luma +0.03%; `chapel-square-noon` SSIM 0.9984,
MAD 0.36, changed 0.0%, luma +0.02%). The earlier -8.31% brightness shift on `rtpool-keep`'s `west-gate-exit`
snapshot did not reproduce (`a->b1` luma -0.38%, `a->b2` -0.25%, `b1->b2` +0.14%, SSIM >= 0.9911), confirming
transient exposure timing rather than stale HZB/shadow/sky targets.

The remaining ~120-128 ms of `Shadow.Virtual.PhysicalPagePool` misses in B1/B2 are 256 MiB allocations
(`11.5-13.9 ms`) triggered ~1 s before fade-in when world drawing briefly turns on behind the loading screen;
at fade-in itself, both `PhysicalPagePool` and `HZBPhysicalPagePool` reuse in 0.00 ms.

In the follow-up worker trace (`shadow-workers-20261219-123241-trace-b`), `VERSION.dll+0x1779C0` resolves via
the `shadow-load` PDB to `opf::RenderHook` (`src/OblivionPerfFix/src/render/rt_build_batch.cpp:247`, wrapping
`FDeferredShadingSceneRenderer::Render` at `exe+0x1D5E0F8`). During the worst fade-in frames, `RenderThread 0`
waits inside `UpdateLumenScene` (`exe+0x1FE2C20 > exe+0xF38571`) for the single-threaded `FLumenSceneUpdateTask`
(`exe+0x1FC7870 > exe+0x1FBAC60 > exe+0x1F95F10`, `UpdateLumenScenePrimitives`), which calls SSE double-precision
transform/bounds math at `exe+0xEAE0B0` (`0x1F96A12`, `0x1F97DBE`) while other worker threads remain 60-83% idle.
The `west-gate/enter` `Background Worker #6` spike (`exe+0x390BC40 > ... > exe+0x41FE7C0 > exe+0x418122E`) is
Recast navmesh tile building (`RecastBuildLayers` / `rcBuildHeightfieldLayers`), and the `west-gate/exit`
`exe+0x6011C00 > ... > exe+0x606B080` workers are `oo2::OodleLZ_Decompress`.

**`LumenMathAvx2` A-B-A** (`lmath-20261219-140412`, `build/lumen-math`, `cheydinhal`, `profile small`,
`reversed_ts=False` on all 4 runs, all stacked on top of `LoadingShadowPoolKeep=1` +
`r.bFlushRenderTargetsOnWorldCleanup=0` + `r.RenderTargetPoolMin=2048`; opt-in default `0` in
`src/OblivionPerfFix/src/render/lumen_math_avx2.cpp`). Pure AVX2 (no FMA, runtime CPUID+OSXSAVE+XGETBV gated)
replaces the 4 non-aliasing call sites inside `UpdateLumenScenePrimitives` (`exe+0x1F96A12`, `0x1F97DBE` ->
`exe+0xEAE0B0`; `exe+0x1F97781`, `0x1F97DD3` -> `exe+0x26EDAF0`).

- Offline parity & microbenchmark (against mapped Steam exe): `0/100,000` `MatrixMul44d` diffs, `0` non-NaN
  `Box3fTransformBy44d` diffs (only 6 `qNaN` sign-bit differences on synthetic NaN rows); `1.82x` / `1.60x`
  faster individually (`1.87x` separate, `2.09x` fused).
- Mode 2 call counts (`c2`, one 4-minute Cheydinhal run): **`6,996,431` `MatrixMul44d`** and **`6,920,375`
  `Box3fTransformBy44d`** calls total (`3.14M` in a single 66 s window around `west-gate`, ~1.5M per exterior
  transition).
- Exact fade-in `sync_ms` (`since_fade` 0..1 from `OblivionPerfFix-ledger.csv`, sum over 9 fades >= 15 ms):
  ON B1 **`481.8 ms`** (mean `53.5`), OFF A **`523.8 ms`** (mean `58.2`), ON B2 **`453.5 ms`** (mean `50.4`),
  ON C2 **`476.3 ms`** across the matching 9 fades (`496.5` incl. one extra `20.2 ms` fade). Exterior fades
  improved consistently across ON runs (e.g. fade 5: `60.6 -> 51.3 / 53.2 / 53.1 ms`, `-8.1 ms`; fade 6:
  `84.6 -> 79.3 / 78.3 / 72.2 ms`, `-8.0 ms`; fade 9: `67.2 -> 55.1 / 51.2 / 52.3 ms`, `-14.3 ms`).
- Door frames `>50 ms`: `32` (OFF) -> `29` (B1) / `28` (B2) / `31` (C2). `afterWorstMs` in `compare.md` was
  dominated by post-fade noise (`b2` had `37,910/s` page-ins on `west-gate/exit`).
- Because ~1.5M instances per exterior transition still run on **one single worker thread** while 5-6 others
  sit 60-83% idle, the larger remaining win is either fusing/parallelizing `0x1F978A3..0x1F97E7E` or reducing
  redundant work in `UpdateLumenScenePrimitives`.

**`LumenAddFast` A-B-A + visual** (`ladd-20261219-144317`, `build/lumen-add` after fixing `EmitStub` `sub rsp, 0x20`
stack alignment for `exe+0x1F978A3`'s 16-byte-aligned `rsp` and guarding `boundsArr->Num` before fallback;
`cheydinhal`, `profile small`, `reversed_ts=0` and `restarts=0` on all 6 runs, stacked on `LoadingShadowPoolKeep=1` +
`r.bFlushRenderTargetsOnWorldCleanup=0` + `r.RenderTargetPoolMin=2048` + `LumenMathAvx2=1`; opt-in default `0` in
`src/OblivionPerfFix/src/render/lumen_add_fast.cpp`).

- Mode 2 throughput (`c2`, entire 4-minute Cheydinhal run): **`10,068` primitives, `6,920,375` instances** (exact match
  to `lmath-c2`'s `6,920,375` `Box3fTransformBy44d` calls), `931` batches >= 512 (`maxBatch=33,890`), **`169.00 ms` total
  (`24.4 ns/instance`)** — `17.89 + 20.18 + 115.27 + 15.66 ms` across the four report windows.
- Visual pass (`visual-b1` vs `visual-a`): `west-road-noon` `same` (`SSIM=0.9884`, `MAD=1.41`, `PSNR=38.9 dB`,
  `changed=0.2%`, `brightness=+0.02%`); `chapel-square-noon` `same` (`SSIM=0.9985`, `MAD=0.37`, `PSNR=47.9 dB`,
  `changed=0.0%`, `brightness=-0.05%`).
- Door frames `>100 ms` (sum across 6 doors): **`20`** across all 4 `lmath` runs and `ladd-a` (`LumenMathAvx2=1` only)
  -> **`18` (`b1`) / `17` (`b2`) / `19` (`c2`)** (`inn-door/exit` and `chapel-door/exit` each dropped `3 -> 2` in both
  `b1` and `b2`).
- Exact loading-state fade-in `sync_ms` (`since_fade == 1.0`, `state == loading`, 7 fades >= 15 ms):
  - `lmath-a` (both OFF): **`485.6 ms`** (mean `69.4 ms`)
  - `lmath-b1/b2/c2` (`LumenMathAvx2=1`): **`442.9 / 413.8 / 438.2 ms`** (mean `63.3 / 59.1 / 62.6 ms`)
  - `ladd-a` (`LumenMathAvx2=1` only): **`408.5 ms`** (mean `58.4 ms`)
  - `ladd-b1 / b2 / c2` (`+LumenAddFast`): **`393.1 / 361.5 / 396.0 ms`** (mean `56.2 / 51.6 / 56.6 ms`).
  First 3 fades improved consistently across all ON runs (`53.9 -> 48.4/47.2/46.7`, `50.2 -> 42.6/42.3/41.8`,
  `51.5 -> 42.1/44.0/48.5 ms`).
- **Caveat / conclusion:** `ladd-a` had the lowest background CPU of all 8 runs (`otherCores` avg/max `1.21/3.16` vs
  `1.66/4.92` in `b1`, `1.68/4.40` in `b2`, `1.47/4.32` in `c2`), and post-arrival `afterWorstMs` sum was **not**
  lower on `b1/b2` (`598.5 ms` OFF vs `736.4 / 673.0 / 666.0 ms` ON). With all 6.92M instances already down to
  `169.0 ms` total (`24.4 ns/instance`), multi-threading `LumenAddFast` has little remaining headroom; the real
  remaining door-transition wins sit on `RenderThread 0` (the `D3D12Core.dll+0x824DC` kernel call and
  `UpdateLumenMeshCards` `exe+0x1F41AA0`).

**Exact fade-in `RenderThread 0` wait breakdown (`trace-b`) & `TransientHeapKeepMB` sweep** (`theap-20261219-152041`,
`build/lumen-add`, `cheydinhal`, `profile small`, `reversed_ts=0` and `restarts=0` on all 4 runs, stacked on
`LoadingShadowPoolKeep=1` + `r.bFlushRenderTargetsOnWorldCleanup=0` + `r.RenderTargetPoolMin=2048` +
`LumenMathAvx2=1` + `LumenAddFast=1`).

- Exact `trace-b` kernel waits (`win32u.dll+0x60D0` = `NtGdiDdDDIWaitForSynchronizationObjectFromCpu`, 128/491
  `RenderThread 0` samples across the 6 worst fade-ins): `87` (68%) `ID3D12Device::CreateCommittedResource`
  (`exe+0x25407F6`, vtable +0xD8, 64 texture / 23 buffer) and `41` (32%) `ID3D12Device::CreateHeap`
  (`exe+0x2555D15`, vtable +0xE0, `FRHITransientHeapCache::Acquire` -> `FD3D12TransientHeap`, all 41 coinciding
  with GT waiting in `SyncHook` after the Lumen task wait).
- `TransientHeapKeepMB` reuse (`[heapkeep]`):
  - `256 MiB` (`b1` / `b2`): `12` / `32` heaps reused, **`13` / `14` evicted** (did not fit).
  - **`512 MiB` (`c512`)**: **`47` heaps reused** (`9 + 9 + 18 + 11`), **`0` evicted** (peak held `512 MiB`).
- Exact all-10-fade `sync_ms` (`since_fade == 1.0`, `>= 5 ms`):
  - `a(0)` (`otherCores 1.28/3.21`): **`414.5 ms`** (7 loading fades: **`360.4 ms`**; `doorWorstSum 655.8`, `>50=30`, `>100=18`)
  - `b1(256)` (`otherCores 1.54/3.34`): `520.0 ms` (7 loading: `470.8 ms`; `doorWorstSum 913.0`, noisy cold run)
  - `b2(256)` (`otherCores 1.70/4.25`): `373.0 ms` (7 loading: `327.9 ms`; `doorWorstSum 659.1`, `>50=32`, `>100=17`)
  - **`c512(512)` (`otherCores 1.28/3.20`)**: **`329.2 ms`** (7 loading: **`285.6 ms`, `-74.8 ms` / `-20.8%` vs `a(0)`**;
    `doorWorstSum 625.9`, `>50=28`, `>100=17`). First loading fade dropped `45.3 -> 10.2 ms`; `inn-door/exit`
    `afterWorstMs` `153.6 -> 123.2 ms` (`-19.8%`); `west-gate/exit` `>100 ms` `5 -> 4`, hitch `326 -> 224 ms` (`-31.3%`).
- Cumulative loading-state fade-in `sync_ms` today: `lmath-a` `485.6 ms` (mean `69.4 ms`) -> `theap-c512` `285.6 ms`
  (mean `40.8 ms`, **`-200.0 ms` / `-41.2%`**).
- Next: `LumenCardsFast` (`exe+0x1F42820` drops per-instance 4-byte `memcpy` at `exe+0x1F42894` -> `VCRUNTIME140.dll+0x1B360`;
  `exe+0x1F41EF0` SSE-packs 32-byte `PrimitiveGroup` upload entries) + fresh worker trace after combined retention.

**`LumenCardsFast` A-B-A + mode-2 stats + visual** (`lcards-20261219-154633`, `build/lumen-cards`, `cheydinhal`,
`profile small`, `reversed_ts=0` and `restarts=0` on all 6 runs, stacked on `LoadingShadowPoolKeep=1` +
`r.bFlushRenderTargetsOnWorldCleanup=0` + `r.RenderTargetPoolMin=2048` + `TransientHeapKeepMB=512` +
`LumenMathAvx2=1` + `LumenAddFast=1`; opt-in default `0` in `src/OblivionPerfFix/src/render/lumen_cards_fast.cpp`,
installed after `LumenCardsNarrow`).

- Mode 2 counts (`c2`, entire 4-min run):
  - **Mapping loop (`exe+0x1F42820`)**: **`25,085` primitives / `6,779,796` instances** (stock called imported
    4-byte `memcpy` at `exe+0x6BFC458` -> `VCRUNTIME140.dll+0x1B360` **6.78 million times** per 4-min run!)
  - **Primitive-group upload loop (`exe+0x1F41EF0`)**: **`14,101` calls / `7,545,934` items**
  - **`[heapkeep]` re-confirmation (`512 MiB`)**: **`46` heaps reused** (`9 + 9 + 18 + 10`), **`0` evicted**.
- Visual pass (`visual-b1` vs `visual-a`): `west-road-noon` `same` (`SSIM=0.9907`, `MAD=1.31`, `PSNR=39.7 dB`,
  `changed=0.3%`, `brightness=+0.01%`); `chapel-square-noon` `same` (`SSIM=0.9987`, `MAD=0.35`, `PSNR=48.9 dB`,
  `changed=0.0%`, `brightness=+0.00%`).
- Exact fade-in `sync_ms` (`since_fade == 1.0`, `>= 5 ms`):
  - `a(0)`: `allFades(10) = 329.6 ms`, `loadFades(7) = 287.1 ms` (mean `41.0 ms`, `>100=17`) — reproduces
    `theap-c512` (`329.2 / 285.6 ms`) within `0.5%`!
  - `b1(1)`: `allFades(10) = 298.5 ms`, **`loadFades(7) = 254.6 ms` (`-32.5 ms` / `-11.3%`, mean `36.4 ms`, `>100=16`)**
  - `b2(1)`: `allFades(10) = 290.9 ms`, **`loadFades(7) = 247.3 ms` (`-39.8 ms` / `-13.9%`, mean `35.3 ms`, `>100=17`)**
  - `c2(2)`: `allFades(10) = 294.2 ms`, **`loadFades(7) = 251.1 ms` (`-36.0 ms` / `-12.5%`, mean `35.9 ms`, `>100=17`)**
  - `doorWorstSum`: `611.2` (OFF) -> `634.4` (`b1`) / **`580.6` (`b2`)** / **`596.5` (`c2`)**.
  - Fade 4 (`west-gate/enter`): `58.3 -> 42.6 / 39.7 / 48.0 ms` (`-10.3` to `-18.6 ms`!).
- **Cumulative loading-state fade-in `sync_ms` progression today (7 fades):**
  - `lmath-a` (pool keep + shadow keep, before Lumen/TransientHeap wins): **`485.6 ms`** (mean `69.4 ms`)
  - `+ LumenMathAvx2=1` (`ladd-a`): **`408.5 ms`** (mean `58.4 ms`, `-15.9%`)
  - `+ LumenAddFast=1` (`theap-a`): **`360.4 ms`** (mean `51.5 ms`, `-25.8%`)
  - `+ TransientHeapKeepMB=512` (`theap-c512` / `lcards-a`): **`285.6 / 287.1 ms`** (mean `40.9 ms`, **`-41.1%`**)
  - `+ LumenCardsFast=1` (`lcards-b1/b2/c2` mean): **`251.0 ms`** (mean **`35.9 ms`**, **`-234.6 ms` / `-48.3%`**).

**Fresh full-stack worker trace** (`ftrace-20261219-162540-full`, `build/lumen-cards`, `fast` 1 ms sampler,
`cheydinhal`, `profile small`, `restarts=0`, all verified wins ON: `LoadingShadowPoolKeep=1` +
`r.bFlushRenderTargetsOnWorldCleanup=0` + `r.RenderTargetPoolMin=2048` + `TransientHeapKeepMB=512` +
`LumenMathAvx2=1` + `LumenAddFast=1` + `LumenCardsFast=1`).

- Exact fade-in `sync_ms` (`since_fade == 1.0`, `>= 5 ms`): `allFades(10) = 294.8 ms`, `loadFades(7) = 252.0 ms`
  (mean `36.0 ms`). Even under 1 ms stack sampling: `inn-door/exit` `24.3 ms` (was `53.3`), `chapel-door/exit`
  `30.6 ms` (was `59.2`), `west-gate/enter` `46.4 ms` (was `84.1`), `west-gate/exit` `37.7 ms` (was `68.3`).
- `RenderThread 0` inside the 6 matched fade-in windows (`163` samples) vs earlier `trace-b`:
  - `CreateHeap` (`FD3D12TransientHeap`): `41` -> **`0` (0.0%)**
  - `WaitLumenSceneTask` (`FLumenSceneUpdateTask`): `78` -> **`3` (1.8%)**
  - `UpdateLumenMeshCards` self + `VCRUNTIME140` copy: `44` -> **`0` (0.0%)** (only `7` GPU buffer alloc/resize
    calls remain: `4` `0x270B520` upload init + `3` `0x270CB10` resize)
  - **`CreateCommittedResource`: `57` (35.0%)** — `23x` from `FRenderTargetPool::FindFreeElement` (`0x26DC1E0`),
    `7x` `UpdateLumenMeshCards` buffers, `4x` `GPUScene.Update` (`0x1DD8D40`), `4x` Lumen targets (`0x1FD6BE0`)
  - **`CreatePlacedResource`: `17` (10.4%)** (`9x` `0x1CBBC20`, `5x` `0x1CBBAE0`)
  - **`UpdateAllPrimitiveSceneInfos`: `14` (8.6%)**
- **Root cause found in `[doordiag]`:** peak pool memory hit **`2,294 MiB`** while `r.RenderTargetPoolMin=2048` —
  evicting `Shadow.Virtual.PhysicalPagePool` (`256 MiB`, `11x` misses / `160.49 ms` incl. `32.16 ms` at `fade 9`),
  `VirtualPhysicalTexture` (`35x` / `27.40 ms`), `GlobalDistanceField.*` (`24x` / `18.65 ms`), and
  `SkyAtmosphere.SkyViewLut` (`7x` / `9.34 ms`). Next zero-rebuild test: `r.RenderTargetPoolMin=3072` vs `2048`.

**Ruled out: raising `r.RenderTargetPoolMin` from `2048` to `3072`** (`rt3072-20261219-163445`, `build/lumen-cards`,
`cheydinhal`, `profile small`, `reversed_ts=0` and `restarts=0` on all 3 runs, full stack ON):
- Total pool misses were virtually unchanged: `b1(3072)` **`106` (`236.5 ms`)**, `a(2048)` **`109` (`203.9 ms`)**,
  `b2(3072)` **`107` (`227.9 ms`)**; `Shadow.Virtual.PhysicalPagePool` stayed `11 / 10 / 11` (`165.6 / 128.2 / 152.9 ms`);
  `VirtualPhysicalTexture` stayed **`35 / 35 / 35`** (`31.3 / 26.4 / 27.7 ms`); peak pool memory stayed `2,240-2,256 MiB`.
- `loadFades(7)` `sync_ms` was mixed (`244.8 / 281.0 ms` vs `258.5 ms`), though `doorWorstSum` edged lower
  (`723.5 / 695.4` vs `746.3`) and `>100` was `17 / 17` vs `19`.
- **Conclusion:** keep **`r.RenderTargetPoolMin=2048`**. The remaining `10-11` `PhysicalPagePool` and `35`
  `VirtualPhysicalTexture` misses are **not** pool-min evictions — they are explicit target/VT re-creations
  (and `PhysicalPagePool`'s extra `+262 MiB` alloc while `LoadingShadowPoolKeep` holds its buffer during loading).

**`LumenBufferKeep` v1** (`lbuf-20261219-170235`, `build/lumen-buf`, `cheydinhal`, `profile small`, `reversed_ts=0`,
`restarts=0`, visuals `same` `SSIM=0.9850/0.9977`):
- `loadFades(7)` `sync_ms`: `b1` `274.8 ms`, `a` `316.8 ms`, `b2` `271.7 ms`, `c2` `255.6 ms` (`otherCores 2.05/2.19/2.20/1.35`).
- Mode 2 (`c2`) caught a key design gap: v1 only inspected `*outBuf`, so after `FLumenSceneData` resets across doors
  (`*outBuf == nullptr`), it logged `1,254/1,253 kept` in minute 1 (`lastDelta 0.01-0.03 MiB`), then `0 kept` in
  minutes 2-4 with **`113` power-of-2 resizes still occurring** (`21` `PrimitiveGroup`, `41` `MeshCards`, `34`
  `Heightfield`, `17` `InstanceToMeshCards`). Upgraded to v2 with per-buffer session-peak tracking (`g_peakBytes[4]`,
  world requests >= `16 KiB`, `MemoryRelief`-gated, matching `DfObjectBufferKeep`).

**`LumenBufferKeep` v2** (`lbuf-20261219-174404`, `build/lumen-buf` `D130107F...`, `cheydinhal`, `profile small`,
`reversed_ts=0` and `restarts=0` on all 6 runs, visuals `same`: `west-road-noon` `SSIM=0.9886` `MAD=1.44` `chg=0.1%`
`luma=+0.02%`; `chapel-square-noon` `SSIM=0.9984` `MAD=0.39` `chg=0.0%` `luma=-0.01%`):
- Mode 2 (`c2`) crushed non-`Heightfield` resizes from `79` (v1) to **`16`** (`PrimitiveGroup`: `7` `jumpedToPeak`,
  `7,557` kept, `9` resizes / `0` in min 4, peak `64 MiB`; `MeshCards`: `8` `jumpedToPeak`, `13,268` kept, `0` resizes
  in mins 2-4, peak `0.50 MiB`; `InstanceToMeshCards`: `5` `jumpedToPeak`, `4,034` kept, `7` resizes / `0` in min 4,
  peak `16 MiB`; `Heightfield` stayed `0.00 MiB` with `34` tiny resizes).
- `loadFades(7)` `sync_ms`: `a(0)` **`275.3 ms`** -> `b1(1)` `262.7 ms`, `b2(1)` **`249.0 ms`**, `c2(2)` **`245.9 ms`**
  (ON mean `252.5 ms`, **-22.8 ms / -8.3%**; `west-gate/enter` `64.6 -> 38.4 ms` in `c2`). `allFades(10)`:
  `321.0 -> 314.7 / 294.5 / 297.9 ms`. Average FPS: `134.8` (`a`) -> `131.3` (`b1`, `cpu=2.05`), `136.7` (`b2`,
  `cpu=1.78`), `138.8` (`c2`, `cpu=1.73`). Caveat: `b2`/`c2` had `143K`/`88K` system page-in spikes and `>100` stayed
  flat at `28` (`doorWorst` mixed `615.6` vs `619.6-660.6`). Kept ON (`=1`) for the overnight confirmation batch.

**Follow-up discoveries prepared for the overnight batch** (from `ftrace-20261219-162540-full` + Codex read-only pass):
- `LoadingShadowPoolKeep=2`: `7/7` transitions hit a `11.5-16.3 ms` (`89 ms` total) `PhysicalPagePool` miss during
  `DrawBehindLoadingScreen=3` because `BeforeView` held `g_load.texture` until `fade` incremented, and `fade 9` hit an
  extra `32.16 ms` miss when `kLoadMs = 5000 ms` expired at `5190 ms`. Mode `2` borrows/re-holds `g_load.texture` for
  `DrawBehindLoadingScreen` and raises the timeout to `15 s` (`Room(used, budget)` still gates VRAM).
- `GpuSceneKeepFloorMB=48` (+ re-testing `GpuSceneAvoidPeakShrink=1`): `ftrace` showed both `12 -> 192 -> 48 MB` in 6 ms
  (`GpuSceneAvoidPeakShrink=0` left off) and `48 -> 12 -> 48 MB` across interior/exterior doors (`InstanceBufferFloor`
  only fires at `>= 14000 MiB` budget). Opt-in floor holds `InstanceSceneData` at a power-of-two MiB floor when
  `Dedicated` + `>= 2 GiB` spare VRAM.
- `DoorDiag` blind spot fixed (Codex catch): `44/57` `CreateCommittedResource` fade-in samples bypass `0x26DC760` via
  RDG's direct call `exe+0x26AFAAE -> exe+0x26DC1E0`. Added `[doordiag] rdg-pool` miss/slow logging with dims, format,
  flags, and same-size `free`/`held` counts.
- Startup CVar candidate (Codex catch, verified in exe): `RHI.TransientAllocator.TextureCacheSize=256` +
  `BufferCacheSize=256` (defaults `64`, read-only, set via `Engine.ini [SystemSettings]`).
- Parked: `UpdateAllPrimitiveSceneInfos` (`0x21C2840`) — redundant work confirmed, but `0/14` samples overlapped GT
  `sync_ms`.

**Batch suite results** (`overnight-20261219-182234`, `build/overnight` `E6C87512...`, `LumenBufferKeep=1`, `rev=0`,
`restarts=0` on all 13 completed runs; `version.dll` restored cleanly):
- **`lshadow2` (`LoadingShadowPoolKeep=2` vs `1`) — REJECT mode 2's pre-draw release, keep mode `1`:**
  - `b1(2)`: `loadFades(7) = 360.9 ms`, `pppMiss = 20 / 298.1 ms`, `predraw = 0/7`.
  - `a(1)`: **`265.2 ms`**, `pppMiss = 14 / 163.4 ms` (`8/9` matched in `0.03-0.13 ms`; only `fade 9` expired at `5 s` for `30.16 ms`).
  - `b2(2)`: `336.4 ms`, `pppMiss = 20 / 295.6 ms`, `predraw = 0/7`. Visuals `same` (`SSIM=0.9875 / 0.9987`).
  - Cause: `DrawBehindLoadingScreen=3` returned from `InitializeHook` in `0.003 ms` (`miss`), releasing `g_load.texture` so every fade paid `21-27 ms`. Only the `5 s -> 15 s` timeout bump should be kept.
- **`gsfloor` (`GpuSceneKeepFloorMB=64` + `GpuSceneAvoidPeakShrink=1` vs `0/0`) — DROP floor, KEEP `GpuSceneAvoidPeakShrink=1`:**
  - `b1(64/1)`: `291.9 ms` (`cpu=1.88`, `pageIn=8,151.9`, dipped `< 2 GiB` spare 3x late); `a(0/0)`: **`229.5 ms`** (`cpu=1.27`, `pageIn=50.8`, `>100=26`); `b2(64/1)`: `240.1 ms` (`doorWorst=609.0`, `141.3 FPS`). Visuals `same` (`SSIM=0.9876 / 0.9981`).
  - Resizes dropped `11 -> 6` (zero `48 -> 12` shrinks, zero `12 -> 192 -> 48` 6-ms thrash), but frame times were flat on top of the current stack.
- **`trcache` (`RHI.TransientAllocator.TextureCacheSize=256` + `BufferCacheSize=256` vs `64/64`) — RULED OUT (keep stock `64/64`):**
  - Effective values verified via `result.json` (`"256.0"` vs `"64.0"`).
  - `b1(256)`: `387.1 ms` (`cpu=2.19`, `doorWorst=794.7`, `>50/100=50/32`, `130.5 FPS`);
  - **`a(64)`**: **`201.2 ms`** (**new record, `28.7 ms/fade`**, −58.6% vs `485.6 ms` baseline earlier today; `cpu=1.48`, `pageIn=434.7`, `>50/100=47/27`, `135.0 FPS`);
  - `b2(256)`: `236.2 ms` (`cpu=1.59`, `pageIn=3,799.8`, `doorWorst=609.6`, `>50/100=44/28`, `138.0 FPS`).
- **#1 next test (unlocked by `[doordiag] rdg-pool`):** `DistanceFields.DistanceFieldBrickTexture` hit **`36` misses** for **`248.54 ms`** (`lshadow2-b1`, max **`92.08 ms`**) and **`214.47 ms`** (`trcache-a`, max **`48.18 ms`**) walking `8 -> 16 -> 32 -> 64 -> 128 -> 256 MB` across doors because **`DfAtlasKeep=0`** was off in `OblivionPerfFix.ini`. Testing `DfAtlasKeep=1` next (already compiled and verified bit-identical; zero rebuilds).
- `otrace` note: skipped cleanly by `try/catch` due to `-StackMode` param name typo (fixed to `-StackSampler fast -StackIntervalMs 1`).

**`DfAtlasStartPeak=1`** (`dfatlas-20261219-195132`, `build/dfatlas` `67E4C7EC...`, `cheydinhal`, `profile small`,
`reversed_ts=0` and `restarts=0` on all 5 runs, visuals `same`: `west-road-noon` `SSIM=0.9881` `MAD=1.41` `chg=0.3%`
`luma=+0.02%`; `chapel-square-noon` `SSIM=0.9987` `MAD=0.32` `chg=0.0%` `luma=+0.01%`):
- Prior run `dfatlas-20261219-191851` proved `DfAtlasKeep=1` alone logged **`kept in 0 frames`** (`39` re-creations /
  `215.2 ms`, longest `43.3 ms`) because UE 5.3 destroys and recreates `FDistanceFieldSceneData` across doors
  (`!tex`, climbing `16 -> 32 -> 64 -> 128 -> 256 MB` on every exterior transition).
- With `DfAtlasStartPeak=1` (`gameZ >= 2`, `LoadingScreenNow() == 1`, `Dedicated` + `>= 2 GiB` spare VRAM):
  - `DistanceFields.DistanceFieldBrickTexture` misses dropped **`36 / 125.0 ms`** (`a`) -> **`11 / 26.1 ms`** (`b1`,
    −79.1%) and **`11 / 20.2 ms`** (`b2`, **−83.8%**; **−90.6%** vs earlier `215.2 ms`!).
  - `[dfatlas]` stats went from `kept in 0 frames` to **`kept in 4,652 / 4,678 frames`** (`18` re-creations total,
    `26.4 / 20.5 ms`, longest **`8.8 / 7.0 ms`** — **zero** `64/128/256 MB` misses after the first exterior load!).
  - `loadFades(7)` `sync_ms`: `b1` **`232.0 ms`**, `a` `253.4 ms`, `b2` `254.5 ms` (`b2` had 5/7 fades `23.7-31.6 ms` +
    one `60.7 ms` outlier at `west-gate/enter`); `allFades(10)`: `274.1 / 301.5 / 297.3 ms`; `west-road-noon` 1% low
    `64.9 -> 80.4 FPS` (+23.9%), worst `21.9 -> 16.4 ms` (−25.3%); `chapel-square-noon` 1% low `75.8 -> 82.3 FPS`
    (+8.5%), worst `34.3 -> 17.6 ms` (−48.8%). Average FPS: `140.8 / 144.2 / 143.4` (`cpu=1.30 / 1.36 / 1.06`).
  - Peak private memory delta: `+0.14 to +0.23 GB` (`18.18 -> 18.32 / 18.41 GB`).
  - Verified win; `DfAtlasKeep=1` + `DfAtlasStartPeak=1` join the recommended stack.

<a id="uploadmemorykeep"></a>

### Upload memory kept between streaming bursts (`UploadMemoryKeep`)

[Explanation](how-it-works.md#uploadmemorykeep).

- **Found:** at other spots the render thread waits 25-41 ms either inside a new D3D12 upload allocation (distance-field
  brick upload) or in the render graph's setup waiting for a task that waits for the upload allocator's lock, while one
  thread is in the graphics driver creating and mapping a new upload buffer.

- **Cause:** `FD3D12Adapter::EndFrame` (`exe+0x24FFDA0`) cleans the upload heap allocator's three pool allocators with
  a fixed lag of 20 frames, and the fast allocator keeps only `d3d12.FastAllocator.MinPagesToRetain` (5) of its 4 MB
  pages. Streaming comes in bursts a few seconds apart, so each burst creates its upload pools again (committed upload
  resource + map in the kernel), partly under the fast allocator's lock.

- **The change:** the three clean-up calls get a lag that never expires (a lag that lasts for the session) instead of 20, and the page count is raised to the retained page count (24: travel never needed more than that, measured with a live page counter; keeping 64 cost an extra 160 MB). Memory is kept, never
  requested beyond what the game itself asked for at its peak, and reused by later bursts: +0.04-0.46 GB committed
  over a route and four transitions, working set unchanged, no growth. A 3600-frame limit was dropped: the pools of a
  save load then expired together a minute later and were destroyed in one frame on the RHI thread under the
  big-block lock (~140 ms of driver calls, the render thread waiting ~60 ms).

- **Result:** the upload spots go (110 -> 14 ms hitch time at the worst one); south leg hitch time with `LumenKeepArrayCapacity` and `UploadMemoryKeep`
  573 -> 210 ms at the 60 fps cap.

- **Not to do:** `r.DistanceFields.UseNewAtlasUploadBufferShrink=0` makes it much worse: the volatile brick upload
  buffer then stays large and every frame with an upload takes all of it from the upload heap.

<a id="gpuscenekeepcapacity"></a>

### The GPU's object lists keep their size (`GpuSceneKeepCapacity`)

[Explanation](how-it-works.md#gpuscenekeepcapacity).

- **Found:** on a night flight from Roxey Inn (4K, FSR Performance, frame generation), the same spot 2,500 units west
  of the inn gave the run's worst frame in two runs: 109 and 118.6 ms. The render thread was in `GPUScene.Update` ->
  `FGPUScene::UpdateBufferState` (`exe+0x1DD8D40`) -> `ResizeStructuredBufferSOAIfNeeded` (`exe+0x270CB60`) -> a D3D12
  committed-resource creation in the kernel (15 of 45 stack samples; the rest waiting on tasks), the game thread
  waiting at frame sync: `GPUScene.InstanceSceneData` growing to the next power of two, 2M -> 4M instances
  (96 -> 192 MB). In two other runs of the same routes the same growth cost 22-34 ms: the kernel allocation's cost
  varies run to run.

- **Cause:** UE 5.3 sizes every GPU-scene buffer (primitive data, 672 bytes per primitive; instance data, whose
  reserve is also the SOA stride every shader reads; instance payload; BVH; lightmap) to the next power of two of what
  it holds and re-creates it whenever that changes, in both directions (a new RDG buffer plus a GPU copy: a fresh
  block of video memory while the frame waits). The update runs twice per frame (the main update `exe+0x1DD87BF` and
  the per-view dynamic-primitive upload `exe+0x1DD8D40`), and the two disagree about the small payload buffer: it
  flips between 4 KB and 8-16 KB every frame, ~2,100 re-creation pairs per minute. On these routes the big instance
  buffer only ever grew (2M -> 4M); it did not shrink even after a forest-to-city teleport.

- **The change:** the instance reserve is changed where the game computes it (a thunk at `exe+0x1DD8913` /
  `exe+0x1DD8E9E`, both instances or none), so buffer size and stride always agree; `GPUScene.PrimitiveData` and
  `GPUScene.InstancePayloadData` are held through their `ResizeStructuredBufferIfNeeded` calls (`exe+0x1DD88C0` /
  `exe+0x1DD8E51` / `exe+0x1DD899E` / `exe+0x1DD8F29` -> `exe+0x270CB10`, found by their name strings). Policy per
  buffer: keep the capacity while the need stays above a quarter of it; never shrink a buffer under 4 MB (ends the
  payload flip); a grow past an eighth of the session's largest size goes straight to it (`LumenKeepArrayCapacity`'s rule). Every change
  is logged (`[gpuscene]`, with per-minute counts).

- **Check:** with every GPU-scene buffer held at twice the size the policy chose, so the instance stride differed from
  the game's own value everywhere, the image comparison matched the stock game (forest at noon: SSIM 0.965 against a
  0.941 stock-vs-stock floor; Roxey at night: 0.984 against 0.954). In a session that returns to the main menu between
  worlds, the instance buffer shrank 4M -> 1M (the need had fallen to a quarter, a real shrink) and grew straight back
  to 4M in one step 4 s later instead of doubling.

- **What it does not fix:** the first growth to a size the session has not had yet, which is what the 109/118 ms frame
  was. It removes the repeats (shrink and regrow, the per-frame payload flip, the doubling steps after a fast travel
  or door), which these one-way benchmark routes do not produce; its effect over a long play session is not measured
  yet.

<a id="rtscenebufferkeep"></a>

### The ray-traced scene's list keeps its memory (`RtSceneBufferKeep`)

[Explanation](how-it-works.md#rtscenebufferkeep).

- **Found (2026-10-20, 4K at the test PC's play settings, horse routes):** the render-thread stalls of the worst frames
  were the render thread in `NtGdiDdDDIWaitForSynchronizationObjectFromCpu` under D3D12 resource creation, called from
  `FRayTracingScene::Create` (exe+0x2208A30, UE 5.3 RayTracingScene.cpp:88) creating the TLAS result buffer
  "FRayTracingScene::SceneBuffer"; the GPU was idle meanwhile (its paging fence while video memory made room). UE 5.3
  re-creates that buffer when the need is above its size or below half of it (16 MiB steps): it dropped after every
  scene start and grew back in several creations, at the same places on every pass. Each creation is normally a few
  milliseconds; the stalls occurred only near the video memory budget.
- **The change:** the check `cmp; ja grow; shr rax,1; cmp; jae keep` becomes a call to a stub that answers "keep" for the
  shrink case (the growth case and the registers as in the game). The three `RHICreateBuffer` calls of `Create`, recognised
  by the debug names they pass, are timed for the stats line (a creation is logged only when the TLAS changes size or a
  creation takes 1 ms or more, 5 ms for the upload buffers). Start-up install; then 1 = keep, 0 / 2 = the game's way.
- **Why identical:** the TLAS is built at the start of the buffer it is given and the ray tracing layers' views use the
  scene's own offsets, so the acceleration structure is the same; screenshots of the same flight with and without the
  fix showed no difference beyond the flight's own end-point variation. Extra video memory: at most the session's largest
  TLAS size minus the current need.
- **Results:** with the fix the buffer was kept instead of shrinking for over a thousand frames per pass and not
  re-created again within a pass; on a loading screen the engine drops it (the "no buffer" path), so the first growth
  after a door still happens, now in one creation. The routes used are maintainer routes that are not in the public
  benchmark, so no frame numbers are quoted here. Self-test: the site, the patch and the stub's decisions in both modes.

<a id="naniteinitialrootpages"></a>

### Nanite's page block starts big enough (`NaniteInitialRootPages`)

[Explanation](how-it-works.md#naniteinitialrootpages).

- **Found (2026-10-22, showcase flight at the test PC's play settings, fresh game processes):** a freeze of up to
  ~1.7 s about 45 s into the Imperial City flight, just past the Talos bridge, always at the same place. In the long
  frame the render thread was in `Nanite::FStreamingManager::ProcessNewResources` (exe+0x35D2FA0, UE 5.3
  NaniteStreamingManager.cpp) -> `ResizeByteAddressBufferIfNeeded` -> `CreateCommittedResource`, waiting on the paging
  fence, and the GPU then needed up to ~1.2 s more; video memory rose by ~0.55 GB at that moment and fell back. The
  buffer is ClusterPageData: the 512 MiB streaming pool plus root pages x 32 KiB, root pages = max(
  `r.Nanite.Streaming.NumInitialRootPages` (2048), the root-page allocator's size rounded up to 2 significant bits). The
  first time a process needs more than 2048 root pages it makes a new 608 MiB buffer beside the 576 MiB one and copies
  it on the GPU. Once grown it does not grow again in that process, which is why runs in one held game never froze.
- **The change:** at start-up the value of `r.Nanite.Streaming.NumInitialRootPages` becomes 3072, the first growth step
  (2048 rounded up to 2 significant bits, just past it), so the buffer starts at 608 MiB and that re-creation is never
  needed; past 3072 root pages the engine grows it as before. The variable is found through its registration and
  checked against `ProcessNewResources`' read of it, and is written only while it holds the built-in 2048 (an Engine.ini
  line, applied later, still wins). It is the same as `r.Nanite.Streaming.NumInitialRootPages=3072` under
  `[SystemSettings]` in Engine.ini (tested that way too: the same buffer sizes). The version.dll route writes it before
  the variable is registered; the OBSE64 route runs the start-up after the static initialisers and before `WinMain`
  (no ini read, no renderer yet), and writes the same int (the console variable's displayed value stays 2048 there).
- **Why identical:** root pages are addressed from `MaxStreamingPages` (`GPUPageIndexToGPUOffset`), not from the buffer's
  size; the bigger buffer only has unused space at its end. The other users of the count are `RootPageInfos` and a
  stat. Visual pass (small profile, Cheydinhal canal and chapel square at noon): the same.
- **Cost:** +32 MiB of video memory from the first area on (stock reaches the same 608 MiB at the bridge). 4096 would
  also skip the next step, for +64 MiB.
- **Results** (showcase, the test PC's play settings, a fresh game per run): stock, five runs: long frames adding up to
  952, 1,739 (1,416 + 323), 1,333 (731 + 602) and 121 ms at the spot, and once 19 ms (the re-creation is deterministic,
  its cost depends on how full video memory is); with 4096 and with 3072, one run each: the buffer was never
  re-created, no freeze, worst frames of the flight 119 and 66 ms.

<a id="instanceclearreserve"></a>

### Clearing grass without re-copying its list (`InstanceClearReserve`)

[Explanation](how-it-works.md#instanceclearreserve).

- **Found (Echo Mine -> Brotch Camp):** under a 60 fps cap the walk had a 56-64 ms frame at ~11.7 s
  in both runs: ~22 ms of the game thread copying inside `FMallocBinned2::Realloc`, called from
  `UHierarchicalInstancedStaticMeshComponent::ClearInstances` (`exe+0x31FA640`): it calls
  `FInstanceUpdateCmdBuffer::Reset` (`exe+0x325A7B0`, `Cmds.Empty()`, frees the list) and then `HideInstance`
  (`exe+0x3254850`, `Cmds.AddDefaulted_GetRef()`, 0x150-byte commands) once per rendered instance; the list grows by the
  default policy (+3/8 + 16) through `exe+0x2298580`, i.e. ~30 reallocations and copies for 29k instances.

- **The change:** the call to Reset at `exe+0x31FA7CE` is redirected (rel32, written before the game's code runs) to a
  stub that calls the game's Reset and then sets the list's capacity to the loop's own bound,
  min(`[[comp+0x6D0]+0xC0]+0x40` render instances, `[comp+0x668]` instances), through the engine's allocation helper
  (`exe+0xDE6200`, as the grow function calls it). Only for 256+ commands. Same commands, same order; less spare capacity.

- **Results:** 15 clears per walk (122,457 commands, the largest 29,458). Capped walk A/B, one game process, 3+3 runs: time
  over 25 ms per walk 69-131 -> 46-57 ms, frames >= 25 ms 17-22 -> 12-14, mean frame 17.0-17.4 -> 16.8-16.9 ms (cap 16.7).

<a id="ospagecache"></a>

### Spare memory blocks reused (`OsPageCache`)

[Explanation](how-it-works.md#ospagecache).

**Measured (2026-10-16, with every call traced, Kvatch spot C flight in a new world, 480p, one running game,
ABBA):** page faults during the flight halved (19,000 -> 9,800 a second); in the 7.2 s around spot C the collision
index passes took 14-16 ms instead of 24-26, the trees' growth 9-12 ms instead of 17-19, the time over 16.7 ms
319-326 ms instead of 526-547, frames over 25 ms 7-9 instead of 12-15, the worst frame 38-41 ms instead of 48-49.
Cheydinhal canal at noon: page faults 4,800-5,000 a second instead of 105,000-116,000, but no measurable change in
frame rate or thread times there. At 4K with the test PC's own play settings (60 cap, frame generation) the index passes and tree
growth were again shorter (cisa 16-19 vs 19-23 ms, growth 10-13 vs 13-21 ms) but the frame counts stayed within noise.
Memory: the game's private bytes and working set rose by about the cap (0-60 MB) or less.

<a id="navmeshbuildnobusywait"></a>

### Navigation tiles built only by free threads (`NavmeshBuildNoBusyWait`)

[Explanation](how-it-works.md#navmeshbuildnobusywait).

- **Found:** the worst of a sampled 4K run's 12 long presents (83.7 ms) had the game thread waiting ~28 ms in
  `FTickTaskSequencer::ReleaseTickGroup` (`exe+0x37C8160`) -> `FTaskGraphImplementation::WaitUntilTasksComplete`
  (`exe+0xDD66B0`), the wait for a tick group's parallel tasks, with every helper but one idle. That helper had run
  over 100 ms of Altar's NPC steering tick: a path-follow nav query issued a `UE::Tasks` busy wait (`exe+0xE595C0`) for
  a per-navmesh-data task, and while waiting the helper had picked up a queued-pool task it may not abandon: a Recast
  navmesh tile build (`RecastBuildLayers` `exe+0x41FE7C0`, `rcBuildHeightfieldLayers` `exe+0x41810C0`), 20-110 ms each.

- **Cause:** a priority inversion. UE 5.3's scheduler runs any queued task flagged `AllowBusyWaiting` inside a busy
  wait, and the queued-thread pool clears that flag for work marked `EQueuedWorkFlags::DoNotRunInsideBusyWait`; the
  navmesh generator starts every tile task without flags (`StartBackgroundTask`), in 5.3.2, 5.4.0 and 5.5.0 alike.

- **How often:** in that run, 76 of 1,898 helper samples inside Recast were nested in a busy wait, all in the steering
  tick's, and it produced the run's longest frame; in a sampled 854x480 run, 3 of 3,300 and none in a long frame; 11
  further sampled runs: none. Rare, but each occurrence is one frame as long as a tile build while the other helpers
  sit idle.

- **The change:** one byte. The tile generator's inlined task start writes priority and flags as one 16-bit constant
  (`mov word [rdi+28h], 3` at `exe+0x41FD57E`); the fix sets the flags byte at `exe+0x41FD583` to 1
  (`DoNotRunInsideBusyWait`). The site is found by the generator's checks, the inlined start, the pool call and the
  task's constructor and vtable.

- **Result:** the same tiles are built from the same data; only which helper builds them, and when within the frame,
  changes. In a sampled 854x480 run with the fix: 1,858 Recast helper samples, all at the top of a helper, none inside
  a busy wait, and no long present with a task nested in a tick (the one nested sample left is a steering tick running
  a Detour path query inside another's wait, not a tile build).

<a id="busywaitflagcheck"></a>

### The navigation wait check completed (`BusyWaitFlagCheck`)

[Explanation](how-it-works.md#busywaitflagcheck).

**Measured:** Imperial City flight, small profile: tiles built inside a wait 6 in 10 flights without the fix (frame stalls of 82 ms to 2.6 s), 0 in 7 with it (largest tick-group-0 wait 29 ms); 4K FG test completed without a crash.

<a id="vtstreaminguploads"></a>

### Streamed virtual texture pages per frame (`VtStreamingUploads`, trade-off, off)

[Explanation](how-it-works.md#vtstreaminguploads). Off by default: detail arrives sooner, so the picture differs
during the first seconds after a door.

- **Found:** after the Imperial City Waterfront lighthouse exit (the contributor's save at the lighthouse door) the stair
  walls ~40 m away come in blotchy without mortar lines; their 1-px detail at full resolution rises 0.052 -> 0.060 from
  ~5 to ~10 s after the fade-in starts, contrast 0.46 -> 0.39 (patchy tint evening out), 4-px detail flat. Not Lumen
  (reflections or diffuse indirect off: the same). The console variable `r.VT.MaxUploadsPerFrame.Streaming` set to 64
  from the console: final look as the fade completes (~2.4 s), 1-px detail 0.060 by ~4.5 s (2 + 2 runs, with and
  without `r.VT.MaxUploadsPerFrame` 64, vs 2 default runs).
- **Why no ini works:** the variable is registered in code with default 0 and flags render-thread-safe | scalability
  (registration exe+0xA69B5B); the game's scalability settings set 4 after the ini layers. Engine.ini [SystemSettings],
  [ConsoleVariables] and a user DeviceProfiles.ini all left it at 4.
- **The change:** the registration found by name and shape (as `GpuSceneParallelUpload`); both copies of the value
  written from the monitor once a second whenever the value is not N; N wins while the key is on; 0 puts back the
  game's value if it is still N. In play the game writes its 4 once, ~5 s after start-up; the fix writes N again.
- **Measured** by the contributor (a door and flights, 0 vs 64): pull request #34; not measured by us (optional key).

<a id="navlinkfast"></a>

### Navigation tiles linked with less searching (`NavLinkFast`)

[Explanation](how-it-works.md#navlinkfast).

- **Found (2026-10-23, a maintainer road route at the test PC's play settings):** some slow frames' tail was level
  streaming's `AddToWorld`, and its largest single items were `ANavigationDataChunkActor::BeginPlay`:
  `UNavigationSystemV1::AddNavigationDataChunk` -> `ARecastNavMesh::OnStreamingNavDataAdded` -> `AttachTiles` ->
  `dtNavMesh::addTile` per tile (UE 5.3 DetourNavMesh.cpp). `addTile` calls `connectExtLinks` for every other layer of the
  tile's cell and every layer of the 4 neighbouring cells, both ways; each call walks the tile's polygons and, for each
  portal edge on the side, calls `findConnectingPolys`, which walks all polygons of the target. A probe counted many
  `connectExtLinks` calls per chunk, most of which could not make a link (the tile had no portal edge for that side,
  or the target had no polygon facing back). One chunk attach is one actor, so the engine's time-slicing of
  `AddToWorld` cannot split it.
- **The change:** per tile, one walk (cached for the chunk attach, keyed by the tile's slot, salt, header and polygon
  count) notes the sides its portal edges point to and, per side, the polygons with an edge marked exactly for it.
  (1) A `connectExtLinks` call is left out when the tile has no portal edge the call would look at, or the target has
  no polygon marked for any side those edges would search: then every search the stock call makes returns nothing, so
  it makes no link and changes nothing. (2) A call that is made searches through `findConnectingPolys`' one call site:
  the game's own `findConnectingPolys` runs once per listed polygon on a copy of the target's tile descriptor that
  starts at that polygon, so it does exactly the per-polygon work of its own loop; each entry's polygon reference is then
  written as the stock code computes it for the real tile. Tiles with polygons of more than 6 vertices and odd sides take
  the stock path. The four call sites in `addTile` and the one in `connectExtLinks` are checked before they are written,
  only while the game starts (version.dll route).
- **Why identical:** the maintainers' check mode compared every fast search with the stock search in the game, byte
  for byte (no difference), and made every left-out call anyway (none made an entry); the self-test does the same on
  thousands of random tiles, against a brute-force run of every search the stock call would make.
- **Results:** chunk attaches became cheaper with the same links, and the frame totals moved within the run-to-run
  noise. The route is a maintainer route that is not in the public benchmark, so no numbers are quoted here.

## Travelling: physics, when a new area arrives

<a id="physicstreetimeslicing"></a>

### Physics search tree rebuilt a little at a time (`PhysicsTreeTimeSlicing`)

[Explanation](how-it-works.md#physicstreetimeslicing).

- **Found:** at one spot of the route the game thread waits ~30 ms in the physics step while a helper builds an AABB tree.

- **Cause:** above `p.Chaos.AccelerationStructureTimeSlicingMaxQueueSizeBeforeForce` (1000) queued changes, Chaos
  rebuilds its acceleration structure in one go instead of over several frames.

- **The change:** the limit is 100000 (the variable, found by its registration). The same tree is built, over more
  frames; until then queries and collision detection use the current tree plus the tree of changed bodies, so they find
  the same bodies.

- **Result:** that spot 48 -> 21 ms hitch time (two runs each).
- **Adaptive slices (Echo Mine -> Brotch Camp):** each slice of the rebuild handles
  `p.IterationsPerTimeSlice` = 4000 elements and the finished tree is copied to the game thread's structure
  `p.Chaos.AccelerationStructureTimeSlicingMaxBytesCopy` = 100,000 bytes per frame, so with a streamed forest a rebuild
  cycle lasts 38-131 physics steps; every change made meanwhile is queued and applied to both new trees in the step the
  rebuild finishes (`FPBDRigidsEvolutionBase::FlushAsyncAccelerationQueue`, PBDRigidsEvolution.cpp): 9,000-13,000
  changes, 25-44 ms while the game thread waits. The fix also sets the slices to 40000 elements and 1,000,000 bytes
  (both variables found by their registration; never below the game's values, read lazily because a constructor sets the
  first after the DLL starts). The copy slice adapts per step through a detour of
  `ComputeIntermediateSpatialAcceleration`: the game's 100,000 bytes while quiet (a cycle then lasts ~10 steps as in the
  stock game), the bigger slice from the 8th step of a cycle or with 2048 changes waiting. Cycles while streaming: 6-18
  steps; the largest catch-up 9.6-12.8 ms without `PhysicsFlushParallel`. `PhysicsTreeTimeSlicing` off (limit 1000) does not avoid the first big catch-up
  (28.6 ms).

<a id="physicsflushparallel"></a>

### Collision catch-up on two threads (`PhysicsFlushParallel`)

[Explanation](how-it-works.md#physicsflushparallel).

- **Found (Echo Mine -> Brotch Camp):** the worst frames of the walk (49-79 ms at the test PC's 4K play settings, 48-72 ms at 480p) are the game thread waiting for one physics step whose helper runs
  `FlushAsyncAccelerationQueue` (`exe+0x1931660`): for each queued change it updates the rebuilt physics-thread copy
  (AsyncInternal, `+0x2E0`, plus the spatial cache) and then the game-thread copy (AsyncExternal, `+0x2E8`), each an
  insert into the copy's dirty tree (~1.4 us).

- **The change:** an entry detour; for at least 1024 queued changes the game-thread copy's
  updates run on a helper thread with the game's own calls (the per-op block at `exe+0x1931B14` replicated: remove via
  vtable +0x80 for a delete, else update via +0x88 with the handle built from the particle arrays +0xE0 / +0x50, the
  query/sim filter helpers `exe+0x16F11F0` / `0x16F1260`, the bounds +0x170 and the bounds flag +0x188; dynamic-tree
  buckets skipped as the game skips them), while the game's function runs with an inert stand-in in the copy's slot and
  does the physics copy and the cache. The copy gets the step's timestamp (+0xC) afterwards. The two copies share no
  substructures (UE 5.3 copies dynamic trees with DeepAssign), the game-thread copy is used by nothing else until the swap,
  and the particle data is not written during the step.

- **Results:** 10 splits per walk, the largest 4,227 changes in 6.6 ms (helper 6.2 ms). With `PhysicsTreeTimeSlicing`'s adaptive slices
  (one game process, 3+3 runs taken in turn, 480p): the largest catch-up 7.3-8.0 ms instead of 31.6-35.9 ms
  without these two changes, worst frame 33-36 instead of 56-57 ms, no frame >= 50 ms (was 1-2), time over 25 ms in the
  spike window 17-45 instead of 63-81 ms, the same mean frame time (14.5 ms). A fixed 1 MB copy slice instead of the
  adaptive one cost ~1.5 ms of mean frame on the walk (a swap every step; the game thread re-applies its pending
  changes to each new structure).

<a id="parallelstaticbodies"></a>

### Collision for woods and rock fields on several threads (`ParallelStaticBodies`)

[Explanation](how-it-works.md#parallelstaticbodies).

**Measured (2026-10-14, 4K with frame generation, three fresh games, Kvatch walls flight):** below the north cliff
37.4 rendered fps with it against 35.2 / 35.6 without, frames of 25 ms or more 126 against 158 / 154, the same image
(visual comparison "same"); on the Brotch walk no measurable change. No crash in any run.

**Two parts of this fix:**

- *The helpers' own tool boxes.* The game's memory manager gives each of its own threads a
  private stock of small memory blocks; a thread without one has to queue at a shared counter for every block. `ParallelStaticBodies`'s helper threads (and `PhysicsFlushParallel`'s) are the DLL's own threads, so they queued there for every one of the many small
  pieces a physics body is made of, and mostly waited for each other: four helpers made the bodies only about 1.3 times
  as fast as the main thread alone. Each helper first asks the game for its own stock, exactly as the
  game's threads do. Only where in memory the pieces sit changes. *Analogy:* the helpers each get their own box of
  nails instead of lining up at the one box the foreman keeps.

- *Filing while numbering.* After the bodies are made, the game numbers each one in the physics
  world and then files it into the collision search index, body by body. Now the main thread numbers them while one
  helper files them, in the same order, each one only after it has its number; the physics world is locked against
  everyone else until both are done, so nothing can look at a half-filed index. The game's own code does both jobs.

Measured (2026-10-14, 480p, Kvatch flight past the north cliff, one fresh game per run, 2 runs each way): making the
bodies 2.6-2.8 -> 1.5 microseconds each (95-102 -> 54-56 ms per flight), adding them to the physics world 2.2-2.3 ->
1.8-1.9 microseconds each (70-75 -> 58-61 ms): about 55 ms less main-thread time per pass below the cliff. The same
bodies in the same order in every run (36,475 made, 32,482 filed, no order mismatch). The frames there are still
held up by the physics step that follows (inserting the same bodies on the physics side).

<a id="pipelinedbodycreation"></a>

### Collision bodies handed over in batches (`PipelinedBodyCreation`)

[Explanation](how-it-works.md#pipelinedbodycreation).

**Evidence.** The self-test checks ordering and results for 300 random meshes. An isolated timing measurement for this part is not available.

<a id="dirtytreequickinsert"></a>

### A quicker filing rule for new collision (`DirtyTreeQuickInsert`)

[Explanation](how-it-works.md#dirtytreequickinsert).

**Measured (2026-10-14, 480p, Kvatch flight past the north cliff, one held game, 3 runs each way interleaved):** the
physics step's index work below the cliff 51-58 ms instead of 88-96 ms, its longest step 23-29 ms instead of 38-41 ms,
adding the bodies on the main thread 1.0 instead of 1.8 microseconds each (the main thread waited 20 instead of 44 ms
for the inserts, with pipelined scene addition); below the cliff the worst frame 52-54 ms instead of 56-59 ms, frames of
33 ms or more 6-7 instead of 9-10, time over 16.7 ms 303-387 ms instead of 400-438 ms. Whole flight: time over 16.7 ms
363-471 instead of 490-504 ms.

<a id="bulkindexinsert"></a>

### New collision filed as one branch (`BulkIndexInsert`, `PhysicsInternalFlushParallel`)

[Explanation](how-it-works.md#bulkindexinsert).

**Measured (2026-10-15, 480p, Kvatch flight to the north cliff, one held game, 3 + 2 runs interleaved):** the physics step's index work below the cliff 33-42 ms instead of 55-58 ms (filing the new
bodies 0.55 instead of 0.95 microseconds per change; the largest catch-up step 7.5-11.8 instead of 12.7-13.5 ms). The
frames there do not get measurably better at 480p (time over 16.7 ms 257-310 vs 262-321 ms, worst frame 52-55 vs
50-51 ms): the main thread's wait for the physics step in those frames is now mostly an earlier, single-threaded part
of the step (the physics side of handing the new bodies over, 70-82 ms per arrival, single frames up to 13-16 ms),
which runs before the index work. `PhysicsPushParallel` targets that intake. At the test PC's own play settings
(4K, frame generation, 60 fps cap, one run each) the same: no change beyond noise. No regression on the Brotch and
Imperial City flights, the same path on foot through the streaming area, and the same image (SSIM 0.98).

<a id="physicspushparallel"></a>

### New collision taken in by the physics side in one go (`PhysicsPushParallel`)

[Explanation](how-it-works.md#physicspushparallel).

**Measured (2026-10-15, 480p, Kvatch flight to the north cliff, one running game per comparison, on/off interleaved):**
the physics side's intake below the cliff 26-28 ms instead of 59-60 ms per arrival (the biggest single frame's 6.2-6.5
instead of 12.6-13.6 ms; batching alone, without bounds on the helpers: 33-45 vs 69-83 ms). Frames below the cliff over
five on and five off runs: time over 16.7 ms 272 vs 323 ms (-16 %), frames of 33 ms or more 4.8 vs 6.6 per flight, worst
frame about the same (51-55 ms: what is left there is other work). No regression on the Brotch and Imperial City
flights; the same image (only the animated night sky differs between two captures).
At the test PC's own play settings (4K, FSR Performance, frame generation, 60 fps cap; one fresh game per run, two on, one off):
below the cliff time over 16.7 ms 369 / 374 vs 427 ms, frames of 33 ms or more 4 / 4 vs 6, the intake 30 ms per arrival
(biggest frame 7 ms).

<a id="physicsqueueshrinkonce"></a>

### Collision change list shrunk once (`PhysicsQueueShrinkOnce`)

[Explanation](how-it-works.md#physicsqueueshrinkonce).

**Measured (2026-10-15, Kvatch flight over spot C, 480p, one held game, five runs each way):** the main thread's
hand-overs at C 1-4 ms in all instead of 11-20 ms; each big one (10,000 changes) under 1-2.6 ms instead of 4-6.7 ms. The
frames that carry them 21-27 ms instead of 24-32 ms. At the test PC's own play settings (4K, FSR Performance, frame generation, two
runs each way) the main thread's hand-overs at C 1.3-1.4 ms in all instead of 9.5-15.1 ms; the frame totals there are
within the run-to-run noise. No change on the Brotch walk.

<a id="physicsdestroybatch"></a>

### Removed collision taken apart faster (`PhysicsDestroyBatch`)

[Explanation](how-it-works.md#physicsdestroybatch).

**Where the time went (2026-10-22, Imperial City flight, timers on the physics step's stages):** the main thread's
EndPhysics waits at the stone bridge were bodies being removed, not added: World Partition unregisters one big
instanced mesh (1,000-2,500 bodies) per frame, and each body costs the step ~1.8 us to disable and ~3.4 us to take apart
(1.44 us deleting its proxy object, 0.35 us rebuilding the particle views). Over the flight the destruction was 31 % of
the EndPhysics waits above a calm frame's.

**Measured.** 480p, one held game, four runs each way: 3.46 -> 1.88 us per body; at the stone bridge (outbound) the
EndPhysics wait in frames waiting 5 ms or more 120 -> 73 ms. At the test PC's own play settings (4K, FSR Performance,
frame generation, 60 fps cap; showcase flight, one held game, two A-B-B-A blocks, four flights each way): 3.67 -> 2.02 us
per body; EndPhysics waits 950 -> 767 ms per flight (878-1080 vs 738-795); their part in frames of 25 ms or more
365 -> 260 ms (328-442 vs 243-275), about 5.6 % of those frames' time over 16.7 ms; stone bridge (outbound): frames of
25 ms or more 14.0 -> 11.5, worst 41 -> 32 ms. Frame totals: time over 16.7 ms 6,119 -> 5,851 ms, frames of 25 ms or
more 149 -> 134 (within the run-to-run noise: one block showed the gain, the other none).

## Travelling: characters and cells

<a id="npcfadeinnorebuild"></a>

### Characters fade in without being rebuilt every frame (`NpcFadeInNoRebuild`)

[Explanation](how-it-works.md#npcfadeinnorebuild).

- **Found (2026-10-17, a player's report of more than 16 GB of video memory at Anvil's docks):** at every dock exit the
  game's DXGI usage rose 2-3.5 GiB within ~1 s, 2.5-5 s after arrival, and went over the budget for 2-2.75 s; UE 5.3's
  residency manager then evicted and made resident ~4 GiB in 2.5 s and frames took 420-620 ms with the GPU nearly idle
  (`D3D12.ResidencyManagement=0` removed the freeze but left memory demoted to system RAM). A D3D12 allocation trace
  named the rise: RDG transient heaps and buffer pools (~1.7 GiB, normal) plus +1.5 GiB of acceleration-structure pool
  from 698 skinned-mesh BLAS built in 2.5 s, each for a brand-new `FSkeletalMeshObjectGPUSkin`: ~160 components had their
  render state recreated ~50 times in 16 s.
- **Cause:** the remaster's `UPrimitiveComponent` fields `bDoDither` (+0x316) and `DitherScale` (+0x318), copied by the
  scene proxy at construction (+0x7D, +0x80) and read only by the primitive uniform / GPU-scene parameter builder. Their
  setters (`exe+0x3044B20`, `exe+0x3044B00`) call `MarkRenderStateDirty` on every change. `UVCharacterFadeInOutComponent`
  (tick `exe+0x48D5A40`) runs a fade-in for every spawned actor (5 -> 0 at 4 per second, then dither off) and sets the
  value on every primitive of the actor every frame.
- **The change:** the float setter's entry jumps to a hook. A changed value on a registered component with a live,
  not-dirty render state whose proxy matches the bool is stored, written to the proxy's copy (one aligned 4-byte store)
  and pushed with `FScene::UpdateCustomPrimitiveData` (the engine's per-primitive path; its apply step marks the
  uniform buffer and the GPU-scene entry dirty). Everything else, and every change of the bool, goes through
  `MarkRenderStateDirty` as before. Found by shape; the proxy offset is read from `UpdateCustomPrimitiveData`'s code.
- **Results:** ABBA on `anvil-docks` (4K user profile, fresh launch per arm): dock-exit VRAM peak 12.93-13.11 -> 11.23-
  11.49 GiB, over budget 2.0-2.75 s -> 0 s, skinned mesh objects per run 24,740 -> 2,441, after-arrival fps 18.5 -> 52.3
  (exit) and 46.3 -> 66.9 / 43.6 -> 72.8 (exit2), dock circuit 78.1 -> 95.4 fps (Render 5.61 -> 4.55 ms, RHI 8.74 ->
  6.68, Game 8.54 -> 7.31, GPU 12.38 -> 10.35), settled docks VRAM -0.6..-0.8 GiB. Visual: one guard held at dither
  values 0-5 with the key 0/1/1/0, identical pictures; component and proxy values sampled every 5 ms: off = a new proxy
  every frame, on = the same proxy, its value equal in all but single-sample read races. A day of normal play on it.

<a id="npccreationpacing"></a>

### Far-away characters created a piece per frame (`NpcCreationPacing`)

[Explanation](how-it-works.md#npccreationpacing).

- **Found:** when travelling attaches a new row of cells, the game creates every NPC and creature in it within a few
  frames: at Sheogorath's shrine on the benchmark forest route (see "What still limits the game") 31 actors in 4 frames
  of 40-110 ms; measured more closely, 5-6 frames of 21-72 ms at 854x480, and at Peryite's shrine (all five wear robes
  there, 31-49 ms per NPC) four frames of 42-105 ms, 384-397 ms over the median per run. Each NPC costs the game thread
  20-40 ms, in units that cannot be split: the create command (spawn, first animation setup, construction script, AI
  controller, 4-12 ms), a head/headwear command (~7 ms), then one frame later the appearance apply (the real body and
  head meshes with a second animation setup, 4.6-14.6 ms), one equipment unit per clothing piece (a wizard robe 14 ms)
  and the hair (1-3 ms).

- **The change** (14 vtable-slot hooks, no code patching): these units run under a per-frame game-thread budget
  (4 ms, or under a frame-rate cap the cap period minus the game thread's own busy time minus 1.5 ms).
  The first unit of a frame always runs; a further unit waits only if its actor is farther than 4096 units and, for the completion units, has not been rendered in the last 0.5 s. The old engine's command queue
  to the Unreal side stays FIFO: a waiting command holds everything behind it, nothing is reordered. The fix counts the
  queue's runs (S) against the executed end commands (E) and continues only while E < S, so the game thread never waits
  for an old-engine frame that itself waits for the game thread. The budget grows with the age of the oldest waiting
  work (triple at 15 frames), and everything older than twice that (30 frames) runs at once. Nothing
  waits during travel, loading screens or menus, or whenever a check fails; switching the fix off drains the backlog
  at once.

- **Nested completions:** a completion that finished inside a running unit (hair or equipment completing
  during an appearance apply) must inherit its parent's distance. Treating it as "near" regardless of budget meant a distant appearance unit
  pulled its pieces into the same frame: one measured frame held 4 units, 115 ms of them (an appearance apply of 59 ms
  plus three hair units), presented at 117.7 ms. Nested completions inherit the running unit's distance.

- **Owner walk (lab key `PacingOwnerWalk`, not shipped):** an equipment delegate's owner is the character's
  `VCharacterBodyPairingComponent`, whose word at the actor's root-component offset is data, not a pointer; reading it
  faults and ends the owner walk, so the unit counts as near and runs whatever the budget. Pull request #25's first
  version let the walk go on to the outer (the character); its author withdrew that part on 2026-10-27 after re-runs
  showed no measurable gain. Our AMD check agrees (4K, FSR Performance, frame generation, 60 fps cap, RX 9070 XT;
  `ic-spots` scene `ic-waterfront-pass`, one game, live toggles): about 10 more equipment units per pass are paced,
  frame-level numbers within the noise. It stays a lab switch.

- **Area-loading order:** the game's per-area "level flows" (set-up for each newly loaded area, run at the end of the frame's world
  update) met an owed queue and forced the waiting creates through: 2-3 creates plus equipment, 17-27 ms of units in
  one frame, 25-40 ms frames at fixed spots of the Silver Road climb. The flow waits (at most three frames without progress, up to eight while creation progresses), and so does the frame's end command to the old engine,
  which pauses it exactly as a long stock frame does; the command order between the threads stays the game's.

- **Result** (interleaved runs, off -> on; worst frame in the burst window):

  | Spot | Worst frame | Frames >= 33 ms |
  |---|---|---|
  | Sheogorath's shrine, 854x480 | 61-68 -> 36-43 ms | 4-5 -> 1-2 |
  | Peryite's shrine, 854x480 | 89-98 -> 41-51 ms | 4-5 -> 4-5 |
  | Sheogorath's shrine, 4K, FSR Performance, frame generation, 60 fps cap | 68-86 -> 31-54 ms | 2-4 -> 0-2 |
  | Peryite's shrine, same settings | 79-85 -> 34-52 ms | |

  The same work runs in about twice as many shorter frames. The flow-wait A/B on the Silver Road climb (854x480,
  interleaved): where a flow met an owed queue the worst frame dropped by 8-14 ms (35.3 -> 21.4-23.5 ms at one spot,
  38.0-39.3 -> 26.2-31.0 ms at another); whole-climb presents >= 25 / >= 33 ms were 58/16 and 57/22 without the wait
  and 48/8 and 59/17 with it. No wait reached the 3-frame bound. Which spots meet an owed queue varies from run to run.

- **What it does not fix:** the unsplittable units still take one frame each (an appearance apply of 16-22 ms, a
  robe's equipment unit of 13-21 ms), and the first frame of a flow event is the same with and without the wait
  (41-44 ms at one spot): a burst becomes a series of shorter hitches, not none.

- Robustness: 15+ flights over both shrine spots, the Cheydinhal and fast-travel scenarios, crowds and a quickload
  0.4 s into a spread, without a hang or crash; the self-test runs a simulated old engine (order, bounds, off switch).
  It changes timing only (a few frames for far-away, unseen NPCs); used in ordinary play on the test PC, and on by default.

- **The flow keeps waiting while creation progresses.** Echo Mine -> Brotch Camp at 4K (with a per-frame unit log): 5-13 creature creates of 7-11 ms at ~15 s, one per frame
  (17-25 ms frames under the 60 fps cap); in 2 of 6 runs a level flow had waited the 3-frame bound, the queue drained
  and that frame ran two creates (29-30 ms). The bound stays 3 only without progress; while each held frame ran a
  create or head/BP unit of the main queue and nothing older than the flow's own OT frame is owed, the flow waits up
  to 8 frames. Self-test: 6 creates in one OT frame -> one per frame,
  no drain; 10 -> drain after 8 held frames; a three-frame bound reproduces the drain. In 14 further runs (4K walk 4 + 4,
  Peryite 3 + 3, the bound changed live) the bound was not reached with either bound: no frame with two creates, no
  regression. On the Silver Road climb (3 runs) a flow waited 5 frames with one create per frame (19.8-22.8 ms
  frames): the two creates the old bound would have drained into one ~29 ms frame ran in frames of 20.1 and 21.7 ms. The order of every command between the threads is unchanged; the OT waits up to 8 GT frames instead of
  3 (it waits for the stock game's single long frame the same way).

- **The bound's drain runs the main queue only (`PacingLeanFlowDrain`, pull request #25 by mkusm, 1.2.3):** at
  y -56660 on the Imperial City flight one level flow (its RunSession called from exe+0x4881C55) reaches its 3-frame
  bound in most runs, the queue owing 4-6 older OT frames with 13-21 delegates waiting, and `Drain` then ran the owed
  queue and every waiting delegate in one frame. A flow on a complete queue already leaves the delegates queued (in the
  game the flows run before the frame's delegates); at the bound the flow needs only the main queue before it, so
  `Drain(manager, false)` leaves the delegates to the frame's replay. Travel and other sessions drain as before. The
  same idea had been a lab switch of ours since 2026-10-20 (`PacingFlowDrainLite`), with no measurable gain on its own
  at our settings; the pull request's version ships.
  mkusm measured it on NVIDIA (pull request #25). Our check (2026-10-27, 1.2.3 candidate, RX 9070 XT, 4K, FSR
  Performance, frame generation, 60 fps cap; `ic-spots` scene `ic-waterfront-pass`, one game, live toggles in a
  palindrome): with the switch on, the drain frame at the Waterfront flow's bound ran the owed main queue only in 4 of 4
  runs, the 10-12 kept delegates following in later frames, and it was shorter than the one off run whose flow reached
  its bound (that off run also had a lab-only change to the owner walk, so we give no number). Whole passes within the
  noise.

- **Fade-aware "seen" test (1.2.3, hidden key `PacingFadeAware`, on):** the pacing let a far character's pieces wait only
  while the engine had not drawn it in the last half second. New far characters failed that test although nobody could
  see them: every character that appears dither-fades in (fully invisible at first; the fade component's value 5 -> 0,
  >= 3 for about the first 0.75 s of 1.25 s), and at Namira's Shrine on the Bruma night route (`bench/scenarios/bruma-night.json`)
  the worshippers about 180 m away were behind terrain and trees as well: the engine draws a newly shown object as visible
  until its first occlusion result comes back. In our runs (4K, FSR Performance, frame generation, 60 fps cap) every far
  character the test called "seen" while its pieces were due was still fully faded out. A far character whose fade
  component (found from its tick by byte pattern, owner class checked) is fading in at 3 or above now counts as unseen,
  and the first waiting piece is re-checked every frame so it runs as soon as the character could be seen. Bruma night
  route: about 28 % less of the frame-time jitter from building characters; Imperial City Waterfront: no change; no
  piece of a far character ran after it had become visible. Near characters are untouched.

<a id="clothregisterlite"></a>

### Robes built once instead of up to three times (`ClothRegisterLite`)

[Explanation](how-it-works.md#clothregisterlite).

- **Found (2026-10-08 to 10-20, NPC creation profiles):** inside one `EquipBodyPart` call (exe+0x484CCD0) a robe's
  `UChaosClothComponent` builds `FClothSimulationProxy` at registration (`OnRegister` -> `RecreateClothSimulationProxy`,
  UE 5.3 ChaosClothAsset ClothComponent.cpp) and its Blueprint's `OnAttachedToPhenotype` rebuilds it once or twice; each
  rebuild starts with `ClothSimulationProxy.Reset`, so the earlier proxies are never ticked or rendered. Most of a build
  is `FClothingSimulationCloth::FLODData::Add`'s `FClothConstraints::AddRules`. A first attempt that left the
  registration build out altogether was not identical: the registration itself reads its bounds (`UpdateBounds`).
- **The change:** every build inside the call is made without `AddRules` ("lite"). Each lite build records its `AddRules`
  calls (the constraints object and arguments, the LOD's particle X / InvM at that moment) and the constructor's
  `FClothConstraints::Update` calls. At the end of the call the proxy that is left is completed in place: X put back for
  `AddRules` (InvM must be unchanged), the rules added per LOD in order, `FClothConstraints::Enable` for the active particle
  ranges, the Update calls replayed. Records of proxies dropped inside the call (`OnUnregister`, a second registration)
  are retired; anything unexpected rebuilds that cloth in full. Hooks: the native table's exec thunks, `OnRegister`'s and
  `SetSkinnedAssetAndUpdate`'s calls, two vtable slots, `EquipBodyPart`, the `AddRules` and `Update` call sites; layout
  offsets checked against the code that uses them. Start-up install (the native table is read at class registration).
- **Why identical:** the bounds a lite proxy shows come from the particles' positions (`AddParticles` / `ResetStartPose`
  before `AddRules`, and `Solver->Update(0)`, which with a zero time step never steps the evolution, the only place rules
  act); `FClothConstraints::Update` / `Enable` test every constraint pointer, so a rule-less cloth runs through the same
  code. The completed proxy gets rules from the same inputs in the same order (the evolution's constraint ranges get the
  same offsets). Verified with the maintainers' build: every completed proxy compared bit for bit with a full build made
  beside it, on routes with hundreds of robes: no mismatch, no fallback.
- **Results:** cheaper NPC equipment steps and fewer hitch frames where many robed characters appear at once, measured
  at the test PC's play settings together with the three keys below; the routes are not in the public benchmark yet, so
  no numbers are quoted here. Self-test: every site, the install, and lite builds and completions against fakes (key
  switched off mid-call, 12 LODs, spoiled constraints, unregistration).

<a id="clothbuilddefer"></a>

### A far-away robe's cloth built a few frames later (`ClothBuildDefer`)

[Explanation](how-it-works.md#clothbuilddefer).

- **Found (2026-10-19/20, stack samples and a build log at Peryite's Shrine, `npcburst`):** most of a robed NPC's creation
  unit is `UChaosClothComponent::RecreateClothSimulationProxy` (exe+0x53CD090) building a whole `FClothSimulationProxy`,
  a few ms per robe; per robe an `OnRegister` build, a script rebuild ~5 ms later and another 40-90 ms later after the
  proxy ran 1-3 ticks, each inside the NPC's creation unit. Every rebuild starts from nothing, so only the last build's
  proxy survives.
- **The change:** `RecreateClothSimulationProxy`'s entry is detoured. A request on the game thread inside a
  `NpcCreationPacing` unit whose actor may wait (far, not rendered recently, a frame that defers; the unit's owner is
  passed from `TimeUnit`), for a registered component with no proxy yet, is held. A robe is built in an equipment unit,
  whose owner is the character's `VCharacterBodyPairingComponent`: its word at the actor's root-component offset holds
  data, not a pointer, so pacing's owner walk faults there and runs the unit as near. This question walks on past such
  an object to the character (`ActorLocationGuarded`; pacing's own walk is unchanged): without it almost no robe build
  is held. Later requests from such units merge into it; a request from anywhere else builds at
  once (dropping the held one). Held builds run at pacing's frame start with the game's function and the component's
  state then: when quiet for `ClothDeferQuietFrames` frames (6) or 30
  frames after the first request, inside the frame's pacing budget (which grows with the wait as pacing's does), and
  counted as a unit; at once when the actor is near or rendered, the frame does not defer, or 60 frames after the first
  request. `execIsSimulationSuspended`'s call and `execIsSimulationEnabled` (both answer from the proxy) build a held
  build first, so Blueprint logic sees the stock answer. `OnUnregister`'s vtable slot (exe+0x803EF20; in front of
  ClothRegisterLite's hook there, found through `ClothRegisterUnregisterSlot`) drops a held build. A held build runs only
  if the component is still the same registered object (vtable, object index) with no proxy.
- **Why the result is the same:** the same component state is built by the game's own function, a few frames later and
  only off-screen. Until then the component has no proxy: `TickComponent` skips the proxy tick (null check), the render
  data falls back to plain skinning, `OnUnregister` resets nothing. With ClothRegisterLite a held build leaves no proxy,
  so its completion at the `EquipBodyPart` call's end has nothing to complete, and the later build is a full one.
- **Bounds (added by OblivionPerfFix on merging, 2026-10-30):** the registration's render state creation gives the
  renderer the component's local bounds (`FScene::AddPrimitive` -> `GetLocalBounds()` = `CalcBounds(Identity)`,
  exe+0x53C7500), which computes them from the proxy (`FClothSimulationProxy::CalculateBounds_AnyThread`: the solver's
  particle bounds; right after a build no simulation task exists) and caches them (`a.CacheLocalSpaceBounds`: local
  +0x800 bit 7, world +0x801 bit 0, the box at +0x840). In stock that is the first build's proxy. With that build held
  there is no proxy: the cache holds an empty box, the renderer (GPUScene instance bounds, virtual shadow map culling)
  got it, and `RecreateClothSimulationProxy` invalidates nothing (measured, pr31fix: every held build found the cache
  flags still set, so the cached box stayed empty after the build; without the refresh it stayed empty until a later
  game refresh, ~11 s in 4 of 5 tracked builds). So right after a held build is made (at pacing's frame start, before a Blueprint
  read, or asked for from elsewhere) the fix does what the registration did after its build: clears the two flags
  (`InvalidateCachedBounds`), calls the game's `CalcBounds` with the identity transform (`GetLocalBounds`: caches the new
  proxy's box) and then `MarkRenderTransformDirty` (exe+0x2FE7B70): at the frame's end `SendRenderTransform` runs
  `UpdateBounds` and hands the renderer `GetLocalBounds()` (`FScene::UpdatePrimitiveTransform`), the values
  `AddPrimitive` took in stock. Same function, same kind of proxy (the start pose of the build, a few frames later than
  stock's); only for the cloth component class whose vtable and `CalcBounds` were checked. Found in our review of
  PR #31; mkusm's notes in its discussion match our reading of the exe and the UE 5.3 source.
- **Checked before writing:** `RecreateClothSimulationProxy`'s prologue and its proxy field, `OnUnregister`'s single
  vtable slot (or ClothRegisterLite's hook in it), both Blueprint readers' code; anything else: not installed, one log
  line (the self-test changes one byte of the entry and checks that nothing is written). Installed at start-up on the
  version.dll route, after ClothRegisterLite; on the OBSE64 route it stays off with one log line. Then live.
- **Image check** (`npcburst-visual`: the shrine flight, then two frozen views of the five worshippers, near and from
  above; `tools\Compare-Benchmark.ps1`, visual pass, off and on in fresh games): every robe present, draped and of
  normal length; the worshippers stand and pose differently, as between any two runs, and the foreground grass moves in
  the wind.
- **Measured (2026-10-29/30, our test PC: Ryzen 7 5800X, RX 9070 XT; 4K, FSR Performance, frame generation, capped at
  60; `npcburst-visual` / `npcburst-shadow`, a fresh game per run, on/off/off/on):** every on run held the same 5 robe
  builds with 15 merged requests, all built when quiet (29-31 ms of builds, at most 6.8-8.7 ms in one frame). Where the
  five worshippers are created, the NPC creation units of those ~18 frames: off 183 / 194 / 181 / 181 ms, on 114 / 119 /
  110 / 110 ms; frames over 25 ms there off 3 / 4 / 1 / 2, on 0 / 1 / 0 / 1. With the bounds refresh every held build
  left a non-empty cached box (5 of 5 per run, each empty before the refresh). Shadow check at hour 16 (the robes in
  sunlight, from above and at an angle): every robe and its shadow present, on vs off within the off/off floor.

<a id="rigvmhashmemo"></a>

### Animation rig set-up remembered (`RigVmHashMemo`, `RigLogicMapCache`)

[Explanation](how-it-works.md#rigvmhashmemo).

- **Found (2026-10-20, NPC creation profiles):** every `UControlRig` an NPC's anim graph creates (2-3 per humanoid) calls
  `URigVM::ComputeVMHash` (exe+0x49A95D0, RigVM.cpp:327) four times (`PostInitInstance` and `InstantiateVMFromCDO`, on
  the instance and on the class default object). The head rig's `FRigUnit_RigLogic` (RigUnit_RigLogic.cpp:85) on its
  first run maps every DNA joint, control, blend shape and animated-map name to a hierarchy index through `FString`
  building, `FName` creation (name pool lock) and the hierarchy lookup, on a worker the game thread waits for.
- **The change:** `ComputeVMHash`'s entry jumps to a memo keyed on everything the function reads (function names, byte
  code with its alignment, branch infos, external variables' names and types, the memory storage classes' hashes computed
  with the game's own functions), compared in full. `InitializeRigLogic`'s four map calls go to a cache that keeps, per
  DNA content, the `FName`s the stock function created (captured at its own `FName` call site) and the reader-side
  values, keyed on everything it read from the DNA reader in its order; a later head with the same reads replays the
  same `TArray` operations and does every hierarchy lookup live. Reader classes are checked once (the `Unwrap` code shape,
  the dna getters) and every captured dna string must equal the stock `FString` getter's result, else that class is left
  to the game. Both functions' bytes are checked in full; start-up install, then live.
- **Why identical:** `ComputeVMHash` is a pure function of its inputs; an `FName` of a given string never changes once
  it exists and the lookups are live, so the indices are the stock ones. Verified with the maintainers' build (a mode
  that runs the game's function beside the cache and compares): thousands of hashes and hundreds of heads per map,
  Argonian and Khajiit heads included, no mismatch.
- **Results:** see `ClothRegisterLite` above (measured together). Self-test: the sites, the memo against a fake hash over
  every input (any change misses, a copy at another address hits), the map replay against reference functions written
  from the UE 5.3 source, refused reader classes, verify mode.

<a id="npcbodiesonelock"></a>

### A character's physics bodies made under one lock (`NpcBodiesOneLock`)

[Explanation](how-it-works.md#npcbodiesonelock).

- **Found (2026-10-20, NPC creation profiles):** `USkeletalMeshComponent::InitArticulated` (exe+0x36E3100,
  SkeletalMeshComponentPhysics.cpp:665) -> `InstantiatePhysicsAsset_Internal` (exe+0x36E8080) creates ~37 bodies per
  humanoid and their constraints; every `FBodyInstance::InitBody` and `InitConstraint` goes through
  `FPhysicsCommand::ExecuteWrite`, whose lock scope takes the solver's recursive SRW write lock (~550 lock scopes per
  humanoid create); the game thread waited in those acquires behind scene queries on other threads.
- **The change:** `InitArticulated`'s call of `InstantiatePhysicsAsset_Internal` is redirected to a wrapper that takes
  the same lock once, the game's way (write count in the lock's TLS slot, `AcquireSRWLockExclusive` for the first hold),
  and releases it after; the nested `ExecuteWrite`s only count. `InitArticulated`, `InstantiatePhysicsAsset_Internal`,
  `InstantiatePhysicsAssetBodies_Internal` and `InitConstraint` must equal build 19115871's bytes (FNV-1a over each whole
  function); the solver and lock offsets are read from `ExecuteWrite` and its lock scope.
- **Why equivalent:** the game thread runs the same code with the same arguments in the same order. Other threads see the
  scene before the first body or after the last constraint, both states the stock game can show them (lock order between
  threads is not fixed), so the outcomes are a subset of the stock ones. Nothing inside the hold waits for another
  thread (5.3 source), so it cannot deadlock. The hold also covers shape creation, which readers now wait for: measured
  in the maintainers' build with a lock-wait probe, the extra reader waits were a very small share of the workers' time;
  holds are logged every minute (count, mean, longest).
- **Results:** see `ClothRegisterLite` above (measured together). Self-test: the sites and pinned functions, then the
  wrapper with a fake: off, on (one hold, released after), nested inside a hold, no solver, no scene.

<a id="animteardownparallel"></a>

### Animation data taken apart on helper threads (`AnimTeardownParallel`)

[Explanation](how-it-works.md#animteardownparallel).

**Measured (2026-10-17, 480p `small`, Kvatch wall flight, on/off/off/on in one game):** at the heaviest crossing the
NPCs' animation teardown 9.4-10.0 -> 4.9 ms, the row change 30-32 -> 26 ms and the game thread's wait 33-35 -> 28 ms; at
the next one 7.2 -> 4.2 ms of animation teardown; light crossings unchanged. About 1 million interpolators went through
the helpers with no fallback and no crash. It shortens the worst crossings by ~5-7 ms; it does not remove them (the rest
of the row change is other unloading and loading). `AnimTeardownParallel=1` is on by default.

<a id="cellbufferpacedevict"></a>

### Old cells unloaded over a few frames (`CellBufferPacedEvict`)

[Explanation](how-it-works.md#cellbufferpacedevict).

**Measured (2026-10-17, Kvatch wall flight, `AnimTeardownParallel` on in every comparison, the fix switched live in one game):**

| | 480p `small`, on/off/off/on | 4K play settings (60 cap, FG), off/on/off |
|---|---|---|
| crossing frame (old engine), mean of 7 crossings | 24.9 / 26.2 -> 13.2 / 14.3 ms | 27.6 -> 13.7 ms |
| game thread's wait in it, mean | 21.9 / 22.6 -> 10.6 / 11.7 ms | 19.9 -> under 4 to 9 ms |
| worst crossing's wait | 31 / 29 -> 12 / 13 ms | 28 -> 9 ms |
| each later unloading frame | +3.5 ms old-engine frame on average (1.2 ms median per cell, one heavy cell 10-13 ms); the game thread's wait in it 6.8 ms mean, 17 ms worst | worst wait 16 ms |
| slow game-thread frames (>= 25 ms) with a wait >= 8 ms | | 7 (worst 46 ms) -> 2 (26, 32 ms) |

What is left of the crossing frame is the incoming row (temporary data load ~3.5 ms, attaching the cells ~3.5 ms) and the
old engine's ordinary frame work. `CellBufferPacedEvict=1` is on by default.

## Doors, loading screens and start-up

<a id="preparecollisionbehindloadingscreen"></a>

### Collision prepared behind the loading screen (`PrepareCollisionBehindLoadingScreen`)

[Explanation](how-it-works.md#preparecollisionbehindloadingscreen).

- **Found:** after a door, city gate or fast travel, the picture comes back with one frame of 120-220 ms (720p) or
  140-270 ms (4K with frame generation), about a tenth of a second into the fade-in. Stack samples of that frame showed
  the first physics step rebuilding Chaos's broad-phase tree (`ComputeIntermediateSpatialAcceleration`, `exe+0x192CC60`),
  with the GameThread waiting.

- **Cause:** while a transition loads, the game freezes the world, and the freeze clears
  `UWorld::bShouldSimulatePhysics`. So nothing the level load adds reaches the physics engine until the world starts
  again, and the first step then takes in every body at once.

- **The change:** just before the game starts the fade-in, while still frozen, the fix asks the solver for a zero-time
  tick, the engine's own "flush" that the editor also uses. That tick takes in pending changes and updates the
  acceleration structures but simulates nothing. Afterwards the fix refreshes the game thread's scene-query structure, as
  the end of every physics frame does. The freeze, the fade, the timers and the moment the player gets control are not
  touched. The fix only acts on the transition's own freeze, never on a menu.

- **Result:**

  | Setting | Frame as the world starts, before | After |
  |---|---|---|
  | 720p, door exits | 144-199 ms (median 164) | 29-60 ms (median 37-41) |
  | 4K + frame generation, door exits | 123-136 ms | 18-26 ms, no slow frame left in the fade-in |
  | Fast travel, 720p / 4K | 86-147 / 77-129 ms | 36-59 / 19-36 ms |

<a id="streambehindloadingscreen"></a>

### Textures streamed behind the loading screen (`StreamBehindLoadingScreen`)

[Explanation](how-it-works.md#streambehindloadingscreen). Found and measured by the contributor (pull request #34); the exe addresses below were re-checked in our review.

- **Found:** with `PrepareCollisionBehindLoadingScreen` on, the picture after a door still comes back late. A WPR trace
  (the contributor's) showed the fade-to-game frame (the game thread mostly in short timed waits) inside the
  game's fade handler (`exe+0x488CA80`), which sets `r.Streaming.PoolSize` back and calls the streaming manager's
  stream-all-resources (`exe+0x30D6CB0`): the block loop (`exe+0x30ACCF0` -> `exe+0x37709C0`) waits until the new
  view's textures are created (`RHIAsyncCreateTexture2D`, `exe+0x254A8D0`), with under 3 of 16 cores busy.

- **Cause:** the transition's loading-start handler (`exe+0x488C4C0`) stores the pool size in a TOptional
  (transition+0x234 / +0x238) and sets the pool to 1 MB, dropping every streamed mip for the loading screen. When the
  heavy loading is over, `exe+0x4882730` arms the fade gate, a 0.5 s looping timer (`exe+0x4878670`): world partition
  streaming completed (`exe+0x38B7BF0`), no pending travel (`exe+0x3864220`), no async loading (global query at
  `exe+0x8DAA2E8`), then fade-to-game on the next tick. Everything the fade-in waits for could have streamed while the
  loading screen idled.

- **The change:** a detour of the gate-arming function remembers the transition; per frame (NpcCreationPacing's frame
  hook), once the gate is armed and async loading is idle and no travel is pending, the fix sets the stored pool size
  back through the same console variable call as the fade handler (cached by the game at `exe+0x9306EA8`, set by code)
  and runs the streaming manager's non-blocking update (vtable +0x10, `exe+0x30D9650`, the update stream-all runs first)
  once per frame until fade-to-game clears the gate. A diagnostic, `DoorDiag` (off, not in the shipped ini), times
  every stream-all, the loading-screen timeline and render-target pool misses.

- **Tried first:** starting when the gate's own three checks pass (evaluated per frame) gave no lead time: during the
  freeze they only turn true at the gate's tick, whose first call advances level streaming. Starting right at arming
  removed the wait too, but in 2 of 5 native runs the first exit's loading screen took one more gate tick (+0.45 s):
  its streaming competed with the level's last loads. Waiting for async loading to be idle does not (2 of 10 runs
  with one more tick, the fix off 2 of 15: the gate's own phase).

- **Measured** by the contributor (the Cheydinhal inn door, a city gate and fast travel, at two resolutions, 5 + 5 and
  3 + 3 fresh launches): pull request #34.
- **Ours** (2026-10-31, the 1.2.4 candidate, our PC, small profile (854x480), Cheydinhal inn door, switched live A B
  B A A B: the fade-in's texture wait 0.3-1.9 ms with it against 99-710 ms without; the loading screen a little
  shorter at every transition (arriving outside 6325 -> 5977 ms, entering the inn 89 ms shorter, leaving it 4402 ->
  3949 ms); hitch time after the exit -29 %; the end pictures within the run-to-run difference of two runs without it;
  2.1-2.7 ms more main-thread work per loading-screen frame, behind the loading screen (DoorDiag on). The main-thread
  cost per loading frame at an
  exterior arrival is above the ~1.2 ms we aimed for; harmless there (the loading screen still ends sooner), worth one
  look at 4K.

<a id="unfreezebehindloadingscreen"></a>

### Exits settle behind the loading screen (`UnfreezeBehindLoadingScreen`, trade-off, off)

[Explanation](how-it-works.md#unfreezebehindloadingscreen). A trade-off (the world runs ~1 s unseen, the loading
screen is ~1 s longer), off by default.

- **Found:** on indoor -> outdoor exits the player is seen dropping into place (T-pose at first) and the scene settles
  during the fade-in, in every state tested (fix on, `StreamBehindLoadingScreen` off, every switch at 0): the game's
  own behaviour. DoorDiag shows why: on entries the transition's freeze ends 0.7-1.7 s before the fade-in; on exits it
  lasts until the game's unfreeze timer, armed by fade-to-game (`exe+0x4877E80`) with the delay
  `VAltarUserInterfaceSettings.FadeInDurationUntilUnfreeze` (default 0.5 s; 0 breaks transitions, the timer is never
  set). The new level's loaded handler (`exe+0x48354B0`) calls the transition's SetLoadingFreeze(off)
  (`exe+0x4887110`: the freeze subsystem back to mode 0, flags +0x200 / +0x1F1 cleared; the same two calls as the
  unfreeze timer body `exe+0x4881640`), which is what unfreezes interiors behind the loading screen.
- **World hidden behind the loading screen:** the game viewport's `bDisableWorldRendering` (bit 1 of viewport+0x6C;
  UWorld::GetGameViewport `exe+0x385EE90`, written by UGameplayStatics::SetEnableWorldRendering `exe+0x31D8600`) is set
  early in the loading screen and cleared ~30-40 ms after fade-to-game.
- **The change:** once `StreamBehindLoadingScreen` sees the area loaded and the transition still frozen, the bit is
  cleared (the world drawn under the opaque loading screen) and SetLoadingFreeze(off) is called on the game thread.
  The fade gate's tick (its delegate's Execute / ExecuteIfSafe .rdata slots, vtable `exe+0x7D7BD78` + 11 / 12 * 8) is
  skipped until the world has run N ms, counted only over frames on which the freeze subsystem is out of its loading
  mode, each at most 50 ms; hold cap 3 s.
- **First version wrong:** counting wall time from the call never held the gate: the old engine stalls the game thread
  ~1.2 s right after the call and the freeze subsystem leaves its loading mode 1.6-2.1 s after it, so the freeze ended
  only ~0.27 s before the fade-in.
- **Result:** measured by the contributor (pull request #34); not measured by us (optional key).
- **Not measured:** an image A/B (the spectator camera hides the player; the change is deliberately visible), save
  and load round trips during the hold, combat during the hold.
- **Fast-travel hold (`UnfreezeBehindLoadingScreenFastTravel`).** A longer hold for fast travel only.
  - Why fast travel: the grass completes ~2.5-3 s after the world starts running, whatever the hold (a 1500 ms hold
    filled it ~1 s earlier than 500 ms).
  - How a fast travel is recognised (probe games, UE4SS hooks and per-frame reads):
    - `VLevelChangeData.bIsFastTravelling` (+0xB8) stays false through a map fast travel.
    - `bIsSeamlessTravelling` (+0xB9) is set in the first ~3 s of fast travels, teleports and door entries alike.
    - `OnFadeToBlackOverBeforeFastTravel` is never called (the binder exe+0x4898750 picks it only under conditions
      a map fast travel does not meet).
    - `VMapMenuViewModel.DelayFastTravelRequestUntilFadeEnd(true)` is called once per map fast travel, before the
      gate arms.
  - The hook: the fix redirects that function's exec thunk's call (exe+0x468ACF0 +0x6E -> exe+0x4918830) through a
    stub that notes the time when the argument is true. The next transition armed within 60 s holds
    UnfreezeBehindLoadingScreenFastTravel ms. The thunk is found by its registered name in the native function table.
  - Runs (3 teleports + 3 map fast travels; an inn door in and out; 500 / 1000):
    - every fast travel "fast travel, hold 1000 ms", world ran 1132-1501 ms, unfrozen 3.2-3.8 s before the fade-in;
    - every teleport and door "door or gate, hold 500 ms", world ran 622-837 ms, 2.6-2.7 s.
  - Not measured: the grass at the fade-in with 1000.
  - Bench caveat: a bench map click started indoors, where no "travel to" box was shown, crashed the probe game
    (old-engine null read at exe+0xEA20E0). This is the bench driving the map, not the fix (a build without the hook).
- **Save loads get the fast-travel hold.** Loads wait like fast travel; doors and gates keep the shorter value.
  - Not usable (four rounds in play):
    - Who arms the fade gate (hook return address, stack walk). Main-menu loads came from the timer manager's tick
      (return exe+0x37FAFB2), from exe+0xDC0EA5, and through Altar's wrapper from the doors' path (return
      exe+0x4709190). Pause-menu loads came through the doors' path too.
    - A menu just before the arming (a named freeze within 2 s): it was seen before doors as well, so every door got
      the long hold.
  - Used: the engine save system's `LoadGame`. The settings save's writer gets the save system through
    IPlatformFeaturesModule::Get and +0x40, then calls SaveGame at +0x28. LoadGame is at +0x38 (vtable exe+0x7770828,
    exe+0x35876B0). A diagnostic hook logged one LoadGame of the save's slot per load and none for doors or the Load
    list. The main-menu read came 8 s before the arming; the pause-menu read came between that load's two armings. So
    the rule is "a non-settings slot read since the previous transition ended", checked when the hold is needed.
  - In play with the fix (500 / 1000): a main-menu load held 1000 ms, a door 500 ms, a pause-menu Load 1000 ms.

<a id="fadevtflushskip"></a>

### The fade-in's virtual texture flush (`FadeVtFlushSkip`, trade-off, off)

[Explanation](how-it-works.md#fadevtflushskip). Off by default: the picture during the fade differs.

- **Found:** fade-to-game (`exe+0x4877E80`) arms, besides the unfreeze timer, a second timer when the transition asks
  for it (transition +0xBB): delay `VAltarUserInterfaceSettings.FadeInDuration` (+0x188, 2.5 s) x 0.6 (constant
  `exe+0x6EC6E80`) = 1.5 s. Its delegate (vtable `exe+0x7D7BCA8`; Execute / ExecuteIfSafe thunks `exe+0x4881630` /
  `exe+0x48817D0`) calls `exe+0x48774E0`, which looks up and executes the console command `r.VT.Flush`. It runs on every
  transition type (11 in a run of one inn door in and out, a city gate in and out twice and four fast travels).
- **Effect in the picture, measured** by the contributor (full-resolution captures through the fade-in at the
  Imperial City Waterfront lighthouse exit): pull request #34; not measured by us (optional key).
- **The change:** the delegate's two .rdata slots (`exe+0x7D7BD00` / `+0x7D7BD08`) point to stubs that skip the call
  while the key is on and pass through to the game's thunks otherwise. Found by the flush function's prologue and its
  `r.VT.Flush` name (the only one in .rdata), the thunks by pattern and target, the slots by value (one each, adjacent).
- **Not covered:** a deliberate weather change between departure and arrival, long sessions, why the game flushes.

<a id="psoprecompilefast"></a>

### Start-up shaders built faster in menus (`PsoPrecompileFast`)

[Explanation](how-it-works.md#psoprecompilefast).

**Measured (2026-10-16, 480p `small`, fresh launches, scenes right after arriving, ABBA on/off/off/on plus stock after
its own precompile):** the precompile finished at 22-25 s after launch instead of 110-148 s (8 s of it at the Fast
pace, during the main menu). The first doors after arriving: the world appeared 0.7 s (inn entry) and 1.6-1.7 s (inn
exit) after arrival, as in stock once its precompile is done, instead of 5.7-5.8 s and 6.6-6.7 s while stock's
precompile was still running. Frame rate in Cheydinhal right after arriving: 42.7-44.5 fps with the fix, 45.0 in stock
after its precompile; stock during its precompile was a little faster (46-47.5 fps; it has not finished building yet),
so the fix costs nothing lasting. Cost: for those ~8 seconds in the main menu, menu frames of up to ~30 ms (p99)
instead of ~4 ms. At 4K with the test PC's play settings (frame generation, 60 fps cap) it finished 27 s after launch (10 s
at the Fast pace), menu frames p99 31 ms meanwhile, and the first doors showed the world 0.7 s / 1.6 s after arrival.
With a cold driver cache (the AMD cache moved away, as after a driver update) the Fast pace ran in the main menu and
during the first load (3,400 pipelines in 27 s, against ~45 in the 15 s at the game's pace before the menu appeared),
the game's pace came back in play, and the precompile ended after ~6 minutes, about as long as a cold start took
without the fix. Start-up videos before the main menu count as play for the fix (no menu freeze yet), so
those seconds keep the game's pace.

**Start-up crash in the driver-thread check** (2026-10-29). Two start-up crashes
(on the contributor's PC, pull request #33) on
the monitor thread: access violation calling address 0. The 2026-10-29 dump: the crashing frame returns into
chrome_elf.dll+0x14D7 (CEF 90.6, the game's own Engine\Binaries\ThirdParty\CEF3), which had called a function pointer
it keeps at +0x11E000; below it chrome_elf+0x1902 (a 10-argument hook, NtMapViewOfSection's shape), kernel32, and our
call to Thread32Next. Toolhelp's Thread32First/Next map the snapshot with NtMapViewOfSection on every call, one call per
thread on the PC (thousands per search), and they do it outside the loader lock. Chromium's chrome_elf hooks
NtMapViewOfSection while it loads, under the loader lock, which normal DLL loads respect; a call between the hook going
in and the original's address being stored jumps to 0. Reading: our search is the one caller that can land in that
window, thousands of times per second while it runs. (The window itself is from how chrome_elf installs its hook; the
pointer's value could not be read, the dump does not hold that page.) The fix lists this process's threads with one
NtQuerySystemInformation(SystemProcessInformation) call, which copies into our buffer and maps nothing; the game
thread at install (the first-created thread) comes from the same list. Self-test: the list against a snapshot in the
test process (same count, same first thread). Not reproducible on demand, so the check is the absence of the crash over
time.

## Menus

<a id="displaymodecache"></a>

### Display modes kept for the Graphics page (`DisplayModeCache`)

[Explanation](how-it-works.md#displaymodecache).

- **Found:** opening the menu on the Graphics settings page cost one frame of 720-771 ms at 4K (450-515 ms at 854x480),
  every time. The menu reopens on the last page used, so for anyone who adjusts graphics that is every press of Esc.
  About a quarter of that frame was display-mode enumeration.

- **Cause:** the page forces a rebuild of the engine's display metrics four times
  (`FDisplayMetrics::RebuildDisplayMetrics`, `exe+0x1183FB0`). Each rebuild's monitor scan (`exe+0x1172DB0`) reads every
  display mode of every monitor twice with `EnumDisplaySettingsW`: once for the game's own list of resolutions and once
  for the engine's maximum-resolution loop. The test monitor reports 683 modes at ~0.1 ms each, so 21-30 ms per full
  read and about 180 ms per page show at 4K, more with several monitors.

- **The change:** the game exe's import slot for `EnumDisplaySettingsW` is hooked. Only the calls from that monitor scan
  are answered from a per-monitor copy of the list; every other caller goes to Windows as before. Every read is first
  checked against Windows (~0.7 ms): the current mode and modes 0, N/4, N/2, 3N/4 and N-1 compared byte for byte, and
  mode N must not exist. Any difference reads the list again. `EnumDisplaySettingsW` writes exactly its returned `dmSize`
  (188 bytes) whatever the buffer held, so a copy gives the caller the same bytes. The fix checks this once at its first
  use and stays off if it doesn't hold.

- **Result:**
  - 2 ms instead of ~60 ms per enumeration.
  - In game, 163 of 166 reads came from the copy, and none was ever out of date.
  - The engine's display data after the page's rebuilds, read from memory with the fix off and on, is identical
    (monitor, native resolution, all 24 resolutions, work area, DPI).

<a id="monitornativefromwindows"></a>

### Display resolutions for wide monitors (`MonitorNativeFromWindows`, `FullscreenAllResolutions`, game bug)

[Explanation](how-it-works.md#monitornativefromwindows).

- **Symptom** (the contributor's AW3926QW, 5120x2160 at 165 Hz): fullscreen lists only 3440x1440. Windows offers 30 resolutions,
  and the engine's own `GetSupportedFullscreenResolutions` returns 25, including the native mode and the DLDSR 6826x2880 /
  7680x3240 (live call).
- **Cause:**
  - the page's list (exe+0x48EFAC0) comes from exe+0x31AB020, which:
    - for borderless returns the monitor's native resolution only;
    - for fullscreen keeps the monitor's modes whose aspect ratio equals native within 1e-8 and that are no wider
      than native;
  - native is FMonitorInfo +0x20/+0x24, set by GetMonitorsInfo (exe+0x1172DB0) from the EDID's first detailed timing;
  - the monitor's registry EDID (three instances) has 3440x1440 there (pixel clock 231 MHz), with CTA and DisplayID
    extension blocks after it.
- **Borderless draws at the desktop's size anyway:** the window client in the contributor's probe game had the desktop's size while the page said
  3440x1440.
- **The fixes:**
  - GetMonitorsInfo's one call (exe+0x11840B5) goes to a stub that then sets each monitor's native size to Windows'
    preferred mode (QueryDisplayConfig + DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_PREFERRED_MODE, matched by desktop
    position), when that mode is in the monitor's own list;
  - the fullscreen filter's jnz (exe+0x31AB49E) becomes a jmp to the same end.
- **Live** (the contributor's AW3926QW): the log names the EDID's 3440x1440 and Windows' preferred mode as the native
  resolution, and the borderless entry reads the preferred mode.
- **Not checked:** the fullscreen list on screen, and HDR in exclusive fullscreen (switching a probe game to exclusive
  fullscreen would take over the display).
<a id="hdrmenurows"></a>

### HDR rows in the Graphics menu (`HdrMenuRows`, off)

[Explanation](how-it-works.md#hdrmenurows). Off by default: a menu addition.

- **The menu is data** (UE4SS probes, 2026-10-27):
  - Each page is a `VModernSettingTable` with a `Settings` array of `ModernSettingTableRow` (stride 0x138, array at
    +0xB0): name and description texts, Type (1 steps, 2 slider), PlatformFlag (int, bit 0 = PC), StepProperties
    (Index, DefaultIndex, Steps of {Label, Command.ConsoleCommand, ...}) and SliderProperties (Value, DefaultValue,
    CVAR, Min/Max/Step/Jump).
  - `DT_Modern_Settings_GraphicsGeneral` has console-only rows: 1 "Performance / Quality" (204), 8 a console Frame
    Rate Limit (224), and 15 `r.Lumen.Reflections.ScreenTraces` (206; PC has its own row 16).
- **The HDR switches** (live reads):
  - `Altar.GraphicsOptions.HDR` 1/0 runs the game's HDR switch: IsHDREnabled, bUseHDRDisplayOutput and
    `r.HDR.EnableHDROutput` follow.
  - `Altar.GraphicsOptions.HDRWhitePoint` sets HDRDisplayOutputNits, the output device (3 at 1000 nits, 4 above) and
    `r.HDR.Display.MaxLuminance`; while HDR is off it is only stored.
- **Launch bug** (three benchmark launches with HDR on at 1300 in GameUserSettings.ini): `Altar.GraphicsOptions.HDR` 0
  and `HDRWhitePoint` 1000 after start, so MaxLuminance was 1000 with the 2000-nit device. Setting the WhitePoint to
  1300 gave MaxLuminance 1300. Not yet checked in a launch outside the benchmark.
- **Engine helpers**, each pinned by the self-test:
  - FText::FromString(const FString&), exe+0xE56680, reached from Conv_StringToText's exec function; it copies the
    string;
  - FName(const TCHAR*, EFindName), exe+0xF3B8B0 (UE4SS's verified constructor);
  - FMemory::Malloc, exe+0xE32F40 (GMalloc slot +0x28);
  - GUObjectArray, from ~UObjectBase;
  - Altar's command setter, exe+0x48F7F10, as FrameRateLimitAtStart finds it;
  - UAltarGameUserSetting::AddOrUpdateSettingsToSave, exe+0x4757FA0, found by its name in the native-function table;
  - the settings save's writer, exe+0x476B290 (serialises the object, then SaveGame to the "Save_Settings" slot).
  Reflection offsets are those UE4SS measures for this build (FField Next 0x18 / Name 0x20, FProperty Offset 0x44,
  UStruct ChildProperties 0x50). Every field is looked up by name and type at run time.
- **What had to be found live:**
  - a slider row with step commands runs a step, not its CVAR, so the sliders' steps are emptied;
  - two Altar setter commands for one variable in one frame keep only the last, so the nits nudge and the target are
    10 frames apart;
  - the game keeps, and writes back at launch, only the options of rows that exist when it loads Save_Settings.sav,
    which is before the rows exist;
  - the file is therefore read on the monitor thread's first tick (about 1 s after load; the game's write came about
    23 s after load), and its HDR options are put back and saved once.
- **Live check** (probe games 2026-10-27):
  - the rows show on the PC Graphics page;
  - through the menu's own widgets, HDR Off/On switches the output, peak 1000/1400 sets nits, device and
    MaxLuminance, and UI 200/250 sets `r.HDR.UI.Luminance`;
  - the menu's save writes all three options;
  - with a save holding HDR On, 1000 nits and UI 250, the next launch shows and applies 1000 / 250 (device 3,
    MaxLuminance 1000), and the file still holds the three options after the game's launch write;
  - with the player's save without HDR options: rows from the ini (On, 1300), MaxLuminance 1300, nothing written.
- **Not checked:** a menu Apply followed by a real restart outside the benchmark runner (the runner restores the save
  after every run); the look of 1300 vs 1000 nits by eye.
- **HDR section** (second version, same day):
  - **Sections are data.** The page table's Graphics page points to `DT_Modern_Setting_GraphicsTable`, a
    `VModernSettingCategoryTable` whose `Categories` array (+0xB0, 0x28 per row) holds {Name text +0x8, Settings object
    +0x20}: General, Quality, Advanced.
  - **What the fix does:**
    - creates a `VModernSettingTable` with UGameplayStatics::SpawnObject (exe+0x31C1860, found by name; NewObject),
      outer the category table;
    - fills it with five rows deep-copied by reflection from General's PC rows "Screen Space Reflections" (step
      template) and "Brightness Intensity" (slider template): texts counted once more, strings and arrays copied;
    - inserts a category "HDR" after General.
  - **Kept alive:** the category table (object index above GUObjectArray's never-collected pool) references the new
    table; two forced collections (KismetSystemLibrary::CollectGarbage) left both intact.
  - **Picture tests** with HDR on: paired shots indoors, against no-change controls of 0.43-0.65:
    - `r.HDR.Display.MidLuminance` 15 -> 30: 19.9;
    - `r.HDR.Display.MinLuminanceLog10` -4 -> -1: 1.06;
    - `Altar.GraphicsOptions.Brightness` 0 -> 5: 0.53, i.e. no effect in HDR (the game's description is left as it is);
    - `r.HDR.Display.ColorGamut` 2 -> 1: 0.44 (no live effect; HDR10 output is Rec.2020 = 2, as the game sets it).
  - **Widgets and saving:** every row works through its widget (HDR off/on, 1000 nits, paper white 220, black floor -3.5,
    mid-tone 20). The menu's save writes all five; the next launch shows and applies them, and the file keeps them.
  - **Found live:**
    - the slider label rounds (-3.5 showed as -3), so Black Floor moves in whole steps;
    - the game's own HDR sub-type (5) greys the row out, shows "Off" and switched HDR output off in a probe game, so
      it is not used; the game's row locks are wired per sub-type, so no row can be greyed out generically.
  - **Text and defaults:**
    - Labels have no units; each description says it once.
    - Defaults (DefaultIndex / DefaultValue): HDR Off, peak 1000, paper white 200, black floor -4, mid-tone 15.
      The shown values stay the current state.
    - Paper white is set to 200 at start-up when none is saved.
    - Probe game, 2026-10-27 18:13: all five rows as specified; the saved On / 1300 / 250 / -4 / 15 shown and in
      effect.
    - Mid-Tone 15: measured, the game's own value, and the value HdrGamma22's preview used. Mid-tone ~20.7 matches
      SDR brightness instead.
    - Black Floor's "-2 for LED/LCD": -2, -3 and -4 measured the same in one interior scene; -1 lifts the shadows.
  - **Locks:**
    - The settings widgets lock rows by `EModernSettingWidgetSubType` (UE4SS): Resolution 1, Upscaler 2, HDR 5,
      HDROptions 6, SDROptions 8, VSync 17, and others. `UpdateLockState` / `IsLocked` have no native-table entry.
    - A locked row is a disabled widget: the game's greyed Display Resolution, Resolution Scale and V-Sync report
      `GetIsEnabled` false. `UpdateLockState(true)` alone sets `IsLocked` and leaves the widget enabled.
    - The fix sets the four sliders to HDROptions and General's Brightness Intensity (sub-type 0) to SDROptions.
      This is applied only when General's Display Resolution and V-Sync rows carry 1 and 17, as in build 19115871.
    - Probe game: HDR on, Brightness disabled and the sliders
      enabled; HDR off through the HDR row, the reverse; on again, back. The game switches them itself, and they
      look like its own locked rows.
    - A widget made before the sub-type changes keeps its state; the fix sets it before any menu opens.
    - Not tested: controller navigation over a locked row; Reset / Reset All on it (the game's own locked rows are
      handled the same way).

<a id="hudaspectrow"></a>

### HUD Aspect Ratio row (`HudAspectRow`, off)

[Explanation](how-it-works.md#hudaspectrow). Off by default: a menu addition.

- **Where the HUD is** (probe game, UE4SS): during play the only real widget on screen is WBP_PrimaryGameLayout_C
  (CommonUI's primary game layout). Its root overlay holds ten VActivatableWidgetStack layers: GameStack (active:
  WBP_ModernHud_PrimaryLayout_C, the HUD), GameMenuStack, MenuStack, ModalStack, FadeWidgetStack, LoadingScreenStack
  and others. Menus live in the other stacks.
- **The method:** left and right padding on GameStack's OverlaySlot. Live in Lua, 16:9 / 21:9 / 4:3 on the contributor's ultrawide
  (Slate 2560x1080 at scale 2: padding 320 / 20 / 560) moved the bottom-right HUD icons in, with the compass centred and
  menus untouched.
- **Prior art:** none found that works at run time; Better HUD (Nexus, Caites) offers 16:9, 16:10 and 21:9 HUD layouts
  (reviews; unverified how).
- **In the DLL:** UObject::ProcessEvent found by its prologue (exe+0x10F3EA0; UE4SS reports the same address).
  UFunctions are found by name on the object's class and checked by parameter count and size: OverlaySlot.SetPadding
  (1, 16), UWidgetLayoutLibrary.GetViewportSize (2, 24, return at 8: FVector2D of doubles), .GetViewportScale (2,
  12/16, return at 8), UUserWidget.GetOwningPlayer (1, 8). The world context must be the owning player: with the
  layout widget or the stack, the library returned its 1x1 / scale 1 fallback (in Lua too, this session's world
  L_ICMarketDistrict), with the player controller's viewport at the full window size and scale 2.0.
- **The row:** OPF.HudAspect is an int console variable registered with the console manager's slot +0x18 (checked at
  the game's own registration of r.VT.MaxUploadsPerFrame.Streaming). The row is
  a copy of Show FPS, with five steps from its first step (ModernSettingSingleCommand: Label text +0, Command at +24).
  The HDR section's templates are now found by their commands (Screen Space Reflections, Brightness), since the row
  moves them down by one.
- **Probe game** (2026-10-29):
  - The row sits at General row 9 of 17 (after the two Frame Rate Limit rows, before Show FPS). The HDR section and the
    Ray Reconstruction row are made as before.
  - OPF.HudAspect 2 / 1 / 3 / 4 / 0 through the console gave padding 320 / 560 / 20 / 0 / 0, screenshots as expected.
  - Not yet checked: the row's steps in the menu and the saved choice across a restart.
- **Self-test:** ProcessEvent at exe+0x10F3EA0, the registration site, the padding arithmetic (3 checks).

<a id="dlssrayreconstruction"></a>

### DLSS Ray Reconstruction row (`DlssRayReconstruction`, trade-off, off)

[Explanation](how-it-works.md#dlssrayreconstruction). Off by default: Ray Reconstruction changes the picture.

- **The switch:** the game's DLSS plugin has `r.NGX.DLSS.DenoiserMode`; set live to 1 with NVIDIA's nvngx_dlssd.dll in
  place, the picture changed by 0.70-0.90 per switch against no-change controls of 0.38-0.45, four of four switches
  above every control (indoors, fixed camera, 2026-10-27): Ray Reconstruction runs. The value stayed 1 across a DLSS
  mode change (a mod's claim that it resets was not reproduced at the variable).
- **The menu data** (probe game 2026-10-29): DT_Modern_Settings_GraphicsUpscaler has 10 rows, every one of sub-type
  Upscaler (2); DLSS rows have platform flag 209, FSR rows 241; Frame Generation is a step row on Altar.DLSS.FG.Enabled
  0 / 1 / 2.
- **The lock:** a first build (row copied, sub-type and flag included) showed the row enabled with FSR selected while the
  real DLSS rows greyed, and the FSR rows still locked correctly after moving down one place (so not by position). The
  rule is native: the widget's upscaler lock (exe+0x495BF70) looks the row's console variable up in a function-static
  table (exe+0x495AFD0: Altar.GraphicsOptions.ScreenPercentage and .AntiAliasingMode -> none, Altar.DLSS.* -> DLSS,
  Altar.FSR3.* -> FSR, ...) and calls the widget's SetIsEnabled (vtable +0x2C0) with "current upscaler == the entry's";
  a variable not in the table leaves the widget as it is. The fix answers DLSS for r.NGX.DLSS.DenoiserMode only, after
  the table said nothing (the call at exe+0x495BF8C; the table's other caller, exe+0x4756410, untouched).
- **Result** (probe game, rows read through the widgets): DLSS selected: Ray Reconstruction enabled,
  the FSR rows greyed; FSR selected (the Upscaling row stepped with its own arrows): Ray Reconstruction greyed with the
  DLSS rows, the FSR rows enabled; back to DLSS: as at first. The row's steps set r.NGX.DLSS.DenoiserMode 1 and 0.
- **Cost:** measured by the contributor on an NVIDIA card (pull request #36); we have none to measure it.
- **In play** (2026-10-29): a recording with the row switched On and Off shows the change in the same view
  (deeper, more detailed indirect shadows on a shaded rock; slightly sharper water reflections). Applied On, then a
  restart: Save_Settings.sav held "r.NGX.DLSS.DenoiserMode" "1", the log showed the saved option put back and the row
  made On (saved option).
- **Self-test:** the lock's call at exe+0x495BF8C to the table at exe+0x495AFD0 through the stub; the wrapper with a fake
  table passes the game's entries through, answers DLSS for r.NGX.DLSS.DenoiserMode and nothing for other unknown names.

<a id="menuscreenshotfilter"></a>

### The menu's screenshot filtered in one go (`MenuScreenshotFilter`)

[Explanation](how-it-works.md#menuscreenshotfilter).

- **Found:** each menu open takes a screenshot of the game view, presumably for the save-game picture. The game then
  passes it through `FImageUtils::ImageResize` (`exe+0x32548C0`) with a destination as large as the source. At the same
  size that is a 2x2 box filter, computed in double precision one pixel at a time: 139 ms at 3840x2160 on the game
  thread, 31% of the 4K menu-open frame.

- **The change:** the one call of that function (`exe+0x32549A3`) goes to a hook. The hook computes the same-size,
  non-linear case with integer SSE2 and leaves every other case to the game. For 1, 2 or 4 pixels the double-precision
  average is exact before truncation, so an integer sum shifted right gives the same byte.

- **Result:**
  - 139 ms becomes 3.1 ms at 4K.
  - The game's own function (run from the mapped exe in the self-test) and the hook give identical bytes on 120 images
    (20 sizes from 1x1 to 1279x719; random, white and noise; alpha forced or kept) and at 3840x2160.

**`DisplayModeCache` and `MenuScreenshotFilter` together**, 4K, FSR Performance, frame generation, the open on the Graphics page, switched live in one
game session:

| Fixes | Frame as the menu opens |
|---|---|
| neither (as the game ships) | 720-724 ms |
| display-mode cache only | 530-554 ms |
| screenshot filter only | 550-573 ms |
| both | 390-426 ms |

The rest of that frame is the game's own work, which we left alone:
- the player's cloth is rebuilt for the menu view (~19%);

- the game thread waits for the screenshot's GPU readback (~18%);
- the menu widgets are built (~30%).

<a id="screenshotreadbackconvert"></a>

### Screenshot colours converted four pixels at a time (`ScreenshotReadbackConvert`)

[Explanation](how-it-works.md#screenshotreadbackconvert).

**Measured (2026-10-15, 4K, the test PC's own play settings, inventory opened at the Cheydinhal canal, one held game, switched live
on/off/off/on, four opens each, plus one more off block):** the frame that opens the inventory 130-148 ms (median 134.5)
instead of 166-195 ms (median 170): -35 ms; the time the screen stood still 78-99 ms (median 80.5) instead of 114-145 ms
(median 115). The conversion itself 40 ms -> 9-10 ms in the game (5 ms offline; the rest is fresh memory being touched for
the first time). Containers open without a screenshot, so they are not affected; nothing changes while a menu is open or
when it closes. Pictures of the inventory and of the world after closing look the same with and without.

<a id="screenshotparallel"></a>

### Screenshots copied on helper threads (`ScreenshotParallel`)

[Explanation](how-it-works.md#screenshotparallel).

**Measured (2026-10-15, 4K, the test PC's own play settings, inventory opened at the Cheydinhal canal, one held game with `ScreenshotReadbackConvert` on,
switched live on/off/off/on, four opens each):** the frame that opens the inventory ~121 ms instead of ~140 ms (median,
-19 ms); the time the screen stood still ~70 ms instead of ~88 ms. Each 33 MB copy now ~3 ms (was 6-9). With `ScreenshotReadbackConvert`:
170 ms -> ~121 ms, screen still ~115 ms -> ~70 ms. Pictures of the inventory and of the world after closing look the
same with and without. Closing the menu is not affected (that hitch is the world's first frame being drawn again).

## Saving

Measured 2026-10-19 in a held save-free scene (quicksaves by `Altar.QuickSave` through the benchmark bridge, also
`Altar.AutoSave`, the quicksave input handler and door autosaves with `Altar.SaveOnLoading 1`), frames from the hitch
ledger, keys switched live in A-B-B-A order.

<a id="savebytesbulk"></a>

### `SaveBytesBulk`

[Explanation](how-it-works.md#savebytesbulk).

- **Found:** stack samples of a save frame: `UGameplayStatics::SaveGameToSlot` for `saves_meta.sav` on the game thread,
  twice per save, inside `SaveGameToMemory`; ~1.6 MB of the list are `TArray<uint8>` thumbnails, and a tagged (not
  unversioned) archive sends them through `FArrayProperty::SerializeItem` -> `FByteProperty::SerializeItem` ->
  `Ar.Serialize(&b, 1)` per byte (UE 5.3 PropertyArray.cpp / PropertyByte.cpp): 14-17 ms per list write at any resolution.
- **Result:** per write 14-17 -> 1.7-2.7 ms; the save frame at 4K (user's settings) 91-109 ms (median 104) -> 80-88 ms
  (median 84) with this key alone.
- **Identity:** for an archive whose `Serialize(p, n)` equals n calls of `Serialize(p + i, 1)` (memory writer behind the
  name-as-string proxy, as `SaveGameToMemory` builds it) the bytes are the same; the self-test runs the game's
  function and the hook on random arrays into a recording archive; the test build's verify mode wrote every save both
  ways in game and compared (identical, 21/21). Call sites: an SSE2 scan for `E8` calls to `SaveGameToMemory` (4 in
  build 19115871), each checked to lie in a `.pdata` function and be followed by `test al,al` within 8 bytes.

<a id="savethumbnailasync"></a>

### `SaveThumbnailAsync`

[Explanation](how-it-works.md#savethumbnailasync).

- **Found:** `UGameViewportClient::ProcessScreenShots` reads the save's screenshot with `GetViewportScreenShot` ->
  `FRenderTarget::ReadPixels` (a render command with `ImmediateFlush(FlushRHIThread)` + `RHIReadSurfaceData`, then
  `FlushRenderingCommands`): 42-50 ms of game-thread wait at 4K, 17-25 ms at 480p. Its broadcast reaches the save's
  thumbnail callback (copy, remove, trigger the JPEG task's event) and the save system's permanent screenshot cache.
- **Result (all three keys):** 4K, 60 cap, frame generation: save frame 90-113 ms (median 110) + a 30-43 ms second frame
  -> 25-32 ms (median 28), no second frame above ~28 ms; 480p 70-77 (median 75) -> 27-30 ms. The picture is delivered
  50-80 ms after the request at 4K (25-45 ms at 480p).
- **Identity:** the same render command's copy point (`FRHIGPUTextureReadback::EnqueueCopy`), the same conversion as
  `ScreenshotReadbackConvert`; the test build's verify mode compared every pixel with the game's own read-back: 12/12
  identical (480p and 4K with frame generation; quick, auto, input-handler and door autosaves). Delivery order: the
  cache listener first, then the save callbacks (the save callback's event lets the save continue, which reads the
  cache). Taken over only when every listener is the save's callback or the cache; others (pause-menu save, rest/wait)
  run the game's way.
- **HDR route (2026-10-30).**
  - Found (the contributor's WPR CPU trace of a play session in HDR10, pull request #33): every autosave frame was long,
    game-thread work late in the frame. On the game thread most samples were in ProcessScreenShots' FLinearColor -> FColor loop
    (exe+0x3223140), the rest in the save's callback and allocations.
  - Why the SDR takeover missed it: a DIAG at the takeover logged no call. ProcessScreenShots picks its read by the
    viewport's HDR flag (FViewport vtable +0x40). The SDR read is GetViewportScreenShot (exe+0x37E4F30, the call the fix
    redirects). The HDR read is GetViewportScreenShotHDR (exe+0x37E4FB0): ReadLinearColorPixels (exe+0x37F32F0), the same
    render command shape, lambda exe+0x37D2B50 calling RHIReadSurfaceData's FLinearColor overload (vtable +0x240). With
    delegate listeners and the delegate cvar on, it then converts per pixel with FLinearColor::ToFColorSRGB
    (exe+0xEAB6A0), sets alpha 0xFF and broadcasts through the same call.
  - Identity: the D3D12 read (exe+0x252B510) converts the back buffer's raw rows with exe+0x251C400. Its format-18
    (A2B10G10R10) case multiplies each 10-bit channel by 1/1023.f (exe+0x709E164 = 0x3A802008). ToFColorSRGB's channels
    are independent (one sRGB table, per-lane constants). So per channel, table[v] = ToFColorSRGB(v x 1/1023.f), built
    with the game's function. The self-test calls the mapped exe's converter and quantiser on every 10-bit value per
    channel plus 8,192 random pixels and compares: 0 differences. Other back-buffer formats: the render thread does the
    stock linear read into the marker, and the helper applies the game's ToFColorSRGB per pixel.
  - Measured by the contributor (a play session with eight door autosaves, and a benchmark at the Cheydinhal inn door in
    HDR10, 5 runs each side): pull request #33. Our benchmark game runs hidden in SDR: we checked the SDR route only.


<a id="hdrmenubackground"></a>

### The menu's background in HDR (`HdrMenuBackground`, trade-off, off)

[Explanation](how-it-works.md#hdrmenubackground). Off by default: it changes the picture on purpose.

- **What draws it** (probe game, UE4SS widget walk with the System page open): `WBP_InventoryBackgroundWidget`, a
  CanvasPanel with an Image "Background" showing a transient Texture2D, under a BackgroundBlur (strength 5). Altar's
  OnScreenshotCaptured handler (exe+0x4924EF0) makes that texture from the menu-open screenshot after its one call of
  `FImageUtils::ImageResize` (TArray version exe+0x32548C0, called at exe+0x4924F69; the function's other two callers,
  exe+0x48AA433 and exe+0x48CB3EE, are elsewhere).
- **The cause, measured** (FP16 window captures of the System page and of the world at the same view, HDR10 output
  device 4, UI luminance 250 / 200; 16 background regions of 300 px, buttons excluded):
  - Stock HDR menu / SDR menu: x1.74 on average, x2.09 in dark regions and x1.45 in bright ones (log spread 0.30):
    darks lifted, contrast flattened. UI elements themselves scale with the UI luminance (map page 1.22 = 250 / 204).
  - The handler's bytes, dumped once and compared with the world capture pixel by pixel: byte 112 / 128 / 184 =
    1.65 / 3.5 / 80 nits, which is sRGB(PQ(nits)) within 1-2 codes. The UI decodes sRGB and shows the PQ value as the
    colour. A first table that treated the bytes as PQ directly only brightened every region ~1.6x (contrast unchanged),
    which is how the encoding was pinned down.
- **The change:** the call at exe+0x4924F69 goes through a stub to a wrapper. The wrapper calls the game's ImageResize,
  then, when the switch is on and `r.HDR.EnableHDROutput` is 1 with `r.HDR.Display.OutputDevice` 3 or 4 (ST 2084), it
  maps the result's B, G, R bytes through a 256-entry table: sRGB-decode, PQ to nits, divided by `r.HDR.UI.Luminance`,
  a soft shoulder above 0.8, sRGB-encode. Alpha is kept. The console variables are read through the game's console
  manager: GConsoleManager exe+0x9007F28, found from the game's own lookup of `r.HDR.UI.Luminance`.
  `FindConsoleVariable` is at vtable+0xB8, `AsVariableInt` at +0x58 and `GetFloat` at +0x98, each as the game's own
  code calls them.
- **Result:** the contributor's captures and timing (pull request #36); not measured by us (optional key, HDR).
- **Self-test:** the call site, ImageResize and the console manager at their build-19115871 addresses; the table
  (monotonic, about 100 nits at a 250-nit white gives sRGB 170); the wrapper with a fake resize converts for output
  devices 3 and 4 and passes SDR, scRGB and off through unchanged.

<a id="hdrsavethumbnail"></a>

### Save thumbnails in HDR (`HdrSaveThumbnail`, trade-off, off)

[Explanation](how-it-works.md#hdrsavethumbnail). Off by default: it changes the picture on purpose.

- **Report** (HDR, 2026-10-29): the Load menu's thumbnails look washed out, like the menu background did.
- **Where the picture comes from** (static, build 19115871): the save's screenshot callback (exe+0x48AF8A0) is a
  listener of the same screenshot broadcast as the menu background's handler (see SaveThumbnailAsync), so its bytes are
  the same: the PQ value sRGB-encoded in HDR10. It copies them into its holder with the TArray<FColor> copy-assign
  (exe+0xF9DEB0, called at exe+0x48AF8DA); the JPEG task reads the holder. The callback is reached from the broadcast,
  from SaveThumbnailAsync's helper (same arguments), and directly from the save function (exe+0x48CBAE0) with the save
  system's cached screenshot (+0x1B4 / +0x1B8 / +0x1C0, filled by its own listener exe+0x48CF190) for a save made in a
  menu (Ghidra: the only references to both functions).
- **The change:** that call goes through a wrapper: the game's copy, then the holder's B, G, R bytes through
  HdrMenuBackground's table (HDR10, UI white r.HDR.UI.Luminance). Converting only there covers all three routes; the
  cache stays raw, so a menu save's picture is converted once. SaveThumbnailAsync checks that the callback's copy and the
  cache's copy are the same function; it now looks through the stub to the game's copy (`HdrSaveThumbnailResolve`, the
  one line this adds to `saves/save_thumb.cpp`).
- **Cost:** the same table pass as the menu background, on SaveThumbnailAsync's helper for a quicksave or autosave,
  on the saving thread for a menu save (the contributor's timing: pull request #36).
- **Checked by eye in play** (2026-10-30): the new autosaves' thumbnails in the Load menu look right, no longer washed
  out. Not measured.
- **Self-test:** the call at exe+0x48AF8DA through the stub, SaveThumbnailAsync's view of the copy; the wrapper with a
  fake copy converts for output devices 3 and 4 (alpha and source kept) and leaves SDR, scRGB and off unchanged.

<a id="saverefidindex"></a>

### `SaveRefIdIndex`

[Explanation](how-it-works.md#saverefidindex).

- **Found:** stack samples of the old engine thread during saves: `TESSaveLoadGame::SaveGame` spends its time in formID
  -> refID lookups, a linear search over the save's formID table (inline in `SaveFormIDs` and `GetRefID`) with an append
  on a miss. A fresh game: ~4,000 entries, 32,000-40,000 lookups, 22-28 million entries read per save; the table only
  grows over a game.
- **Result:** the old engine's `SaveGame` 30-36 -> 23-31 ms at 480p, 28-35 -> 19-23 ms at 4K (new game). The gain on a
  long game's save is larger but not measured (it needs a long-game save; the benchmark is save-free).
- **Identity:** the index returns the first position, as the linear search does; self-test over a million random
  lookups with repeats, clears, outside appends and reallocations; the test build compared every lookup in game:
  0 differences in ~300,000.

<a id="savedatabulk"></a>

### `SaveDataBulk`

[Explanation](how-it-works.md#savedatabulk).

- **Found (2026-12-10, savetimers):** game-thread stack samples during saves of two long-game saves (2.8 and 5.9 MB)
  in a held scene: about two thirds of the save frame under `exe+0x48AB840`, the loop that writes each object of
  `VAltarSaveSystem.AltarSaveDataArray` into the new `VAltarSaveGame` through an `FObjectAndNameAsStringProxyArchive`
  over an `FMemoryWriter`: allocator (15-18 %), the FString writer (9-12 %), the writer's memcpy (9-12 %), FName to
  string (4-6 %). A probe counted the objects: `VPhysicsSaveData.PhysicsControllablesStates` 8,155 / 15,249 entries,
  the rest tens or fewer.
- **Result** (live key, ABBA, n=4 each, small profile): save frame 199.1-217.5 (median 203.4) -> 137.4-142.7 (median
  139.5) ms with the 5.9 MB save, 110.5-113.9 (median 111.3) -> 76.5-82.0 (median 81.9, n=3) ms with the 2.8 MB save.
  The old engine's `SaveGame` and the main thread's wait for it unchanged.
- **Identity:** verify mode (each object written with the fix, then the game's way, compared, the game's bytes kept):
  27 of 27 objects identical; self-test on fakes with the game's layouts (8 saves, repeated, numbered and UTF-16 names,
  raw bytes, sizes up and down; mode 0, a filled array, a writer not at 0, another thread, a non-plain writer, a
  loading proxy, a foreign proxy, a name after a seek back, a name over 4096 bytes, a change of the writer's flags;
  verify catching a planted difference).

<a id="autosavefollowsmenu"></a>

### Autosaves with every autosave option off (`AutosaveFollowsMenu`, game bug)

[Explanation](how-it-works.md#autosavefollowsmenu).

- **Reported by players:** autosaves keep happening with every autosave option in the menu off.
- **Found (2026-10-28, static analysis of build 19115871, Ghidra and dumpbin):** the old engine's autosave is
  `exe+0x6703BC0` (it skips when a flag of the save manager is set or the player check `exe+0x65FB200` says
  no, else saves as "autosave"). It has six callers: `exe+0x65D460D`, `exe+0x65F6165` (travel),
  `exe+0x65FF287`, `exe+0x6731CBB` (an activated door), `exe+0x6793A44` (rest/wait) and `exe+0x6A07684`. The
  Gameplay menu's handler `VGameplayMenuHandlersATO::SetGameplaySettings` (`exe+0x6571340`) stores its four switches
  in `bSaveOnInteriorExteriorSwitch` (`exe+0x941DAD8`), `bSaveOnTravel` (`0x941DB28`), `bSaveOnRest` (`0x941DA80`) and
  `bSaveOnWait` (`0x941DA68`), all `:GamePlay` (names from their static initialisers), and saves each through the
  settings collection. Two callers check settings the menu never sets: the end of a level-up (`exe+0x65FEF80`)
  checks `bSaveOnLevelUp:Gameplay` (`exe+0x941DAC8`, default 1) before `exe+0x65FF287`, and the scripts' `Autosave`
  command (`exe+0x6A07670`) checks `bAllowScriptedAutosave:General` (`exe+0x8FAF520`, initialised to 1) before
  `exe+0x6A07684`.
- **Fix (`saves/autosave_menu.cpp`):** those two calls go to a stub and a wrapper that does not call the autosave
  while all four menu settings are 0 (read at the call), and calls it as before otherwise. Found by three patterns
  (the menu handler's four stores, each followed by a `lea rdx` of the same setting; the level-up's check and call;
  the script command), each matching once; checks: the settings in `.data` and distinct, both calls reach the same
  function in `.text` with the same save manager, `bSaveOnLevelUp` within 0x100 bytes of the menu's settings.
  Rejected: setting `bSaveOnLevelUp` and `bAllowScriptedAutosave` from the menu's values (writes the player's
  settings; a quest's save point would also stay off after the player switches an option back on, until a restart);
  only documenting the two ini keys (players would need to know them, and a key set wrong keeps those
  autosaves off with the menu's options on). Not changed: the door caller (`exe+0x6731CBB`, inside `exe+0x6731990`: an activated `TESObjectDOOR` with
  flag 1, in its "Unequip" handler branch) and `exe+0x65D460D` (a flags-word bit check); what they are in play is
  not known yet. Self-test: sites, patches and the wrapper's decisions with fakes.

## Frame generation

<a id="framegenasynccompute"></a>

### Frame generation's GPU work beside the next frame (`FrameGenAsyncCompute`)

[Explanation](how-it-works.md#framegenasynccompute).

- **Found (Cheydinhal frame-generation comparison):** at 4K FSR Performance, RT 3, Shadows
  High, FG on vs off in one game per comparison: 44.6-47.2 / 48.3-49.5 / 57.3-60.1 vs 56-59 / 62-68 / 75-80 rendered
  fps (canal / chapel square / inn front). Per rendered frame +1.5-4.3 ms of GPU work and 0-3.7 ms with neither the GPU
  nor a main thread busy. AMD's library is FSR 3.1.0: the proxy `Present` (+0x1C2F0) waits for the previous frame's
  interpolation on the GPU (interpolation event) and the game queue waits for the previous real frame's composition, so
  the game runs at most one frame ahead; with `r.FidelityFX.FI.AllowAsyncWorkloads` 0 (the game's value) the
  interpolation runs on the game's graphics queue between frames. Its presenter and interpolation threads busy-wait
  (fence and QPC loops, ~70-90 % of a core each), but two external spinning threads cost FG-off runs ~0 fps (chapel -4):
  not the cost in these views. `r.FidelityFX.FI.UIMode 1`: within noise.

- **The change:** `r.FidelityFX.FI.AllowAsyncWorkloads` = 1 (AMD's supported option: interpolation on the swap chain's
  async compute queue). It is registered read-only (flags 4, `ECVF_ReadOnly`) during the exe's static initialisation
  (exe+0xAA0690; the `TConsoleVariableData<int32>*` stored at exe+0x92BB250) and read when the plugin creates its swap
  chain (exe+0x51EC110) and frame generation context (exe+0x4098580). A thread from the DLL's start-up polls the pointer
  (1 ms sleeps) and writes 1 into both values once it is set, unless `amd_fidelityfx_dx12.dll` is already loaded (too
  late; left alone). Anything that sets it later (an Engine.ini line) wins. Found by the name string, the
  registration's shape (default 0, flags 4, `AsVariableInt` result stored at auto+0x10).

- **Results:** `-IniCvars` A/B, two fresh games, FG on / off / on / off each: FG on **54.6 / 63.5 / 74.7 vs
  44.6 / 49.5 / 58.0** (+22 / +28 / +29 %), 1 % lows 41.6 / 43.5 / 55.0 vs 32.4 / 35.4 / 41.5; FG-on rate 93-94 % of the
  same game's FG-off rate instead of 76-79 %; idle time 0.1-0.6 ms; present-to-present spread unchanged. In the game
  through the DLL (one world): 54.1 / 61.8 / 74.2, the value set ~1.7 s before AMD's library loads
  and read back 1 by the benchmark; with the key at 0 it stays 0; main-menu returns with FG on: no crash.

<a id="framegenpacingtuning"></a>

### Frame generation pacing after a slow moment (`FrameGenPacingTuning`)

[Explanation](how-it-works.md#framegenpacingtuning).

**Measured (2026-10-14, 4K, FSR Performance, ML frame generation with the SDK 2.3.0 DLLs, 60 fps cap, Kvatch walls
flight, two games, the key switched while running):** below the walls (spot C) the rendered frame rate stayed at
48 fps instead of 39-45 and was back to normal within 0.5-1 s instead of 3-5 s. The spacing of the frames on screen
was not worse: standing still the same (95th percentile 9.5-9.7 ms against 9.9-11.2 ms), over the whole flight a
little more even (95th percentile 11.0 against 11.7-11.9 ms). The one difference: a hitch the game itself makes (a
rendered frame of 33 ms or more, as often with and without) more often shows as one longer gap instead of being
spread over a few frames, about five more gaps over 25 ms in a two-minute flight.

**With Adrenalin's own swap chain (2026-10-26, driver FG 4.0.2 / swap chain 4.0.0 / upscaler 4.1.2, all the driver's;
4K, FSR Performance, frame generation, RT mode 3, 60 fps cap; hidden runs, the key switched live in held games, ABBA;
`rumare-loop-flight` and `kvatch-walls`):** the driver's swap chain accepts the key, and left unconfigured it paces like
AMD's defaults. Set B there: game-thread frames over 17.5 ms 16.0-16.5 % against 18.1-19.2 %, the game's present
blocked less (95th percentile about 5 against 10 ms), rendered frame rate +1-1.5 %; but the shown frames less even:
present gaps over 16.7 ms 127-146 against 85-104 per flight, over 25 ms 21-28 against 11-15, frame-to-frame timing error
(present step minus content step) +40 % on the Imperial City flight and +22 % on the Kvatch walls. The Kvatch spot C
slow-down that Set B was chosen for did not arise in a warm world. Since 1.2.2, `FrameGenPacingTuning=1` therefore
leaves the driver's swap chain (provider id bit 31) at its own pacing and sets Set B only on AMD's DLL swap chains;
`3` sets Set B everywhere.

<a id="framegencamerainfo"></a>

### The camera for AMD's ML frame generation (`FrameGenCameraInfo`)

[Explanation](how-it-works.md#framegencamerainfo).

**Verification.** The self-test checks the call site and view offsets, valid and invalid camera matrices, the off switch, the injected call and a pass-through export counter. Every frame is checked before camera data is attached; the log counts calls that reached AMD's library. `FrameGenCameraInfo=1` is on by default and acts with AMD's FSR 3.1.4 DLL; the game's own FSR 3.1.0 DLL ignores the data. See [the guide](guide.md#optional-amd-ml-frame-generation-radeon-rx-9000). No generated-image quality difference or frame-rate gain has been measured; the frames rendered by the game itself are unchanged.

## Crash and bug fixes

Game bugs (they also happen without OblivionPerfFix). Bugs in our own fixes are documented in the fix's section.

<a id="namelookupcrashguard"></a>

### A crash in the game's name table (`NameLookupCrashGuard`)

[Explanation](how-it-works.md#namelookupcrashguard).

- **Found:** a crash on the old engine's thread inside `_stricmp`, three times in one day of testing.

- **Cause:** a game bug. The old engine's name-to-form table (`exe+0x8FAB580`) stores pointers to each form's editor-ID
  string and never updates them. Interior cells re-create that string whenever they reload, so entries point at freed
  memory: about 1,565 after start-up and about 3,400 after a new game, the same without our fix installed. Lookups
  (console names, collision sounds, opening a body) read those strings, and crash once Windows has taken the memory back.

- **The change:** the table's key compare is replaced with the same `_stricmp`, called inside an exception guard. Only a
  read fault inside the stored key counts as "no match", which is what such an entry yields while its memory still
  exists. Every other compare and every other exception behaves as before.

- **Result:** with a dead entry forced onto unmapped memory, the game without the guard crashed with the exact recorded stack. With the
  guard, both teleports arrived and the log reported two lookups kept from crashing.

<a id="trapcrashguard"></a>

### Traps let go of characters that no longer exist (`TrapCrashGuard`)

[Explanation](how-it-works.md#trapcrashguard).

- **Found (2026-10-12 crash, Kvatch Oblivion gate):** the old engine's `TESTrapListener`
  (RTTI-named, one per Havok world) keeps raw actor pointers per trap node and, after every Havok step
  (`bhkWorld::Update` -> listener vtable slot 5, `exe+0x66D67E0`), calls each actor's trap hit (vtable +0x250,
  `exe+0x65A8B90`: damage and push-back from the trap script's variables). Entries leave on contact end, on the actor's
  character controller leaving the world, or through the destructors' clean-up `exe+0x657AF30`, which finds the
  listener through the actor's current parent cell and is skipped for form flag 0x4000 or a global flag. The crash:
  `call [rax+250h]` with `rax` = FMallocBinned2's free-block header (896-byte block, canary 0xE3): the clannfear the
  rocks had hit and thrown was freed while still listed.

- **The change:** the update's vtable slot (the only `.rdata` qword holding it, its vtable's RTTI checked) points at a
  wrapper that, before the game's update, checks every actor entry (readable under SEH, vtable in `.rdata`, class
  derived from `Actor` by the RTTI base-class list, cached per vtable) and removes a dead one with the game's own
  contact-ended removal `exe+0x66D6560` (which also drops an emptied trap node). Live entries are never touched; the
  only behaviour change is no crash. Not covered: freed memory reused by another actor before the next step.

- **Results:** self-test with the real vtables and the crash's freed header; installed live (Kvatch plane runs).

<a id="bow-sneak-1x"></a>

### Bow sneak attacks at 1x (`BowSneakAttackFix`, game bug)

[Explanation](how-it-works.md#bow-sneak-1x).

- **Reported by players:** sneak attacks with a bow often say "Sneak attack for 1X damage" and do 1x, at random,
  where Marksman sneak attacks should do 2x-3x (UESP lists it under the remaster's regressions). Reloading a save
  shows the damage really is 1x.
- **Found (2026-10-27, static analysis of build 19115871, Ghidra):** the old engine's perk settings
  (`fPerkSneakAttackMarksman*Mult`, `fDamageSneakAttackMult`) are only registered at start-up, no code reads them. The
  multiplier comes from the Unreal side, taken when the arrow lands:
  1. `AVAmmunition:OnBounce` (exec thunk `exe+0x461B290`, body `exe+0x4834230`) and the hit box's handler
     `exe+0x48092F0` (`UVHitBoxComponent:OnOverlapTriggered`, and called natively from `exe+0x48141B0`) call the
     arrow-hit function `exe+0x48652E0` with (shooter, target, arrow).
  2. That calls `AVPairedPawn::GetBaseSneakDamageMultiplierForCurrentWeapon` (`exe+0x4855D60`) on the shooter at that
     moment: `WeaponsPairingComponent` (+0x7D8) -> `WeaponActor` (+0x168) -> virtual +0x768 (`exe+0x4858EA0`,
     `AVWeapon.WeaponTypeTag` at +0x358), matched (tag or parent) against the rows of `UVOblivionRuntimeSettings`'
     `WeaponSneakDamageMultiplierDataTable` (soft path at +0x2D0); the column follows Sneak (actor value 0x1F: <25, <50,
     <75, <100, else Master). No matching row or the table not resolved: **1.0**. No `WeaponActor` (null or flagged
     for destruction) does not give 1.0 by itself: `exe+0x48BB6C0` then uses a default tag (global at `exe+0x9306860`),
     and the probe read 2.0 with `WeaponActor` null.
  3. The value goes to the old engine in an `Arrow_hit_Reverse_Pairing` command; its handler (`exe+0x65572E0`) passes it
     to the hit function `exe+0x65A5220` (`Actor.cpp`), which multiplies the arrow's damage by it and shows
     `LOC_ME_SneakDamageMultiplier` with `round(value)`: the "1X" on screen is the multiplier used.
- **When `WeaponActor` is empty:** `exe+0x48B7140` (the paired weapon form changes) destroys `WeaponActor` and sets it
  to null, and `exe+0x48D09B0` makes the new one, at once or after an asynchronous asset load (spawned in
  `exe+0x48A95A0`); unequipping clears it too. An arrow that lands in that window, or after the shooter switched or
  put away the weapon while it flew, would get the default tag's value (not 1x, see above).
- **Measured** by the contributor (probes reading the hits and the target's health, and a play check of 20 sneak
  shots with the fix): pull request #35.
- **Found (2026-10-28, a native probe (not included), one session):** the 1.0 comes from the **old
  engine's own projectile impact**, not from the Unreal side. `exe+0x6665690` (the old engine's projectile impact,
  reached from `exe+0x6952900`; it checks "Disable_Impact_System" but goes on) calls the shooter's hit-with-projectile
  slot (+0x868 -> `exe+0x65A5160` -> slot +0x860 `exe+0x65A5220`) with the multiplier hard-coded to 1.0
  (`movss xmm0,[exe+0x870FDAC]` at `exe+0x6665A20`) when the shooter is the player. All 15 Unreal-side hits queued
  2.0 and reached `exe+0x65A5220` with 2.0 (shooter = the player pawn, same `WeaponActor` throughout). 9 calls came
  with 1.0 from `exe+0x6665A4A`: 5 for the same old-engine arrow about 9 ms before the Unreal hit's 2.0 arrived, 4 for
  arrows the Unreal side never reported a hit for. Which side sees the impact first is a race between the two
  engines' projectile collision; when the old engine's is first (or the only one), the hit is "Sneak attack for 1X".
- **Fix (`guards/bow_sneak.cpp`, 2026-10-28):** the handler's call to the hit thunk (`exe+0x65574B0`) and the old
  engine's impact call through the attacker's vtable (`call [r10+868h]` at `exe+0x6665A43`, rewritten as a call to a
  stub plus a 2-byte nop) go through wrappers, only for the player as attacker: the first hit of an arrow on a target
  is made, a second one within 500 ms (either path) is not; the old engine's hit gets the Unreal side's last multiplier
  for the player's arrow hits instead of 1.0, only for projectiles of the class those hits carried, and only once one
  exists. Rejected: switching the old engine's impact off for the player (its 9 of 23 hits that the Unreal side never
  reported would deal nothing); only correcting the multiplier (double hits would become 2x + 2x); only one hit per
  arrow (the old engine is usually first, so double hits would become 1x); delaying the old engine's hit until the
  Unreal one could arrive (same result as the fix, more code on the OblivionThread). Self-test: sites, patches and
  the wrappers' decisions with fakes.
- **Ruled out:** the table being unloaded (`UVPairedAssetsLoadingSubsystem`'s start-up, `exe+0x48BF870` ->
  `exe+0x48C4E40`, loads it and adds it to the root set); hit location and headshots (no input to the getter or to
  the arrow damage); the old engine's detection check at the queued hit (`exe+0x65A5220`), which gives no sneak attack
  and no message, not 1x.

<a id="objectreplacecrashguard"></a>

### A rare object-list crash turned into a log line (`ObjectReplaceCrashGuard`)

[Explanation](how-it-works.md#objectreplacecrashguard).

- **Found (crash dumps of 2026-10-12 and 2026-10-21):** "LowLevelFatalError UObjectArray.cpp:234 Attempting to add
  CombatMovement_IDLE (ProcedureExecution_WANDER) at index ... but another object exists at that index". The object being
  added is the "other object": `StaticAllocateObject` (exe+0x111F2D0) replacing an existing object in place (find by
  outer and name, BeginDestroy / FinishDestroy, then under `GUObjectArray`'s lock `~UObject()` with index recycling off,
  then the same memory constructed again at the old index). The AI's combat-movement setter (exe+0x47E5690) drops its
  old movement object and calls `NewObject(controller, "CombatMovement_<mode>")`, so re-entering a mode before the next
  garbage collection re-creates the old object in place: routine in fights. In both dumps the slot held the state after
  FinishDestroy with the free never done; `~UObjectBase` (exe+0x110BEE0) skips `FreeUObjectIndex` when the class pointer
  reads null (or `GIsCriticalError` is set, ruled out). Why the header changed in that window is not known. None of the
  DLL's code was on the stack or in that path; both crashes were with the DLL installed, so a cause on our side is not
  ruled out.
- **The change:** the 8 bytes `mov rcx,rdi; mov rax,[rdi]; call [rax]` at that destructor call become `mov rcx,rdi; call`
  a near jump to a function that makes the same call, reads the old index from the caller's frame and checks that slot.
  Freed (every normal case): nothing else. Still holding the destroyed object: the slot is cleared as `FreeUObjectIndex`
  does with recycling off, and the object's header before and after is logged. Patterns: the destroy sequence (the lock
  and recycling targets must be `GUObjectArray`+0x30 / +0xB4), the old index's store and `AddObject`'s read at the same
  frame offset, and `~UObjectBase` with the same `GUObjectArray`; any mismatch: not installed, with a log line. Start-up
  install, then live (0 = count only, the stock fatal).
- **Results:** self-test (the sites, a normal destroy untouched, a kept slot released or only counted, another object's
  slot and bad indices untouched). In the game: in-place re-creations are routine (about 40 a second in a kept battle),
  all untouched; a test that cleared the class pointer of the next three re-created objects got three "slot released by
  the guard" lines and the game played on; with the guard only counting, the same test stopped the game with the same
  "UObjectArray.cpp:234" message as the player's crash. Kept on in the maintainers' own play since 2026-10-21: it never
  had to act.

<a id="taskwaitdeadlockguard"></a>

### Task threads that wait for each other woken up (`TaskWaitDeadlockGuard`)

[Explanation](how-it-works.md#taskwaitdeadlockguard).

- **Found (2026-10-23, a stock crash dump with a cold driver cache, then live stack samples):** every task worker asleep in
  `~FScopedEvent` inside `WaitUntilTasksComplete`'s worker branch (exe+0xDD66B0), called from the
  `FD3D12RayTracingPipelineState` constructor (waiting for its shader-collection compiles); every reserve worker idle; the
  render thread waiting for tasks, the game thread for the render thread, until UE's `RenderingThread.cpp:1272` fatal
  error after 120 s. UE 5.3 `TaskGraph.cpp` (old front end): a waiting worker hands its slot to a reserve worker
  (`DoReserveWorkUntil`, condition "tasks done") and sleeps on an event set by an `FTriggerEventGraphTask`; the reserve
  returns to sleep as soon as the condition holds, which is exactly when the trigger task becomes ready, so with all
  workers waiting nobody runs the trigger tasks.
- **Fix:** the worker-wait vtable slot (found by byte pattern, layout of the stock condition checked at run time) points to
  the same steps, with a condition that also wakes the waiter when it sees the tasks done; the trigger task gets a
  reference-counted stand-in event; whichever comes first wakes. Start-up install only (`version.dll`; not on the OBSE64
  route, logged). Self-test: addresses, protocol with fake reserve/trigger threads, a 6-lane stress test.
- **Results:** 8-core cold start: no deadlock (2026-10-23). The test PC limited to 4 cores (a Job object, one logical
  processor per core, and `-corelimit=4 -physicalcorelimit=4`; 2026-10-24), warm cache: the stock game (no DLL) froze in
  the first teleport and ended with the `RenderingThread.cpp:1272` fatal error after 120 s; the DLL with the guard off froze
  at the main menu (same stacks); with the guard on (and the pool) no freeze, also cold at 4 and 6 cores. Not tested on
  NVIDIA (the bug is in UE's task system, not the driver).

<a id="psocompilethreadpool"></a>

### Graphics pipelines prepared on the engine's own pipeline threads (`PsoCompileThreadPool`)

[Explanation](how-it-works.md#psocompilethreadpool).

- **Found (2026-10-23, cold driver cache, UE sized for 6 cores):** the first teleport froze 33-36 s: the game thread in
  `FlushAsyncLoading`, every task worker inside the driver compiling graphics pipelines (`FCompilePipelineStateTask`),
  the loader's shader-preload tasks queued behind them.
- **Fix:** `r.pso.PrecompileThreadPoolSize` (UE 5.3's `FPSOPrecacheThreadPool`, off in this game) set at start-up to the
  logical processors minus 2: precompile and precache pipelines compile on that pool at UE's below-normal priority. Only
  with `TaskWaitDeadlockGuard` installed in mode 1 (the pool alone hung 125 s in the deadlock above); the player's own
  Engine.ini pool setting wins.
- **Results (cold driver cache):** 6 cores (UE-sized, 16 CPUs): no freeze, longest stall 4.2 s (stock: froze >= 33 s); 8
  cores: inn door 5.2 / 4.7 s instead of 6.4 / 16.2 s. Real CPU limit (Job object, 2026-10-24): 4 cores, stock code paths:
  never got from the main menu into the world (stalls up to 176 s); with the pool and guard: into the world, teleport
  (longest frame 26 s) and door done; 6 cores: teleport's longest frame 18 s, no freeze. Warm cache: no difference
  (5 runs, 2026-10-23); 4K, FSR performance, frame generation, 60 fps cap, Imperial City slices, both keys on vs off in
  alternating fresh games (ABBA, 2026-10-24): game thread 6.82 / 6.47 vs 6.89 / 6.61 ms per frame, render thread 3.54 / 3.54
  vs 3.70 / 3.71 ms, stutter 202 / 332 vs 430 / 394 ms: no difference beyond noise. Not tested on NVIDIA.

<a id="havokpickwarningguard"></a>

### The game no longer stops behind a "Havok picks" box (`HavokPickWarningGuard`)

[Explanation](how-it-works.md#havokpickwarningguard).

- **Found (2026-10-20, actors-battle runs lost to a dialog):** the old engine's pick function (`exe+0x65E1B60`) counts
  picks per frame by kind (path / LOS / view caster / other, from `pick+0x48 & 0x3f`) and drops any pick past the
  setting `iMaxPicks:HAVOK` (setting object `exe+0x8FABF50`, default 40, copied to `exe+0x8FAAB98` at Havok init by
  `exe+0x66A8D60`; 31 path picks is a second limit): result cleared, fraction 1.0, no cast. The Havok world's update
  (`exe+0x65E1030`, OblivionThread) then, unless the counting is off (`exe+0x941F986`, set from the frame loop), checks
  `picks > iMaxPicks`, formats `"%d Havok picks (%d path, %d LOS, %d ViewCaster) used this frame."` (`exe+0x861BBB0`,
  or the variant with `(Other type = %d)`) and calls the handler pointer at `exe+0x8FB7CC8` -> `exe+0x691B460` =
  `MessageBoxA(NULL, "WARNING", text, MB_TOPMOST)`; afterwards it zeroes the counters. The box blocks the
  OblivionThread; the game thread then blocks in the pairing session at its next OnWorldPreActorTick, so the game
  freezes until the box is closed (the benchmark's dialog watcher restarts the game). The shipped `ObvData\Oblivion.ini` sets
  its default (`iMaxPicks=40` under `[HAVOK]`); raising it would change which casts the engine skips, i.e. gameplay, so it stays.

- **The change:** the handler pointer (in `.data`; its value checked to be the MessageBoxA function above, the call
  site checked by pattern: counters, cap, the two format strings, `"WARNING"`) points at a wrapper. A call whose
  return address is the pick warning's call site (`exe+0x65E10F5`) is counted and logged (the text three times, then
  counts with the stats) and returns 0 as the handler does; every other caller (`exe+0x699E850`, `exe+0x6A23240`) gets
  the game's handler with the same arguments. The counter reset after the call and the cap in the pick function are
  untouched: the engine skips the same picks as before, with or without the box.

- **Results:** self-test with the real pointer and call site (held back from the call site, forwarded from another
  caller, switch off = the box). Live (2026-10-20): actors-crowd with `iMaxPicks=2` put first under `[HAVOK]` in
  `ObvData\Oblivion.ini` for the run only, so the warning fires as soon as the crowd paths: the log shows the held-back
  messages ("20 Havok picks (20 path, 0 LOS, 0 ViewCaster) used this frame.", then 10 a frame) from the first second
  of the scene, and the run went through at 42.1 fps with 0 restarts, where the stock box would have stopped the game
  on its first frame. Without the forced setting the box is rare (2 of 10 actors-battle runs); the guard costs nothing
  per frame (one pointer, no code on the frame path).

<a id="viewrenameguard"></a>

### Views kept up to date when the graphics card's memory is tidied (`ViewRenameGuard`)

[Explanation](how-it-works.md#viewrenameguard).

- **Found (UE 5.3.2 source and the game executable, 2026-10-12):** `FD3D12View::CreateView`
  (`exe+0x255CDC0`, not inlined; every SRV/UAV/RTV/DSV and texture view goes through it) registers the view as a rename
  listener (the inlined `AddRenameListener` takes the base resource's `RenameListenersCS`, base+0x10) *after* its
  caller read the buffer's location, and stores `ResourceInfo` after registering. The RHI thread's pool
  defragmentation (`FD3D12ResourceLocation::OnAllocationMoved`, `exe+0x2549E80`) rewrites the location without that
  lock, then notifies the listeners under it. A notification between the caller's read and the registration is missed
  (the view keeps the old resource, freed a frame later: UE-217692, the 2026-10-07 crash); one between registration and
  the caller's stores is overwritten. Epic's 5.5 fix creates every view on the RHI thread (5.5.4 `D3D12View.h:418`).

- **The change:** both entries detoured at start-up (5-byte jumps, trampolines in near memory). A view's first
  registration runs under `RenameListenersCS` for the whole original call; before the lock is released the view's
  resource is compared with the location's current one (and with moves of that location in the last second, recorded by
  the `OnAllocationMoved` detour), and a stale view is repaired by its own `ResourceRenamed` (vtable slot 0), as the
  engine's notification loop would. Every move's notification takes the same lock, so it is either complete before the
  check or repairs the registered view after it. UAVs with a counter resource (`FD3D12UnorderedAccessView`, UpdateDescriptor
  `exe+0x2567B50` at slot 2, counter at +0x88) are not repaired under the lock (their rename creates a counter buffer;
  a committed resource, so no allocator lock, but left as stock as a precaution). Lock order checked: the RHI thread
  takes the default-buffer allocator and pool locks, then `RenameListenersCS`; nothing under `RenameListenersCS` takes
  an allocator or pool lock.

- **Results (live, cpu profile, frame fence on):** with 1 GB/frame buffer defragmentation and a race amplifier
  (500 us delay on every 8th registration): 6.3-6.4 M view creations, 1.1 M guarded registrations, 44-51 K moves per run;
  0 stale views found (count-only mode), 56,757 repairs of views of recently moved buffers (repair mode), and a separate
  probe saw 0 stale UAVs in 31 M binds; no crash in 12 launches. Cost: fps 55.0 / 54.2 vs 54.1 / 54.7 without, thread
  times within noise. Images: the same (visual pass with a noise floor; one scene flagged by an NPC standing elsewhere).

- **What it enables:** `RdgParallelTranslate`'s frame fence is used only while `ViewRenameGuard` is installed and on, and
  then buffer defragmentation runs alongside parallel translation: -0.24 GB at 720p (three fresh launches each),
  -0.21 GB at 1440p at a 12 GB card's budget, the same frame rate.

<a id="framegencrashguard"></a>

### Frame generation waits for the graphics card instead of crashing (`FrameGenCrashGuard`)

[Explanation](how-it-works.md#framegencrashguard).

- **Found (three crashes on 2026-10-08 and 2026-10-13 at 4K with frame generation, all at the benchmark's return to the main
  menu):** `EXCEPTION_ACCESS_VIOLATION` reading 0x8 at `amd_fidelityfx_dx12.dll+0x1D9BF` on the RHI thread. The library's
  command-list pool (+0x1D7C0, 6 direct calls; per D3D12 queue type 8 slots {queue, allocator, list, fence, value} after a
  CRITICAL_SECTION) takes the first slot whose fence reached its value and never waits; with all 8 on the GPU it uses a
  null slot. The caller (+0x20222) signals the previous slot and takes the next once per frame-generation dispatch, so
  the queue must be 8 dispatches behind: a long GPU stall (video memory over budget while the world unloads).

- **The change:** when the game loads the library (`LdrRegisterDllNotification`, before its code runs) the function is
  found by its prologue and slot layout and its 6 calls are redirected (rel32 to a jump near the library) to a wrapper:
  under the pool's own (re-entrant) lock it checks the slots as the function will; if none is free it lets the lock go,
  sleeps 1 ms and checks again, at most 3 s, then calls the function. A reloaded library is patched again.

- **Results:** self-test with the game's own library on a WARP device: a queue held by a fence wait, 8 lists taken, the
  9th waits ~220 ms for the queue (the library alone: the same access violation at +0x1D9BF). In the game: installed at
  start-up, 6 of 6 calls. Normal frames always find a free slot (nothing changes).

- **AMD FSR 3.1.4:** the same eight-list failure reproduced at `+0x2016A` in AMD's newer DLL and was prevented by the guard. Later SDK 2.x libraries use 32 slots and need no check.

<a id="restorefsrafteralttab"></a>

### FSR and frame generation back after alt-tab (`RestoreFsrAfterAltTab`)

[Explanation](how-it-works.md#restorefsrafteralttab).

- **Found:** after an alt-tab the game often kept rendering at native resolution with frame generation off, although
  the settings page still said FSR was on. Only changing the upscaler in the settings brought it back.

- **Cause:** the game's focus handler (`exe+0x495EE00`) writes only `r.FidelityFX.FSR3.Enabled`. On focus loss it writes
  0, which also ends the frame-generation threads. On focus gain it writes 1 only if its "menu visible" flag
  (`VAltarUISubsystem+0xE2`) is clear, and nothing re-enables FSR later. That flag goes stale: the menu-visibility
  function (`exe+0x4729660`) sets it when any menu opens but clears it only when the pause menu (the System page) or the
  main menu closes, or a loading screen passes. After the inventory, map, character sheet or wait menu has been opened
  and closed once, every alt-tab in plain play leaves FSR off. And with a menu or a conversation really open at the
  focus gain, nothing switches FSR on when it closes. The game does not open a menu by itself when it loses focus
  (`bPauseOnLossOfFocus` is off; also checked with the full alt-tab message sequence).

- **The change:** the fix ignores the stale flag and uses a signal the game keeps right: the freeze subsystem's count of
  named freezes (`UVFreezeInMenuSubsystem`, read by its own `IsFreezing`), which every menu, conversation and the main
  menu push and pop. After a focus loss that switched FSR off, FSR is switched back on once the window has the focus,
  nothing holds the world, FSR is still the chosen upscaler and still off. It is the same cvar write, with the same
  set-by priority, as the handler's own focus-gain branch. The check runs at the focus gain, after each menu-visibility
  call, and every 100 ms only while a restore is pending (2.7-3.4 microseconds per check). If the player picked another
  upscaler meanwhile, the fix does nothing; FSR quality and the frame-generation option stay as the player set them.

- **Result** (4K, FSR Performance, frame generation, 60 fps cap): plain play after the inventory was used once, then an
  alt-tab: stock stays at native resolution without frame generation; with the fix FSR is back at the focus gain,
  87.8 fps shown / 43.7 rendered. Pause menu open across the alt-tab: 60/60 in the menu, 82.6/39.8 after it closed.
  Also checked: Esc, Tab, closing from another page, the wait menu, a conversation, a loading screen and the main menu;
  sharpness of screenshots confirms the render scale (FSR on 545, off 263, back 548). `Save_Settings.sav` was
  byte-identical before and after every test.

<a id="menuopenflashfix"></a>

### No bright flash when the menu opens (`MenuOpenFlashFix`)

[Explanation](how-it-works.md#menuopenflashfix).

- **Found (GitHub issue #5):** the first time the pause menu, inventory or map opens after some play, one frame shows a
  bright, washed-out landscape behind the menu panels. It happens without OblivionPerfFix too.

- **Cause:** the player menu does not draw its background in 2D. The view switches to a Blueprint preview box
  (`BP_Box_Preview_Inventory`) placed about 336 km outside the playable world: its camera looks at a translucent plane
  showing the menu's screenshot of the game view, inside a large unlit cube that hides the world around the box. On the
  open frame the menu widget (`VBackgroundWidgetBase::RequestCapture`) requests that screenshot and the box's parts are
  shown while the camera is still the game's. When the box's far-away location lies in the game camera's view (UE has
  no far plane), occlusion culling judges the just-shown cube and plane from the old camera, where they are hidden; on
  the next frame, inside the box, it culls both, and that frame shows the world outside the box. It needs more than about
  8 s since the last menu (the engine trusts recent "proven visible" results for that long), which is why a quick second
  open is fine.

- **The change:** `r.AllowOcclusionQueries` is 0 for the open frame only. The request call (game thread, before that
  frame's scene goes to the render thread) sets it with the variable's own set-by priority, and
  `UGameViewportClient::ProcessScreenShots`, which the viewport calls on the game thread every frame right after the
  frame's scene was sent, sets it back to 1. The variable is render-thread-safe, so the render thread sees each change in
  command order and only the open frame renders without occlusion culling. The fix switches nothing unless the restore
  point ran within the last second, the call is on that game thread and the variable's interface checked out on the
  live object; if a restore does not take three times, it stops for the session and the log says what the variable was
  left at.

- **Why the picture is otherwise the same:** without occlusion culling a frame draws more, never less; whatever the
  culling would have removed lies behind opaque geometry and is depth-tested away. Custom depth and stencil effects are
  never occlusion-culled by UE, so they cannot change. UE switches occlusion off the same way for its high-resolution
  screenshots. Not on screen: for that one frame the hidden objects get a fresh "last rendered" time while the game is
  entering the paused menu.

- **Measured:** hidden game, the frame rate capped low so every rendered frame is captured, camera facing the box: fix
  off: the wrong frame in 6 of 6 opens (854x480 and 4K, FSR, frame generation), fix on: 0 of 7; with the fix
  the second frame shows the menu's normal background. It costs one longer frame at menu open.

- **Where:** `src/menus/menu_open_flash.cpp`, `[menuflash]`; installed at start-up with the version.dll route (not on
  the OBSE64 route, which loads after the game's code has started; the log says so), then switched live.

<a id="frameratelimitatstart"></a>

### The saved frame-rate cap works from the start with frame generation (`FrameRateLimitAtStart`)

[Explanation](how-it-works.md#frameratelimitatstart).

- **Found (2026-10-22, game bug, also without the DLL):** with frame generation on, the saved Frame Rate Limit (60 on
  the test PC) was not in effect after a launch: `t.MaxFPS` 0 from the start-up videos through the main menu and the
  world, while the settings page showed 60; showing the Graphics page set it to 60; switching frame generation off kept
  60, on again 0. The same without the DLL in the game folder.
- **Cause:** at start-up the game applies the saved options (`Save_Settings.sav`, `UAltarGameUserSetting::SavedSettings`,
  console commands run through Altar's command setter exe+0x48F7F10). Frame generation's switch (exe+0x495F610) is called
  by the FSR and DLSS console-variable sinks; on "on" it stores V-Sync and the Frame Rate Limit and sets both to 0 (it
  restores them on "off"). Replaying the saved options switches frame generation on after the limit was applied, so
  every launch with frame generation on starts uncapped. The Graphics page applies every row's saved value when it is
  built (the Frame Rate Limit row is not locked while frame generation is on), which is why viewing it fixes it.
- **The change:** the switch's entry gets a 5-byte jump (one atomic 8-byte write). After its first switch from off to on
  in the process, with no menu open, the saved `Altar.GraphicsOptions.FrameRateLimit` is read from `SavedSettings` with
  the game's own lookup and run once through the game's setter with the same name and force off, as the page does; the
  game's own sink then sets the cap. Every later switch is left to the game. Installed only while the switch's state is
  still off: from `DllMain` on the version.dll route, and from OBSE64's start-up hook (after the static initialisers,
  before `WinMain`) on the OBSE64 route.
- **Result:** with the fix, `t.MaxFPS` was 60 from the first sample through the main menu and the world; a Graphics page
  visit changed nothing; frame generation off: 60; on again in play: 0, as stock (left to the game; the next page visit
  restores it).
- **Narrowed in 1.2.2 (2026-10-26, worker framecap2; findings "2026-10-26 (worker framecap2)"):** two players with NVIDIA
  DLSS frame generation reported a much lower frame rate with the key on (120 cap -> ~29 fps; 90 -> 50-60), normal with
  it off. From the exe: the DLSS sinks (exe+0x495F160 / 0x495EF90) are per-frame console-variable sinks like FSR's and
  only check that the mode is a valid `UStreamlineDLSSGMode` value, so the start-up T(on) and the lost cap happen with
  DLSS too. T(on) also sets `Altar.Reflex.Mode` 2 when its Reflex flag (exe+0x930A86C: hardware GPU scheduling on,
  GRHIVendorId 0x10DE, Reflex available; so always 0 on AMD) is set, and with Reflex on, Streamline's MaxTickRateHandler (exe+0x44C2C00, `t.Streamline.Reflex.HandleMaxTickRate`
  default 1) takes `t.MaxFPS` as Reflex's `frameLimitUs` (only on frames faster than the cap) instead of the engine's own
  sleep. That path, and how NVIDIA's limiter treats it with DLSS frame generation, was never measured (AMD test PC). The
  fix now acts only when the switch came from FSR's sink (exe+0x495F380, by T's return address), T's Reflex flag is 0 and
  the limit is still 0; otherwise it logs and leaves it to the game.
- **And not on NVIDIA (1.2.2, 2026-10-26, worker rel122fix after review rel122review; findings "2026-10-26 (worker
  rel122fix)"):** the Reflex flag means "T switches Reflex on" (HAGS && NVIDIA && feature), not "Reflex is off": an NVIDIA
  PC with hardware GPU scheduling off and Reflex on from an old saved `Altar.Reflex.Mode` or Engine.ini would pass that
  gate. The hook now also leaves it to the game when GRHIVendorId is 0x10DE (or not known, 0), read through the vendor
  check T itself calls for its flag: T's lazy initialisation block (exe+0x495FC0C, unique pattern; checked to jump back
  into T and to store into the flag T reads) calls exe+0x265B230 (`cmp GRHIVendorId,0x10DE / sete al / ret`, checked
  bytes). So the key acts only with FSR frame generation on AMD and Intel GPUs; on NVIDIA it is the stock game. Self-test:
  the variable found; NVIDIA with flag 0, vendor 0 -> left; Intel -> applied.

<a id="frozenclothstretchfix"></a>

### Frozen cloth keeps its shape (`FrozenClothStretchFix`)

[Explanation](how-it-works.md#frozenclothstretchfix).

- **Found (2026-10-13, Ilav's robe stretched in play; full process dump):** the robe's cloth was suspended, at LOD 1,
  with zero solver time, and its 353 particles were 6.6-7.8 m from their animation targets; the renderer's positions
  matched the solver's, so the fault was in the CPU-side cloth state. Stock `WriteSimulationData` (`exe+0x53CF250`)
  calls `Solver::Update(0)` (`exe+0x53CF40B`) when a suspended cloth's LOD changes; that moves the reference frame with
  the asset's ordinary velocity scales (robe linear 0.5, guard 0.3) and no physics step follows.
- **Reproduced without the DLL:** a frozen guard moved 1000 cm, then forced to LOD 1: every particle 300.0 cm behind; the
  same with the DLL removed. Recreating the proxy repairs it.
- **The change:** only that call goes through a stub. When the proxy has no running task and the component is
  explicitly suspended, each cloth's teleport flag (+0x45) is set before the update unless a reset (+0x44) is pending;
  `Cloth::Update` already applies teleport by zeroing the velocity scales and clears both flags. Positive time steps,
  running cloth and the normal simulation tick are untouched. All layouts are checked by pattern at start-up.
- **Results:** guard 300.0 cm -> 0.0001 cm; grey robe (Ilav's asset) 500 cm -> median 0.24 / max 2.83 cm (its own drape);
  rotation, LOD 2 and the non-adjacent LOD 2 -> 0 also clean; ordinary simulation after resuming unchanged.

<a id="shaderscreenafterdriverchange"></a>

### The first-launch shader screen after a driver change (`ShaderScreenAfterDriverChange`, game bug)

[Explanation](how-it-works.md#shaderscreenafterdriverchange).

- **What decides it** (static, build 19115871): at start-up exe+0x44E1290 sets the start-up movie player's +0x89 to
  "no Save_Settings save" (UGameplayStatics::DoesSaveGameExist at exe+0x31A4F30, called at exe+0x44E12C4: the platform
  save system's vtable +0x10). exe+0x44E8350 adds the ShaderLoadingScreenMovie, its timeout and the precompile callbacks
  (begin: r.ShaderPipelineCache.MaxPrecompileTime saved and set to 0; complete; clean-up: restored, SetBatchMode
  Background) only while +0x89 is set; only those read it. The screen's widget (exe+0x44E2330) shows "Shaders
  preloading:" and "Compiling shaders to optimize performance during gameplay." This also explains the PCGamingWiki tip
  (rename Save_Settings.sav).
- **The change:** that one call goes through a wrapper. It compares DXGI's vendor, device, subsystem, revision and
  user-mode driver version of the hardware adapter with the most dedicated memory with `OblivionPerfFix-gpu.txt`; on a
  difference it answers "no save" to this caller, and tells PsoPrecompileFast to apply UE's Fast values (16 ms, no
  cold-cache guard) until the main menu: the game itself asks only for Background behind the screen. The record is
  written when PsoPrecompileFast sees the precompile end.
- **Measured** by the contributor (warm and cold driver caches, with and without the screen, flights after
  start-up): pull request #33. Our check of the record and the start-up path: the self-test and our live test.
- **Self-test:** the call at exe+0x44E12C4 to DoesSaveGameExist at exe+0x31A4F30 and the flag store; the wrapper with a
  fake save check and a fake card: first record, unchanged, changed (the Fast hold set, the old record kept until the
  precompile ends), no settings save at all.

<a id="vramcounterfix"></a>

### The "Show VRAM" counter (`VramCounterFix`, game bug)

[Explanation](how-it-works.md#vramcounterfix).

- **Reports:** Steam discussions for the game: the counter reads 0/0 on AMD and NVIDIA cards; one player quotes support
  calling it a known bug. Reproduced by the contributor (with the fix off): "VRAM: 0/0".
- **What draws it** (static, build 19115871): the widget class AltarGraphicsSettingsDebugInfo formats VRAMText as
  "VRAM: {0}/{1}" in its update (exe+0x48C2170), with the two outputs of one query, exe+0x47B6AF0, called at
  exe+0x48C2511. The Blueprint function GetUsedVRAMMB is a thin exec thunk around the same query (its call at
  exe+0x46019EB). The query zeroes both outputs, then reads GDynamicRHI (exe+0x9206108, as pinned by RdgSubmitBatch's
  self-test), calls its vtable+0x30 (the RHI behind any validation layer), takes the first adapter of the array at
  +0xC8, and scales two 64-bit fields at +0x760 and +0x768 by 2^-20 (MB). The widget passes the +0x768 value as {0}
  and the +0x760 value as {1}: the order of DXGI's video memory info (budget, then current use), so the counter was
  meant to read use / budget.
- **Why 0:** nothing in the shipping build refreshes those two fields; read in a probe game they stay 0 (the counter shows
  0/0 for the whole session).
- **The change:** both call sites go through one stub to a wrapper that calls the game's query, then, only if both
  results are 0, writes the monitor thread's latest local-segment DXGI sample (`QueryVideoMemoryInfo` on the GPU the
  game uses the most memory on: budget and current use, in MB). The game thread only reads two atomics; the sample is
  at most a second old. If the game's own numbers are non-zero they are passed through and counted.
- **Result:** checked in game by the contributor (pull request #33): the use and the budget with the fix, "VRAM: 0/0"
  switched off live.
- **Self-test:** the query, both calls and GDynamicRHI at their build-19115871 addresses, both calls going to the stub;
  the wrapper with a fake query and a fake sample fills 0/0, passes the game's own numbers through, leaves 0/0 before
  the first sample and while switched off.

## Memory safety and diagnostics

<a id="memoryrelief"></a>

### Memory given back when Windows runs short (`MemoryRelief`, `GpuCrashReport`)

[Explanation](how-it-works.md#memoryrelief).

- **Observed crash:** a GPU driver timeout after 31 minutes of 4K play with frame generation left 0.87 GiB of 31.9 GiB RAM and 1.72 GiB of 63.9 GiB commit free; the game held 21 GiB of private memory. Windows watchdog dumps show timeouts on this PC months before the mod. One event cannot exclude the extra ~0.7 GB video memory and up to ~0.5 GB RAM retained by `RdgParallelTranslate`, `LumenKeepArrayCapacity` and `UploadMemoryKeep`.

- **Current behaviour:** `MemoryRelief` checks once a second. RAM below 1 GB for three seconds suspends upload retention; commit below 1 GB also lets Lumen release spare capacity. `OsPageCache` returns spare blocks during either shortage. Normal retention resumes after 2 GB has been free for 60 seconds. Commit includes page-file growth room, capped per volume at free space minus 4 GB; this avoids treating Windows' page-file growth (63.9 -> 65.9-69 GB in testing) as a shortage. GPU scene capacity is unchanged. No fix is switched off for video-memory pressure; `CommandAllocatorTrim` releases unused command memory instead.
- **Release ramp:** retained upload pools are released oldest first over 900 frames, about 15 seconds at 60 fps, down to the game's 20-frame lag. After the same 854x480 flight, the longest clean-up was 54.8 ms with the ramp and 111.2 ms without (one run each). Releasing everything in one call had cost ~140 ms, with a 136 ms present. Pools from one burst still expire together.

- **Live RAM check:** relief engaged at 0.94 GB free during an 854x480 run and stayed engaged (about 1.1 GB free parked, 0.4 GB during transitions).
- **`GpuCrashReport=1`:** the handler finds the real D3D12 device on the crashing thread and writes the removal reason, DRED state, unfinished command lists and pass markers, page-fault details and the last 30 seconds of memory use. A device-creation hook only saw test devices because AMD's AGS extension creates the real one internally. A software-device self-test and deliberate live device removal verified the report: written in 2 ms, followed by the engine's normal crash path. It only reads state and writes the log.

<a id="commandallocatortrim"></a>

### Command memory given back after loads (`CommandAllocatorTrim`)

[Explanation](how-it-works.md#commandallocatortrim).

- **Found:** counting `FD3D12CommandAllocator` constructions per queue (`exe+0x24ED9D0`, r8d = queue type) through
  six scenes with teleports between them (720p): the stock game ends with 475 allocators (84 direct, 389 copy), the
  DLL with parallel translation 607 (~152 direct). The pools jump at every load and never shrink: every buffer or
  texture created with initial data gets its own copy context, allocator and submission (`FD3D12CopyScope`), so a
  world load leaves 350-450 idle copy allocators. Releasing them showed what each holds: 311 copy allocators -> 0.27
  GB less local video memory, 444 copy + 42 direct -> 0.50 GB (per-second DXGI budget log): about 1 MiB each, the
  driver's minimum command chunk, also for tiny copy lists. (RMV had shown 400-640 resident command chunks, 430-490 MiB.)

- **Cause:** UE 5.3 keeps a lock-free pool per device and queue (`ObtainCommandAllocator` `exe+0x2527730`,
  `ReleaseCommandAllocator` `exe+0x252E2E0`, pool at `Queues[type]+0x240`, queue stride 0x300); a released allocator
  is reset and pushed back, never destroyed, and the driver keeps an allocator's chunks across resets. A pool is as
  large as the most allocators ever in flight at once.

- **The change:** the obtain, release and constructor entries are detoured (5-byte entry jumps, trampolines in near
  memory) to count allocators in flight per queue and their peak over the last 20 s. Once a second, if the pool has a
  clear surplus over that peak (plus max(8, peak/8)), the monitor thread pops its free allocators with the engine's own
  lock-free pop (`exe+0xDE3320`, link table `exe+0x8FFF980`), swaps the surplus wrappers' `ID3D12CommandAllocator` for
  an inert stand-in (its `Reset` returns S_OK; the release path calls it before pushing), pushes every wrapper back
  through the engine's own release (stand-ins first, so the real ones are on top), then releases the real allocators
  four at a time with 25 ms pauses, at most 32 a second. A wrapper popped by the engine with the stand-in in it gets a
  new allocator from the engine's own constructor in the obtain detour. Only the obtain function pops this pool (all
  28 calls of the pop function checked). Policy: only the copy pool, when the game is within 2048 MB (0.5 GB hysteresis)
  of its DXGI budget, with a 3 s window once it has been over the budget for 10 s in a row.

- **Results:** mean local VRAM over six 720p scenes 8.25 / 8.31 / 8.26 / 8.56 GB trimming always vs 8.48 / 8.78 / 8.87
  without (-0.36 GB), fps 58.1-58.4 vs 57.6-57.9, 1% lows 46.0-46.1 vs 44.2-45.4. At 1440p with a 12 GB card's
  budget (11.27 GB), the inn-exit peak was 11.61 GB with every fix vs 11.97 GB for the stock game. Re-creating an
  allocator costs ~0.03 ms (258 in 6.7 ms).

- **Pitfalls met:** (1) releasing hundreds in one run held up the game's own submissions (418 in 415 ms: frames of
  174 / 79 / 158 ms at 1440p; 395: 194 ms; 524: 224 ms; nothing at 720p); four at a time with pauses: frames inside the
  release windows at most 37 ms (median 16) and the scenes' worst frames 19-73 ms instead of 31-224 ms. (2) Trimming the
  direct pool made the engine create ~300 direct allocators again in 5 minutes on a roomy card (~60 MB), and ~960 in 6
  minutes over an ~8.2 GB budget, where each new one took fresh chunks from a paging driver and two scenes ran 9-19%
  slower than the stock game: direct and compute pools are never trimmed. (3) A second process patching the constructor entry first makes the fix stand
  down ("the constructor is not the expected one"). (4) The 20-s rule kept too few for rides (our bug, fix built after
  1.5.0): after a load it left 12-20 copy allocators; a later texture-streaming burst re-made 15-24 at once, their first
  command chunks queued on the driver's paging fence ahead of a new texture pool created under the D3D12 pool
  allocator's lock (`TryAllocateInternal` > `CreateNewPool` > `FD3D12MemoryPool::Init`), and the render thread waited
  30-50 ms for that lock (one of our sampled plays; not reproduced in a public scenario yet). `AllocatorTrimCopyFloor`
  (live; 0 until the next release, which sets 64) stops give-backs below that many, counting those in use, except after
  10 s over the budget; it never makes allocators. That it removes the holds is expected, not yet shown. Why 64: in our
  own logs the copy need outside loads clusters at 48-63 with few intervals above. Cost about 64 MB (311 copy allocators
  had freed 0.27 GB).

<a id="cmdmempregrow"></a>

### Command memory made ahead of time (`CmdMemPregrow`)

[Explanation](how-it-works.md#cmdmempregrow).

- **Driver rule (headless study, nothing submitted):** an allocator gets 1 MB at its 1st, 17th, 33rd list since its last Reset, empty lists too; per such group 64 KB on the first RT clear and 256 KB on the first texture copy; chunks survive Reset; a second round makes no allocation.
- **In the game (held view, one PC):** 300 allocators (204 new): video memory +503 MB, non-local +19 MB (DRED breadcrumbs), RAM free -45 MB. A headless device on the same PC places the 1 MB chunks in non-local memory instead, so the headless figure is not the game's.
- **Results (ours; RX 9070 XT, 4K, FSR Performance, frame generation, 60 cap; fresh games, interleaved, scripted flights):**

  | scene | runs each | frames >= 33 ms | ms over 16.7 per run | command chunks of a new size in the flight | peak VRAM GB |
  |---|---|---|---|---|---|
  | Imperial City bridge slice | 6 | 21 -> 5 | 607 -> 437 | 150 -> 4 | 10.8-11.0 -> 11.1-11.5 |
  | Imperial City west slice | 6 | 9 -> 2 | 363 -> 332 | 16 -> 0 | same runs |
  | Road to Bravil | 3 | 13 -> 1 | 789 -> 524 | 224 -> 4 | 9.6-9.9 -> 9.9-10.0 |

  Not a claim about real play. One bridge run with it on had a 133 ms game-thread frame with no driver wait in it, unexplained; the longest frame in that tick group in the other 11 runs was 37 ms. Launch to first world is unchanged (27.3 vs 27.6 s); the background shader precompile finishes about 6 s later (no slower frames).
- **Give-back (ours, same PC, "card as if full" forced in a lab build, nothing overfilled):** releasing the allocators really returns the memory: 164-190 allocators: video memory -368 to -432 MB (about 2.3 MB each), non-local and RAM free unchanged, about 1.1 s in all, longest single release 0.2-4.4 ms; in a held view frames during it at most 20.3 ms against 19.5-20.0 in controls, in a flight's first seconds at most 27.3 ms against 26-40. A give-back shortly before a burst makes that burst worse than the stock game's (Imperial City bridge slice, 4 runs: 9 hitches, worst 84-144 ms; stock, 9 runs: 5 hitches, worst 31-73 ms), probably because the part to remake is larger. So it fires only within 512 MB of the budget: on this PC normal sessions stay above about 0.54 GB, while the copy pool's 2 GB line is reached in every 4K flight. At that 2 GB line, after the peak, it gave back only 16-17 allocators. Not measured: a real over-budget give-back, or a sudden arrival.
- **Not established:** behaviour on other AMD GPUs and drivers, small cards, a saturated CPU during the pass.

<a id="hitchledger"></a>

### The stutter ledger (`HitchLedger`)

[Explanation](how-it-works.md#hitchledger).

**Verification.** The self-test measured about 0.15 microseconds per frame. In-game overhead has not been quantified here. The diagnostic records frames of at least 25 ms by default, including the cap wait, plus ten-second summaries for rates per hour. A fixed memory queue keeps disk writes off the main thread; a background thread writes once a second, up to 48 MB, keeping the previous recording. It reads clocks and counters without changing game results. Garbage collection is part of the remaining frame time rather than separately timed; missing instrumentation is recorded as -1. `HitchLedger=0` is the default; set it to 1 before starting the game to install the recording hooks.

**The tick split (`HitchLedgerTickSplit`, lab since 2026-10-16, public since 1.2.3, off).** Redirects the
tick task's `ExecuteTick`, `FTickableGameObject::TickObjects`' per-object `Tick`, the timer manager's native, dynamic
and TFunction delegate calls, plus six of UWorld::Tick's direct calls (physics set-up, the collision tree, latent actions,
timers, tickables, streaming) to timing stubs, each found by pattern and checked as a call into the game's code; any
mismatch leaves that part untimed with a log line. Game-thread time per (kind = the tick function's `ExecuteTick`,
class of the ticked object, released group), exclusive of nested ticks; ticks on other threads per kind. Fixed tables,
no locks or allocation on the game thread; the monitor thread writes 2 s windows and each slow frame's top 3 to
`OblivionPerfFix-ticksplit.csv` (~0.3 MB per minute in our runs, capped at 64 MB). Cost: ~45 ns per timed call in the
self-test; in a held crowd (~1,300 timed calls per frame, a 2026-10-16 lab build) live A/B 4 x 30 s: 33.37 vs 32.93 ms per frame
(+0.44 ms, +1.3 %, within the noise). With 0 at start-up nothing is installed. `tools/tick_split.py` names the kinds
and ranks the windows (per benchmark scene with `--run`).

## Tried and not shipped

| Idea | What it gave | Why it is not in the fix |
|---|---|---|
| Bundling AMD's signed FSR 3.1.4 DLL | Enables the driver's ML frame generation upgrade on Radeon RX 9000; no frame-rate gain measured against the game's own frame generation | AMD's 6.7 MB file is an optional, separate download: see [the guide](guide.md#optional-amd-ml-frame-generation-radeon-rx-9000). The mod supplies camera information, pacing tuning and the crash guard |
| Patching AMD's frame generation busy-waits (presenter QPC loop, fence spins) | two external spinning threads cost FG-off runs ~0 fps in Cheydinhal at 4K (chapel -4) | not where the frame rate goes in these views |
| `r.FidelityFX.FI.UIMode 1` (HUD extracted instead of redrawn for generated frames) | FG-on Cheydinhal views within noise (the benchmark camera has no HUD) | no measured gain; can show HUD artefacts on generated frames |
| `p.Chaos.EnableAsyncInitBody=0` (the game ships 1) | Echo Mine walk at 4K: AddToWorld and physics-state samples about doubled, worst present 41 ms | the game's own setting is already the better one |
| `s.AdaptiveAddToWorld.AddToWorldTimeSliceMax 2` (game 4), `s.LevelStreamingComponentsRegistrationGranularity 2` (game 10) | the same spike window within run-to-run noise (4K, 2 + 2 runs each) | no gain; smaller slices only make cells appear later |
| Collision index settings: `p.Chaos.AccelerationStructureUseDirtyTreeInsteadOfGrid 0` (dirty elements in a grid), `p.aabbtree.DynamicTreeLeafCapacity 32` (game 8) | Echo Mine walk, 480p with the 60 fps cap, 3 runs each in one game: the spike window's worst frame and time over 25 ms within the defaults' spread | the inserts they cheapen run on the physics helper; no gain |
| Deferring the immediate insert of new bodies into the game thread's collision structure | ~35 ms of game thread spread over the spike second at 4K | queries (movement, traces) must see newly streamed collision in the same frame; deferring risks falling through new ground |
| Spreading GPU work of newly streamed geometry (`r.RayTracing.Geometry.MaxBuiltPrimitivesPerFrame`, `r.LumenScene.SurfaceCache.CardCapturesPerFrame`) | at 480p (where that work is the same) the spike window's GPU time equals a quiet stretch's: the 4K GPU spike is resolution-bound work, not these builds | would not help; also a look change (new objects' ray-traced lighting a few frames late) |
| Hardware ray tracing off | +39-46% fps | Changes the look |
| `r.Lumen.HardwareRayTracing.LightingMode` 0 instead of 3 | +8% fps, halves the ray-tracing shader bindings | Changes the look (hit lighting); kept at 3 |
| `r.RayTracing.Culling.Radius` 5000 (from 30000) | +10% fps | Water reflections visibly change (sharper, bluer) |
| Starting the world behind the loading screen (an alternative to `PrepareCollisionBehindLoadingScreen`) | Removed the visible slow frame | The world and your controls ran about 1.5 s before you could see them. That is not the stock experience, so it was removed |
| The game's own "fast transition" system (`bIsFastTransitionEnabled` in `Altar.ini`) | Leaving an inn took ~1 s instead of ~3.6 s | The game leaves it off: the next door stops working, hangs and a crash on returning to the main menu, missing light through windows, interiors 25% slower |
| A longer black screen after doors | Fade-in clean | The same hitches simply move to after it |
| `CommonLoadingScreen.*` settings | Nothing | Dead code in this game |
| Switching parallel translation on and off automatically by RHIThread load | Avoided the GPU cost before batching existed | Not needed once batching removed that cost; switching it on at runtime also exposed the descriptor crash |
| Pinning the GameThread and old-engine thread to their own cores | Old-engine thread -16..-40% | No fps change in 11 runs; hardware-specific |
| `tick.AllowAsyncTickDispatch`, `tick.AllowAsyncTickCleanup`, `a.ForceParallelAnimUpdate` | ≤ 0.07 ms | Too small, and some change the order objects tick in |
| `r.Streaming.PoolSize 6000`, `p.EnableDeferredPhysicsCreation 1`, finer level streaming budgets | No effect on travel hitches | Nothing to gain |
| `r.Nanite.MinPixelsPerEdgeHW` | -0.4..-0.8 ms in one rainy test | No gain at real settings |
| UE 5.4+ defaults: PSO precompile pool, `r.RayTracing.AsyncBuild`, transient skin-cache scratch, five GPU-side 5.8 defaults, kinematic deferral, a bigger upload heap with DRED off | Nothing beyond noise in those test scenes | No gain there; `GpuSceneParallelUpload` has a separate gain when large areas stream in |
| `r.RDG.Events=0` | RenderThread -0.3 ms per frame | No fps change on the test PC; it also removes the pass names GPU crash reports and profilers rely on |
| `D3D12.ResidencyManagement=0` | Submission thread -16..-21%, RHIThread -6% | No fps change on the test PC, and risky on graphics cards with less than 16 GB of memory (the game uses ~9-10 GB at 4K and briefly up to ~13 GB after a door) |
| NPC perception at 2.5 Hz instead of 5 Hz | +10% fps in a 40-NPC crowd | NPCs would notice things half as often: a gameplay change |
| `bAlwaysCheckFloor` off for NPCs | +4% fps in a crowd | A standing NPC would not notice the floor changing under it: a gameplay change |
| Foliage reflection roughness 0.2 (game: 0.4) | +12% fps in rain | Some leaf highlights get dimmer |
| Shadows "High" instead of "Ultra" | 13-25% less GPU time outdoors | Visible (dappled leaf shadows): a choice for each player in the game's own menu |
| Internet "Engine.ini tweak packs" | - | Many keys don't exist in UE5 or this version, and comments after a value aren't comments in Unreal ini files |
| `ClothRegisterSkip` | No cloth build skipped at Peryite's shrine | The first build supplies drawing bounds, so omitting it would need another way to compute identical bounds |
| `OblivionThreadCaches` | ~97% fewer shared-counter trips; 131,000 frees/18,500 allocations became ~2,000/~400; Windows returns 163-177 vs 246-261; one crossing 26.8-28.2 vs 29.6-31.3 ms | Across crossings and town scenes, frame times stayed within noise; unloading itself dominates |
| `PhysicsPushGrowParallel` | Three big batches 4.3-5.6 vs 7.8-8.7 ms at 480p; 5.2 vs 8.9 ms at 4K, about 1-1.5 ms per affected frame | Too small to show in frame totals |
| `PhysicsFlushThreeWay` | Swap steps 4.3-7.1 ms (mean 5.4) vs 4.7-10.4 (7.4); own-copy work 5.6-6 ms, list 2.4-3.1 ms | At 4K, 8.8/5.0 and 11.1/7.3 ms on vs 9.9/5.6 and 9.3/5.8 off: no measurable gain |
| `TreeBatchReserve` | Enlargements 161-182 -> 19-21, but filing 27.7 ms on vs 26.5 off; swaps 5.6-9.0 vs 6.1-8.6 ms | First writes into fresh Windows pages still cost the same; frames unchanged |
| `TreeLeafTransfer` | 124,535 entries compared with no difference; swaps 9.5-13.2 ms on vs 7.1-11.1 off | No frame-time gain; the fresh memory's first write dominates rather than the removed copy |
| `PerceptionIgnoreReuse` | 440,971 comparisons, zero differences; 1.4% conservative fallbacks; crowd 510.7 vs 544.5 microseconds per round (-6.2%, about 0.3-0.35 ms/frame); repeat -35 microseconds; battle -31 to -35 (-9%) in five noisy pairs, then -8 (-3%) as it thinned | Small saving, below whole-frame noise; not included in this release |
| `MeshMergeReserve` | Temporary-array growth calls ~400 -> ~230 per minute, but mixed timings and unchanged NPC-burst waits at both small and 4K settings | No measurable gain |
| Reusing immediate command allocators for 16 lists | Direct pool 156/157 -> 113/117, about 40-43 MB saved; same frame rate | Too little saving for a change to the main command lists' memory use |
| Fewer, larger translation lists (`r.RDG.ParallelExecute.PassMin` 4 or 8) | A third fewer command lists; 8.49 vs 8.51 GB | No video-memory saving |
| A cap on simultaneous translation jobs | Limits 2/4 gave no fps gain in a 40-NPC crowd or Imperial City market; 8.60/8.50 GB vs 8.42-8.54 without a cap (two fresh launches each); limit 2 lost ~2.5 fps in 1% lows | Neither CPU nor memory benefit |
| Keeping a character's first animation instance | No measurable gain in the repeated appearance set-up | Leaves animation set-up different from the game's |
| Releasing upload pools after 3600 frames | Pools from one load expired together: ~140 ms of driver calls and ~60 ms render-thread wait | Creates a later hitch instead of removing the round trip |
| Pausing retention or translation when over the video-memory budget | Other apps used 4.3 GB of a 16 GB card; budget fell 15.06 -> 10.96 GB. Fresh worlds used 9.0-9.8 GB, played worlds 10.4-11.4 GB; a trial stayed at 11.0-11.3 GB, 44-57 seconds per minute over. Three ~8.2 GB-budget tests rose 8.30 -> 8.64-8.75 GB and added 25-73 ms clean-ups; translation pause saved only ~0.2 GB. A simulated-budget test fell 9.54 -> 9.30 against 8.79 GB and still failed | Trials did not reliably restore headroom and sacrificed useful CPU gains; RAM/commit relief remains enabled |

## What still limits the game

- **The GameThread, in crowds and battles.** Each standing NPC costs about 0.4 ms of GameThread time per frame.
  - **Perception:** the game's perception code checks the line of sight between every pair of NPCs five times a second
    (1-3 ray casts per pair), 4 ms per frame in a 40-NPC crowd.
  - **Waiting for the old engine:** the GameThread waits for the old engine's thread every frame (2-6 ms), whose
    per-actor scene-graph update dominates its time.
  - **Everyday checks:** standing NPCs still re-check the floor under their feet, run overlap queries and move their armour
    and weapon bodies with their idle animation.

  All of these produce real results, so nothing can simply be skipped. In a 40-NPC crowd the GameThread needs 25-27 ms
  per frame, and in battles up to 35 ms.

- **The GPU at 4K.** In the rainy forest near Leyawiin, the biggest costs per frame are:
  - virtual shadow maps (the Nanite shadow raster: 6.4 ms);
  - Lumen reflections (5.1 ms, mostly wet foliage);
  - Nanite's visibility buffer (2.8 ms) and post-processing (2.8 ms).

  These come from the game's above-stock quality choices. Async compute can't be used, because the game was built without
  inline ray tracing. We found nothing to save without changing the look.

- **Fast travel across the landscape** at high speed: the GameThread is saturated. We saw no blocking streaming waits.
- **A group of NPCs arriving at once** while travelling: when the old engine attaches a new row of cells, the game
  creates all of its NPCs and creatures within a few frames (on the forest route: five worshippers at Sheogorath's
  shrine with their clothing and weapons, 31 actors in 4 frames of 40-110 ms). Most of it is the game's own work on the
  GameThread: spawning and registering each actor and its clothing pieces, initialising every skeletal mesh's animation
  twice (once at registration, again when the game swaps in the NPC's real body a frame later), Blueprint code, and
  waits for the allocator's global lock while helpers compile the new materials' ray-tracing pipelines. `NpcCreationPacing` spreads far-away, unseen creation over frames. Individual body/head and robe steps still cannot be split (about 16-22 and 13-21 ms respectively).

- **New materials streaming in** keep the background helpers busy compiling ray-tracing pipelines; the render thread
  can then wait for the ray-tracing instance setup (40-50 ms frames at one spot of the route).

- **Doors:** the big stalls (the old engine attaching the cell, 1.2-2.9 s; re-reading about 2.4 GB when leaving a city
  interior) happen behind the loading screen, where you don't see them.

## Game behaviour worth knowing

- **Start-up pipeline compilation:** the stock game builds pipelines in the background for about 100-200 seconds. Measurements found canal frame rates of 34-36 instead of 41-53 fps while this work ran, and door/fast-travel screens up to five seconds longer. `PsoPrecompileFast` uses the fast pace in menus and loading screens: a warm-cache precompile finished 22-25 seconds after launch at 480p and 27 seconds at 4K. In play it returns to the game's pace.

- **After a driver update or a fresh install,** the graphics driver compiles shaders in the background for ~6 minutes,
  keeping four cores busy, with nothing on screen to say so.

- **Don't minimise or alt-tab while the game is starting up.** Minimising before the main menu appears crashed it three
  out of three times, with and without our fix (a D3D12 copy-queue error).

- **FSR switches off when the game's window loses focus**, and frame generation with it. Without our fix, an alt-tab
  often leaves it off until you change the upscaler in the settings, because the game thinks a menu is still open once
  you have used the inventory, map or wait menu (`RestoreFsrAfterAltTab` explains why). With the fix it comes back as soon as no
  menu is open.

- **UE4SS Lua mods can grow the game's memory over time.** In our test harness unpatched UE4SS 3.0.1 kept about 1 GB/h of Lua
  wrapper objects; the benchmark build includes a fix for that leak. The game itself does not leak: no object build-up and no frame-rate drift over 105 minutes.

## Post-5eb5b14 verification and 1440p rain findings (2026-12-19)

Measured on Ryzen 7 9850X3D + RTX 4070 SUPER 12 GB (driver 32.0.16.1088, build 19115871, `build\dfatlas\OblivionPerfFix.dll` `67E4C7EC…` on checkpoint `5eb5b14`).

- **Door transitions (`otrace-20261219-201818-full`, `cheydinhal`, `profile small`, 1 ms fast stacks, `rev=0`):**
  - `loadFades(7)` = **237.6 ms** (mean 33.9 ms, **-51.1%** vs 485.6 ms baseline), `allFades(10)` = 283.0 ms, `doorWorst` = **581.5 ms**, `>50` = **42**, `>100` = 27, 141.9 FPS.
  - All 15 longest `>100 ms` frames (581–1,021 ms) occurred 1.0–2.9 s *before* fade-in behind the opaque loading screen. Every visible fade-in was 11–38 ms except `west-gate/enter` (55.3 ms).
  - Active stack all fired cleanly: `LoadingShadowPoolKeep=2` 9/9 matched (0.03–0.13 ms, incl. fade 9 at 4,969 ms), `DfAtlasStartPeak=1` + `DfAtlasKeep=1` kept 6,480 frames (max resize 6.9 ms), `TransientHeapKeepMB=512` 0 `CreateHeap` samples (was 41), `UpdateLumenMeshCards` 1/244 (0.4%, was 44).
  - Remaining 244 RT samples inside matched fade-ins: `CreateCommittedResource` 88 (36.1%: 20× RDG pool, 18× `GPUScene.Update`), `OtherRT` 59 (24.2%), `Idle/Wait` 38 (15.6%), `WaitLumenSceneTask` 28 (11.5%), `CreatePlacedResource` 13 (5.3%), `UpdateAllPrimitiveSceneInfos` 12 (4.9%).

- **Open-world riding (`ride-20261219-203126-trace`, `challenges`, `profile small`, 2 ms fast stacks):**
  - `ride-track-fly`: 101.9 FPS, 1% low 75.2, worst 28.3 ms, 0 hitches (Game 3.70, Render 2.95, RHI 3.31, IO 165.7 MB/s).
  - `ride-track-gallop`: 104.7 FPS, 1% low 79.8, worst 23.2 ms, 0 hitches (Game 4.09, Render 3.01, RHI 3.23, IO 171.0 MB/s).

- **NPC arrival burst (`npcburst-20261219-204719-trace`, `npcburst`, `profile small`, 2 ms fast stacks):**
  - `peryite-flight`: 94.7 FPS, 1% low 71.5, worst 62.1 ms, 1 isolated hitch (51.6 ms; `FRDGBuilder::Execute` wait at `f16322`), Game 2.71 ms, 0 NPC burst hitches.

- **1440p rain GPU cost (`native-nofg`: 2560×1440 borderless, FSR3 Performance / 1280×720 internal, HWRT Lumen `LightingMode=3`, `sg.*=3`, FG off):**
  - Baseline (`rain-20261219-210352-native-nofg`): Fog costs ~0.00 ms; Rain costs **+2.41 ms** in `leyawiin-forest` (15.82 → 18.23 ms) and **+2.81 ms** at `leyawiin-gate` (13.83 → 16.64 ms).
  - Coarse CVar isolation (`rainiso-20261219-211315`, `rainiso2-20261219-214411`): `r.Lumen.Reflections.Allow=0` cut the gate rain delta from **+2.77 ms → +0.57 ms (-79.4%; +13.5 FPS / +23.6% in rain)**; `fx.NiagaraAllowGPUParticles=0` accounted for ~0.28 ms and `r.VolumetricFog=0` ~0.2–0.4 ms; `r.VolumetricCloud=0`, `r.Lumen.DiffuseIndirect.Allow=0`, `r.Water.SingleLayer=0`, `r.SkyAtmosphere=0`, and `r.Fog=0` did not reduce the rain delta.
  - Sub-CVar isolation (`lumrefl-20261219-220939`; note Steam had inherited Nsight Capture's HUD during this sweep, so relative deltas were confirmed clean afterwards): `BucketMaterials=0` (+3.4–3.9 ms), `ScreenTraces=0` (+1.4–1.9 ms), and `TraceCompaction.WaveOps=0` were all slower (game defaults are optimal); `Retrace.HitLighting=0`, `Retrace.FarField=0`, and `HiResSurface=0` were negligible; `MaxRoughnessToTrace=0.2` with foliage left at 0.4 did not help while `MaxRoughnessToTraceForFoliage=0.2` cut the delta sharply, confirming wet **foliage** is the roughness cliff.
  - Clean non-Nsight confirmation (`lrconf-20261219-223659`, Steam restarted, HUD gone, `inv=0` on `radc`/`ds2radc`/`ds2fol2`/`combo`/`base2`, quiet CPU 0.53–1.19 cores):

| Run | `DownsampleFactor` / `RadianceCache` / `ForFoliage` | Forest Clear | Forest Rain | F-Delta | Gate Clear | Gate Rain | G-Delta |
|---|---|---:|---:|---:|---:|---:|---:|
| `base1` | `1 / 0 / 0.4` | 16.07 | 18.61 | +2.54 | 13.75 | *(inv)* | — |
| `base2` | `1 / 0 / 0.4` | 15.79 | 18.28 | +2.49 | 13.88 | 16.76 | +2.88 |
| `radc` | `1 / 1 / 0.4` | 16.26 | 18.38 | +2.12 | 13.87 | 15.95 | +2.08 |
| `ds2` | `2 / 0 / 0.4` | 15.75 | 17.15 | +1.40 | 13.99 | *(inv)* | — |
| `ds2radc` | `2 / 1 / 0.4` | 16.07 | 17.16 | +1.09 | 13.84 | 15.38 | +1.54 |
| `ds2fol2` | `2 / 0 / 0.2` | 16.16 | 16.78 | **+0.62** | 13.91 | **14.55** | **+0.64** |
| `combo` | `2 / 1 / 0.2` | 15.70 | **16.52** | +0.82 | 14.06 | 14.68 | **+0.62** |

  - `ds2fol2` cuts **75–78%** of the rain delta; `combo` achieves the fastest Forest Rain (16.52 ms, +10.7% vs `base2`, −2.09 ms vs `base1`) with Clear flat (15.70 / 14.06 ms). Visually indistinguishable in 1440p stills, though both trade slight quality (dimmer wet leaf highlights from `ForFoliage=0.2`, softer mirror metals/still water from `DownsampleFactor=2`), so they belong as **opt-in `Engine.ini` recommendations**, not forced DLL defaults.
  - Note on Nsight Graphics `2026.4.1`: `ngfx.exe` CLI hit a `Qt6Core.dll` `0xc0000409` crash; `ngfx-capture.exe` failed `ExecuteIndirect(DISPATCH_RAYS)` readback (`8589934592` bytes) and triggered transient HDR/FSR3 tile corruption (and relaunched `steam.exe` inherited the hook until Steam was restarted).

- **`GpuScenePackFast` (`ae559e2`, `gpupack-20261219-235802`, `cheydinhal`, `profile small`, `rev=0` on all 4 runs):**
  - Hooks the 5-byte `E8` call at `exe+0x328C4E6` (`→ exe+0x328C550`) with a bit-exact SSE2 replacement (packed `sqrtps`/`divps`, zero FMA/approx rcp, no stack cookie or 10 callee-saved XMM saves, exact `sPivot * sHand` sign for Y scale).
  - Offline self-test: 20,009/20,009 matrices byte-exact (0 bit diffs).
  - Live proof mode (`GpuScenePackFast=2`): **22,579,007 calls (22,579,007 fast, 0 fallback, 0 mismatches)** across ~1.04 GB of packed output. `b1`: 22,765,554 fast; `b2`: 22,133,153 fast.
  - Reversed A-B-A (`b1, b2` vs `a`): all 6/6 door `after: fps` faster (+4.7% to +26.3%) and 5/6 `after: 1% low` better (+7.2% to +212.9%); `west-gate/exit` 81.8 → 103.3 FPS (+26.3%, worst 361.1 → 113.7 ms, hitch 1363 → 276 ms); `inn-door/enter` 180.3 → 188.8 FPS (1% low 89.6 → 134.4, hitch 50 → 0 ms); `cheydinhal-road-walk` 85.8 → 94.0 FPS (+9.6%, 1% low 38.8 → 75.7, worst 126.4 → 24.0 ms, Render/RHI/Game −6.5% / −13.5% / −13.6%); `west-road-noon` 90.3 → 99.1 FPS (+9.7%); `chapel-nave` 179.1 → 193.3 FPS (+7.9%); `>50 ms` frames 84 → 59 / 80. Caveat: `canal-noon` dipped 82.3 → 76.6 (−7.0%), `after: hitch ms` rose on 3 exits/entries, and background CPU varied slightly across runs.
  - Fixed `DoorDiag` `rdg-pool` offsets (`cf20f38`, `+0x24/+0x28/+0x2C/+0x2E/+0x30/+0x33`) verified live: `VirtualPageTable_0` `128x64x1 fmt=28 mips=8` (`+64 KB`), `DistanceFieldBrickTexture` `1024x1024x8 fmt=3 mips=1` (`+8192 KB`), `Hair.LUT(DualScattering)` `64x64x16 fmt=10 mips=1` (`+512 KB`).

- **PR 3 `VramPolicyAuto` overnight check (`d34785c`, `ovpr3-20261220-005653-*`, `cheydinhal`, `profile small`, `-CpuOnlyCapture`, `-Pin`):**
  - `shadow` (`VramPolicyAuto=2`) completed cleanly (`restarts=0`, `rev=0`, `otherCores` / `pageIns` logged, `GpuScenePackFast` hit 0 mismatches across 12.1M+ reported calls). Shadow math matched legacy to the MiB with zero double-counting:
    - `00:57:15`: `spare=8069 MiB`, `granted=2240 MiB` (`sh=512 + th=512 + df=256 + gp=384 + lb=64 + up=512`), `left=4805 MiB`, `policy=0x6F vs legacy=0x6F`.
    - `00:58:30`: `spare=4347 MiB`, `granted=2240 MiB`, `left=1083 MiB`, `policy=0x6F vs legacy=0x6F`.
    - `00:59:27`: `spare=4301 MiB`, `granted=2240 MiB`, `left=1037 MiB`, `policy=0x6F vs legacy=0x6F`.
    - During three brief `[lumenbuf] paused (memory relief)` windows (`00:58:28` at `spare=2409 MiB`, `00:58:54` at `3950 MiB`, `00:59:24` at `6643 MiB`), `VramPolicyAuto` withheld all 7 claims (`policy=0x0`) while legacy kept `UploadPagePreGrow` on (`legacy=0x40`); `LoadShadowPoolKeep` dropped `allowed=0` on fades 4 and 6 (`26.89` and `31.82 ms` init vs `0.03–0.15 ms` when matched).
    - Also noticed a minor pre-existing diagnostic quirk in `DfAtlasKeep`: `Z -504107216 -> 1 (was -4032857728)` on scene reset (`00:58:12.609`).
  - **Incomplete / blocked A-B-A (overnight):** `on1` (`=1`), `off1` (`=0`), `on2` (`=1`), and `off2` (`=0`) all crashed ~10–12 s into startup before entering Cheydinhal, so `VramPolicyAuto=1` vs `0` frame-time comparison could not be completed overnight. `on1` and `off1` hit `ACCESS_VIOLATION` reading `0x30` at `exe+0x475A342 < exe+0x4767049 < exe+0x1B680C1 < exe+0xDF2039 < exe+0x390727F < exe+0x390F856` (GameThread, `rcx=0`, verdict: no OblivionPerfFix code involved); `on2` and `off2` hit `ACCESS_VIOLATION` writing `0x24` at `ntdll.dll+0x1A12D < exe+0x6BEFD86` (before GPU/upscalers loaded). Because both `=0` and `=1` crashed identically and `ovclr` ran 6/6 cleanly immediately after with the same DLL (`F4B898B0…`, `DoorDiag=0`, `HitchLedger=0`), `VramPolicyAuto` did not cause the crashes.
  - **Follow-up `memory relief` check (`main.cpp:181-204`, `load_peak_keeps.cpp:125-144`):** Working as designed — `LoadPeakKeepsTick` keeps a 60 s rolling peak and window-minimum DXGI budget, setting `relief.upload = true` for the duration of a loading screen whenever peak usage is within `2560 MB` of budget. `VramPolicyAuto` consistently gates `UploadPagePreGrow` on `memRelief` along with the other 6 claims (strictly safer than legacy `0x40`).
  - **Completed reversed A-B-A (`pr3aba-20261220-071049`, `on1 → off1 → on2 → off2`, `DoorDiag=0`, `HitchLedger=1`, `10 s` cooldown, `rev=0` and `restarts=0` on all 4 runs):**
    - Policy enforcement: **`18/18` gameplay fades matched** across `on1` (`9/9`, `0.022–2.459 ms`) and `on2` (`9/9`, `0.024–5.206 ms`). Both locked `mask=0x6F` (`granted=2240 MiB`, `spare=8270 / 8689 MiB`, `left=5006 / 5425 MiB`, `0 s over budget`) with **zero unexpected evictions** (meanwhile `off2` paused 4 times under legacy `LoadPeakKeepsBack`).
    - Static scenes (`on1, on2` vs `off1, off2`): `west-road-noon` `87.1 → 92.1 FPS (+5.7%, ~)`, `chapel-square-noon` `90.5 → 94.5 FPS (+4.4%, ~)`; `on1` beat both `off1` and `off2` on `>50 ms` (`54` vs `69 / 60`) and `>100 ms` (`31` vs `38 / 35`).
    - **Caveats (noisy morning window):** `otherCores` was heavy across all 4 runs (`on1` `1.14–2.86` + `LiveKernelEvent 141` watchdog note at `07:13:05` + `pageIn` up to `22,851/s`; `off1` `1.75–3.44`; `on2` **`1.95–5.68` / max `7.30` of 8 cores** + `pageIn` up to `22,198/s` during `chapel-door/enter`; `off2` `2.03–3.57`). That `on2` CPU spike drove `Compare-Benchmark`'s `chapel-door/enter` regression flag (`after: hitch ms 23 → 325 ms`); `on1` alone had `0` hitches on `chapel-door/enter` (`204.8 FPS`, `worst 28.9 ms`). On 12 GB GPUs `mask=0x6F` is identical between `=0` and `=1`, so **PR 3 is verified safe and ready** (keep opt-in `VramPolicyAuto=0` default until tested on 6–8 GB GPUs).

- **Clear-weather 1440p GPU CVar sweep (`ovclr-20261220-005653-*`, `2560×1440`, FSR3 Perf, RT ON, FG OFF, `rev=0` on all 6 runs, `restarts=0`):**
  - Tested `r.Lumen.RadianceCache.SortTraceTiles` (`s`) and `r.Nanite.VSMMeshShaderRasterization` (`v`) on `leyawiin-forest-clear` and `leyawiin-gate-clear` (`base1`/`base2` fresh, middle 4 `-Session reuse`; effective CVars verified in `result.json`):

| Run | `SortTraceTiles` / `VSMMeshShader` | Forest FPS (ms) | Forest `cpu` mean | Gate FPS (ms) | Gate `cpu` mean |
|---|---|---:|---:|---:|---:|
| `base1` | default / default | 62.1 (16.10) | 1.77 | 71.5 (13.99) | 1.80 |
| `s0v0` | `0 / 0` | 61.9 (16.16) | 1.96 | 71.3 (14.03) | 1.86 |
| `s1v0` | `1 / 0` | 62.1 (16.10) | 1.84 | 70.5 (14.18) | 1.86 |
| `s0v1` | `0 / 1` | 62.7 (15.95) | 2.12 | 70.8 (14.12) | 1.89 |
| `s1v1` | `1 / 1` | 63.1 (15.85) | 1.83 | 71.4 (14.01) | 1.81 |
| `base2` | default / default | 61.7 (16.21) | 1.82 | 71.1 (14.06) | 1.96 |

  - **Verdict — inconclusive / dead end until re-verified displayed:** Individual flags (`s1v0`, `s0v1`) were flat or slightly slower on Gate. Combined `s1v1` showed `−0.31 ms` (+1.9% FPS) on Forest vs baseline mean (16.16 ms) and was flat on Gate (14.01 vs 14.03 ms). Visuals (`s0v0` vs `s1v1` 1440p stills) were indistinguishable (mean abs diff `3.46` / `3.96` vs `3.50` / `3.11` baseline sway noise). Caveats: PresentMon recorded all 6 passes **CPU-side only** (frames never displayed, so `GPU ms` was not measured), `otherCores` was elevated (`1.77–2.12` mean vs `0.53–1.19` in `lrconf`), and middle 4 passes reused the process. Do not recommend `SortTraceTiles` / `VSMMeshShaderRasterization` without a clean displayed repeat.

- **Read-only forensics (build `19115871`, no code edits):**
  - **`f16322` isolated `62.1 ms` `FRDGBuilder::Execute` stall (`npcburst-20261219-204719-trace`):** `RenderThread 0` inside `FRDGBuilder::Execute (0x26B948B)` alternated between command-list flush/dispatch (`0x265CFB2 → 0xDE720B → 0xDCF8C0 → 0xDCB710 → 0xDD72E0`) and Nanite BasePass parallel command-list node append (`0x26BA580 → 0x20C6280 → 0x20B0F61 → 0x20C34DC`, linear bump allocator `[rdi+0x98]/[rdi+0xA0]` overflowing to `FMemStackBase::AllocateNewChunk` at `0xEE4000`). No shader compile stall; looks like transient parallel command-list scheduling/dispatch wait. Low priority — await recurrence.
  - **`UpdateLumenScenePrimitives` parallelization blockers (`exe+0x1F978A3..0x1F97E7E`):** Four shared mutable structures prevent naive `ParallelFor`: (1) `FSpanAllocator` (`+0x30`, sequential pop + `Consolidate()`), (2) `TSparseGroupsRaw::data` (`+0x00`, `ResizeGrow` invalidates pointers) and non-atomic 32-bit `allocFlags` (`TBitArrayRaw` `+0x10`), (3) `TUniqueIntArrayRaw` (`+0x180`, sequential append + non-atomic bitfield + order-dependent consumers), and (4) loop-internal `ResizeGrow`/`IntGrow`/`Free` mutating `FLumenSceneData`. Since `LumenAddFast` is already `24.4 ns/inst`, defer unless it resurfaces (would require a two-phase reserve-then-parallel-write design).
  - **`west-gate/enter` `GPUScene.Update` `CreateCommittedResource` sites (`0x1DD8D40`, `0x1DD9B2F`):** `exe+0x1DD8D40..0x1DD8E56` (`FGPUScene::UpdateBufferState`) rounds capacity to a power of 2, compares `[r14+0x1A8]`, and at `exe+0x1DD8E1E` calls `ResizeStructuredBufferIfNeeded` (`0x270CB10`, stride `0x2A0`) for `"GPUScene.PrimitiveData"` (`exe+0x710A7F8`). `exe+0x1DD9AE0..0x1DD9C20` compares `[rbp+0x1A8]` against the power-of-2 shift at `0x148DD7B9C`, invokes `0x26EE1B0` and `0x26DA8D0`, and emits the RDG upload pass referencing `"UpdateGPUScene NumPrimitiveDataUploads %u"` (`exe+0x710A990`).

## Reproduce it

- [benchmark.md](benchmark.md) runs the scenes above and compares runs with and without the fix.

- `src\OblivionPerfFix\build.ps1 -SelfTest` checks every patch site against your installed game without running it.
