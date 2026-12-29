# ReSTIR GI: the indirect pass with reservoirs (check R10)

Branch `w3-restirgi`, 2026-12-24. Built and tested outside the game (`rhi\rt\test`); wired into `f4rhi.dll` behind
`F4RHI_GI=restir`; **not run in the game**. Default behaviour is unchanged: without the switch none of this code runs.

Files (all new): `rhi\rt\rt_restir_gi.h`, `rt_restir_gi.cpp` (class `rtp::RestirGi`), `rt_restir_gi.hlsl` (four compute
shaders), `rhi\rt\test\restir_test.inl`, `restir_test.hlsl`. Hunks in existing files are listed in section 9.

## 1. What it is

The old pass (`rtp::Passes::Gi`, `rt_gi.hlsl`) sends one cosine-weighted ray a half-resolution pixel a frame, shades
the hit, and leaves everything else to the denoiser. The new pass sends the same ray and shades the hit with the
same function (`Shade()` of `rt_gi.hlsl`: sun, light grid, emissive, colour table, last frame's light for further
bounces), but each pixel keeps the best sample it has seen in a reservoir and shares it:

| pass | what it does |
|---|---|
| `rg_prep` | the game's depth, normal and motion targets to the trace grid: normal, distance, where the pixel was last frame |
| `rg_sample` | last frame's reservoir along the motion vector; one new sample merged into it, or (every second traced frame) a validation of the stored sample |
| `rg_spatial` | 3 neighbours' reservoirs merged with the Jacobian; one visibility ray for a sample taken from a neighbour; the pixel's light |
| denoiser | `rt_denoise.hlsl` unchanged (temporal + 3 a-trous), or whatever is plugged in (section 5) |
| `rg_upsample` | trace grid to the rendered rectangle, weighted by plane and normal |

A reservoir is 32 bytes a pixel in three textures: sample position relative to the camera (or the sky direction) and
weight W; outgoing radiance and sample count M; normal (2 x 12 bits), age (7 bits), a sky bit, and the 32-bit seed of
the random numbers its light was worked out with.

Details that matter (each one was a measured defect before it was fixed; the comments in the shader say the same):

- **Target function** `luma(Lo) x cos`; new samples are cosine-distributed, so their weight is `luma x pi`.
- **Temporal reuse takes the nearest of the four reservoirs** around the reprojected position when it passes the
  distance and normal tests, one of the others at random only when it fails. Picking by bilinear weight copies some
  reservoirs to several pixels; under jitter or motion that raised the denoised error by a third (0.019 to 0.026).
- **History cap M = 6.** A long history (20) makes consecutive frames the same sample, which the temporal denoiser
  then cannot average: with 20 the street scene came out worse than the old pass (0.029 against 0.020), with 6 better.
- **Spatial reuse**: neighbours within 1.5 % of the trace grid's height (16 pixels at 1920 x 1080), same plane and
  normal within 37 degrees; Jacobian `(cos_x / cos_q) x (d_q^2 / d_x^2)`, neighbours beyond a factor 10 skipped; the
  merged weight is divided by the count of those reservoirs in whose hemisphere the chosen sample lies. Pixels with
  under 4 samples of history (just uncovered) try twice as many neighbours.
- **Visibility ray** to a sample taken from a neighbour. If it is blocked the pixel shows its own reservoir instead
  (`occludedFallback`; slightly bright in theory, measured 0.99 of the reference in corners, and less noise than
  showing nothing).
- **Validation** re-traces the stored sample from the pixel. Whatever the ray finds replaces the stored point and
  light, **with W and M kept** (the reservoir chose a direction; W is one over that direction's chance). The light is
  worked out **with the sample's own random numbers** (the stored seed). Three variants that look right were tried and
  are wrong: fresh random numbers with W kept loses light (interior at 0.80 of the reference); restarting the
  reservoir from the new hit with a cosine sample's weight brightens (the direction was chosen for the vanished
  light); dropping the reservoir brightens too (the survivors are those that held another light, with weights that
  stand for all of it - a room got brighter for 20 frames when its door shut).
