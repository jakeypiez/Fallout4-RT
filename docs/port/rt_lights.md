# Local lights lit and shadowed by ray tracing (`F4RHI_LIGHTSHADOWS`, check R11)

Branch `w3-lights`, 2026-12-24. **Nothing here was run in the game.** Every game offset is from reading the source.
Marks as elsewhere: (S) read in the source or built, (T) shown by the offline test, (G) needs the game.

## 1. What it does

With `F4RHI_LIGHTSHADOWS=1` the game no longer draws its local lights (point, hemisphere and spot lamps, with or
without a shadow map of their own). `f4rhi.dll` lights every pixel from all of them in one pass, with the game's own
lamp maths, and shadows that light with one ray a pixel. So every lamp casts a shadow, and the cost depends on the
screen and hardly on the number of lamps (T: 50 times the lamps, 1.25 times the GPU time).

This is "option (a)" of the two that were weighed: the DLL owns the local-light direct term. Option (b), a mask
applied to the game's own draws, was not built.

The default is off. With the switch unset no code of the pass runs and the game's function takes its old path.

## 2. Design

### 2.1 The pass (`rhi\rt\rt_lights.hlsl`, `rtp::Passes::Lights` in `rhi\rt\rt_passes.cpp`)

Each frame the DLL collects the lights the game was about to draw (section 3), puts them in a grid over the view
(the grid of the indirect pass, `BuildLightGrid`), and runs these steps over the rendered rectangle (2.5; the
denoiser works at half its resolution, 2.6):

1. **trace.** For the pixel's grid cell, compute the game's exact unshadowed diffuse `Ud` and specular `Us` summed
   over the cell's lights. One light is then drawn with probability in proportion to what it gives this pixel
   (`Luma(albedo * diffuse + specular)`), and one shadow ray is sent to it. The ray's answer becomes an estimate of
   the *share* of the unshadowed light that arrives: colour for diffuse, one number for specular.
