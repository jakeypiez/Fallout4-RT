# Path tracing (`F4RHI_RTQUALITY=path`)

Written 2026-12-29 on branch `feature/ray-quality-setting` (Steam 1.11.240). Run in the game and offline on an RTX 4090.
It is the fourth step of the menu's "Ray tracing quality" (Settings > Display; live) and off by default.

Files: `rhi\rt\rt_path.hlsli` (the paths), `rhi\rt\rt_gi.hlsl` and `rt_reflect.hlsl` (what calls them), `RaysNow()` in
`rhi\f4rhi.cpp` (the step's numbers), tests `rhi\rt\test\path_test.inl` and check 14 of `refl_test.cpp`.

## 1. What changes

In the other steps the light at a ray's first hit is its direct light plus a stand-in for every further bounce: last
frame's indirect light where the hit happens to be on screen, else a share of the game's ambient. With path tracing the
ray goes on instead:

| Part of the light | Standard, High, Ultra | Path tracing |
|---|---|---|
| Sun and lamps on what the camera sees | shadow rays | the same (one sun ray, four lamp rays a pixel) |
| Bounced light | 1, 2 or 4 rays a pixel, one bounce, then the stand-in | 2 rays a pixel, up to 8 bounces, a sun ray and a lamp ray at each |
| Reflections | as `F4RHI_RTREFLECT` says (off by default) | one ray a pixel on glossy surfaces, hits lit by paths as well |

At each surface a path collects the surface's own glow, the sun and one lamp drawn by weight, each with a shadow ray, and
goes on in a cosine-distributed direction. A path that can bring little more ends by chance and the others count for it
(Russian roulette), so the mean stays right. Since 2026-12-30 this holds for bounce 2 of the bounced light as well
(`F4RHI_PATH_GO`, 3): it is traced with three times the chance of the hit's own colour, at least one in four. Reflected paths
always make it. A ray that leaves the scene takes the game's ambient. The bounced
light does not depend on what the camera sees and follows a lamp switched on or off at once, but for the averaging of
rare samples (section 3).

Two other menu rows meet it. "Reflections" on Lite keeps its cheap profile, one ray per 4 x 4 pixels on metal only. On Metal
(`F4RHI_RTREFLECT=metal`, since the merge of upstream 1.3) it is widened to all glossy surfaces, as with On. The indoor
light bounces (`F4RHI_GI_INDOORS`) and the radiance cache have no effect while path tracing is on: the bounces are traced.

## 2. What it is not

- The first surface comes from the game's G-buffer, not from a camera ray.
- Surfaces met by a path scatter light evenly: the ray tracing scene holds one colour a texture and no roughness, so there
  are no caustics and no mirror seen in a mirror.
- A reflection ray that hits something on screen takes last frame's finished picture there.
- Very bright samples are limited: `g_giClamp` 8 for bounced light, luminance 16 for reflections. That loses a little light
  close to strong lamps.
- Fog, smoke, water and glass are drawn as before.

## 3. Rare light in the reflections (`F4RHI_RTREFLECT_RARE`, default 1)

With reflections on, soft dots flickered on dark metal and wood in Vault 88. One reflection ray in some hundreds meets a
lamp's surroundings and is thousands of times brighter than its neighbours. The game's bloom runs before Ray Reconstruction
and turns each such pixel into a disc of about 25 pixels, at another place every frame. This is the same fault as that of the
bounced light (`F4RHI_RR_GIRARE`, `CHANGES.md` 3.10) and probably cause 3 of the specks for which the lite profile was
shelved (3.7).

What is done, in `rt_reflect.hlsl` ("rare light"):

1. What a sample has above four times the mean of its 5 x 5 neighbours is cut off. The mean leaves out the brightest ones.
2. The cut parts are accumulated by themselves over up to 128 frames, without a colour clamp.
3. They are smoothed over the surface: six steps, eight neighbours each, no further than the reflection's own blur.
4. They are added back. After a turn they fade in as frames are gathered, sooner where hits are frequent.

It works in front of Ray Reconstruction and in front of the pass's own denoiser, but not with the lite profile or NRD. It
also applies to `F4RHI_RTREFLECT=1` without path tracing.

| Offline, dark room with one small lamp | without | with |
|---|---|---|
| Pixels over ten times their surroundings, one raw frame of 443,613 | 2,711 | 0 |
| The same at half resolution | 1,944 | 0 |
| Mean light against the raw trace | | within 1.4 % |
| Own denoiser: mean light against the raw trace | 26 % off | 2.6 % off |

The price: a sheen that comes from a small lamp on a dark surface builds up over about 0.4 s after a fast turn (about 1 s at
40 frames a second in Mass Fusion). Without it that sheen was there at once, as flickering dots.

## 4. Speed

Average frame time at 3024 x 1898, HDR10, RTX 4090, camera still, no frame cap. One run a view; single views vary by some
tenths of a millisecond.

| View, DLSS Quality with Ray Reconstruction | Standard | Ultra | Path tracing |
|---|---|---|---|
| Vault 88, dark corner (242) | 7.2 ms | 10.3 ms | 12.3 ms |
| Vault 88 (152) | 7.2 ms | 10.7 ms | 13.7 ms |
| Vault 111, cryo room | 7.8 ms | 12.1 ms | 15.2 ms |
| Mass Fusion lobby | 10.0 ms | 18.4 ms | 23.8 ms |
| Dugout Inn | 6.7 ms | 8.7 ms | 10.8 ms |
| Sanctuary, noon | 8.1 ms | 11.9 ms | 12.6 ms |

Without Ray Reconstruction (`F4RHI_DLSS_RR=0`) the bounced light is traced on a half grid: Vault 88 goes from 6.0 to
8.8 ms, Vault 111 from 6.0 to 10.3 ms.

The table is from 2026-12-29. Faster since 2026-12-30, median frame time in the same kind of view, one run each, the build before
against the one after:

| View, path tracing, DLSS Quality with Ray Reconstruction | Before | After |
|---|---|---|
| Diamond City | 22.5 ms | 18.0 ms |
| Concord museum | 20.9 ms | 14.4 ms |
| Sanctuary, noon | 12.8 ms | 11.4 ms |
| Cambridge plaza, night | 14.7 ms | 12.4 ms |

- An earlier run of the build before had 22.3, 19.9, 11.9 and 14.3 ms, so differences under about 1 ms are not certain.
- Most of it is the second bounce traced by chance (`F4RHI_PATH_GO`: 2.9 ms in Diamond City, 2.1 in the museum, 0.9 at West Everett)
  and the top-level structure built for quick rays (`F4RHI_TOPLEVEL`).
- The trace shaders without what path tracing never uses (`F4RHI_LEANTRACE`) bring 0.15 to 0.2 ms, in Diamond City nothing.
- One path a pixel in place of two would save 1.0 to 1.9 ms more. It was left at two: fine detail on a dim lamp-lit wall in
  Diamond City then changes twice as much between pictures (2.0 % against 0.9 %).

GPU time of the indirect pass alone, offline at 3840 x 2160, for 1 and 8 bounces (before that): two rooms 1.16 and 1.54 ms, an interior with 64
lamps 1.31 and 2.65 ms, a street 1.75 and 3.36 ms.

## 5. What was checked

- **Against theory:** in a closed box that gives off 0.2 and reflects 0.8, n bounces must give 1 - 0.8^n. They do, for 1 to 32.
- **Against a reference:** two rooms joined by a doorway, 1 to 8 bounces, compared with a separate path tracer that shares no
  code with this one: mean light 0.9995 to 1.0006 of it, with ReSTIR 0.9885 to 0.9988.
- **The second bounce by chance:** with most second bounces left out the mean light is 1.0000 to 1.0001 of that with all of them.
- **No leaks:** with the door shut the sealed room gets exactly nothing. With the lamp off the raw trace is dark in the next frame.
- **In the game:** the six views above, at rest and after sudden turns; three of them also with a slow turn. No invalid
  numbers in the dumped pictures. Vault 111 gains most (floor, pods and tanks reflect); the Dugout Inn looks almost the same as Standard.
- **In the menu:** Standard, High, Ultra, Path tracing and back, applied while the game runs and still set after reopening.

Not checked: long sessions, combat, weather, cards other than the RTX 4090, FSR and XeSS together with path tracing.

## 6. Switches for tests

| Switch | Values | Meaning |
|---|---|---|
| `F4RHI_PATH_BOUNCES` | 1 to 32 | Most bounces of a path, whatever the step says; 1 is no path tracing |
| `F4RHI_PATH_GO` | 0 to 100 | The second bounce's chance is this times the hit's colour, at least 1/4 (3); 0: always traced |
| `F4RHI_LEANTRACE` | 0 / 1 | 0: the full builds of the two trace shaders in place of the ones built for path tracing alone (`RT_LEAN`); the same picture |
| `F4RHI_PATH_REFLECT` | 0 / 1 | 0: path tracing leaves the reflections as `F4RHI_RTREFLECT` says |
| `F4RHI_PATH_GAIN` | 0 to 4 | Factor on the light of the second and later bounces (1); read once at the start |
| `F4RHI_RTREFLECT_RARE` | 0 / 1 | 0: rare bright reflection samples stay as they are |
| `F4RHI_GI_SPP`, `F4RHI_LIGHTSHADOWS_SPP` | 1 to 16, 1 to 4 | Rays a pixel, whatever the step says |

`F4RHI_PATH` and `F4RHI_PATH_*` other than these belong to the recorded walk (`CHANGES.md` 3.15), not to path tracing.

Offline: `rhi\rt\test\build.ps1`, then `rhi\out\rt\rt_test.exe <folder>` (`RT_PATH_ONLY=1`: the path part alone);
`rhi\rt\test\build_refl.ps1`, then `rhi\out\rt\refl_test.exe <folder>` (`REFL_RARE_ONLY=1`: check 14 alone).
