# Ray-traced reflections (check R12)

Written 2026-12-24 on branch `w3-refl` (worktree `<worktrees>\refl`, from `266a88cc`). Marks: **M** measured here
(offline, RTX 5090, `rhi\rt\test\build_refl.ps1 -Run`), **S** read from the source or the earlier documents,
**I** inferred. Sections 1 to 7 were written before anything was run in the game. **What is used today is section 9**
(`F4RHI_RTREFLECT=metal`, 2026-12-28): metal alone, a ray for one of its pixels in four, handed raw to Ray Reconstruction.

Since 2026-12-29 path tracing (`F4RHI_RTQUALITY=path`, `rt_path.md`) runs this pass at one ray a pixel, and rare bright
samples are averaged apart (`F4RHI_RTREFLECT_RARE`, `rt_path.md` section 3). That was run in the game.

## Summary

- `F4RHI_RTREFLECT=1` (default off) traces one reflection ray for every 2 x 2 rendered pixels from surfaces the
  G-buffer calls glossy, filters the result over time and space, and adds it to the game's specular light in place
  of the game's cube-map term. No game shader is changed.
- A hit the camera can see takes its colour from **last frame's lit picture** (textures, the game's own lights and
  shadows, fog, all for free). A hit the camera cannot see is lit by the pass from a per-object record: **one colour
  per texture, no texture detail, no normal maps, no fog**. A miss takes the sky from the picture if it is in the
  picture, else the game's directional ambient (the game's sky is not available as a cube map yet).
- **GPU cost (M)**, whole pass, 3840x2160 targets, test scene with 20,000 instances, eight runs on a GPU that other
  work was sharing (single passes vary by +-0.1 ms from run to run):

  | case | glossy share of the picture | whole pass |
  |---|---|---|
  | native 4K, half-resolution tracing (default) | 23.5 % | 0.60 to 0.99 ms |
  | native 4K, floor filling more of the view | 36 % | 0.69 to 1.05 ms |
  | native 4K, **every** pixel traced (gloss threshold 0, no sky) | 100 % | 1.71 to 2.07 ms |
  | DLSS quality (2560x1440 rendered), default | 23.5 % | 0.23 to 0.65 ms |
  | DLSS quality, every pixel traced | 100 % | 0.72 to 0.79 ms |
  | native 4K, one ray a pixel (`F4RHI_RTREFLECT_RES=1`) | 23.5 % | 2.2 to 3.6 ms |
  | DLSS quality, one ray a pixel | 23.5 % | 0.71 to 1.33 ms |

  So the 1 ms target is met at DLSS quality in every case, and at native 4K while no more than about a third of the
  picture is glossy; a native-4K view that is glossy everywhere costs about 2 ms. **What sets the cost is the
  filter and the upsample, not the rays**: the trace itself is 0.10 to 0.16 ms for 490,000 rays (0.09 to 0.15 at
  DLSS quality), the three filter passes together 0.3 to 0.5 ms, the full-resolution resolve 0.15 to 0.33 ms.
  Without the filter the whole pass at DLSS quality was 0.07 to 0.17 ms in three of four runs. What the game's scene
  does to the trace time (more geometry behind each ray, alpha-tested leaves) only the game can show.
- Memory (M): 190 MB of the pass's own textures at 3840x2160 with half-resolution tracing, 570 MB with one ray a pixel,
  plus three target-sized copies of the game's targets (material, cube-map, scene colour) and one result texture.

## 1. What the G-buffer says about gloss (S, `lighting_ggx.md` 2.2 and 9)

| target | what the pass reads |
|---|---|
| 30 (R8G8B8A8) | x = gloss g, y = specular strength s, w = material id (1/255: hair, whose x and y hold a direction) |
| 29 | y = cube-map index / 255 (0: the material has no cube map), z = sqrt(0.02 x the material's cube-map scale) |
| 27 | view-space normal; 32 motion vectors (previous uv - current uv, unjittered); depth target 1 |
| 1 | the lit scene, linear, before tone mapping (copied after the forward and refraction passes) |

The game's own reflection is one line of its composite: `cube x w x envScale x diffuse light`, with
`w = 3 s min(1, sqrt(saturate(g - 0.3)))` and `envScale = 50 x (target 29 z)^2`, only where the material names a cube
map. It has no Fresnel term, it is zero below gloss 0.3, and it is multiplied by the diffuse light as a stand-in for
occlusion. The cube is the cell's or the material's static picture, which is what the trace replaces.

Gloss becomes a lobe the way the GGX replacement shaders map it: exponent `2^(10 g + 1)`, GGX
`alpha = max(sqrt(2 / (exponent + 2)), 0.03)`. g = 0.3 gives alpha 0.33, 0.5 gives 0.17, 1 gives 0.031. **Even
gloss 1 is not a perfect mirror**: at alpha 0.031 a reflection of something 600 units away is blurred over tens of
pixels at 4K, and about 3 % of the lobe (GGX has a long tail) lands well away from the mirror direction. The test
reproduces both against its reference; it is the material model, not the filter.

## 2. Design, as built

Files: `rhi\rt\rt_reflect.hlsl` (four compute shaders, inline ray queries, cs_6_5), `rt_reflect.h/.cpp`
(`rtp::Reflections`), `rt_gbuf.hlsli` (every G-buffer read and write goes through it: rendered rectangle, jitter,
depth range, first-person depth), `rt_reflect_weight.hlsli` (what a surface reflects), `rt_reflect_game.inl` (the
game side, included by `f4rhi.cpp`), `rhi\rt\test\refl_test.*` and `build_refl.ps1` (the test).

`rtp::Reflections` stands beside `rtp::Passes` and shares only the scene (`rtp::Frame`) and `rt_common.hlsli` with
it: its own root signature, descriptor heap, constants and textures. That was chosen over adding passes to
`rtp::Passes` because five other branches were changing `rt_passes.*` at the same time; it costs a second blue-noise
texture and nothing else.

1. **trace** (half resolution by default). A pixel is traced if gloss >= threshold (0.3), strength >= 0.02, it is
   not hair, not sky and not first-person geometry. One direction from the GGX distribution of visible normals
   (Heitz 2018), alpha capped at 0.35. Ray length 16,384 units. Then, in this order:
   - hit, and the camera sees that point this frame (it projects into the rendered rectangle, the depth buffer
     holds that very point there, and the surface there faces the same way): **last frame's lit colour**, fetched
     through that pixel's motion vector with both frames' jitter taken out;
   - hit otherwise: lit by the pass as the indirect-light pass lights its hits (object colour from the colour
     table x (ambient + sun through a shadow ray + local lights through the light grid) + what the surface gives off);
   - miss, and the sky (or a surface further than 4,096 units) is in the picture in that direction: last frame's
     colour there;
   - miss otherwise: a sky cube map if one is supplied (slot built and tested; the game side supplies none yet),
     else the game's directional ambient in that direction.
   One sample is clamped to luminance 16 (a ray into the sun's image would otherwise take the whole history to fade).
2. **temporal**. History is looked up at the **image of the reflected point** for surfaces smoother than alpha 0.2
   (the reflection of a far object does not move with the surface under a moving camera), falling back to the
   surface's own motion vector; taps are accepted on normal, lobe width and plane / depth. Up to 24 frames (17 for
   the smoothest surfaces). Two guards against ghosts: the history colour is clamped to the 3 x 3 neighbourhood
   (tight for smooth, loose for rough), and the history is cut when the **hit distance** it was built from lies
   outside what the neighbourhood's rays now return (what the clamp of a rough surface lets through).
3. **spatial filter**, three a-trous passes whose reach is the lobe's own blur at that pixel (alpha x hit distance
   over total distance, in pixels, capped at 12 traced pixels), so a sharp reflection is not blurred and a rough one
   is; edge-stopped on plane, normal, lobe width and luminance against the measured variance.
4. **resolve** to the game's resolution (bilateral 2 x 2), multiplied by what the surface reflects of it.

The denoiser sits behind one hook (`Reflections::external`): it is handed radiance + hit distance, normal + alpha
and a destination on the traced grid, which is what NRD's specular denoiser takes; `F4RHI_RTREFLECT_DENOISE=0`
shows the raw trace.

### Composition (no game shader changed)

Run from `F4RHI_Ambient` stage 1, while the game's light targets are being filled:

- specular light target (34) `+=` traced radiance x weight x coverage;
- cube-map target (29), blue channel only, `*= sqrt(1 - coverage)`: the composite squares it, so the game's own
  cube-map term fades by exactly the share the trace took over, and stays where nothing was traced (below the
  threshold, first-person geometry, hair).

Weight = `max(F0 x A + F90 x B, saturate(the game's own cube weight x ENVGAIN))`, A and B the usual environment
split for the lobe and view angle; F0 = 0.2 s; F90 = s for the game's lighting, `saturate(50 F0)` with `F4RHI_GGX`.
Coverage rises from 0 to 1 over 0.1 of gloss above the threshold, so the hand-over is not a line across a surface.

### What matches the game's look and what changes

- **Matches**: which surfaces reflect strongly (the game's own cube weight is the floor of the traced weight on
  cube-mapped materials); surfaces below gloss 0.3 are untouched; the specular highlights of lights are untouched.
- **Changes on purpose**: the reflection shows the actual surroundings instead of a static cube; it is occluded by
  geometry instead of being scaled by diffuse light; it follows a lobe (blur grows with distance and roughness).
- **Changes that are a decision to make in the game**: glossy surfaces *without* a cube map now reflect by Fresnel
  (a few percent head on, more at grazing angles), where the game shows nothing. `F4RHI_RTREFLECT_ENVONLY=1` traces
  only where the game has a cube map, which is the closest to the original look. The traced term is not multiplied
  by the diffuse light, so a cube-mapped surface in shadow reflects more than in the game.
- **Left as it is**: the game's ambient specular (`ambient(R) x 0.25 x (1 - n.v)^(3 - g) x s`) still adds to the
  traced reflection; it is small and removing it needs the ambient's scratch-target path.

## 3. Switches

| switch | default | what |
|---|---|---|
| `F4RHI_RTREFLECT` | 0 | 1: on; `lite`: the cheap profile of section 8 (other defaults for the switches below, nothing else); `metal`: section 9 |
| `F4RHI_RTREFLECT_RAYS` | 1 | with `metal` under Ray Reconstruction, live: 1 a ray for every pixel, 2 / 4 one pixel in 2 / 4 (section 9) |
| `F4RHI_RTREFLECT_LIMIT` | 2 with `_RAYS=4`, else 0 | a ray is at most so many times as bright as the brightest traced pixel around it; 0: no limit |
| `F4RHI_RTREFLECT_HIT` | 1 | 0: Ray Reconstruction is not told how far the rays went (tests) |
| `F4RHI_RTREFLECT_GLOSS` | 0.3 | gloss below which a surface is left to the game (0.7: polished surfaces only) |
| `F4RHI_RTREFLECT_RES` | 2 (lite 4) | 2: one ray per 2 x 2 rendered pixels; 1: one a pixel; 4: one per 4 x 4 |
| `F4RHI_RTREFLECT_MISSKEEP` | 0 (lite 1) | 1: a ray that meets nothing in reach, in a direction the picture does not show, leaves the game's cube-map term its share |
| `F4RHI_RTREFLECT_MAXDIST` | 0 (lite 8192) | surfaces further from the camera are left to the game (0: no limit) |
| `F4RHI_RTREFLECT_RRRAW` | 1 (lite 0) | under Ray Reconstruction: 1 the raw trace is handed over, 0 the pass's own filter stays on |
| `F4RHI_RTREFLECT_REUSE` | 1 | 0: no hit takes last frame's picture (every hit lit by the pass) |
| `F4RHI_RTREFLECT_DENOISE` | 1 | 0: the raw trace |
| `F4RHI_RTREFLECT_ENVONLY` | 0 | 1: only surfaces with a cube map are traced |
| `F4RHI_RTREFLECT_ENVGAIN` | 1 | how much the game's cube weight counts in the traced weight (0: Fresnel alone) |
| `F4RHI_RTREFLECT_MODEL` | follows `F4RHI_GGX` | 0 / 1: weight for the game's lighting / for GGX |
| `F4RHI_RTREFLECT_CUBE` | 0 | 1: the game's cube-map term is left in as well |
| `F4RHI_RTREFLECT_RAYLEN` | 16384 | ray length, game units |
| `F4RHI_RTREFLECT_HISTORY` | 24 | most frames accumulated |
| `F4RHI_RTREFLECT_JITTER` | 1 | multiplies the jitter handed to the pass (0, -1: to diagnose shimmer in reused colour) |
| `F4RHI_RTREFLECT_DEBUG` | 0 | 1 radiance unweighted; 2 source of each ray's colour (green last frame's picture, red lit by the pass, cyan sky from the picture, blue ambient); 3 lobe width; 4 hit distance; 5 history length; 6 raw trace. Added to the picture, not shown alone |

Peel-back order when something looks wrong: `_DEBUG=2` (is the colour from the picture or from the pass?),
`_REUSE=0`, `_DENOISE=0`, `_RES=1`, `_CUBE=1`, `_GLOSS=0.7`.

## 4. Test results (M, `rhi\rt\test\build_refl.ps1 -Run`, 1920x1080, all checks pass)

"Relative error" is sum |result - reference| / sum reference over the named surface; the reference is 256 rays a
pixel drawn from the normal distribution with a different estimator and random numbers.

| check | result |
|---|---|
| 1. estimator: 64 frames of one ray against the reference | smooth floor 1.2 %, glossy floor (gloss 0.6) 3.0 %, wall panel 3.6 %, means equal to three digits; one frame's raw rays 7 / 17 / 26 % |
| 2. coverage | 0 of 365,434 pixels under the threshold traced; 979,231 of 979,231 over it covered; threshold 0.7 halves the rays |
| 3. self-intersection | 0 of 70,446 (and 0 of 17,276 in a view skimming the floor 14 units up) rays stop within 4 units; brightness 1.0007 / 0.9988 of the reference |
| 4. denoiser, still view | glossy floor 2.7 % (raw 16.8 %), smooth floor 1.3 %, frame-to-frame change 0.4 % |
| 5. reuse | the checkered wall in the smooth floor: 3.3 % with reuse, checker contrast 0.240 of 0.241; lit by the pass 12.1 % and contrast 0.158 (**this is the "one colour per texture" limit in numbers**). The yellow wall behind the camera shows in the panel at 0.631 0.605 0.154 against 0.638 0.614 0.174 |
| 6. misses | sky from the picture 1.0 %; without a cube map the same pixels are 50 % off (the ambient is not the sky) |
| 7. camera moving 6 units a frame | smooth floor 2.9 %, glossy 5.9 %, panel 5.0 %; with history looked up at the surface instead of the reflected point: 7.7 % and 7.1 % |
| 8. a box jumps out of a reflection | error there 56 % before, 54 % one frame after, 26 % two after, 8 % eight after |
| 9. render scale 0.667 with the game's jitter | smooth 1.9 %, glossy 3.1 %, panel 5.1 %; 0 of 1,152,000 pixels outside the rendered rectangle written; as a true mirror through the jittered picture 2.8 % (3.6 % with the jitter's sign wrong) |
| 10. weighted result | differs 0.6 % from the test's own weighting |

`rhi\build.ps1` builds `f4rhi.dll` with the pass; `rhi\test_native.ps1`: 112 PASS, 0 FAIL, both runs;
`rhi\rt\test\build.ps1 -Run` (the other passes' test) passes unchanged.

## 5. Limits, plainly

1. **Hits off screen are coarse**: one colour per texture, flat normals, no fog, lit by sun + ambient + local
   lights only. Real diffuse texture at the hit needs a texture coordinate for every mesh in the scene (16 bytes a
   triangle of attributes instead of the 4 the normals take) and the game's textures as Direct3D 12 handles (native
   mode only). It is the next step in quality, and it costs memory rather than time.
2. **Reused colour is last frame's and view-dependent**: a hit takes the highlight the camera saw, not the one the
   reflecting surface would see; something that appeared this frame is wrong for one frame (check 8: one frame).
3. **Sky off screen is the directional ambient**, a flat colour, about 50 % off in the test. A reflection of open
   sky in a puddle at your feet gets it. Fix: render or copy the game's sky into a cube map (the slot exists).
4. **Water is left to the game.** Water is drawn forward, is not in the G-buffer and not in the traced scene. For
   it the water pixel shaders have to trace themselves: the `rhi\fwd` route (scripted edit of the recovered
   shaders, DXIL package, the scene bound to the forward pass) with a reflection ray in place of the water
   shader's cube / screen-space lookup. Wet surfaces are different (I): they are opaque and in the G-buffer, so they are traced
   wherever the game's wetness shows up as gloss in target 30. Whether it does, and how much, only the game can
   show (`F4RHI_RTREFLECT_DEBUG=3` on a wet street).