2. **accumulate** (only in cells with more lights than are looked at, see 2.2): `Ud`, `Us` averaged over frames.
3. **denoise** of the two shares (temporal accumulation + edge-aware blur; the denoiser of the sun's soft shadows),
   at half resolution after a **down** step.
4. **resolve:** light target 33 gets `Ud * shareDiffuse / 3`, target 34 gets `Us * shareSpecular`, added by a
   Direct3D 11 fullscreen draw with additive blend, where the game's own lamp draws would have added them.

Why the split into "exact unshadowed light times a share": the unshadowed part carries all the detail (falloff,
cones, highlights, normal maps) and is computed exactly, without noise, so it needs no denoising and cannot be
blurred. Only the share is noisy, it is between 0 and 1, and it is smooth except at shadow edges, which is what a
denoiser handles well. With no occluder in reach the share is exactly 1 and the picture is the unshadowed picture
bit for bit, which is what makes the look comparable with the game's (section 4).

Details that turned out to matter (each found by a failing check):

- **The share estimate is centred on last frame's denoised share** (control variate): `x = c + (visible - c) *
  weight`. Without it, a lit pixel with one of several lamps hidden jumps between values far from the truth.
  (`RT_LS_CENTRE`, always on in the game.)
- **Pixels no lamp reaches** send a ray to the nearest lamp anyway (or keep last frame's share); otherwise they
  carry "share 1" and the blur spreads it into the shadow beside them.
- **Normals are decoded from the game's normal target (27) itself**, not from the passes' half-float geometry
  texture: the shortened normals dimmed tight highlights by 5 to 15 %.
- **Shares of 0.98 and more snap to 1**, so open floor is exactly the unshadowed light.
- The ray stops `F4RHI_LIGHTSHADOWS_NEAR` (16) units short of the lamp, so the lamp's own fixture does not hide it,
  as with the older `F4RHI_LIGHTNEAR`.

### 2.2 Many lights: candidates and reservoirs

A pixel looks at up to `F4RHI_LIGHTSHADOWS_CANDIDATES` lights (K, default 32, at most 128).

- Cell with at most K lights (every place measured in the game so far: 18 to 27 lamps in view in most places, 185
  in `ConcordMuseum01` in the whole view): all are computed, nothing is estimated but the share.
- Cell with more: the grid builder orders the cell's list by the most each light can give the cell. The first 3/4 K
  are computed exactly, 1/4 K are drawn from the rest (stratified), and the sum is an estimate that step 2 averages
  over frames. A reservoir a pixel (light, weight, count) carries the choice; it can be merged with neighbours'
  (spatial reuse) and with last frame's (temporal reuse) as in ReSTIR DI. Visibility is not part of the reservoir's
  weight, so reuse can never make a lit pixel dark.

**What the measurements said about reuse** (T, 200 lamps packed into one room, 99 in a cell, error against brute
force after 32 frames): no reuse 2.04 %, spatial 2.60 %, spatial + temporal 3.61 %, temporal alone 8.51 %. With
K = 32 and ordered lists the proportional draw is already close to the best possible, and temporal reuse makes
neighbouring frames choose the same lamp, which the temporal denoiser then cannot average away. With K = 8 reuse
does help the worst region (worst block 0.95 down to 0.23–0.33). So: spatial on, temporal **off** by default,
both only act in cells with more than K lights, and both have switches.

### 2.3 NVIDIA's SDKs

RTXDI (`<toolchain folder>\rtxdi`) and NRD (`<toolchain folder>\nrd`) are on disk and approved.

- **RTXDI is not used.** Its resampling answers "which of thousands of lights matters here"; the design above
  computes the unshadowed light of up to 32 lights exactly and needs a sampler only for the share, where
  proportional sampling is already near optimal (numbers above). RTXDI would need its own bridge (light buffers,
  its reservoir format, its BRDF hooks pointed at the game's maths), could not be committed, and would make the
  build depend on a folder outside the repo. Nothing from that folder was run, copied or included; the build is as
  before without it. If a place turns up with thousands of lamps in one grid cell, its ReGIR or presampling would be
  the thing to add behind the same pass.
- **NRD is another branch's work** (`w3-nrd`, `rhi\rt\rt_nrd.{h,cpp}`). This pass calls its denoiser through
  `rtp::Passes::denoiser`, a `std::function<int(list, const DenoiseJob&)>`: noisy signal (rgb or alpha), the passes'
  geometry texture (depth, normal, roughness), motion, history and output textures. Empty (the default) means the
  project's own denoiser. The answers and the signal made for NRD's SIGMA are in 2.6 and 2.7.

### 2.4 Two-device mode

Written for and tested with one device (native mode). In two-device mode the same code runs: the two game targets
read (albedo 26, material 30) and the two results go through shared textures (`ShareAs`) and the existing
fence/wait calls, which costs two more cross-device waits a frame than native. That path compiled but was never
executed; treat it as untested (G).

### 2.5 Render scale and jitter

Under DLSS the game draws into the top-left corner of full-size targets (quality at 3840x2160: 2560x1440) with a
projection shifted by a fraction of a pixel each frame. The pass follows the convention `w3-rtscale` uses for the
other passes, so the two merge with little overlap:

- `Frame::c.size` is the **rendered rectangle**, not the targets' size. `Passes::Bind` clamps it to the targets
  and every dispatch covers the rectangle only. `RenderWidth()` / `RenderHeight()` give it back.
- Every read of a game target in `rt_lights.hlsl` (albedo 26, normal 27, material 30, depth, motion) goes through
  one set of helpers (`GDepth`, `GNormal`, `GMotion`, `GAlbedo`, `GMaterial`) that clamp to the rectangle's last
  pixel; nothing outside the corner is ever read.
- All of the pass's textures have the rectangle's size (the denoiser's half of it). They are made when first
  needed and remade when the rectangle changes, which is also a history reset. In `f4rhi.cpp` the shared copies of
  targets 26 and 30 and the two result textures have the rectangle's size as well; the copies in and out are boxes
  of the corner, and the additive Direct3D 11 draw has the rectangle as its viewport, so targets 33 and 34 are
  written in the corner only.
- Jitter: `Constants::jitter` / `prevJitter` (pixels; the same two lines `w3-rtscale` adds). `clipToWorld` is the
  jittered matrix the picture was drawn with, so world positions are exact; motion vectors and `worldToPrevClip`
  carry no jitter. The game's lamp shader reconstructs position the same way (`df_light.hlsl`: pixel centre times
  1 / render size), so the look matches under scale too. **`f4rhi.cpp` on this branch leaves both jitter fields
  at 0: filling them is `w3-rtscale`'s change**, and the lights pass picks them up from the same `Constants`.

Merge notes for `w3-rtscale` (it had only working-tree changes when this was written): the `Constants` lines for
`jitter`, `prevJitter`, `geoNormalReach` are identical and sit after the `litScale` row, the lights' fields follow
(`sizeof(Constants) == 576` here); `Dispatch(..., extB, bits, extA)` has one more trailing argument than theirs;
the `Bind` block that sets `rw_`, `rh_`, `rhw_`, `rhh_` is the same; in `p_d` this branch uses bit 4 in the
temporal step and bit 8 for "not the indirect light's clamp at scale 2" (theirs uses 4 in the à-trous step).

### 2.6 Half-resolution denoising, raw output, the denoiser hook

- **Half resolution (default, `F4RHI_LIGHTSHADOWS_HALF=1`).** A `down` step averages the four full-resolution
  one-ray shares of each 2x2 block (weighted by "same surface" and by the unshadowed light each multiplies); both
  denoise chains run on the half-size geometry texture the indirect pass already makes; `resolve` brings the
  shares back with a bilinear x depth-plane x normal weight and, where no half-resolution neighbour is on the
  pixel's surface, uses the pixel's own one-ray estimate. The unshadowed light stays full resolution, so falloff,
  highlights and normal-map detail are untouched; only shadow edges are a half-resolution signal.
- **`F4RHI_LIGHTSHADOWS_ATROUS`** (3; 1 to 5): filter steps. **`_DENOISE=1`**: one chain, specular follows diffuse.
- **Raw output (`F4RHI_LIGHTSHADOWS_DENOISE=0`, `Settings::lightsRaw`).** No denoiser, no centring on last frame,
  no reuse, nothing carried between frames: each frame is `unshadowed x one-ray estimate` and its mean over
  frames is the right picture (check 13). Meant for a denoiser of the composed frame (DLSS Ray Reconstruction,
  `w3-rr`). Costs the trace and the resolve only.
- **The hook** answers each job with `DENOISE_BUILTIN` (0: the project's denoiser does it), `DENOISE_DONE` (1: the
  hook wrote `job.out`) or `DENOISE_RAW` (2: nobody denoises this). When every job of a frame is answered RAW the
  next frames run exactly as raw output. With a hook set the shares are offered at full resolution.
  **Merge note for `w3-nrd`:** the hook's type changed from `bool(const DenoiseJob&)` to
  `int(ID3D12GraphicsCommandList4*, const DenoiseJob&)`, and `DenoiseJob` gained two trailing members (2.7).

### 2.7 The signal for NVIDIA's SIGMA (`Settings::lightsSignal`, hand-over to `w3-nrd`)

`w3-nrd` measured SIGMA several times cheaper than the project's denoiser on the sun's shadow but could not take
the lamp shares, which carried no occluder distance. With `passes.settings.lightsSignal = true` **and** a hook
set, the trace finds the *nearest* occluder toward the chosen lamp (not the first) and writes one RGBA16F texel:

    rgb = light through (1 1 1 visible, 0 0 0 hidden)
    a   = penumbra radius = min(0.5 * lightDiameter * distOcc / max(distLight - distOcc, 1e-6), 32768)
          65504 where the ray met nothing; 0 (with rgb 0) where the surface faces away or no lamp lights the pixel

That is `RtNrdPenumbraLocal(distOcc, distLight, lightDiameter)` of `rt_nrd_pack.hlsli` with `kRtNoOccluder`
(here `LsPenumbra` and `kLsNoOccluder` in `rt_lights.hlsl`; use theirs at merge). `lightDiameter` is twice
`F4RHI_LIGHTSHADOWS_SIZE`. The hook is offered one job a frame named `"lights signal"` with `job.signal` (the
texture), `job.lightDiameter` and `job.out` (RGBA16F, rectangle size). If it answers `DENOISE_DONE`, the rgb of
`job.out` is used as the share of both the diffuse and the specular light; after any other answer the two
ordinary share jobs are offered in the same frame, as without the signal (reservoir reuse is off in this mode: the
signal uses a reservoir's texture slot). There is no environment switch for it: `f4rhi.cpp` sets the flag where it
installs the NRD hook. Check 14 compares the texel with occluder distances found on the CPU triangle by triangle.

What is and is not sound about sending it through `SIGMA_SHADOW_TRANSLUCENCY`:

- **Sound:** the chosen lamp is drawn in proportion to what it gives the pixel (`albedo x diffuse + specular`), so
  the mean of its visibility *is* the share of the pixel's combined lamp light that arrives. One denoised number
  times the exact unshadowed diffuse and specular is a correct picture wherever both are shadowed alike.
- **Lost:** separate diffuse and specular shares (a highlight from a hidden lamp on a surface lit diffusely by a
  visible one keeps part of its brightness) and the colour of the share (a red lamp hidden beside a white one
  dims the pixel neutrally instead of removing the red). The built-in path keeps both; the switch table's
  "one chain" row (2.9 to 3.0 % against 1.6 %) shows the size of the first loss.
- **Not sound: packing the two share estimates into the translucency's colour channels.** They are not
  visibilities: they are centred on last frame's value and weighted by the lamp's colour over the mixture, so they
  go below 0 and above 1 (the raw mode clamps at 4), and SIGMA's translucency is an 8-bit 0..1 value tied to one
  occluder distance. Clamped, they would be biased.
- **A limit of SIGMA itself here:** it blurs by the penumbra radius, and a point lamp (`_SIZE=0`, the default)
  has radius 0 behind every occluder, so it has nothing to blur with; the noise in this pass is mostly *which lamp
  was picked*, not the penumbra. It needs `F4RHI_LIGHTSHADOWS_SIZE` above 0 and is at its best with few lamps a
  pixel. NVIDIA's own answer for many lights is a radiance denoiser (ReLAX / ReBLUR) on the lit result; with the
  hook that is the two ordinary share jobs, which need no change here.

Cost: the nearest-occluder trace measured no slower than the first-occluder one (0.76 against 0.80 ms at
2560x1440, 200 lamps; within the noise of a shared card).

### 2.8 The player's own body, and first-person pixels without their projection

*The body.* In first person the game hides the player's third-person body; `F4RHI_PLAYERSHADOW` keeps it in the ray
tracing scene with a mask bit of its own (`RT_MASK_PLAYERBODY`, `g_rtBody` in `rt_common.hlsli`), so that it casts a
shadow on the world while rays that start on the arms and the weapon (depth <= depthMin) never meet it.
`LampSurface` sets that up for every ray of this pass.

The body stands at the camera, so every lamp behind the player throws its shadow, large, onto whatever the player
looks at; with a point for a source the edge is a hard line across the picture. `F4RHI_LIGHTSHADOWS_BODYSIZE`
(default 8 units, 0 off) gives the body a source radius of its own whenever the lamps' (`_SIZE`) is smaller: the
pixel's ray leaves the body out, and where it arrives a second ray, whose mask is the body's bit alone, goes to a
random point of a disc of that radius around the lamp (at most a quarter of the distance to the lamp, as `_SIZE`).
Everything else keeps its hard edge. The second ray is sent only for world pixels, only while a body is in the scene
(the constant is 0 otherwise) and not when the pass writes the signal for SIGMA (2.7: one occluder distance a pixel).
Cost: one ray that can only meet the body's few instances; in the offline room with a body, measured beside a
running game, about 0.02 ms at 2560x1440 and 0.25 ms at 3840x2160, and nothing while no body is in the scene.

*A bulb inside its shade.* The game models lamps with the light at the bulb, inside the lamp's mesh, and draws
most of them without a shadow, so the light shines through the shade. A ray toward such a light stops
`F4RHI_LIGHTSHADOWS_NEAR` (16) units short of it, a quarter of the way at most - not enough for a shade 30 or 50
units across, which then keeps all the light in except what its opening lets out. A light that has a glowing shape
within the reach that makes it a fixture (8.2 rule 11: its bulb or shade) therefore stops its rays past that
shape's far side: distance to the shape + twice its radius (each capped by `F4RHI_LIGHTCLASS_SHAPE`) + 4 units,
`F4RHI_LIGHTSHADOWS_SHADE` (64; 0 off) at most, kept in the light's flags (bits 10..15, units of 4; `LampStop`), and
never more than half the way from the pixel to the light, so that things close to a lamp still shadow what is far.
It needs the glowing shapes, which the scene has while classes are worked out (they are whenever the switch is on).
Not covered: a shade that does not glow (no emit colour, or an effect-shader glow plane), and a light the game
placed inside a wall or a piece of furniture - that is a fill, and `F4RHI_LIGHTFILL` decides about it.

*First-person pixels.* Their place is rebuilt with the game's inverse first-person projection (3.1). When the
game hands none over (`RT_LS_FP_MATRIX` missing) the pixel is taken to be 40 units along its line of sight
(`RT_LS_FP_REACH`), lit by the lamps as that place is, and sends no ray whatever `_FP` says. It is never left out:
the game's own lamp draws are not made while the pass runs, so a pixel left out is black (the first in-game run).

## 3. The game side

### 3.1 Where the lights are taken

`DrawWorld::DeferredLightsImpl` (0x1428529b0, `src\f4staging\f4blk_142850000_2_f5_mnipoint3-nipoint4.cpp`) is the
one game function changed. It looks up `F4RHI_LightShadows` in `f4rhi.dll` once (GetModuleHandleA + GetProcAddress)
and does nothing new when the export is missing or answers 0.

`F4RHI_LightShadows(stage, light, technique, rendererData, renderTargetManager, secondTarget)`:

- stage 0, once before the point-light loop: the plan. Bit 0 on, bit 1 "leave out the shadow-map draws of taken
  lights", bit 2 "leave out their accumulation too".
- stage 1, for each light after the game has chosen its technique: 1 = taken (the game queues the lens flare and
  goes to the next light), 0 = declined (the game draws it as always).
- stage 2, after both loops, before `NVGodrays::EndAccumulation`: the pass runs and its result is added to targets
  33 and 34.

What the DLL reads of a light each frame (`LightShadowsRead`, once, at stage 1; stage 2 uses what was read, so a
light the game has been told not to draw cannot drop out): position, radius, colour
`pow(diffuse, 2.2) * fade (+0x10) * dimmer` (so flicker, fades and scripted dimming arrive as the game computed
them that frame), the falloff constants, the spot direction and cone, and from the technique: specular (0x200),
spot (0x400), attenuation only (0x800), ignore roughness (0x4000), ignore rim (0x8000).

**The kinds of light** (the shape at BSLight +0x180, chosen by `TESObjectLIGH::GenDynamic` and stored by
`BSLight::SetShape` 0x14285cd80):

| shape | what | here |
| --- | --- | --- |
| 2 sphere | a point light | taken |
| 6 cone | a spot (technique 0x400; exponent and cosine of the half angle at +0xa0 / +0xa4) | taken |
| 3 hemisphere | a point light cut to a half space (the game's one-map parabolic shadow lights) | taken |
| 5 box | a point light whose reference is linked to a box primitive: the point light's shader drawn through a box-shaped stencil volume. Centre and half extents at +0xa0 / +0xac (where a spot keeps its cone), rotation rows at +0x60 / +0x70 / +0x80; the game's CPU test (0x14285be50) is `abs(dot(p - centre, row k)) <= half k` | taken since the second round: `RT_LIGHT_BOX`, the same test in `Lamp()`, the box's record in the light buffer past the lights. `F4RHI_LIGHTSHADOWS_BOX=0` leaves them to the game, `2` takes them without the box |
| 0 none, 1 screen, 4 custom | no light volume this pass can stand in for | declined |

Each kind is taken whether or not the game gave it a shadow map (technique bit 31).

**Declined lights are drawn by the game exactly as without the switch**: a shadow-casting one is accumulated,
its shadow map drawn and applied; any other is drawn unshadowed (the older one-ray `F4RHI_LocalLights` shadows
stand down while the pass has a plan, so such a light has no shadow at all). None is lost. The kinds:

| declined for | why | what could be done |
| --- | --- | --- |
| a projected texture (technique 0x1000) | taken since 2026-12-30 (below). Declined only with `F4RHI_LAMPGOBO=0`, or if its picture cannot be shared | - |
| a negative colour, fade or dimmer | "negative lights" (LIGH flag 0x4) take light away; the pass's shares assume light is added | - |
| further than `F4RHI_LIGHTSHADOWS_RANGE` (8,000) + radius from the eye | the light grid ends there | raise the switch (up to 60,000; the grid's cells grow with it) |
| more than 1,000 lights in a frame | buffer size | - |
| a shape of the table's last row | | - |
| unreadable | no NiLight, a radius outside 0.01..100,000, a position, falloff, cone or box that is no finite number, or a fault while reading | each has its own count in the log |

*Projected-texture lights* (`rhi\rt\gobo.inl`, `Gobo` in `rt_lights.hlsl`; `F4RHI_LAMPGOBO`, on). The game has 115 kinds of light that
throw a picture, placed some 3,300 times: ceiling fans, fire barrels, klaxons, caged bulbs, water. While they were declined the game
drew them, and with no shadow map their light went through roofs and walls: a ceiling fan's blades turned on the ground outside the
house. Now each picture is copied once, with smaller copies for a distance, into a texture both devices can read (30 at a time, at
most 1,024 texels wide), its number and the light's rotation go into a second record, and `Lamp()` multiplies by it as the game does.

- **Shadow rays of such a lamp stop up to 32 units short** (`F4RHI_LAMPGOBO_SKIP`; half the way at most). The picture is the shadow
  of what the lamp sits in, a torn shade, a cage or a barrel's grating up to 28 units away, which must not shadow it again.
- Hits of indirect and reflection rays are lit by these lamps too, without the picture.

*Walls close to a lamp* (`F4RHI_LAMPWALLS`, 2). Every lamp's shadow rays stop short of it, for its own bulb and shade. A lamp 10 units
from a wall therefore lit the room behind that wall. Now a wall or ceiling in that last stretch stops the light:

- **Once a frame, for each lamp** (`rt_lights.hlsl`, `walls`): 128 rays go out from the lamp, as far as its shadow rays may stop short.
  A surface they meet is a wall if it goes on in its own plane for 48 units on both axes (looked for at 24 and at 48), faces the
  lamp, and at least 3 rays met it. Up to 8 planes a lamp are kept, for up to 1,024 lamps.
- **For each shadow ray** (`LampWallAt`): where the pixel's line crosses such a plane in the stretch left out, a short ray looks
  whether something is there. The other rays pay for a comparison only.
- **0** is the state before, **1** checks what the camera sees, **2** also hits of indirect and reflection rays.
- **A first version** searched for walls at every pixel and left its code in the indirect trace, which cost 12 % of that trace
  even when switched off.
- **A false wall, found and fixed:** in Diamond City's Security office two lit walls went dark (about a quarter of one picture). The
  lamp there stands in a floor lamp (`Floorlamp01On`); most likely its own shade passed for a wall, because the ceiling or other
  things near its plane were taken for its other end. With the stricter test above the walls are lit again (1.7 % of that picture
  darker, 2.0 % brighter, which is noise). `lights_test` has a case that fails with the looser test.

The every-600-frames log line `lamps: kinds a frame` (6) has a count for every row of both tables, each as
"all / shadow-casting in the game", and for a declined shape its value.

**The first-person projection** (`LightShadowsFrameData`): the game's lamp shaders rebuild first-person pixels
with cb12 rows 24..27, which `Renderer::SetPerFrameConstants` 0x141d11160 copies from the renderer shadow state's
camera data (`kInv1stPersonProjMat`, +0x8a0 of the state, the state at +0x1b70 of the context);
`DrawWorld::DeferredPrePass` 0x142850cb0 writes the transposed inverse of the first-person camera's projection
there each frame, before the lights are drawn. It is read from the context the calling thread renders with (DAT_146a8cb20,
a thread-local variable of the executable, read through the thread's storage block: `GameThreadLocal`) when that
is set, else from the default context (DAT_1461ddc68). The per-camera cache's entries have a field of the same name at +0x1d0
that the game never writes: the first version read that one, got zeros on every frame of the first in-game run, and
left the arms and the weapon black. If the shadow state holds no usable matrix, the same matrix is worked out from
the first-person camera's cache entry (`*(NiCamera**)0x1467232f8`, projection at +0x90); if that fails too: 2.8.
The log names the source whenever it changes.

The tiled-lighting path is held off under the switch (as under the older local-light switch), and the older
one-ray `F4RHI_LocalLights` shadows answer 0: the new pass replaces them.

**The pass assumes the tiled path is off, and until main 76fd53a7 it was not always.** A light reaches the pass
only through its own deferred draw (stage 1 is called where the game is about to draw one light). The game's
tiled path shades most unshadowed lights in one compute pass with no draw of their own, so in a frame where it
runs those lights never reach stage 1: they are not taken, not shadowed, not classed, not in the census, and
`F4RHI_LIGHTFILL` cannot touch them - the game lights them itself, unshadowed, together with its own ambient
term. (Not twice: a light is either in the tiles or drawn by itself, so nothing here adds a tiled light a second
time.) Up to `lights-s2` only the per-frame flag was cleared, and the game set it again in any view holding
enough lights (its light culling at 0x142813990; setting at exe+0x38c9410), so in-game lamp pictures and
censuses before 76fd53a7 (`F4RHI_TILEDHOLD`) are a mix of the two paths by view: rooms could read brighter and
less shadowed than the pass makes them, a census could miss the unshadowed lights of a busy view, and the
`lights a frame taken` figure dips in such views. In the first census log the lists did hold unshadowed lights
(18 to 48 taken a frame with 0 to 1.5 of them shadow-casting in the game), so the tiled path was off in most of
those frames, but which pictures were clean cannot be told afterwards. Judgements about which rooms are dark
(Valentine's office among them) wait for the retake on a build with the hold; main's log line `the game's tiled
lighting flag was found set on N of the last 600 frames` says whether a run was clean.

### 3.2 Shadow maps of the game's own shadow-casting lamps (`F4RHI_LIGHTSHADOWS_MAPS`)

Where they are made (S): the shadow-light loop of the same function. For each light: `UpdateCameras`, a portal
test, `UpdateQueuedLight`, `Accumulate(&DAT_1467233c0)` (walks the scene from the lamp: main-thread time), then
`RenderShadowMaps(0xff)` (draws: main-thread and GPU time), then the spot's god-ray volume
(`NVGodrays::RenderVolume`), the light's own draw, and volumetric scattering (effects 0xaa–0xaf).

Who reads those maps (S): the light's own deferred draw; the spot god-ray volume; the engine's volumetric shafts of
local spots. No forward or blended shader samples them in the main view (`docs\port\rt_forward.md`). Under the
switch the first reader is gone for every taken light, so a taken light with neither of the other two readers due
that frame has no use for its maps. The game-side test is `mapsRead`: if a god-ray volume or volumetric scattering
is due for this light, the maps are made as before and only the light's draw is left out.

| `F4RHI_LIGHTSHADOWS_MAPS` | what the game does for a taken shadow light whose maps nobody reads |
| --- | --- |
| 0 (default) | accumulates and renders its shadow maps as before (wasted work, known-safe) |
| 1 | accumulates, then drops the passes (as the sun-cascade skip, `main_thread_cost.md` section 9): the draws are saved, the scene walk is not |
| 3 | does not accumulate either; only honoured when the caster feed is running (`F4RHI_CASTERS=1`), otherwise acts as 1 |

Why 3 needs the caster feed: objects behind the camera reach the ray tracing scene when a shadow view accumulates
them (`FUN_14282d800` → `F4RHI_Geometry`). Without any accumulation an off-screen pillar would cast no ray-traced
shadow. The feed supplies them independently.

Why the default is 0: the skip touches game state nothing offline can exercise. Open points (G): whether dropping
the passes of a local light's accumulator is as harmless as it is for the sun's; whether `shadowMapCountData` or
another per-frame count expects the draws to have happened; whether a light whose maps were skipped for many
frames comes back clean when a god-ray volume starts to read them. Focused shadow lights
(`Main::SetupShadowFocus`, 0x140d3dc10) are another block and are untouched.

## 4. What matches the game and what does not

Matches (T, section 5.1, compared against the game's own lamp pixel shader source `rhi\lighting\df_light.hlsl`
compiled as the game's model and drawn lamp by lamp): falloff curve and its 0.001 cut, spot cone, Oren-Nayar
diffuse, rim, specular, hair (view-space direction, shift and scale constants read from the game at 0x1438c4d60…),
first-person pixels (own depth scale and inverse projection), attenuation-only lamps, ignore-roughness and
ignore-rim variants, the /3 into target 33. With `F4RHI_GGX=1` the lamps use the GGX replacement's maths instead
(`F4RHI_LIGHTSHADOWS_GGX` overrides either way).

Does not match, known:

- Lights declined (3.1) are drawn by the game: unshadowed, or with their shadow map, as before.
- World depth is reconstructed exactly; the game's shader uses a slightly different constant (1.01 d − 0.01 against
  (d − 0.01) / 0.99). The difference is inside the 0.04 % measured.
- A hemisphere lamp is treated as a half-space cut, a pixel at exactly `distance >= radius` gets 0.
- First-person pixels (weapon, arms) are lit but not shadowed unless `F4RHI_LIGHTSHADOWS_FP=1` (the first-person
  model is not in the ray tracing scene at its drawn position). Without the game's first-person projection they
  are lit from a stand-in place (2.8): close for lamps some way off, wrong in detail for a lamp within reach.
- The player's own body throws a soft-edged lamp shadow (source radius 8) while every other caster's is hard (2.8).
- A box light is cut off exactly at its box, as the game's stencil volume cuts it; a cone or hemisphere light drawn
  with the plain point technique is not cut to its volume.
- The debug light sphere the game can draw for a light is not drawn for taken lights.
- In a cell with more than K lights the unshadowed light is an average over frames, not exact (2.2).
- Shadows are hard-edged unless `F4RHI_LIGHTSHADOWS_SIZE` gives the lamps a radius; the game's shadow-mapped lamps
  had filtered edges, its other lamps had no shadow at all. **This is the intended visible change.**
- Blended and forward surfaces (glass, particles, hair cards drawn forward) are lit by the game's forward shaders as
  before; they do not go through this pass.
- Shadow edges are denoised at half the rendered resolution (2.6); `F4RHI_LIGHTSHADOWS_HALF=0` for full.
- Memory: 5.3.

## 5. Offline test (`rhi\rt\test\lights_test.cpp`, `build.ps1 -Run`)

RTX 5090. The baseline is **3840x2160 output**. Two configurations, both run by `build.ps1 -Run`:

- **quality**: the picture is the top-left 2560x1440 of 3840x2160 targets whose remainder is filled with harmful
  values (the depth of a surface, bright albedo, random normals and motion) - what DLSS quality gives the pass;
- **full**: 3840x2160 rendered (`lights_test.exe <dir> -size 3840 2160 -target 3840 2160`) - native or DLAA.

A room of 19 objects (walls, a thin wall with lamps in a closet behind it, pillars, a table, a bar, a hair-shaded
box, a moving box, a first-person ball). "Error" is the summed absolute difference from the reference over the
summed reference. All checks pass in both; the existing `rt_test` still passes.

### 5.1 Results

| check | quality (2560x1440 of 3840x2160) | full 3840x2160 |
| --- | --- | --- |
| Look, 16 lamps, no rays, against the game's shader drawn lamp by lamp | world 0.036 %; hair 0.040 %; first person 0.024 % | 0.036 %; 0.041 %; 0.024 % |
| 20 lamps against brute force (a ray to every light) | 1.15 % after 1 frame, 0.70 % after 32; worst 16x16 block 3.8 % | 1.08 %, 0.65 %; 3.0 % |
| still view, frame to frame | 0.024 % | 0.020 % |
| soft edges (radius 8) against 64 rays a light | 0.70 % | 0.66 % |
| open floor (every lamp visible within 32 px, every pixel examined) | 99.990 % of 1.22 M pixels equal the unshadowed light to 0.2 %; worst 0.24 % | 99.999 % of 3.27 M; 0.24 % |
| thin wall, only the closet lamps on | 0.00000 % of their light arrives | 0.00000 % |
| 200 lamps (99 in a cell), 32 frames | 1.65 %; worst block 5.7 % | 1.56 %; 5.0 % |
| 1,000 lamps (239 in a cell) | 4.36 %; worst block 10.5 % | 4.27 %; 10.0 % |
| camera moving 10 units a frame, 200 lamps, 16 frames | 3.89 %; worst block 45 % (disoccluded strips start from one ray) | 3.68 %; 47 % |
| box moving; 8 frames after it stops | 0.80 %; 0.71 % | 0.77 %; 0.67 % |
| brightest lamp removed and the light list reversed | 0.76 % the next frame | 0.72 % |
| **render scale** (check 11): 6 frames in the corner of the larger targets against the same frames with 2560x1440 targets | largest difference of any value 0 (tolerance 1e-6) | - |
| the rectangle changes size | the first frame equals a start from nothing (difference 0) | same |
| **jitter** (check 12): projection shifted up to half a pixel, 8 steps, still camera | 0.70 % from brute force against 0.70 % unshifted; the picture changes 0.70 % frame to frame where the brute-force picture of the shifted G-buffer changes 0.74 % | 0.65 % against 0.65 %; 0.47 % against 0.50 % |
| **raw output** (check 13) | a raw frame is the same whatever ran before; one frame 6.7 % off, the mean of 64 frames 1.02 % (worst block 2.0 %) | 6.7 %; 1.02 % (2.1 %) |
| the hook answering RAW / BUILTIN | the raw frame (difference 0) / the built-in full-resolution result (difference 0) | same |
| **SIGMA signal** (check 14), one lamp of radius 6, against Moller-Trumbore on the CPU | facing away 227 of 227 are `0 0 0, 0`; whole lamp in view 3,682 of 3,682 are `1 1 1, 65504`; wholly hidden 400 of 400 are `0 0 0` with the nearest occluder's distance recovered to 3 % + 8 units; 121 half-shadow pixels all one of the two forms | 454 of 454; 8,304 of 8,304; 884 of 884; 273 of 273 |

Before this round (2560x1440, shares denoised at full resolution): 20 lamps 1.04 %, 200 lamps 2.60 %, 1,000 lamps
5.08 %, still view 0.048 %, open floor 99.45 %. The half-resolution denoiser is more accurate on every row (each
half-resolution pixel starts from four rays, and the fallback to the pixel's own ray keeps thin features).

Switch table, 200 lamps, 32 frames, quality: as shipped 1.65 %; reuse over frames too 2.1; no reuse 1.5; reuse
over frames alone 3.6; raw 22.6 (one frame); one denoise chain 3.0; 8 candidates 9.9; not centred 1.8 (the
centring is kept: it is what makes the share exactly 1 where nothing hides a lamp); unshadowed estimate alone
1.54 %.

### 5.2 GPU time

8 rounds of 30 frames; of each round a step's median, of those the least. **The card was shared with the game
and other agents' tests throughout**, so every figure is an upper bound; the quality figures repeated within
0.1 ms over six runs, the full-3840x2160 ones did not (ranges given). The scene's upkeep and the geometry texture
(shared with the other ray tracing passes) are not counted.

Quality (2560x1440 rendered, the target was 1.5 ms):

| lamps | total | trace | accumulate | down | two chains (temporal + 3 steps each) | resolve |
| --- | --- | --- | --- | --- | --- | --- |
| 20 | 0.81 to 0.88 ms | 0.31 | - | 0.06 | 0.40 | 0.08 |
| 200 | 1.25 to 1.33 ms | 0.68 | 0.07 | 0.06 | 0.41 | 0.08 |
| 1,000 | 1.23 to 1.33 ms | 0.68 | 0.08 | 0.07 | 0.42 | 0.08 |

Before, at 2560x1440: 1.91 / 2.41 / 2.39 ms, of which the two full-resolution chains were 1.56.

On an RTX 4090 (29 December 2026, nothing else on the card): 1.18 / 1.91 / 1.94 ms. The test holds that card to 2.15 ms here
and 5 ms at full 3840x2160; the 1.5 and 4 ms limits were set on an RTX 5090.

Full 3840x2160 rendered: 1.90 to 2.14 / 3.40 to 3.86 / 2.85 to 3.68 ms for 20 / 200 / 1,000 lamps. The steps
that scaled cleanly: down 0.13, each temporal 0.08, each filter step 0.12, resolve 0.17 to 0.18, accumulate 0.17
(denoise and resolve together 1.25 ms). The trace read 0.94 ms with 20 lamps and 2.3 to 2.5 with 200 where 2.25
times the quality figure would be 0.70 and 1.5: either the card's contention or a real loss with more pixels;
it needs one run with nothing else on the card. (A later run, the game still up: 1.89 / 2.92 / 2.88 ms in all, which is what 2.25 times the quality figures predicts.) Shares denoised at full resolution, as before this round, cost
7.3 ms here in the same conditions.

Options measured at 200 lamps (quality; error after 32 frames from the switch table where it was measured):

| variant | time | textures |
| --- | --- | --- |
| as shipped: half resolution, two chains, three filter steps | 1.25 to 1.33 ms | 401 MB |
| shares denoised at full resolution (`_HALF=0`, as before) | 2.34 to 2.63 ms | 619 MB |
| half resolution, one chain (`_DENOISE=1`; error 3.0 % against 1.65 %) | 1.05 to 1.26 ms | 366 MB |
| half resolution, two filter steps (`_ATROUS=2`) | 1.14 to 1.36 ms | 401 MB |
| half resolution, one chain, two steps | 0.99 to 1.19 ms | 366 MB |
| full resolution, one chain | 1.56 to 1.78 ms | 478 MB |
| raw (`_DENOISE=0`) | 0.65 to 0.77 ms | 141 MB |

Two chains at half resolution were kept: one chain saves 0.2 ms and nearly doubles the error; a filter step less
saves 0.1 ms. After half resolution the trace is the larger part, and it is one ray a pixel.

### 5.3 Memory

Every texture is RGBA16F (8 bytes a pixel) of the rendered rectangle, made when first needed, released when the
rectangle changes; the 600-frame log line reports the total. At 2560x1440 one is 29.5 MB (half size 7.4), at
3840x2160 66 MB (16.6).

| textures | when | quality | full 3840x2160 |
| --- | --- | --- | --- |
| one-ray estimates; unshadowed diffuse; unshadowed specular; the two results | always (5 full size) | 147 MB | 332 MB |
| the denoiser at half size: down-sampled estimates, last frame's shares (2), and per chain history (2), moments (2), filter (2) | unless raw | 85 MB | 190 MB |
| two reservoirs, four accumulators of the unshadowed light | only in frames where a grid cell holds more than K lights | 170 MB | 380 MB |
| **total** | at most 32 lights a cell / more | **232 / 401 MB** | **522 / 902 MB** |

Raw output: 141 MB (316). Outside the pass, `f4rhi.cpp` keeps four shared textures of the rectangle's size
(copies of targets 26 and 30, the two results), and the geometry textures belong to the other passes.

Before this round everything was made at the targets' size at start, 200 bytes a pixel: 0.7 GB at 2560x1440 and
1.6 GB with 3840x2160 targets whatever the render scale. What was cut: the rectangle's size instead of the
targets' (2.25 times under quality); the denoiser's twelve textures at a quarter of the pixels; reservoirs as
RGBA16F and, with the accumulators, only when a cell needs them; the diffuse result written over the estimates
when the denoiser runs at full resolution. Still possible and not done: resolving in place into the unshadowed
textures (two fewer, 59 MB at quality); R11G11B10 for results and unshadowed light (half of those four, at some
loss in dim rooms that would need a check against the look test).

### 5.4 What this proves and what it cannot

Proved offline: the lamp maths equal the game's shader's; shadows are where brute force puts them; no light
through a wall; behaviour when things move; cost on this card in a small scene.

Only the game can show: that the values read from the game's light objects are what its shader was given (colour
scale, fade, cone, flags); that targets 26/27/30 hold what the pass assumes at that point of the frame; the hair
and first-person constants; that skipping the draws leaves the rest of the frame intact (lens flares, god rays,
volumetric lights); everything about `F4RHI_LIGHTSHADOWS_MAPS`; the main-thread saving; the trace cost against the
game's real scene; two-device mode.

### 5.5 Checks 16 to 20 (after the first in-game runs)

- **16, no first-person projection.** The ball, three lamps 400 to 500 units behind a camera in the middle of the
  room, `LS_FP_MATRIX` cleared and `LS_FP_TRACE` set: no lit first-person pixel is black; block by block and in its
  diffuse light the ball is close to the picture with the matrix (limits: no 16 x 16 block under half, diffuse
  within 15 %); it equals brute force without rays there (no ray is sent); the rest of the picture is unchanged.
  (With the room's usual lamps, most of them in front of the camera, the ball shows rim light and highlights
  only, and those follow the direction to the eye, which the stand-in place has from the world camera's wider
  projection: such light lands elsewhere on the ball. That is the limit of the fallback, not of the check.)
- **17, box lights.** One boxed lamp without rays, the box's test redone on the CPU from the depth buffer: pixels
  3 units or more inside show what the lamp gives without a box, pixels outside show nothing. Twenty lamps of
  which six are boxed, against brute force after 32 frames.
- **18, the body's mask.** A box around the camera with `MASK_PLAYERBODY` alone, one lamp behind the player, rays
  from first-person pixels on. Brute force: the first-person pixels are identical, value for value, with the body
  present and absent (and lose all their light if the same box is an ordinary caster: their rays do cross it); the
  world pixels in the body's shadow are dark in the pass as in brute force.
- **20, a bulb inside its shade.** A bulb in the middle of a closed box 40 units across: with the usual stop of
  16 units the room is dark (the check that the shade does block); with the light's flags saying 40 the room is
  lit as without the shade, in brute force and in the pass, and pillars and table still throw their shadows.
- **19, the body's source size.** Without a body the picture is the same with and without it; with one, the half
  shadow (10 to 90 % of the lamp) covers many pixels where a point source leaves none, and the pass agrees with 64
  rays a light. The trace is timed with and without the second ray.

### 5.6 Check 24: projected textures and walls close to a lamp (`lights_test -gobo` alone, in the full run too)

RTX 4090, 2560x1440. Pictures against the game's own formula on the CPU, then:

| check | result |
| --- | --- |
| lamp 10 units behind a wall 8 thick, rays 40 short | 68.7 % of its light came through; 0.0000 % with the wall check |
| lamp in a closed shade 40 units across | 0.000 % of its light lost to the check |
| the same in a shade seen from inside, with two things beside it 4 units off its side's plane | 0.000 % lost (20.6 % with the looser test that failed in the Security office) |
| three lamps 12 units before a wall or under the ceiling, on their own side | 0.000 % apart |
| lamp 10 units before a free-standing screen | 0.0000 % from rays that stop 4 units short; 218.7 % without the check |
| time, 203 lamps whose rays stop up to 24 units short | 2.06 ms with the check, 2.05 without |
| time, a picture on every one of 200 lamps | 2.34 ms against 1.97 (the game has a few in view) |

## 6. Recipe for the in-game agent

Needs: the executable built from this branch (`devtools\build_custom.ps1`; with the deployed executable the switch
only turns the older one-ray lamp shadows off and logs nothing from "lamps:"), the DLL from this branch, native
mode, DXR. Usual environment as `docs\port\ingame_testing.md`. Start lists with `tai`, `tgm` and
`setgs fAutoVanityModeDelay 100000`.

**Every run is at 3840x2160 output.** Do steps 1 and 2 twice: natively rendered, and with `F4RHI_DLSS='quality'`
added to the environment (2560x1440 rendered into the corner of the targets). Under quality the 600-frame line
must read `rectangle 2560x1440 of 3840x2160`; natively `3840x2160 of 3840x2160`. Faults that appear only under
quality (lamp light shifted or stretched, a bright or dark frame of pixels along the right and bottom edge of the
picture, shadows crawling in a still view) belong to 2.5: for the last, check first whether `w3-rtscale`'s jitter
is in the build, since this branch alone leaves the pass's jitter at 0.

Log lines to read first (every run with the switch on):

- once: `lamps: F4RHI_LIGHTSHADOWS on: … (rays R, K lights of a cell looked at, flags …, shadow maps plan P, model …)`
- once: `lamps: material target format N` (or the albedo line)
- whenever it changes: `lamps: the first-person projection: from the shadow state of the context the game renders with (+0x8a0)` (or `from the default context's shadow state`, `worked out from the first-person camera's cache entry`, `not found - …`)
- every 600 frames: `lamps: X lights a frame taken (Y of them shadow-casting in the game); most lights in a grid cell N (frames with more than K: M); first-person projection: A frames from the game's shadow state, B worked out from the first-person camera, C without (arm's length, no rays); the body's source size in use / idle / off; T ms a frame on the CPU, waits included; plan P; rectangle WxH of WxH, the pass's textures N MB (and four shared ones of the rectangle's size)`
- every 600 frames: `lamps: kinds a frame, all / shadow-casting in the game. Taken: point …, spot …, hemisphere …, box …. Declined (…): … in all: projected texture … (0 unless `F4RHI_LAMPGOBO=0`), negative colour or fade …, beyond 8000 units …, over 1000 lights …, another shape … (shape value 0 none …, 1 screen …, 4 custom …, 5 box …, 2 / 3 / 6 …, other …), unreadable: no NiLight …, radius …, position …, attenuation …, cone …, box …, fault …`
- any line with `lamps:` and `off` or `failed` is a failure: the lights taken that frame are missing.

Pass for the log: X about the number of lamps in view; first-person projection "from the game's shadow state" on
every frame (B or C above 0: report it); "another shape" and every "unreadable" count 0 (anything else: report the
line as it stands - the shape value says which kind the reader still lacks); "most lights in a grid cell" at or under 32 (if not, try `_CANDIDATES=64`).

**Step 1, the look, with no rays** (answers "do my lamps look like the game's"). An interior lit by lamps, standing
where nothing is between lamp and wall. Three runs, same list:

    $list = 'tai','tgm','setgs fAutoVanityModeDelay 100000','coc DmndValentines01','settle','wait 4','shot look_val','coc MassFusion01','settle','wait 4','shot look_mf','coc ConcordMuseum01','settle','wait 4','shot look_museum'
    & devtools\native_run.ps1 -NoBuild -Seconds 90 -Console $list                                                              # a: off
    & devtools\native_run.ps1 -NoBuild -Seconds 90 -Console $list -Env @{ F4RHI_LIGHTSHADOWS='1'; F4RHI_LIGHTSHADOWS_RAYS='0' }   # b: the look alone
    & devtools\native_run.ps1 -NoBuild -Seconds 90 -Console $list -Env @{ F4RHI_LIGHTSHADOWS='1'; F4RHI_LIGHTSHADOWS_RAYS='0'; F4RHI_LIGHTSHADOWS_DEBUG='2' }   # c: unshadowed lamps as the pass sees them

Pass: b against a differs only where the game's shadow-mapped lamps had shadows (b has none): mean brightness
within 1 of 255 in a room without such lamps, and no lamp missing, doubled, tinted or with a different reach. A
lamp that is brighter or dimmer by a constant factor points at the colour read (fade or dimmer); a missing
highlight at the specular flag; a wrong cone at the spot read. Repeat a and b with `F4RHI_GGX='1'` in both.

**Step 2, shadows.** Same list, `F4RHI_LIGHTSHADOWS='1'` alone, plus one run with `F4RHI_LIGHTSHADOWS_DEBUG='1'`
(the shares alone: white = lit, grey steps = partly shadowed) and one with `='3'` (lights a grid cell). Pass:
furniture, door frames and characters cast shadows away from each lamp; no shadow acne on lit walls; nothing lit
behind a wall that the lamp is not in the room of; a still view does not crawl between two captures (`shot` twice,
2 s apart); the lamp's own fixture does not black out its light (if it does: raise `F4RHI_LIGHTSHADOWS_NEAR`).
Walk test for ghosting: `turn 0 180 6` between two shots.

**Step 3, peel-back, one switch a run, only if step 2 shows a fault:** `F4RHI_LIGHTSHADOWS_DENOISE='0'` (raw
output: noisy by design, but shadows must be in the right places), `='1'`; `_HALF='0'` (shares denoised at full
resolution: if thin shadows or shadow edges are the fault, this tells whether half resolution is the cause);
`_ATROUS='2'` / `'4'`; `_SPATIAL='0'`; `_TEMPORAL='1'`; `_CANDIDATES='8'` / `'64'`; `_HISTORY='8'`; `_SIZE='6'`
(soft edges); `_FP='1'`; `_GGX='0'`.

GPU cost in the game (the offline figures are 0.8 to 1.3 ms under quality, 1.9 to 3.9 natively, on a shared
card): the same scene with `F4RHI_LIGHTSHADOWS='1'` against `F4RHI_LIGHTSHADOWS='1'` + `_RAYS='0'` + `_DENOISE='0'`
with the frame cap off, natively and under quality, three captures each; report the difference in frame time.

**Step 4, main-thread frame time**, an interior with shadow-casting lamps (the 600-frame line's "Y of them
shadow-casting" must be above 0; `DmndValentines01` and `ConcordMuseum01` are candidates, pick the one with the
highest Y). The interiors are held by the display at these settings, so compare the profile and with the frame cap
off, not only the average:

    $list = 'tai','tgm','setgs fAutoVanityModeDelay 100000','coc ConcordMuseum01','settle','wait 6','measure lamps 15','profile lamps 15','shot lamps'
    $base = @{ F4RHI_PROFILE='1'; F4RHI_NOPRESENT='1' }
    & devtools\native_run.ps1 -NoBuild -Seconds 90 -Console $list -Env $base                                                                         # 1: off
    & devtools\native_run.ps1 -NoBuild -Seconds 90 -Console $list -Env ($base + @{ F4RHI_LIGHTSHADOWS='1' })                                         # 2: lamps on, maps still made
    & devtools\native_run.ps1 -NoBuild -Seconds 90 -Console $list -Env ($base + @{ F4RHI_LIGHTSHADOWS='1'; F4RHI_LIGHTSHADOWS_MAPS='1' })            # 3: map draws dropped
    & devtools\native_run.ps1 -NoBuild -Seconds 90 -Console $list -Env ($base + @{ F4RHI_LIGHTSHADOWS='1'; F4RHI_LIGHTSHADOWS_MAPS='3'; F4RHI_CASTERS='1' })   # 4: accumulation skipped too

(The `profile NAME N` entry and `F4RHI_PROFILE=1` are used as in `main_thread_cost.md`; if the list entry needs
another form there, follow that document.) Report for each: `measure lamps` average and 1 % low; from the profile the inclusive share of
`DrawWorld::DeferredLightsImpl` (0x1428529b0) and of `RenderShadowMaps` / `Accumulate` under it; the "lamps: … ms a
frame on the CPU" figure; "plan P" in the log (1, 3, 7 expected for runs 2, 3, 4; 3 in run 4 means the caster feed
was not running). Expected: 2 against 1 saves the lamp draws and adds the pass's CPU time (waits included);
3 saves the shadow-map draws; 4 saves the scene walks as well. Pass for 3 and 4 beyond time: the picture equals
run 2's, spot god rays and volumetric lamp shafts (if the cell has any) are unchanged, no fault on leaving the cell
(`coc` to another interior and back), and in run 4 objects behind the camera still cast shadows into view.