- One loop with one ray and one `Shade()` serves both new samples and validation. Two copies of them cost 40 % more
  of the pass (a wave of pixels pays for both branches).

## 2. Trace resolution

Half the rendered rectangle in each direction (1920 x 1080 for a 3840 x 2160 picture; 1280 x 720 under DLSS quality),
as the old pass. Reasons: `Shade()` reads last frame's indirect light at half resolution for the further bounces, so
only ratio 2 keeps them; the light is diffuse and the upsample follows the full-resolution geometry; at full
resolution the pass would cost about four times as much, far over 1.5 ms. A quarter-resolution grid was not built:
the ray share of the pass is already under half (section 3), so it would save little and cost contact detail.

For fewer rays there is `rate` (2 or 4): a pixel traces every second or fourth frame, reservoirs standing in between.
The stagger is over the 8 x 8 thread groups, not single pixels: a pixel checkerboard saved 8 % of the pass, whole
groups save the expected share.

## 3. Results (`rhi\rt\test`, RTX 5090, 3840 x 2160 output, trace grid 1920 x 1080)

Error = sum of absolute luma differences over the reference's sum; reference = 2048 rays a pixel with the old pass's
trace, every light sampled, no denoiser (two 256-ray references differ by 0.03 to 0.05, so 256 is not enough to
compare at this level). Both passes one ray a traced pixel a frame, same denoiser code. The card was shared with the
running game during these runs; times are each pass's least over 40 frames and move by about 0.1 ms between runs.

**Still camera, one bounce** (old / ReSTIR / ReSTIR tracing every second frame):

| scene | before the denoiser | denoised, frame 1 | frame 4 | frame 16 | frame 64 | frame-to-frame change |
|---|---|---|---|---|---|---|
| open box (sun, sky, lamp, glowing box) | 0.786 / 0.113 | 0.087 / 0.040 / 0.041 | 0.035 / 0.029 / 0.033 | 0.017 / 0.020 / 0.023 | 0.022 / 0.013 / 0.017 | 0.0013 / 0.0013 |
| interior (lamp, glow, daylight through a doorway) | 0.886 / 0.155 | 0.135 / 0.059 / 0.058 | 0.075 / 0.041 / 0.047 | 0.038 / 0.028 / 0.034 | 0.036 / 0.016 / 0.023 | 0.0023 / 0.0018 |
| interior, 512 lamps | 1.044 / 0.177 | | | | 0.054 / 0.025 | |
| street (1.3 million triangles, 64 lamps, sun) | 0.773 / 0.121 | | | | 0.020 / 0.016 / 0.019 | |

The old pass with two rays a pixel reaches 0.016 (box) and 0.025 (interior) after 64 frames: ReSTIR with one ray is
level with or better than the old pass with two.

**Other cases**

| case | old | ReSTIR |
|---|---|---|
| moving camera, 64 frames, error at the last view | 0.025 | 0.018 (6.5 of 7 samples of history kept) |
| no history (a cut; an uncovered pixel), interior, frames 1 / 2 / 4 / 8 | 0.135 / 0.083 / 0.075 / 0.051 | 0.059 / 0.045 / 0.041 / 0.034 |
| render scale 0.667 in the corner of the targets | 0.023 | 0.014; with jitter 0.014; with jitter the pass is not told about 0.015 |
| darkest quarter of the picture (corners, creases), share of the reference | 0.970 box, 0.961 interior | 0.990, 0.987 |
| white furnace, every bounce: mean, maximum (sky = 1) | 0.519 | 0.532, 0.900 |

**GPU time of the whole indirect pass, 3840 x 2160**

| scene | old, 1 ray | old, 2 rays | ReSTIR | ReSTIR, a ray every 2nd frame |
|---|---|---|---|---|
| open box (9 objects) | 1.03 ms | 1.20 | 1.16 | 1.05 |
| interior, 64 lamps | 1.16 | 1.50 | 1.32 | 1.14 |
| street, 1.3 million triangles | 1.45 | 2.08 | 1.68 | 1.36 |

ReSTIR's passes in the street: prep 0.02, sample 0.81, spatial 0.29, temporal 0.11, three a-trous 0.35, upsample 0.10.