5. **First-person geometry** (weapon, arms, power-armour frame in first person) is not traced and keeps the cube
   map; it is also not in the traced scene, so it does not appear in reflections unless it is on screen.
6. **Screen-space reflections of the composite** (its variant with the extra lerp) are not touched; where the game
   uses them on a traced surface the two add. To be looked at in the game.
7. **Not called with the game's tiled ambient path** (`F4RHI_Ambient` is not reached there), nor when the game has
   no separate specular light target (the log counts those frames).
8. With reflections alone the game draws its ambient light in a pass of its own (as with `F4RHI_AO`), because
   `F4RHI_Ambient` stage 0 answers 1. The result should be the same picture; only the game can show it.
9. Transparent surfaces (glass) are not reflectors here and are skipped by the rays unless `F4RHI_RTGLASS=1`.

## 6. Shared files touched

- `rhi\f4rhi.cpp`: `RtNextFlags` bit 8; three `& 2` tests become `& 10` (colour table at registration and at
  scene build, `scene.on`); one `#include "rt/rt_reflect_game.inl"` after `static RtNext rn;`; in `RtNextRun`:
  `want` mask, `rn.passes.Init` / `Begin` / `End` only with the older passes, light buffers also for bit 8,
  `ReflectInputs11` before the fence, `ReflectRun12` after `End`; in `F4RHI_Ambient`: accepts bit 8, and stage 1
  runs and composes the reflections before anything else.
- `rhi\sun\godrays.inl`: one line at the top of `F4RHI_SunGodrays` (`ReflectKeepScene` on stage 1).
- `rhi\build.ps1`: four shader entries and `rt\rt_reflect.cpp` on the compiler line.
- Nothing in `rt_passes.*`, `rt_common.hlsli`, `rt_test.cpp` or the game's source.

**As merged (branch `integ3`, `docs\port\integration_w3.md` section 9):** the check is R12 (R11 is the local lights');
the `RtNextFlags` bit is 16, not 8 (8 is `F4RHI_LIGHTSHADOWS`), so "bit 8" and `& 10` above read "bit 16" and
`& (2 | 16)`; `rn.passes` is made and run when the sun, the indirect light or the lamps want it; `ReflectRun12` takes
the jitter from the frame's constants (`rtp::Constants::jitter`, converted to the NDC offset `ReflectFrame` wants)
instead of measuring it a second time; the pass's dispatches are in the "gpu time:" line as `reflections trace`,
`reflections filter`, `reflections resolve`; with DLSS Ray Reconstruction active the pass hands over its raw trace;
the constant slot is 2 x 768 bytes; `rt_gbuf.hlsli` sets `g_rtBody` (the player's own body, `F4RHI_PLAYERSHADOW`) the
way `SurfaceAt` does; `refl_test.hlsl` uses `rt_common.hlsli`'s `Pcg`; `build_refl.ps1` builds every header
`rt_passes.cpp` now includes and links `rt_nrd.cpp`.

## 7. In the game: recipe (3840x2160)

Needs: native mode, an executable with the `F4RHI_Ambient` and `F4RHI_SunGodrays` calls (on `main` since the
sun-shaft work), DXR.

    & devtools\native_run.ps1 -Seconds 90 -Out .local\refl_on  -Env @{ F4RHI_RTREFLECT='1'; F4RHI_CONSOLE='<list>' }
    & devtools\native_run.ps1 -Seconds 90 -Out .local\refl_off -Env @{ F4RHI_CONSOLE='<list>' }

with the game set to 3840x2160; then the same pair with `F4RHI_DLSS='quality'`, and with `F4RHI_GGX='1'`.

Log lines to look for (`f4rhi.log`): `rt reflections: ready at 3840x2160 (...)`, `rt reflections: first frame:
jitter ... render scale ...` (jitter must be under half a pixel and non-zero with TAA or DLSS on; scale 0.667 at
DLSS quality), every 600 frames `rt reflections: N frames (N with last frame's picture, N composed, 0 without a
specular target)`. "composed" far below "frames", or "with last frame's picture" at 0, means a hook is not reached.

Places (cell names other than `MassFusion01` are from memory and need checking in the console):

- polished interior floors: `coc MassFusion01` (lobby), `coc InstituteConcourse`;
- vault metal: `coc Vault111Cryo`, `coc Vault81`;
- wet streets: `coc DiamondCityExt` or the save's Diamond City spot, then rain (`fw 1ca7f`, the Commonwealth rain
  weather, id from memory); look at the road at a grazing angle with neon signs or lit windows behind it;
- power armour: any frame in third person outdoors at noon (`tfc` to orbit it); the suit's plates should show the
  ground and buildings around it instead of the cell's cube.

What to look at, in this order: `F4RHI_RTREFLECT_DEBUG=2` (green where the reflected thing is on screen, red where
it is not, blue for sky: is the split plausible, is anything traced that should not be?); then the plain picture
against the run without the switch at the same view: reflections of on-screen objects in the right place and
upright, no reflection of the surface in itself, no bright rim at the foot of objects; walk and strafe: no trail
behind the player in a floor, no boiling on rough metal; a door opening or an NPC crossing: gone from the
reflection within a few frames; DLSS quality: no fringe along the edge of the rendered rectangle, no shimmer in
reflected detail (if there is, try `F4RHI_RTREFLECT_JITTER=0` and `-1`). Frame time on against off at each place
(next to `F4RHI_SOFTSHADOWS` or `F4RHI_GI` the pass adds its GPU time only; **alone it also brings what those
already pay**: the scene build, the target copies and the wait for the Direct3D 12 list).

## 8. The cheap profile: `F4RHI_RTREFLECT=lite` (2026-12-25, branch `w3-spec`)

The request: a simple, cheap specular reflection on surfaces like metal; not high resolution, a little specular
is enough. Performance first. **Nothing in this section has been run in
the game.** `F4RHI_RTREFLECT=1` is unchanged (its shaders take the same path as before: every addition sits behind a
flag that only `lite` or its own switch sets; the one change both share is that the target copies now cover the
rendered rectangle only).

Why the full pass was set aside: it was never run in the game; under Ray Reconstruction it hands over its raw
half-resolution trace, one ray stretched over 2 x 2 pixels, and gives RR no hit distance (`integration_w3.md`
section 9); its misses off screen take the flat ambient (limit 3 above); and it traces every surface of gloss 0.3
and up, cube map or not, which changes the look of surfaces the game leaves matt.

`lite` is the same pass with other defaults. Each is a switch of its own and can be set back one at a time:

| what | `lite` | `=1` | switch | where |
|---|---|---|---|---|
| which pixels | the game gave the material a cube map (target 29 y > 0) **and** gloss >= 0.4 (fading in to 0.5) **and** specular strength >= 0.02, not hair, not first person, within 8,192 units of the camera (fading out over the last 20 %) | gloss >= 0.3, any distance | `_ENVONLY` (1), `_GLOSS` (0.4), `_MAXDIST` (8192) | `rt_reflect.hlsl` `Wanted` and `Cover`; defaults `rt_reflect_game.inl` `ReflectRead` |
| rays | one for 4 x 4 rendered pixels: 640 x 360 at 2561x1440, at most 230,400 a frame. The traced pixel stands for the first wanted pixel of its block, so a rail or pipe narrower than four pixels is not lost between grid points | one for 2 x 2 | `_RES` (4) | `trace`, `REFL_PICK` |
| reach | 4,096 units | 16,384 | `_RAYLEN` | |
| a ray that meets nothing | if that direction is in the picture (sky, or a surface beyond 4,096 units): last frame's colour there, as before. Otherwise it **brings nothing and replaces nothing**: the game's own cube-map term keeps that share of the lobe | flat ambient | `_MISSKEEP` (1) | `trace`, `resolve` (`REFL_MISSKEEP`) |
| a hit | on screen: last frame's lit picture. Off screen: lit by the pass as before (ambient, sun through one shadow ray, one lamp from the grid through one shadow ray, one colour a texture). The two shadow rays stay: they are cast only from off-screen hits, at most one per 16 masked pixels | same | `_REUSE` | `ShadeHit` |
| weight | with `F4RHI_GGX`: GGX's environment weight (F0 = 0.2 x strength) x min(the material's cube-map scale, 1), which is what the GGX composite gives the cube map the traced term now stands beside (`lighting_ggx.md` section 9, `GGX_ENV_MODEL=1`); with the game's lighting: the game's cube weight as before | max(GGX weight, the game's cube weight) | `_ENVGAIN` (0 with GGX; 1 brings the game's much stronger weight back) | `resolve` (`REFL_W_ENVSCALE`) |
| under Ray Reconstruction | the pass's own accumulation and filter **stay on** | raw trace | `_RRRAW` (0) | `ReflectRun12` |
| ground (pavement, puddles, roads, floors, terrain) | **left to the game's cube map** (branch `w3-spec2`, section 8.3); the top of an object (car roof and hood, table, machine) is traced | traced | `_GROUND` (0 with lite, 1 otherwise) | `GroundLike` in `trace`, the gate in `resolve` (`REFL_NOGROUND`) |
| a hit the pass has to light itself (off screen) | takes **half** of the cube map's place, the game's cube map keeps the other half | all of it | `_SHADED` (0.5 with lite, 1 otherwise) | `Met` |
| a ray that lands in the reflecting surface's own plane (bump-mapped normals) | counts as one that met nothing | as any hit | with `_MISSKEEP` | `trace` (`self`) |