If run 3 or 4 misbehaves, `F4RHI_LIGHTSHADOWS_MAPS` stays 0 and the saving is the lamp draws alone.

## 7. Files

`rhi\rt\rt_lights.hlsl` (new), `rhi\rt\rt_common.hlsli`, `rhi\rt\rt_denoise.hlsl`, `rhi\rt\rt_passes.{h,cpp}`,
`rhi\rt\test\lights_test.{cpp,hlsl}` (new), `rhi\rt\test\build.ps1`, `rhi\rt\test\rt_test.cpp`, `rhi\build.ps1`,
`rhi\f4rhi.cpp` (`F4RHI_LightShadows`, `LightShadows*`; section 8: `LightClass*`, `LightFactsRead`, `LightCensus*`), `rhi\rt\rt_lightclass.h` (new, section 8), the game source file named in 3.1.

## 8. Lights that come from no lamp: classes, the census, `F4RHI_LIGHTFILL`

The original game lights rooms with lamps and with **fill lights**: lights the level designers placed with no
fixture, to fake the light a room's surfaces bounce. Unshadowed they pass unnoticed; once every light casts a
traced shadow, a fill throws shadows from nowhere. This section is the means to find them and to do something
about them. **Nothing of it was run in the game; which lights are fills, and what looks right, is decided there.**
Everything is off unless one of its switches is set.