Against the target (whole pass within 1.5 ms at 3840 x 2160, noise no worse than today's):

- At one ray a frame the pass costs 12 to 16 % more than the old one and is within 1.5 ms in the two light scenes
  but **not in the heavy one (1.68 ms)**. Its error after the denoiser is 0.44 to 0.79 of the old pass's, its first
  frames after a cut under half.
- Tracing every second frame (`F4RHI_GI_RESTIR_RATE=2`) it is within 1.5 ms in all three (1.05 to 1.36 ms, at or
  under the old pass's cost) with error 0.64 to 0.94 of the old pass's.
- The old pass's time here is the offline test's; in the game the same figures have not been taken.
- On an RTX 4090 (29 December 2026, nothing else on the card): old pass 1.06 / 1.23 / 1.65 ms, ReSTIR 1.31 / 1.50 / 1.93,
  every second frame 1.25 / 1.35 / 1.59 (box / interior / street). The 1.5 ms target was set on an RTX 5090, so the test holds
  a 4090 to its own limits (1.65 and 1.75 ms: what it takes and about a tenth) and judges no time on other cards.

## 4. Failure modes, each with its test

| failure | test | result |
|---|---|---|
| light through a thin wall, by the ray | a lamp six times the room's behind an 8-unit wall | 0.7 % of the room's light differs with the lamp on, as much as two runs without it differ (0.6 %); the wall's room side at 0.988 of the reference |
| light round a thin wall, by spatial reuse | a wall seen end-on with a strong lamp on one side: both sides, floor and ceiling in one picture | dark side at 0.953 of the reference with the visibility ray, **1.103 without it** (old pass 0.970) |
| a lamp switched off, one bounce | share of its light left after 1 / 2 / 4 / 8 / 16 frames | 0.69 / 0.12 / 0.046 / 0.018 / 0.007 (old 0.105 / 0.043 / 0.018 / 0.012 / 0.006); without validation 0.99 / 0.91 / 0.69 / 0.39 / 0.13 |
| a door shut on daylight, one bounce | the same | 0.60 / 0.43 / 0.27 / 0.15 / 0.065 (old 0.38 / 0.27 / 0.15 / 0.077 / 0.024); without validation 0.67 / 0.63 / 0.53 / 0.37 / 0.17 |
| the same two with every bounce | the same, after 8 / 16 / 32 frames | lamp 0.18 / 0.060 / 0.019 (old 0.15 / 0.044 / 0.014); door 0.49 / 0.32 / 0.16 (old 0.39 / 0.23 / 0.10) |
| corners going dark | darkest quarter of the reference | 0.990; without the Jacobian 0.992, counting every neighbour 0.990, without spatial reuse 0.980 (in these scenes the two corrections change little; they are kept because they are what the estimator needs) |
| disocclusion noise | no history, and the moving camera | section 3 |
| camera cut, scale change | history dropped on a change of rectangle, a jump of 1500 units, a turn past 72 degrees | checked; 0.99 samples a pixel afterwards |

Two honest readings of the light-change rows. Before the denoiser the reservoirs forget a shut door in two frames
(the light is back at its settled value on frame 2); what the table shows is mostly the denoiser's 12-frame history.
And the pass is **one to two frames slower than the old one to react**, because half the pixels validate on any
frame, and slower still for further bounces (stored samples carry last frame's light for the bounces after the first,
refreshed a validation at a time). `F4RHI_GI_RESTIR_DENOISE_HISTORY=8` shortens the first at the price of frame-to-frame
change equal to the old pass's.

## 5. Render scale, jitter, denoiser interface

- Every read of the game's depth, normal and motion targets is in `GBuffer()` in `rt_restir_gi.hlsl`, which takes
  the rendered rectangle (`RestirCb`: size in pixels, share of the targets, this and last frame's jitter, motion
  scale). `Frame::c.size` is the rectangle, as for `rtp::Passes`. The trace grid, the reservoirs and the denoiser
  work in the rectangle's corner of their textures; nothing is reallocated when the scale changes.
- Jitter convention (`RestirView::jitter`): pixels of the rectangle, x right, y down; a point the unjittered
  matrices put at `c` was drawn at `c + jitter`. Motion vectors: previous minus current position in fractions of the
  rectangle (`motionScale`, `motionInTargetUv` for other conventions).
- The denoiser runs on the trace grid as if it were a whole frame: a second constants block maps trace pixels to
  rays (jitter included) and the class's own motion texture gives exact reprojection, so `rt_denoise.hlsl` is used
  unchanged.
- **Another denoiser**: set `RestirGi::denoiser`. It is called between the reservoir passes and the upsample with
  `RestirDenoise { noisy, dest, width, height, ratio, reset }`: `noisy` is RGBA16F on the trace grid, rgb = radiance
  without the surface's colour, a = distance to the sample (0: sky) - the contract of `rtnrd::RadianceArgs::diffuse`
  in `rt_nrd.h` on the NRD branch. For NRD: no pre-pass blur (the input is already resampled). The `nrd` branch's flag
  `RT_FLAG_OCCLUDER_DIST` (a miss reports a far distance instead of 0) is honoured.

## 6. Switches

`F4RHI_GI=restir` (or `F4RHI_GI=1` with `F4RHI_GI_RESTIR=1`) selects the pass. Everything else of `F4RHI_GI=1` is as
it was: the same scene, lights, colour table, composite, and `F4RHI_GI_*` tuning switches, `F4RHI_GI_SPP`,
`F4RHI_RTDENOISE`. If `RestirGi::Init` fails the log says so and the old pass runs.

| variable | default | meaning |
|---|---|---|
| `F4RHI_GI_RESTIR_TEMPORAL` | 1 | 0: no reuse of last frame's reservoirs |
| `F4RHI_GI_RESTIR_SPATIAL` | 1 | 0: no reuse of neighbours |
| `F4RHI_GI_RESTIR_VALIDATE` | 2 | 0: no validation; n: every n-th traced frame of a pixel is a validation |
| `F4RHI_GI_RESTIR_VISIBILITY` | 1 | 0: no visibility ray for neighbours' samples |
| `F4RHI_GI_RESTIR_RATE` | 1 | 2 or 4: a pixel traces every 2nd or 4th frame |
| `F4RHI_GI_RESTIR_NEIGHBOURS` | 3 | neighbours tried a pixel (0 to 8) |
| `F4RHI_GI_RESTIR_HISTORY` | 6 | most samples last frame's reservoir stands for |
| `F4RHI_GI_RESTIR_DENOISE_HISTORY` | 12 | frames the denoiser accumulates |
| `F4RHI_GI_RESTIR_DEBUG` | 0 | 1 reservoir weight (grey), 2 sample age (blue new to red 32 frames), 3 sample count, 4 neighbour sample used (green) or blocked (red). Use with `F4RHI_GI_DEBUG=1` |

With temporal and spatial both 0 the pass is the old pass's one ray (test: 0.784 against 0.786 before the denoiser).

## 7. In the game (not done; 3840 x 2160)

    & devtools\native_run.ps1 -Env @{ F4RHI_GI = 'restir' }
    & devtools\native_run.ps1 -Env @{ F4RHI_GI = '1' }                                   # the old pass, same place, for comparison
    & devtools\native_run.ps1 -Env @{ F4RHI_GI = 'restir'; F4RHI_GI_RESTIR_RATE = '2' }  # the cheaper setting
    & devtools\native_run.ps1 -Env @{ F4RHI_GI = 'restir'; F4RHI_DLSS = 'quality' }      # render scale 0.667 with jitter
    & devtools\native_run.ps1 -Env @{ F4RHI_GI = 'restir'; F4RHI_GI_DEBUG = '1'; F4RHI_GI_RESTIR_DEBUG = '2' }   # sample age

with the game set to 3840 x 2160 and `F4RHI_MODE=native` as the script sets it. Log: "rt passes: ReSTIR GI ready:
trace grid 1/2, N MB of textures; ..." once, after "rt passes: ready at 3840x2160".

Only the game can show:

1. That the picture is right at all: the class takes the same `rtp::Frame` the old pass takes, but nothing of it has
   met the game's depth, normals and motion vectors.
2. Noise and lag on real content: interiors lit by many lamps (`DmndValentines01`), daylight through a roof
   (`ConcordMuseum01`), walking and turning, an actor passing a lamp, a door.
3. Jitter. `f4rhi.cpp` passes zero jitter: whether the matrix it unprojects with is the jittered one has not been
   seen in the game. The test puts the cost of not telling at 0.015 against 0.014; if the picture under
   `F4RHI_DLSS=quality` shimmers more than at native, this is the first suspect (`RestirView::jitter`).
4. Moving objects: reprojection follows the game's motion vectors; an object that moves under a still pixel is caught
   only by validation and the distance test.
5. GPU time in the game's scene (thousands of instances, cut-outs with any-hit work) against the old pass.
6. `F4RHI_GI_DEBUG=1` showed nothing in the game with the old pass (R10 note of 2026-12-24); the ReSTIR debug views
   go through the same path and need that fixed first.

## 8. Limits

- Diffuse only, one stored sample a pixel, half resolution.
- Slower than the old pass to react to a light change by one to two frames, more for further bounces (section 4).
- In an easy, evenly lit scene the gain is small (street: 0.016 against 0.020) and at one ray a frame the pass costs
  more than the old one; the gain is in hard light (few bright sources, many lamps) and after cuts and disocclusion.
- About 0.35 GB of textures at 3840 x 2160 beside those of `rtp::Passes` (the Init log line gives the figure). The
  old pass's indirect textures stay allocated when ReSTIR is selected; freeing them means touching `rtp::Passes`.
- The denoiser's light-change test assumes independent pixels; reservoir output is not, which is part of why the
  denoised picture trails the reservoirs.
- `ratio` other than 2 works (tested through the render-scale path) but loses the further bounces.
- The RTXDI SDK in `<toolchain folder>\rtxdi` was not used; nothing of it is referenced.

## 9. Hunks in existing files

- `rhi\f4rhi.cpp`: (1) one `#include`; (2) `RtNextRestir()` added and `RtNextFlags()` bit 1 also set by it;
  (3) two members in `struct RtNext`; (4) the Init block in `RtNextRun` after the passes' material textures;
  (5), (6) `rn.restir.ResetHistory()` beside both `rn.passes.ResetHistory()`; (7) `passes.Gi` skipped and
  `restir.Render` called after `passes.End` when selected; (8) the result copy takes `restir.Result()`.
- `rhi\build.ps1`: four shader entries in the rt loop; `rt\rt_restir_gi.cpp` on the DLL's compile line.
- `rhi\rt\test\build.ps1`: five shader entries; `rt_restir_gi.cpp` on the compile line.
- `rhi\rt\test\rt_test.cpp`: a forward declaration; `RestirSceneObjects()` after `BuildInterior()`; the `#include` of
  `restir_test.inl`; `RestirInit()`; `RestirMaterials(...)`; `RestirTiming` and `RT_RESTIR_ONLY` in the `-time` /
  early-exit lines; `RestirTests(cam, out)` before the final timing.
- `rt_gi.hlsl`, `rt_denoise.hlsl`, `rt_common.hlsli`, `rt_passes.h`, `rt_passes.cpp`: **not touched**.

Merge notes: `rtscale` edits the existing pass files and `rtp::Passes` plumbing, none of which this branch changes;
the only shared file both are likely to touch is `f4rhi.cpp` around `RtNextRun` (hunks 4 to 8 above). `nrd`: plug
`rtnrd` into `RestirGi::denoiser` (section 5); its `Passes::Restore` is not needed here (`RestirGi` binds its own heap
and root signature again after the hook returns).

## As merged (branch `integ3`)

`docs\port\integration_w3.md` section 10 lists what changed at the merge: the jitter is told (`RestirView::jitter` =
`rtp::Constants::jitter`, with `clipHasJitter` because the constants' `clipToWorld` has the jitter in), so the
"jitter left at zero" notes above no longer describe f4rhi; NRD denoises the reservoirs' light when
`F4RHI_RTDENOISE=nrd` is running; only the selected indirect pass's textures are made; the constant slot is 768 bytes.