### 8.1 Where it sits under Ray Reconstruction

(For `lite`. The metal profile decided the other way and supplies the hit distance: section 9.)

The term is added to the specular light target (34) during the deferred lights, so it is in the composed picture
before RR sees it. Decision: **the pass filters its own term and RR gets a settled one** (`F4RHI_RTREFLECT_RRRAW=0`).
The alternative (raw rays, RR denoises) is how the sun shadow, the indirect light and the lamps work, and it is
right for them because they hand RR one independent sample a pixel. A reflection ray for every 4 x 4 pixels is one
sample shared by 16: noise that is the same across a block, which a denoiser sees as detail. That is the one input
RR's guide warns about (`dlss_rr.md` 3.3). So here the order is trace -> accumulate up to 24 frames on the 4 x 4
grid (history looked up at the reflected point's image for smooth surfaces) -> three filter passes whose reach is
the lobe's own blur -> bilateral upsample -> add -> RR. The cost of filtering twice is sharpness and a little lag,
not stability; both filter passes run on 1/16 of the pixels.

RR's optional inputs:

- **specular albedo and roughness**: already fed, derived by `rhi\dlss\rr_guides.hlsl` from target 30 with the same
  gloss-to-alpha mapping the pass uses (`ReflAlpha`). Nothing to add.
- **specular hit distance / specular motion vectors**: **not fed**. RR therefore reprojects the reflection with the
  surface's own motion. The pass has already placed it correctly each frame (its own history follows the reflected
  point), so what remains is RR's history blending in a copy that moved with the surface: a slight smear of
  reflected detail on mirror-like surfaces while the camera moves. At one ray for 4 x 4 pixels there is little
  detail to smear. If it shows, the fix is the hit-distance texture described in `integration_w3.md` section 9.