### 8.1 What the engine knows about a light (from the decompiled source)

At the point where the pass takes a light it holds a `BSLight*`.

| where | what | use |
| --- | --- | --- |
| `BSLight` (size 0x190, ctor 0x14285a930) | NiLight +0xb8; fade +0x10; projected texture +0x158; ambient +0x171, dynamic +0x172, portal-strict +0x173, affects land / water +0x175 / +0x176, specular +0x178, attenuation only +0x179, temporary +0x17e; shape +0x180; lens flare +0x188 | temporary = the muzzle flash (0x140fc7950). Dynamic says little: it is forced on for every shadow light and every light inside a nif, and asked *off* for explosions. **There is no pointer to an owner in it** |
| `ShadowSceneNode::AddLight` 0x14280f330 and its parameters (0xb0 bytes) | dynamic, shadow, portal-strict, land, water, fade, FOV, falloff, near, bias, radius, specular, attenuation only, ignore roughness / rim, ambient only, volumetric, god-ray emitter, lens flare, shape, texture | everything that survives is in the BSLight above; the "restricted scene" parameter is not kept |
| `NiAVObject` | name +0x10, parent +0x28, world transform +0x70 (position +0xa0), flags +0x108 (bit 14: a fade node), user data +0x110 | on a reference's root fade node the user data is its `TESObjectREFR*`; `TESObjectREFR::FindReferenceFor3D` 0x140408580 walks the parents to the first one set. The pass walks the same way |
| `NiNode` | children +0x128, their count +0x132 | what hangs beside the light under its owner's root |
| `TESObjectREFR` | form id +0x14, form type +0x1a, cell +0xb8, base form +0xe0, extra data +0x100 (`ExtraLight`, type 0x29: NiLight +0x18, BSLight +0x20) | type 0x40 a placed reference, 0x41 an actor, above that projectiles and hazards |
| `TESObjectLIGH` (form type 0x22, size 0x1c0; Load 0x14031fec0, GenDynamic 0x140320a60) | model path +0x70 (empty: no mesh); time +0x148, radius +0x14c, colour +0x150, **flags +0x154**, falloff +0x158, FOV +0x15c, near +0x160, flicker period / intensity / movement +0x164..+0x16c, fade +0x180, sound +0x188, projected texture: a `TESTexture` at +0x190 (its **vtable** there, on every light form) whose name, a BSFixedString, is at +0x198 (the game asks for its length), lens flare +0x1b0, god rays +0x1b8 | flags as tested by the code: 0x1 dynamic, 0x2 carried (not proved), 0x4 negative, 0x8 flicker, 0x20 off by default, 0x180 pulse, 0x400 / 0x800 / 0x1000 shadow spot / hemisphere / omni, 0x2000 portal-strict, 0x4000 non-shadow spot, 0x8000 no specular, 0x10000 attenuation only, 0x100000 ambient only. A box light is a linked reference's primitive, not a flag |
| how a placed light gets its NiLight (GenDynamic) | under the node `p-AttachLightOverride`, else `p-AttachLight`, else the root; a NiLight already there is reused, otherwise a NiPointLight named `"%s PtLight"` is made, sometimes through a task queue (**its parent is then null for a moment**) | (a) a light form with no model: a fade node holding only the light. (b) a light form with a model: the light beside the model's shapes. (c) a light inside another object's nif, or an addon node (0x1403f5fa0, visitor 0x140416090): the owner's base form is not a light form |
| effect lights | muzzle flash 0x140fc7950 (temporary); explosion 0x140fafd30; projectile 0x140fce9a0; hazard 0x140fbbef0; spell casting 0x140c54510; magic hit 0x140c61c60; worn torches 0x1401c2420 / 0x1401c4b90; Pip-Boy light 0x140eb9410 (the player keeps its BSLight at +0xc38; in first person its NiLight has no parent) | recognised by the temporary flag, by being the player's light, or by the owner being an actor / projectile / hazard |