**Measured with the real Ray Reconstruction (M)**: `rr_test.exe -spec` (`rhi\rt\test\rr_test_spec.inl`,
`build_rr.ps1 -NoPasses -Spec -Run`; RTX 5090, no game running, 2560x1440 -> 3840x2160, NVIDIA's `nvngx_dlssd.dll`).
No reflection pass runs in it: a stand-in reflection term (a soft pattern fixed in the world, on surfaces the material
target marks glossy) is added to the composed colour and handed over five ways with the same mean: settled, or times
a random factor (uniform 0..2, new every frame) shared by one pixel, a 2 x 2 block, a 4 x 4 block, or a 4 x 4 grid
with interpolation. Output in grey levels of 255 over the 1.63 million output pixels the term changes; the two lines
are RR on linear colour and RR as the game's hook runs it (tone map undone around the model):

| handed over as | frame-to-frame change, still (mean / 99th percentile) | difference from the settled run's output, still | camera moving 2.5 units a frame |
|---|---|---|---|
| settled | 0.05 / 0.1 and 0.06 / 0.1 | - | - |
| one sample a pixel | 0.05 / 0.1 and 0.04 / 0.1 | 0.34 and 0.45 | 0.30 and 0.40 |
| one sample for 2 x 2 | 0.06 / 0.2 and 0.04 / 0.1 | 0.46 and 0.54 | 0.38 and 0.46 |
| **one sample for 4 x 4** | **8.2 / 51 and 7.6 / 50** | 6.4 and 6.1 | 5.8 and 5.7 |
| one sample for 4 x 4, interpolated | 4.8 / 34 and 4.8 / 33 | 3.9 and 4.0 | 3.6 and 3.6 |

So: RR removes noise shared by 2 x 2 pixels as well as it removes per-pixel noise, and it does **not** remove noise
shared by 4 x 4 pixels: it passes it through as flicker a hundred times the settled term's. That settles the
arrangement for one ray per 4 x 4: the pass must filter its own term. It also says the half-resolution raw
hand-over of `=1` is sound as far as the grid goes, and gives a second cheap arrangement worth one launch:
`F4RHI_RTREFLECT=lite` with `F4RHI_RTREFLECT_RES=2` and `F4RHI_RTREFLECT_RRRAW=1` (the lite mask, reach and
miss handling; one ray per 2 x 2; no own filter; RR denoises): offline the whole pass is 0.05 to 0.07 ms in that
form (trace + resolve at half resolution), less than the default lite, and the reflection would be sharper. What the
stand-in cannot say is how RR copes with real reflection noise (heavier-tailed than a uniform factor: a ray either
meets a lamp or does not) and with the missing hit distance while the camera moves, which is why the filtered
4 x 4 form stays the default: it is the one whose steadiness does not rest on the model.

`F4RHI_RTREFLECT_RRRAW=1` alone (4 x 4, raw) is the arrangement the table rules out.

### 8.3 Black shapes on the ground near the camera (reported from play, 2026-12-25; branch `w3-spec2`)

Report after the first play with lite: black, colourless spots on the ground that look fine from a distance and
turn into black shapes when approached. The debug view had already shown
the mask taking the wet cracks and puddles of the pavement, which the game cube-maps. **Read from source and
reproduced offline; not run in the game.** Ranked:

1. **lite on cube-mapped ground** (`rt_reflect.hlsl` `resolve`: the cube map is faded by sqrt(1 - cover) and the
   traced radiance x weight is added). The game's cube term is `cube x w x envScale x the pixel's own diffuse light`
   (`lighting_ggx.md` section 9): in sunlight it is bright whatever stands around. The traced term is what a ray
   from the ground actually meets: a facade in shade lit by the pass with ambient + sun + one lamp and no indirect
   light (`ShadeHit`), last frame's picture of a dark wall, the player's own body, or the ground itself where a
   bump-mapped normal sends the ray into it. Each is several times darker than the term it replaces, and the
   replacement is nearly total on a puddle (gloss near 1). The mask ends at `_MAXDIST` 8,192 units, fading over the
   last 20 %: beyond it the cube map is back, which is "fine from a distance". Offline (`refl_test` check 13, the
   camera 30 units over the floor, render scale 0.58): with the ground traced 89 floor pixels lose over half their
   cube map for a reflection darker than 0.05; with the ground left out, 0.
2. **a non-number in a ray's colour** (`rt_reflect.hlsl` `trace`): an infinite or non-number radiance (an emissive
   overflow, a non-number in last frame's picture) went through the brightness clamp as a non-number and through
   the accumulation and the three filter passes to every pixel around; `resolve` then kept the cover and dropped the
   colour, so the cube map was removed and nothing added: exactly black, in filter-sized shapes. Offline with one
   emissive box set to infinity: 13,796 non-number result pixels, 59 pixels with the cube map replaced by nothing.
3. **contact shadows** (`rt_common.hlsli` `ContactShadow`, `F4RHI_CONTACTSHADOWS=1`): the march allowed for the
   depth slope of the surface it starts on from the SHADING normal. On bump-mapped ground seen at a low angle the
   real slope is the flat ground's and much steeper than the bumped normal says, so the ground shadowed itself in
   the pattern of its normal map, within the reach (1,000 units). Offline (`rt_test -contact`, the floor from 40
   units up, sun 15 degrees over the horizon, stand-in normal map): 0.52 % of the lit floor pixels darkened.
4. **the shadow rays' start offset with `F4RHI_LODCASTERS`** (`f4rhi.cpp`, `rn.biasMax = 64`): the cap only
   changes pixels beyond 7,500 units, a larger offset leaks light rather than darkens, and the stand-ins leave out
   every loaded cell (`rhi\sun\lodcasters.inl`). Not the cause.

The render scale is not involved: the game (`RenderW`), the pass (`Prepare`) and the shaders (`GbufMake`) all take
floor(size x ratio), and the traced grid is (rendered size + 3) / 4; nothing assumes 0.667.

Fixed:
- 1: lite no longer traces ground; it keeps the game's cube map untouched (cover 0, no reflection ray: 188 rays
  against 2,362 in the test view). `F4RHI_RTREFLECT_GROUND=1` brings the old behaviour back for comparison.
  **What is ground** (second version, after the report that things like cars should stay reflective; the
  first version left out every surface facing up). Nothing in the G-buffer separates a car roof from the road: a
  census of the 6,616 materials (read in place from the game's material archive) gives the same constants for
  both (vehicles: 117 of 271 cube-mapped, cube-map scale 0.6 to 1, specular 1; roads and pavements: 28 of 100
  cube-mapped, scale 0.1 to 1.5, specular 0.5 to 1; puddle decals 1 / 1 / 1), the per-pixel values come from
  textures, and instance bounds mean nothing for precombined meshes. So the scene is asked
  (`rt_reflect.hlsl` `GroundLike`, called from `trace` for an up-facing pixel, normal z over 0.6, only when its
  4 x 4 block holds no wanted pixel that does not face up): four probes 192 units away along the world's axes
  drop from 48 units above the surface to 48 below; if two or more land on something that faces up, the surface
  goes on at its own height and is ground (road, pavement, floor; also beside a wall, in a corner, in an alley;
  a kerb or a slope up to 1 in 4 does not end it). A probe that starts inside another object meets that object's far
  side from within and is not counted; the others decide, and a tie is ground. (Until 29 December 2026 such a probe
  counted as an end: open floor with crates or pillars 192 units away on three sides was traced, small sharp-edged
  rectangles of reflection on it. That was the car roof check's failure: 1,518 floor pixels, now 497 of 250,735.)
  A car roof or hood, a table, a crate, a machine top ends
  within reach on at least three sides and stands over 48 units above what is around it: traced. Lost: tops lower
  than 48 units, and the middle of a top longer than 384 units along a world axis (a bus roof). Cost: four rays of
  96 units for a traced-grid pixel that faces up, not measured on the card. Because ground has no traced pixels,
  the resolve gives an up-facing pixel a term only if a traced pixel near it is the same surface (plane, normal,
  roughness); the road beside a hood would otherwise take the hood's reflection whole.
  **The census also says**: the car body materials have smoothness 0.4 to 0.42 (`Vehicles\Car01`, `Automotive\Car00*`,
  `Car02Chrome`), buses and aircraft 0.8 to 1. If the G-buffer gloss is that constant times a texture, car paint sits
  at or under lite's gloss threshold of 0.4 and gets little or no traced term whatever the mask says: if the debug
  view shows car roofs uncoloured, `F4RHI_RTREFLECT_GLOSS=0.3` is the switch to try. Not checkable offline.
- 1, at the root (so that a traced surface, ground or not, cannot go far darker than its cube map for no physical
  reason): (a) a hit that lies in the reflecting surface's own plane counts as a ray that met nothing (a flat
  surface cannot mirror itself; bump-mapped normals send rays into it and they brought its own wet, dark colour);
  (b) a hit off screen, which the pass lights itself without indirect light and with one colour a texture, takes
  only `F4RHI_RTREFLECT_SHADED` (0.5) of the cube map's place and the game's cube map keeps the rest. Hits in the
  picture (last frame's lit colour) and misses are as before: a roof under open sky mirrors the sky in the picture,
  or keeps its cube map where the sky is outside it. Not done: the player's own body still counts as a hit.
- 2: `Finite()` on every ray colour and on the history. Offline: 0 non-number pixels with the infinite box.
- 3: the slack now also takes the slope measured in the depth buffer (the smaller of the two differences to the
  neighbours, per axis). Offline: 0 of 52,839 lit floor pixels darkened; the strap check (the reason the march
  exists) still reads 0.050 in the strap's shadow, and the scenes with nothing in contact are unchanged. Run on
  the software adapter only (`RT_WARP=1`, 960x540; the 0.52 % above is the same build with the measured slope
  multiplied by 0, at 640x360): the graphics card was taken by the game all afternoon.

Offline for the second version (`refl_test -warp -lite -size 640 360`, software adapter, 371x208 rendered at 0.58;
all 17 lite checks pass; **not run on the graphics card**, whose lock was held throughout): a car roof (gloss 0.9,
strength 1, 180 x 90 units, 90 up) in the test view: 1,043 of 1,152 roof pixels have a traced term, 0 of 27,760
floor pixels around it. From above, where the roof mirrors sky and a dark wall that are both outside the picture:
13,524 of 14,800 roof pixels traced (the rest mirror sky and keep the cube map), floor 74 of 49,018; where the
reflection is darker than 0.05 it takes 0.13 of the cube map's place on average and over 0.6 at 0 pixels (with
`_SHADED=1`, as before: 0.25 and 3,019 pixels). The three ground views: 0, 48 (0.13 %) and 0 floor pixels with a
term. One thing the software adapter showed: with the own-plane test written as the first branch of the hit
handling it never finished a frame (and an earlier form of the pixel search lost the device); the test is now
applied after the branches. Whether that was the adapter's compiler or something the card would also dislike is
not known: **the first run on the card (`refl_test`, then the game) is the check**.

### 8.2 Water: `F4RHI_RTREFLECT_WATER=1` (with `=lite` only; off by default; nothing of it run in the game)

Water (`BSWaterShader`, batch group 10) is drawn forward into target 1 after the deferred composite
(`renderer_layer.md` line 1063, `rt_next.md` line 121): it writes neither the G-buffer (targets 27, 29 and 30 hold
the river bed at those pixels) nor depth, it is not in the traced scene, and light target 34, where the metal term
goes, is composed before the water is drawn. The route built needs **no game-exe change and no game shader**: all of
it is in `f4rhi.dll`.

1. **Which geometry is water** (`f4rhi.cpp`, `WaterSeen`, called from `SceneGeometry`). The game already hands every
   registered geometry to `F4RHI_Geometry` with one bit per accumulation hint of its passes. Hint 13 is registered
   into batch group 10 and nothing else is (`BSShaderAccumulator::RegisterObject_Standard`), so bit 13 on the main
   view is "this is water". Its triangles are read once from the game's CPU copy (or the GPU read-back the scene
   already has) and kept in model space with the transform of the last registration. A flat mesh whose triangles
   fill its own rectangle (a cell's water grid) is kept as the two triangles of that rectangle; any other mesh up to
   256 triangles as it is; larger ones are refused and logged. The ray-tracing scene is **not** changed: water is
   not added to it (the older shaders trace with mask 0xfb and would meet it), and the geometry goes on through
   `SceneGeometry` as before.
2. **Each frame** (`rt_reflect_game.inl`, `ReflectRun12` -> `WaterGather`): the water registered for this frame, in
   scene space (world minus the frame's PosAdjust, the transform the instances get), nearest first, at most 256
   triangles within `F4RHI_RTREFLECT_WATER_MAXDIST` (12,000 units).
3. **The `water` pass** (`rt_reflect.hlsl`), on the 4 x 4 grid: the camera ray of each traced pixel's centre against
   the triangle list (a box around all of them rejects most pixels first). Water is seen where it lies in front of
   what the depth buffer holds, from above (the water's plane is met with the depth pixel's own ray before the two
   distances are compared: at a low angle the bed's distance changes by more over half a pixel than shallow water
   lies above it, and comparing along the traced pixel's ray dropped the far part of shallow water, which the
   software-adapter run at 426x240 showed). There, **one mirror ray** off the flat water, 4,096 units
   (`_WATER_REACH`): no lobe, no random number, and the ray's direction has the projection jitter taken out, so a
   still view gives the same result every frame and there is no accumulation. A hit the camera sees takes last
   frame's picture, read as the mean of four taps two pixels apart (the ray stands for 16 pixels); another hit is
   lit with the ambient and the sun with one unjittered shadow ray (no lamp: that choice is random elsewhere). **A
   ray that meets nothing brings nothing: the game's own water reflection stays.**
4. **The resolve pass** marks a pixel as water where the water plane of one of the four nearest traced pixels lies
   in front of that pixel's own depth: result rgb = the reflection, a = **minus** the share to blend
   (Schlick's Fresnel term for water, 0.02 at normal incidence, x `_WATER_GAIN`, at most 0.9, x the share of the
   four rays that met something, fading out toward the distance limit). The metal term's draws ignore negative a.
5. **Composition** (`ReflectWater11`, from `F4RHI_SunGodrays` stage 1, the call `ReflectKeepScene` already uses:
   after Forward has drawn the water, before tone mapping, Ray Reconstruction and the interface): one Direct3D 11
   draw, target 1 = mix(target 1, reflection, share) on the marked pixels. It runs after the copy of the scene for
   next frame's rays, so the rays never see their own result.

Switches: `F4RHI_RTREFLECT_WATER=1`, `_WATER_GAIN` (1), `_WATER_REACH` (4096), `_WATER_MAXDIST` (12000),
`_WATER_DEBUG=1` (share 1 wherever a ray met something: shows where water was found and what is traced). Not in the
options menu yet (untested in the game). Unset: no texture, no pipeline, no draw, and `WaterSeen` is never called; the
one thing compiled in for everybody is that the metal term's add shader now skips pixels with negative a, which only
this switch produces.

**Offline (M)**, `refl_test` check 12 (a sheet of water one unit over the test floor, not in the scene; 1280x720
rendered of 1920x1080, RTX 5090, no game, no `gpu.lock`): without triangles no pixel is marked; with the sheet
133,091 pixels are marked, 0 of them off the sheet and 248 (0.2 %) on the boxes standing in it (their bottom edge);
the mean reflection is within 5 % of the mirror floor's reference under it; the share runs from 0.05 near the camera
to 0.25 far off (Fresnel), at most 0.35; in a still jittered view what is blended in changes by 3.3 % of its mean
between frames and 0.2 % of the water's pixels change sides (the edge against the depth buffer moves with the
jitter). Picture: `.local\refl_test\water.png`. With the jitter's sign wrong the same change is 7.8 %:
the mirror ray does stand still. All 12 checks pass (the run was repeated after the depth comparison of 3 above was
corrected; at this size the figures did not move. On the software adapter at 426x240 rendered the correction took
the marked pixels from 9,757 to 15,036 and the pixels changing sides a frame from 8.8 % to 0.7 %). **GPU time (M)**, 2560x1440 rendered of 3840x2160, water over the
whole lower half of the picture, 20,000 instances: the `water` pass 0.011 ms with 2 triangles, 0.090 ms with 256;
the resolve 0.010 ms more; the whole lite pass 0.125 ms / 0.204 ms against 0.102 ms without water. One more
full-screen draw on the Direct3D 11 side is not in those figures.

**Not known until it runs in the game** (all of these are logged):
- that the game's water geometries arrive as plain triangle shapes with readable vertices (the log names the first
  16: `rt reflections: water '<name>': N triangles kept as M (...)`, or `... left out (<why>)`); `BSDynamicTriShape`
  or a mesh of over 256 triangles that is not a filled flat rectangle is refused;
- that bit 13 marks nothing but water in practice (the same log lines would show other names);
- the look. The game's water has ripples (a normal map) and this mirror is flat: on rough water the reflection will
  look too calm. It is blended by Fresnel, so it is weak looking down and strong toward the horizon. Things in front
  of the water that the depth buffer does not hold (glass, particles, fog cards) get the blend over them;
- a mesh that is flat but not a filled rectangle with 2 % tolerance falls back to its own triangles; where a sheet's
  rectangle reaches past the real water, the terrain's depth usually hides it (shores), an open edge would not be;
- motion: the term is not accumulated, so a moving camera shows the 4 x 4 grid's undersampling of sharp reflected
  detail as shimmer (the four-tap read softens it; `rr_test -spec` says Ray Reconstruction passes 4 x 4 noise
  through). If the burst shows it: `F4RHI_RTREFLECT_RES=2` quarters the block size for water and metal alike.

**In the game: three launches** (3840x2160, the play configuration, a river bank or the harbour near Faneuil Hall
with a pier, boat or bridge standing in the water; same save and view for all):
1. `F4RHI_RTREFLECT=lite` alone, 60 s: full-size picture, the `gpu time:` line, frame time. (The reference.)
2. `F4RHI_RTREFLECT=lite` + `F4RHI_RTREFLECT_WATER=1`, 90 s: the log lines `rt reflections: water on: ...`, the
   `water '<name>'` lines (pass: the names are water; none `left out` for the water in view) and, every 600 frames,
   `water: N triangles this frame; frames with water ..., blended into the scene ...` (pass: N > 0 facing water and
   the two counts equal). The same picture as 1 (pass: piers, hulls, bridge and banks mirrored in the water in the
   right place and upright, nothing changed on land, no hard edge where the water meets the shore); a burst of 12
   pictures 0.25 s apart standing still (pass: the reflection does not crawl) and one walking along the bank
   (shimmer); `gpu time:` entries `reflections water` and `reflections resolve` (pass: the water entry at most
   0.1 ms) and the frame time against 1.
3. The same with `F4RHI_RTREFLECT_WATER_DEBUG=1`: the reflection at full strength wherever a ray met something.
   Pass: it covers water and only water, and stops at the 4,096-unit reach.
### 8.3 Offline results (M)

`refl_test.exe` check 11 (`-lite` runs it alone), RTX 5090 with no game running and no `gpu.lock` (the wrapper
checked during each run), 1920x1080 targets with 1280x720 rendered, traced grid 320x180, the game's 8-phase jitter.
All 11 checks pass (`rhi\rt\test\build_refl.ps1 -Run`).

| check | result |
|---|---|
| coverage (still view) | 435,214 of 435,214 glossy pixels covered, 0 of 162,428 pixels under the threshold touched |
| 48 jittered frames against the 256-ray unjittered reference | smooth floor 2.0 %, glossy floor (gloss 0.6) 3.3 %, wall panel 4.8 % (the half-resolution profile in check 9 of the same run: 1.9 / 3.1 / 5.1 %) |
| **frame-to-frame change, still jittered view**: mean relative change / share of pixels changing by more than a quarter of the mean | **lite, own filter: 0.48 % / 0.13 %**. lite raw: 21 % / 26 %. Half resolution, own filter: 0.85 % / 0.30 %. Half resolution raw (what `=1` hands Ray Reconstruction): 22 % / 28 % |
| the same with the camera moving 3 units a frame (the picture itself changes) | lite 0.91 % / 0.68 %, half resolution 1.18 % / 0.87 % |
| rays cut to 300 units, no sky cube, no reuse | where the floor mirrors sky: 0.000 of the cube-map term replaced, 0.0001 added; where it mirrors the box standing on it: 0.921 replaced |
| distance limit 700 | 27,542 rays without it (4,208 from further away), 23,480 with it, none from beyond 700 |

**GPU time (M)**, `refl_test.exe -size 3840 2160 -time`, 2560x1440 rendered of 3840x2160 targets, 20,000 instances,
the profile as shipped, idle card, mean of 60 frames:

| view | rays a frame | trace | accumulate + 3 filter passes | resolve | whole pass |
|---|---|---|---|---|---|
| test view, 24 % of the grid glossy | 55,702 | 0.021 | 0.046 | 0.033 | **0.101 ms** |
| the same without the own filter | 55,702 | 0.021 | - | 0.033 | 0.054 ms |
| floor filling the picture, 37 % | 85,784 | 0.022 | 0.060 | 0.036 | 0.117 ms |
| every pixel traced (gloss threshold 0, no sky): the ceiling | 230,400 | 0.026 | 0.083 | 0.065 | **0.174 ms** |

(the half-resolution profile in the same run: 0.166 ms in the test view, 0.403 ms with every pixel traced). The
0.5 ms target is met with room by the pass itself in every case. **Expected in the game (I, not measured)**: the
three entries of the `gpu time:` line together 0.1 to 0.25 ms (the game's scene has far more geometry behind a ray,
and alpha-tested leaves: the trace may be several times the 0.02 ms here; the filter and resolve do not depend on
the scene), plus what those entries do not show: three copies of the rendered rectangle (material, cube-map, scene
colour), one of the result, and two full-screen draws, an estimated 0.1 to 0.2 ms. Whole cost 0.2 to 0.45 ms.

Checks 1 to 10 (the pass as `=1` runs it) pass unchanged. `rhi\build.ps1` builds `f4rhi.dll`;
`rhi\options\test\run.ps1` passes (the option is now a choice: `0`, `1`, `lite`). Not run: `rhi\test_native.ps1`
(`native_test.cpp` includes `native\n11.cpp` alone and nothing it compiles was changed), `rhi\rt\test\build.ps1`
(`rt_passes.*`, `rt_common.hlsli` and the other passes' shaders are untouched) and `rr_test` (no Ray Reconstruction
input was changed). The plain `rr_test` run was not repeated (its path is unchanged while `-spec` is not given). **Not tested anywhere:
the pass's actual output under Ray Reconstruction** (section 8.1's measurement uses a stand-in term; only the game
has the two together).

`refl_test.exe -warp` runs the same checks on the software adapter when the graphics card is busy (correctness
only; use `-size 640 360`, larger pictures time out there).

**A defect found in the full profile's filter, left as it is there** (`=1` was to stay as it is): its moments texture
has two channels and the accumulation writes three, so the mean inverse hit distance it keeps for the "what the rays
meet has changed distance" test is read back as 0, and that test then cuts the history to one frame wherever all
nine neighbouring rays hit something. `lite` uses a four-channel texture (`ReflectSettings::wideMoments`). The same
lite checks with the two-channel texture (`REFL_NARROW=1`): frame-to-frame change 1.36 % / 0.59 % instead of 0.48 % /
0.13 %, wall panel 7.2 % from the reference instead of 4.8 %. Setting `wideMoments` for `=1` as well is a one-line
change in `ReflectRead` and costs 17 MB at 3840x2160 targets; it changes that profile's picture, so it was not made.
Tried afterwards (`REFL_WIDE=1 refl_test`): with four channels the half-resolution profile passes every accuracy
check but check 4's history length on the glossy floor reads 19.8 frames of 24 against its bound of 20 (the
hit-distance test, now working, cuts some history there), so the change is not free for `=1` and stays out; it does
not touch `lite`. Under Ray Reconstruction `=1` hands over the raw trace and the moments are not used at all.

Memory (M, `Init` at 3840x2160 targets): 99 MB of the pass's own textures, of which 63 MB is the full-size result
the game's composite reads (190 MB at half resolution, 570 MB at one ray a pixel). No new full-size texture: the
profile's own additions are on the 960x540 grid.
### 8.4 In the game: what to run

Five launches, 3840x2160 output, the play configuration (Ray Reconstruction, `F4RHI_GGX=1`, `F4RHI_GI=1`, lamp
shadows, god rays), `F4RHI_RTREFLECT=lite` unless stated:

1. **Street with metal, off against on** (Faneuil area: metal walls, cars, the power-armour frame). Same save, same
   view, 90 s each: one launch without the switch, one with. Log: `rt reflections: profile lite: ...`, `ready at
   3840x2160 (one ray for 4x4 pixels ...)`, every 600 frames `N frames (N with last frame's picture, N composed, 0
   without a specular target); traced grid 640x360`. Measure: the `gpu time:` line's `reflections trace`,
   `reflections filter`, `reflections resolve` (pass: their sum at most 0.5 ms), the whole frame against the launch
   without (the difference also holds three copies of the rendered rectangle and two full-screen draws, which the
   three entries do not show), full-size pictures of both, and a burst of 12 pictures 0.25 s apart, standing still,
   then one walking past the metal.
2. **The same view with `F4RHI_RTREFLECT_DEBUG=2`**: green = colour from last frame's picture, red = lit by the pass,
   cyan = sky from the picture, blue = nothing met (the cube map stays). Pass: colour only on metal and other
   cube-mapped glossy surfaces, none on the ground, brick, skin, the weapon; mostly green and blue outdoors.
3. **Interior with metal** (Mass Fusion lobby, `coc MassFusion01`): pictures and a burst as in 1. Pass: reflections
   of lit windows and lamps on metal and polished floor in the right place and upright, no bright rim at the foot of
   objects, no light from behind walls.
4. **The Ray Reconstruction arrangement**, the street of 1 with `F4RHI_RTREFLECT_RES=2` and
   `F4RHI_RTREFLECT_RRRAW=1` (one ray per 2 x 2, no own filter, RR denoises; section 8.1): pictures, both bursts and
   the three `gpu time:` entries as in 1. If its bursts are as steady as launch 1's and the walking burst shows no
   trailing of reflected shapes, it is the better default: sharper and cheaper. If the metal sparkles or crawls, the
   default stays. (`F4RHI_RTREFLECT_RRRAW=1` without `_RES=2` needs no launch: measured, it flickers.)
5. **Brightness**, the street of 1 with `F4RHI_RTREFLECT_ENVGAIN=1`: the traced term at the game's own cube weight
   (up to ten times the GGX weight head on). Only if the default of launch 1 is too faint to see.

A pass looks like: metal shows a soft, dim picture of what stands next to it (a car's side takes the colour of the
wall behind the camera, the frame's plates darken where a wall is close) instead of the same static cube everywhere;
in the 12-picture bursts the metal's reflection does not crawl, flash or switch between the traced picture and the
cube map from one picture to the next; a still view's difference between consecutive burst pictures on metal is no
larger than on a matt wall next to it; the frame costs at most 0.5 ms more than without the switch.

What to look for that the test scene cannot show: (a) the mask: how much of a street is "cube-mapped and gloss >=
0.4" (the log's ray count is not printed; `_DEBUG=2` shows it), and whether rusty metal falls under the threshold
(`F4RHI_RTREFLECT_GLOSS=0.3`); (b) fine normal maps on metal: the accumulation accepts history only from a normal
within 26 degrees, and a normal map that varies more than that from pixel to pixel under the jitter would keep it
from settling (it would show as crawl on that material alone); (c) the seam between a traced picture and the cube
map along the line where rays start to miss; (d) power armour in first person is not traced (first-person geometry
never is).

## Reflections shelved (2026-12-25)

The play configuration with `F4RHI_RTREFLECT=lite` and with reflections off were compared by eye in Mass Fusion on an
HDR display: with lite the dark metal looked speckled, with reflections off the view was steady. Three attempts at a
steadier lite were each rejected by eye, and the pass was shelved, to be revisited later. The play configuration is
`F4RHI_RTREFLECT=0` since then, and that is the release default. The switches below are in the code, default off.

What was found (Mass Fusion arrival camera, 3840 x 2160, DLSS balanced = 2227 x 1255, Ray Reconstruction):

1. **Per-pixel gloss gate.** `Wanted` and the resolve decide traced / not traced by the pixel's own gloss (0.40 in
   lite). On chipped-paint metal (the wall trim) the mask flips chip by chip: a static pattern of lit chips and dark
   flecks. A temporal measure does not count it; it is what the eye reads as speckle on a still picture.
2. **History refused on a lobe-width change.** `History()` drops last frame's pixel when its GGX alpha differs by more
   than 25 %. With `REFL_PICK` the pixel a 4 x 4 block is traced from changes with the projection jitter, and on a
   chipped mask so does alpha: those pixels restart from one ray every few frames and blink. In the change map
   (`f4rhi_shots\speckle\DIAGNOSTIC_change_map_right_wall_off_vs_lite_vs_a2.png`) the trim is covered in such dots.
   The colour clamp (`len = min(len, 3)` when nine one-ray samples disagree with the history by 25 %) does the same
   on a camera that stands still.
3. **One-ray hits in a dark room.** A hit the camera does not see is lit by the pass with one randomly drawn lamp
   (`LocalLights`) and one sun sample; in a room of 128 lamps one ray in many returns up to `clampLuma` (16) among
   neighbours that met dark metal, and the filter spreads it into a soft dot that lives as long as the history. In the
   existing `_DEBUG=2` sheet the pipe is almost wholly "lit by the pass", the trim about half.
4. The pass's result is added to the specular light before the game's tone mapping, so it reaches Ray Reconstruction
   through the same linearize pass as everything else and gets `F4RHI_DLSS_RR_FIREFLY` (dlss_rr.md) with it; that limit
   acts on single pixels and does nothing for the pass's own soft dots.

Switches (all default off):

| Switch | What it does |
|---|---|
| `F4RHI_RTREFLECT_SOFTGATE=1` | The resolve gates by the gloss filtered over the surface around the pixel (twelve taps, same facing), leaves early where none of the four traced pixels around holds anything, and fades the term with the weight found (a single far traced pixel, normalised, was the soft bright dot of the first version). Resolve 0.047 -> 0.083 ms. |
| `F4RHI_RTREFLECT_STEADY=1` | Temporal pass: a one-ray sample is at most twice the brightest of its eight neighbours; history is kept across a lobe-width change up to the lobe's own size; a pixel without history starts from the mean of the nine; with the camera in place and the surface's motion under a tenth of a pixel the colour clamp is four times as wide and does not shorten the history. No measurable cost (filter 0.073 -> 0.072 ms). |
| `F4RHI_RTREFLECT_HISTORY=<n>` | Now up to 128 (was 64). 64 alone changed nothing on the trim: the history was being refused, not too short. |

Measured, 12 pictures standing (share of 9 x 9-blurred dark pixels changing by more than 2 grey levels from one picture
to the next: right wall above the gun / pipes / left scene; single-pixel sparkles a frame in the left half):

| Launch | right wall | pipes | left | sparkles | judged by eye |
|---|---|---|---|---|---|
| reflections off | 0.16 % | 0.03 % | 0.24 % | 4.9 | steady |
| lite as played (a0) | 2.14 % | 0.63 % | 1.61 % | 2.7 | speckled |
| a2: SOFTGATE + first STEADY + HISTORY 64 + RR_FIREFLY 4 | 0.67 % | 0.22 % | 0.47 % | 0.1 | not seen |
| a3: the same with STEADY as it is now | 0.22 % | 0.07 % | 0.27 % | 0.0 | rejected |
| a4: a3 with RR_FIREFLY 2 + RR_KNEE 0.5 | 0.28 % | 0.04 % | 0.31 % | 0.1 | rejected |
| r2: a3 at one ray per 2 x 2 (`_RES=2`) | 0.08 % | 0.01 % | 0.12 % | 0.0 | not judged (shelved while it ran) |

So the blinking is solved by these numbers and the picture is still rejected by eye: what remains is the **static**
mottled pattern (crops: `f4rhi_shots\speckle\trim_x2_reflections_off_vs_lite_as_played_vs_all_fixes_a4.png`: with
reflections off the trim is one dark surface; with every fix it is a sheen broken into soft patches that follow the
paint chips). `_RES=2` costs reflections trace 0.156 -> 0.340 ms and filter 0.072 -> 0.160 ms (single launch, quiet).

Not tried:

- A decision per surface instead of per pixel: trace a material when most of it is glossy and give its chips a rough
  lobe, or do not trace chipped-paint materials at all (the game's own cube map has no such pattern).
- Hits the camera does not see lit without a stochastic shadow ray (ambient and indirect light only, or the cube map).
- One ray a pixel (`_RES=1`) with the switches above; a launch was stopped when the pass was shelved.

## 9. Metal, raw rays to Ray Reconstruction (`F4RHI_RTREFLECT=metal`; 2026-12-28)

In the game, 3840 x 2160, HDR, DLSS balanced (2227 x 1255 rendered), Ray Reconstruction, every play feature on, RTX 5090.

**Which surfaces.** Those whose material is metal (`materials.md`), as whole parts: gloss and strength are taken from the metal around a pixel, not
from the pixel, so chipped paint no longer switches the reflection on and off chip by chip (the static pattern of 8.4). Everything else keeps the game's cube map.

**Why `lite` speckled.** One ray stood for 4 x 4 rendered pixels, 175 thousand for 2.8 million, and the pass filtered them itself. What was left were soft spots
four pixels wide and more. Ray Reconstruction takes a spot of that size for detail of the surface and keeps it: strings of
blinking dots along every groove and edge. Section 8.1's measurement had said so (noise shared by 4 x 4 pixels: 8.2 grey levels of flicker, by one pixel: 0.05); the conclusion drawn from it, "so filter
first", was the wrong one of two.

**Now.** One ray for one pixel of metal in four (or two, or for every one), no filter and no history of its own. The model gets the raw rays in the picture and, as a texture of its own, how far
each went (`Reflections::HitDistance`: 0 no ray, 65504 it met nothing) with the two matrices it needs to follow what is seen
*in* a surface as the view moves (`RrCollect`, `RrNative` in `f4rhi.cpp`).

**How many rays** (`F4RHI_RTREFLECT_RAYS` = 1 for every pixel, the default since 28 Dec 2026, 2 or 4; live; the menu's "Metal reflection rays"). One pixel of each 2 x 1 or 2 x 2 block is traced, drawn afresh every frame; it shows its ray times
the block's size and the others show nothing. That is right on average and no two pixels ever share a ray. (A ray shared by 2 x 2 pixels was tried as well: white dots on the ceiling.) The
trace is dispatched a thread a block, so that the card's waves are full; a thread a pixel saved next to nothing.
One pixel in 8 was tried and dropped: it speckles visibly.
2 and 4 also lose light where little of it reaches the metal (29 December 2026, a vent in a dark corner of Vault 88, mean grey level): every pixel 16.6; 1 in 2 14.9;
1 in 4 14.9 without the limit and 14.3 with it. With a ray for every pixel and `F4RHI_RTREFLECT_RARE=0` it is 15.0 as well: rare bright rays are averaged by
themselves only at a ray for every pixel (`rt_reflect.cpp`, `sparse_ <= 1`), and Ray Reconstruction drops part of what is not.

**The limit** (`F4RHI_RTREFLECT_LIMIT`). A ray that comes back from right beside a lamp can be far brighter than its neighbours and shows as a white speck for a frame. With one ray in four
pixels it is held to twice the brightest traced neighbour. With more rays the limit brings nothing and takes 3 to 5 % of the light, so it is off.

Mass Fusion's lobby, two launches; flicker: mean change from one frame to the next, % of the picture's range, standing at the wall trim; specks: single bright
dots that last one frame, a frame, while the view turns:

| | frame time | trace pass | flicker | specks |
|---|---|---|---|---|
| no reflections | 7.77 ms | - | 0.020 | 0.5 |
| `lite`'s arrangement on metal (4 x 4, own filter) | - | 0.17 ms | 0.192 | 1.1 |
| every pixel | +1.06 ms | 0.87 to 1.0 ms | 0.004 | 0.2 to 0.5 |
| 1 in 2 | +0.74 ms | 0.50 to 0.58 ms | 0.004 | 0.8 |
| 1 in 4 with the limit | +0.55 ms | 0.32 to 0.36 ms | 0.010 | 1.0 |
| 1 in 4 without it | +0.55 ms | 0.32 to 0.36 ms | 0.030 | 1.0 |

By eye, in motion: every pixel clean; 1 in 4 slight specks when looking around, steadier with the limit; 1 in 8 speckled. A walk through Boston at DLSS quality with 1 in 4 and the limit: average 7.94 ms,
slowest hundredth 10.1 ms. That became the default.

**Every pixel after all** (28 Dec 2026, DLSS quality with frame generation). In play 1 in 4 left fine dark grain on all metal, plainest on the canopies of the Mass Fusion building over
burning barrels: single pixels without the reflection, others every frame, on the smooth paint and not on the rust beside it. With a ray for every pixel it was gone. The trace took 0.15 ms with
1 in 4 and 0.34 to 0.53 ms with every pixel in that street. Contact shadows had been suspected first; switching them off changed nothing.
Tried and dropped (2489ba38, undone): every pixel starting from the mean of the rays around it (5 x 5 pixels), the traced one adding what its own ray says beyond that. By eye as grainy as before, and
the wider search cost about 0.15 ms more in the resolve: 0.48 ms for trace and resolve together against 0.52 with every pixel.

**Cost elsewhere** (every pixel / 1 in 4): ArcJet +0.89 / +0.44 ms, the Red Rocket station outdoors +0.27 / +0.24 ms. It follows how much metal is in view: sky, road and plants get no ray.
Textures: 206 MB (4 x 4 with its own filter: 99 MB).

**Without Ray Reconstruction** the pass falls back to one ray for 4 x 4 pixels and its own filter, which speckles; `_RAYS` does nothing then.

**Where a hit's light comes from** is as in section 8: last frame's picture where it shows the point, otherwise lit by the pass (ambient, sun and one lamp, one colour a texture).
Not done: textures at the rendered size in place of the output's (about a third of the 206 MB); texture detail on hits outside the picture.

**Not run yet on this state:** `rt_test`, `refl_test`, `rr_test` and `lights_test` since the raw rays, `_RAYS` and the limit were added. Run
since: options, metal rules, composite, GGX (all passed, before 1 in 4 became the default). A check of the three ray counts (same light on average, a distance for every reflecting pixel) is written and not built.