**Plausibly separates a fixture from a fill**, most reliable first: the owner's base form is not a light form
(the light is part of an object); a light form with a drawn model; a shape that gives off light near it (the
scene already knows which shapes do, for the indirect light); flicker, pulse, lens flare, projected texture, god
rays, sound (a designer does not give a fill those); a shadow map in the game. Toward a fill: none of those, a
bare reference, typically no specular, large radius, low intensity.

**Not available at run time, or not found:** editor ids (this build does not keep them: lights cannot be told by
name such as "…Fill…"); any direct "this is a fill" mark (there is none in the data either); the link from a bare
light to the lamp static a designer put beside it (they are separate references: only nearness joins them); the
numeric form types of explosion references (an explosion's light will read as "inside an object that is not a
light form", a fixture: untouched); the meaning of light-form flag bits 0x10, 0x40, 0x200. Every offset above is
from reading the source and **none was compared with the running game**: the census prints each one so that the
first run shows whether they hold.

### 8.2 The classifier (`rhi\rt\rt_lightclass.h`, `LightFactsRead` / `LightClassOf` in `rhi\f4rhi.cpp`)

Four classes: `fixture`, `effect`, `fill`, `unknown`. Only `fill` is ever acted on; `unknown` is treated as a
fixture. Rules in order, the first that applies decides (the census names the rule for each light):

1. the reference's form id, then the base form's, is in the list file (8.4) → what the list says;
2. the temporary flag, or the player's own light → effect;
3. the owner is not a plain placed reference (an actor, projectile, hazard) → effect;
4. the NiLight hangs nowhere yet, or no reference is found above it → unknown (asked again 8 frames later);
5. the owner's base form is not a light form → fixture (`F4RHI_LIGHTCLASS_OWNER=0`: unknown);
6. a shape under the owner's own root gives off light → fixture;
7. a light form with a model whose shapes are in the ray tracing scene → fixture (`_MODEL=0` off);
8. flicker or pulse flag, lens flare, projected texture, god rays, sound → fixture (`_SIGNS=0` off). Each is a
   bit of `LightSigns()` and the census names those that are set. *The first in-game run (2026-12-24) had this rule
   fire for every light form*: the texture was tested at +0x190, which is the `TESTexture`'s vtable, not its name -
   262 of 270 census lines said "texture 1", no light anywhere was a fill, and `F4RHI_LIGHTFILL` did nothing.
   Corrected to the name at +0x198 being non-empty. In those 270 lines the other signs were: flicker flag (0x8) on
   69 lights, lens flare on 10, god rays on 2, sound on none, pulse on none;
9. the game draws it with a shadow map, or the form has a shadow flag → fixture (`_SHADOW=0` off);
10. the scene has no knowledge of glowing shapes this frame → unknown;
11. a glowing shape within `clamp(F4RHI_LIGHTCLASS_EMISSIVE (0.25) x radius, _EMISSIVE_MIN (48), _EMISSIVE_MAX
    (256))` units → fixture;
12. smaller than `_FILL_RADIUS` or brighter than `_FILL_INTENSITY` (both 0: not used) → unknown;
13. otherwise → **fill**.

"A glowing shape" is an instance of the ray tracing scene whose material gives off more than
`F4RHI_LIGHTCLASS_EMIT` (0.02, linear; the emit colour x scale the indirect light already reads, now read
whenever classes are wanted). The distance is from the light to the shape's origin less its bound radius, of which
at most `F4RHI_LIGHTCLASS_SHAPE` (96) is taken off, so that one huge glowing object does not turn every light
around it into a fixture.

Kept per `BSLight` and worked out again every 90 frames or so. Two guards against lights changing class as the
scene fills in: a light is not called a fill before it was seen for `F4RHI_LIGHTCLASS_SETTLE` (30) frames (it is
`unknown` until then: a cell that has just loaded has its lights before its lamp meshes), and a light found to be
a fixture by a glowing shape or a model stays one when that shape later leaves the scene.

Known weak points, for the game to judge: lamps whose bulb is an *effect-shader* mesh (a glow plane) are not seen
as glowing shapes (only lighting-shader materials are read); a fill placed close to a glowing sign becomes a
fixture; a real ceiling lamp whose mesh has no emit colour and whose light is a separate bare reference becomes a
fill (the case the list file is for); windows that glow make nearby "daylight" fills fixtures, which is arguably
right.

**Where the glowing shapes come from, and the fault under `F4RHI_SMOOTH` (found in the game, 2026-12-25).** They
are collected by the scene build's walk over the instance table, from each kept instance's own copy of its
emissive colour (no game memory is read there). That walk exists twice: `RayViewBuild`'s first loop
(`rhi\f4rhi.cpp`) and, with `F4RHI_SCENEJOBS` (part of `F4RHI_SMOOTH`), `scenejobs::FillChunk` /
`WalkAndFill` (`rhi\hitch\scene_jobs.inl`), which replaces it. Only the first collected them, so in every run
with SMOOTH the log said `0 glowing shapes in the scene`, bare lights were `unknown (nothing known of glowing
shapes)`, no light was a fill (the fill modes all gave one picture) and `F4RHI_LIGHTSHADOWS_SHADE` never acted.
Branch `w3-lightsmooth`: the helpers' walk notes them per chunk and `WalkAndFill` publishes them. The offline
guard is `hitch_test same` (`rhi\hitch\test\build.ps1 -Only same`, line `RESULT glow`): a ninth of the
stand-in objects glow, and the glowing shapes and the classes of 512 bare lights among them must be the same
with the single walk, with `F4RHI_SCENEJOBS=3` at every compared frame, and with `F4RHI_SMOOTH=1` once settled.
A rule for the future: anything added to one of the two walks has to be added to the other (the comment above
`FillOut` says so; this was the case it warned of).

### 8.3 The census (`F4RHI_LIGHTCENSUS=1`, console entry `lightcensus [NAME]`)

Logs every local light the pass took in one frame. With the switch: once for each cell the player enters, 180
frames after arriving. The console entry (in an `F4RHI_CONSOLE` list, as `shot`) asks for one whether or not the
switch is set, as long as classes are on (`F4RHI_LIGHTCENSUS`, `F4RHI_LIGHTFILL`, `F4RHI_LIGHTCLASS=1` or the
class view). It runs in the next frame the lamps' pass runs and is written a frame later:

    lightcensus NAME: N local lights taken this frame, player cell XXXXXXXX; classes: ...; F4RHI_LIGHTFILL=M
    lightcensus NAME: #i fill (a bare light with nothing glowing near) | signs [] | ref 000a1b2c type 40, base 00023d4e type 22 | LIGH flags 0 model 0 sound 0 (0) flare 0 (0) texture 0 ("") godrays 0 (0) | BSLight flare 0 texture 0 | shape 2 shadow 0 dynamic 0 ambient 0 attenuation-only 0 specular 0 portal-strict 0 temporary 0 flare 0 texture 0 player 0 | parent 1 owner 1, 0 drawn shapes under it (glowing 0) | radius 512 colour 0.210 0.190 0.150 | at X Y Z, D from the camera | nearest glowing shape 340 (a fixture within 128) | 6.20 % of the local light on screen, lights 41.0 % of the picture
    lightcensus NAME: of the local light on screen (...): F fixtures a %, E effects b %, L fills c %, U unknown d %; G glowing shapes in the scene

`signs [...]` lists what rule 8 saw (`flicker pulse flare projected-texture god-rays sound`); the values in brackets
are what was read behind each (a pointer, or the texture's name), so that a field that is set on every light, or
holds something that is no pointer, shows.

The share is measured, not estimated from radius: a small extra pass (`rt_lights.hlsl` `census`,
`Passes::LightsCensus`) sums each light's unshadowed `Luma(albedo x diffuse + specular)` at 192 x 96 points of
the picture, and the line gives the light's part of the sum of all of them and the part of the points it lights.
Colour is the game's `pow(diffuse, 2.2) x fade x dimmer`; position is the game's world position (compare with
`player.getpos`). Fills a mode removed are in the census with what they would have given.

The 600-frame `lamps:` log gains a line: `lamps: classes a frame: … fixture, … effect, … fill, … unknown;
F4RHI_LIGHTFILL=M acted on … fills a frame (…); … glowing shapes in the scene, … lights remembered`.

**The class view**, `F4RHI_LIGHTSHADOWS_DEBUG=4`: each pixel in the colour of the class of the light that gives
it most: green fixture, blue effect, red fill, grey unknown, black unlit; brighter where that light gives more.
A red room is a room lit by fills.

### 8.4 The list file

`f4rhi_lightclass.txt` in the game's folder (or `F4RHI_LIGHTCLASS_FILE`), read once at start:

    # <form id, hexadecimal>  <fixture | effect | fill | unknown>
    000a1b2c  fixture     # a reference: this one light
    00023d4e  fill        # a base form: every placed light of that form

A reference's id is looked up before its base form's; the list beats every rule. Ids are the game's at run time
(the top byte is the plugin's place in the load order: 00 for the base game). What is appropriate to keep where:
a list holding **only ids and classes** is this project's own judgement about them and can be committed (for
instance as `docs\port\lightclass_list.txt`, copied to the game's folder by the test run); census logs, and any
list annotated with what the census printed (positions, colours, cell contents), are extracts of game data and
stay under `.local\`.

### 8.5 What is done with fills (`F4RHI_LIGHTFILL`, needs `F4RHI_LIGHTSHADOWS=1`)

**The default is 3, fills removed, by the project's decision (2026-12-24).** It acts only while `F4RHI_LIGHTSHADOWS=1`
(on the direct light) or `F4RHI_GI=1` (on the indirect light's list) is on; with neither the game is untouched.
`F4RHI_LIGHTFILL=0` restores the game's lighting. The classes are therefore worked out in every run with either
switch on (8.2: the walk up each new light's parents, 30 frames to settle).

| value | the fills are | effect |
| --- | --- | --- |
| 0 | lit and shadowed like any light | the game's lights, all of them |
| 1 | lit, **not shadowed** | the game's look, without the shadows from nowhere. No ray is sent when a fill is the light a pixel draws, so it costs nothing extra. Light still passes through walls, as in the original game |
| 2 | dimmed by `F4RHI_LIGHTFILL_SCALE` (0.25), shadowed | a middle course |
| 3 (default) | **removed** (taken from the game's draws and not drawn by the pass) | rooms that relied on them go dark |
| 4 | lit and **shadowed softly** | the fill keeps its full strength and the room's objects still shadow it, but what stands right around the light does not shut it in, and its shadows are broad. The interim until many-bounce indirect light; see below |

**Mode 4, fills shadowed softly** (by request: fills must keep casting shadows, yet plain shadowing,
mode 0, chokes a fill that sits inside a wall, a ceiling or a piece of furniture). Two things change for lights
of class fill, nothing for any other light:

- **The ray stops short of the light.** `F4RHI_LIGHTFILL_NEAR` units (0 to 252) when set; unset, a quarter of
  the light's radius, kept to 32..192 units (`rtp::LightFillNear`). On top of that comes the source radius below
  (the ray aims at a point of the source and must not meet what lies between that point and the stop), and it
  never exceeds 0.8 of the way from the surface to the light. The stop travels in the light's flags (bits 10 to
  15, units of 4, the field a bulb's shade already uses; the longer of the two wins). So an occluder nearer the
  light than the stop does not count; a person, a chair leg or a crate nearer the lit surface still does.
- **The light is a sphere of radius `F4RHI_LIGHTFILL_SIZE`** (default 32, 0 to 256; `Constants::lsFillSize`,
  told apart in the shader by the class in the light's flags, bits 8 to 9). Its shadows are broad and soft like
  bounce light, through the pass's own denoiser. With NVIDIA's SIGMA (`-Nrd` builds) the penumbra signal uses
  the same radius.
- `F4RHI_LIGHTFILL_SCALE` dims the fills in this mode **only when it is set** (1 otherwise; mode 2's default of
  0.25 does not apply). `F4RHI_LIGHTFILL_GI=1` passes that same scale to the indirect light's list (nothing
  at 1).

What it costs: against the default (mode 3) the fills are back in the list and send rays, as in mode 0: the
pass still sends one ray a pixel (two where the player's body source is in use), so the trace costs what mode 0
costs (offline, 200 lamps of which a third are fills, quality configuration: trace 0.905 ms in mode 4, 0.903 ms in mode 0, 0.901 ms in mode 1; at 3840x2160 rendered two runs on a shared card gave 5.6 against 4.1 ms and 4.5 against 5.6 ms, that is, no difference that could be measured there). The soft source
leans on the half-resolution denoiser, which runs anyway; with `F4RHI_LIGHTSHADOWS_DENOISE=0` soft fills are
noise. What it does not do: a wall further from the fill than its stop shadows it like any light (no light
through walls, unlike mode 1), and a fill buried deeper than its stop stays choked (raise
`F4RHI_LIGHTFILL_NEAR`; the census line below says how shut in each light is).

**The default stop could not be taken from game data.** The census so far gave no distance from a light to the
geometry round it, so "a quarter of the radius, 32 to 192" is a starting value. The census now measures it:
each line ends `around it (96 rays): nearest surface N, median M, P % within 16, Q % within its mode-4 stop of
S` (one ray a census row from the light itself in 96 evenly spread directions, out to its radius; -1: nothing
met). `P` large with mode 0 means the light is shut in at the ordinary 16-unit stop; `Q` near 100 with a small
median says mode 4's stop clears its casing; a median well above `S` over most directions is a light in the open.

**Mode 3 is only sensible together with traced indirect light** (`F4RHI_GI=1`, or ReSTIR GI on `w3-restirgi`):
the fills stood in for bounce light, and without something computing the bounce the room simply loses that light
(in the offline room, where 7 of 20 lamps are called fills: 36 % darker; mode 2 at 0.25: 27 % darker; mode 1:
0.3 % brighter). Whether the present one-bounce GI carries enough is for the game to show; expect to need its
strength raised, or mode 2, in rooms lit mostly by fills.

`F4RHI_LIGHTFILL_GI` (default 1): the indirect light's own light list (what its ray hits are shaded with,
`ReadLights`) follows modes 2 and 3, so a removed fill does not come back as bounce light. 0 keeps the fills
there at full strength: the direct fill is gone but surfaces it lit still bounce it, a softer version of what the
designers meant. Both are worth a look in the game. Every light of that list carries its class too.

Effects and unknown lights are never touched. A fill that the game drew with a shadow map is a fixture by rule 9
unless `F4RHI_LIGHTCLASS_SHADOW=0`.

### 8.6 Offline test (check 15 of `lights_test`)

- The rules: 31 cases on made-up facts (a bare light with and without a glowing shape at several distances and
  radii, a light inside an object's nif, a light form with and without a drawn model, on an actor, on a
  projectile, a muzzle flash, the first-person Pip-Boy light, no parent, no knowledge of glow, each switchable
  rule on and off, the list by reference and by base form and its file's lines): all give the expected class by
  the expected rule.
- The modes, 20 lamps of which 7 are called fills, 32 frames against brute force over the list each mode makes
  (quality configuration): mode 0 0.70 %, mode 1 0.65 %, mode 2 0.75 %, mode 3 0.76 % (limit 2 %). Brute force's
  own pictures: unshadowed fills darken no pixel; scaled fills land a quarter of the way from none to all.
- The class view: mixed classes give grey, green, blue and red pixels and no other colour; all fixtures: every
  lit pixel green; all fills: the same pixels red.
- The census: a lamp's share against the picture of that lamp drawn alone, five lamps from 0.01 % to 22.7 %:
  largest difference 2.1 % of the share (2.4 % at 3840x2160 rendered; limit 10 %).

What the test cannot show is the point of the exercise: whether the facts read from the game are what the
offsets say, and whether the rules pick the lights a person would call fills.

**Check 21, mode 4** (quality configuration; 3840x2160 rendered in brackets):

- The list: a fill keeps colour and shadow, carries its class and its stop (48 asked: 48; unset: radius 60 gives
  32, 400 gives 100, 1100 gives 192); in the mixed list of check 15 only the 7 fills change, every other light
  is byte for byte mode 0's.
- A fill in the middle of check 20's closed shade (corners 34.6 units from it), stop 48, source radius 32: brute
  force (64 rays) with the shade is 0.00 % from brute force without it, the pass after 32 frames 0.80 % (0.78 %)
  (limits 2 %, 3 %): the room has the fill's full light. The pillars and the table still shadow it, softly:
  362,152 pixels (815,349) lie in half shadow (10 to 90 % of the lamp) in brute force, 361,006 (813,055) in the
  pass, none with the same lamp as a point.
- Fixtures: with all 20 lamps fixtures mode 4's list is mode 0's byte for byte and the picture after 8 frames
  (`lsFillSize` 32 against 0) differs in 0 pixels.
- The 20 lamps with 7 fills (stop a quarter of the radius, source 32) after 32 frames: 0.68 % (0.64 %) from
  brute force with 64 rays a light (limit 2 %). In this room mode 4 is only 0.08 % from mode 0: its fills are
  in the open, so the picture cannot show the mode's point, only that it is computed right.
- The class view of the mixed list is the same picture in mode 0 and mode 4 (0 pixels differ).
- Cost: 8.5.

What it cannot show: whether the game's fills are shut in by less than their stop. That is what the census's
`around it` figures and the pictures of 8.7 i to k are for.

### 8.7 Recipe for the in-game agent (3840x2160; natively rendered unless a step says otherwise)

Needs what section 6 needs. Three interiors: a vault, a house in Diamond City, the Concord museum
(`ConcordMuseum01` and `DmndValentines01` are used in section 6; for the vault try `Vault111Cryo`, for a house
`DmndPlayerHouse01` - neither id was checked here: a `coc` that does not move the player shows in the shot).

**Step 1, the census, nothing changed in the picture.**

    $list = 'tai','tgm','setgs fAutoVanityModeDelay 100000','coc Vault111Cryo','settle','wait 4','lightcensus vault','wait 1','shot census_vault','coc DmndValentines01','settle','wait 4','lightcensus dmnd','wait 1','shot census_dmnd','coc ConcordMuseum01','settle','wait 4','lightcensus museum','wait 1','shot census_museum'
    & devtools\native_run.ps1 -NoBuild -Seconds 120 -Console $list -Env @{ F4RHI_LIGHTSHADOWS='1'; F4RHI_LIGHTCLASS='1' }
    & devtools\native_run.ps1 -NoBuild -Seconds 120 -Console $list -Env @{ F4RHI_LIGHTSHADOWS='1'; F4RHI_LIGHTCLASS='1'; F4RHI_LIGHTSHADOWS_DEBUG='4' }   # the class view, same cameras

First read whether the offsets hold (a fault here stops everything else):

- `type 40` on references of placed lights and `type 22` on their base forms; if most lines say `effect (on an
  actor, projectile, …)` the reference's type byte is not where the source says;
- `parent 1 owner 1` on nearly all; many `no reference above it` means the walk or the user-data offset is wrong;
- `model 1` only on lights that are visibly a lamp object of their own (if every light form shows `model 1` or
  `0`, the string test at +0x70 / entry +0x18 is wrong: set `F4RHI_LIGHTCLASS_MODEL=0` and say so);
- `LIGH flags` plausible (shadow lights 0x400 / 0x800 / 0x1000 agree with `shadow 1`);
- the last line's `glowing shapes` above 0 in a room with visibly glowing lamps;
- the player's Pip-Boy light (turn it on for one run) reads `effect (the player's own light)`.

Then judge the classes against the two pictures of each room: every light whose position is at a visible lamp
should be `fixture`; lights in mid-air with nothing there should be `fill`. Report per room the counts, the share
of the fills (last line), and each light that is wrong with its ids. Wrong ones go in the list file; a pattern
(for instance every lamp of one kind missed because its bulb does not count as glowing) is better met by a
threshold: `F4RHI_LIGHTCLASS_EMISSIVE`, `_EMISSIVE_MIN`, `_EMISSIVE_MAX`, `_EMIT`, `_SHAPE`.

**Step 2, the modes, same cameras, with and without traced indirect light.** One run each, same list with
`shot` names changed:

    F4RHI_LIGHTSHADOWS='1'; F4RHI_LIGHTFILL='0'                        # a: every light shadowed (the shadows from nowhere). The mode is always set: the default is 3
    F4RHI_LIGHTSHADOWS='1'; F4RHI_LIGHTFILL='1'                        # b: fills lit, not shadowed
    F4RHI_LIGHTSHADOWS='1'; F4RHI_LIGHTFILL='3'                        # c: fills removed, no bounce: expect dark
    F4RHI_LIGHTSHADOWS='1'; F4RHI_GI='1'; F4RHI_LIGHTFILL='0'          # d: as a, with traced indirect light
    F4RHI_LIGHTSHADOWS='1'; F4RHI_GI='1'; F4RHI_LIGHTFILL='1'          # e
    F4RHI_LIGHTSHADOWS='1'; F4RHI_GI='1'; F4RHI_LIGHTFILL='3'          # f: fills removed, the bounce carries the room
    F4RHI_LIGHTSHADOWS='1'; F4RHI_GI='1'; F4RHI_LIGHTFILL='3'; F4RHI_LIGHTFILL_GI='0'   # g: removed from the direct light only
    F4RHI_LIGHTSHADOWS='1'; F4RHI_GI='1'; F4RHI_LIGHTFILL='2'          # h: dimmed to a quarter
    F4RHI_LIGHTSHADOWS='1'; F4RHI_LIGHTFILL='4'                        # i: fills shadowed softly (stop a quarter of the radius, source 32)
    F4RHI_LIGHTSHADOWS='1'; F4RHI_GI='1'; F4RHI_LIGHTFILL='4'          # j: as i, with traced indirect light
    F4RHI_LIGHTSHADOWS='1'; F4RHI_LIGHTFILL='4'; F4RHI_LIGHTFILL_NEAR='96'; F4RHI_LIGHTFILL_SIZE='48'   # k: if a room in i is still darker than b

For i to k take a census in the same run (`lightcensus NAME`): the `around it` part of each fill's line says
whether the stop cleared what surrounds the light. Mode 4 is right where the room is about as bright as b and
people and furniture still throw broad shadows; where a room stays as dark as a, the fills there are shut in
deeper than their stop.

Report for each room: mean brightness of each shot against a; whether b removes the shadows that had no source
(compare with a where the class view was red); whether f is believable or simply dark, and whether g is the
better of the two; anything that pops when turning (`turn 0 180 6`: a light changing class shows as light
appearing or vanishing; the 600-frame `classes a frame` line should be steady in a still view). Repeat the
favoured mode once under `F4RHI_DLSS='quality'`.

**What only the game can decide:** whether the facts are read right; whether nearness to a glowing shape is the
right test and at what distance; how many lights need the list; which mode looks right, room by room or as one
default; whether mode 3 needs more than the present indirect light gives; whether exteriors (street lamps, fill
lights under overpasses) want the same treatment.
