# The Pip-Boy light with ray-traced shadows, and as a flashlight

Branches `w3-pipboylight` and `w3-pipboylight2`, 2026-12-25. Check R11 (the lamp pass). The first build ran in the
game and did not pass (section 7); what section 7 changed has run in the game since (section 8). Offline: see sections 6 and 7. The code's own default is off; since release 1.0 the built-in play configuration sets `F4RHI_PIPBOYLIGHT_MODE=1` (shadows).

## 1. How the game makes the light

| What | Where |
|---|---|
| Toggle | `PlayerCharacter::TogglePipboyLight` 0x140eb9380 (`src\f4staging\f4blk_140eb0000_9_o2.cpp:157`): a UI sound, `ShowPipboyLight(!on, false)`, a note to the HUD. |
| Creation | `PlayerCharacter::ShowPipboyLight` 0x140eb9410 (`src\f4staging\f4blk_140eb0000_9_f5.cpp:420`). The light form is, in this order: the light of an addon node on the worn third-person model whose form has flag bit 5 (`:431-452`; a helmet's lamp); the power armour's override light when the worn keyword is there (`:465-468`); the default object `PipboyLight` (`:471-476`). `TESObjectLIGH::GenDynamic` 0x140320a60 makes it (`:508`); the BSLight is kept at player +0xc38, the NiLight at +0xc40. |
| Colour | For the default light only, and only with the game setting at 0x143796210 on: the Pip-Boy colour setting, desaturated and clamped, written into the form (`:481-507`). |
| Third person | The NiLight hangs on the addon node, else on the body's light attach node (`GenDynamic`; `PlayerCharacter::DoShow1stPerson`-side switch at `src\f4global\f4g_140ebb0d0.cpp:469-487`). It moves with the body's animation. |
| First person | The NiLight is detached from every parent (`f4blk_140eb0000_9_f5.cpp:509-513`) and `PlayerCharacter::UpdateActor3DPosition` 0x140ebe600 sets its world transform each frame: `Location + light attach node of the first-person arms` (`src\f4staging\f4blk_140eb0000_e_f5_...cpp:473-478`). It sways with the arms' idle animation. |
| The forms (read from `Fallout4.esm`, read-only, 2026-12-25) | `defaultPipboyLight` 0001ed2d: a sphere of radius 800, fade 1.5, flags 0x1, with a projected texture. `defaultPowerArmorHeadlampLight` 000b48a0 and the `PAT45HeadlampLight*` set: radius 1024 to 1420, flags 0x4021 (bit 14: a spot without a shadow; bit 5), field of view 70, each with a projected texture. No light of the player casts a shadow in the game. |

**Recognising it:** `*(player + 0xc38) == BSLight*`, the player pointer at 0x145aa4388 (`rhi\f4rhi.cpp` `PipboyRead`). The
light classifier already used the same test (`LightFactsRead`, class "effect (the player's own light)").

**What the lamp pass did with it before:** every one of these forms has a projected texture, so
`DrawWorld::DeferredLightsImpl` hands it over with technique bit 0x1000
(`src\f4staging\f4blk_142850000_2_f5_mnipoint3-nipoint4.cpp:1287`) and stage 1 of `F4RHI_LightShadows` **declined** it
(`LW_GOBO`): the game drew it itself, with its pattern, unshadowed. The log's "first-person projection" figures are
about something else: where the pixels of the arms and the weapon are, so that lamps light them (they get no shadow
rays, `F4RHI_LIGHTSHADOWS_FP=0`).

## 2. The switches

| Switch | Meaning |
|---|---|
| `F4RHI_PIPBOYSHADOW=1` | The player's light is taken by the lamp pass with the game's own shape and shadowed. Default 0. |
| `F4RHI_PIPBOYLIGHT_MODE` | The options table's row "Pip-Boy light" (**live**: looked at twice a second): `0` game's own (then `F4RHI_PIPBOYSHADOW` decides), `1` / `shadows`, `2` / `flashlight`. |
| `F4RHI_PIPBOYLIGHT_OFFSET` | First person: the light's place from the eye, `right,up,ahead` in units. Default `-10,-8,0` (12.8 units, down to the left, where the wrist is). |
| `F4RHI_PIPBOYLIGHT_SIZE` | Radius of its source, for soft edges. Default 3 (0 to 63). The other lamps keep `F4RHI_LIGHTSHADOWS_SIZE`. |
| `F4RHI_PIPBOYLIGHT_ANGLE` / `_INNER` / `_SPILL` / `_REACH` / `_GAIN` / `_FOLLOW` | The flashlight: half angle of the cone's edge (35) and of its full middle (22), level of the dim light over the half space ahead (0.06), radius over the game's (2), most strength over the game's (4), seconds the axis lags the view (0.07). |
| `F4RHI_PIPBOYSHADOW_HEADLAMP=0` | A spot with a projected texture (the power armour's headlamps) stays with the game: pattern kept, no shadows. Default 1: taken as a plain spot, shadowed. |
| `F4RHI_PIPBOYLIGHT_FP` | What the light gives first-person pixels (arms, weapon, a power armour's frame): `1` (default) what it gives them where and as the **game** has it, unshadowed; `0` nothing; `2` what it gives them from the pass's place beside the eye (the first build: white at arm's length). Section 7. |
| `F4RHI_PIPBOYLIGHT_RAYS` | `2`: where this light is a pixel's main lamp the pixel's shadow ray is sent every other frame; `1` (default): every frame. Section 7. |
| `F4RHI_PIPBOYLIGHT_TEST=sphere` | **Test switch, not for play.** A spot of the player (a power armour's headlamp) is taken as the Pip-Boy's own light is: a sphere of radius 800. For trying both modes with a character in power armour. Logged at start. |

All of it needs `F4RHI_LIGHTSHADOWS=1`. The settings are in `rhi\f4rhi.cpp` (`PipboySettings`), the defaults in
`rhi\rt\rt_pipboy.h` (`rtp::PipboyParams`).

## 3. Design decisions

1. **Taken, pattern lost.** A taken light is not drawn by the game (stage 1 answers 1 and the game's loop skips it), so
   the sphere is never drawn underneath. The pass takes these lights without their picture (other
   lamps keep theirs since 2026-12-30, `rt_lights.md` 3.1): the Pip-Boy light's and the headlamps'
   patterns are not shown while the switch is on. Whether that is missed has to be seen in the game.
2. **Where the rays go (first person): a fixed place in the camera's frame**, not the game's. The game's place rides
   on the arms' idle animation, so every shadow in the room would sway with it; a light at the eye throws every shadow
   behind its caster. 12.8 units off the eye is inside the player's collision capsule (so never behind a wall the
   player leans on) and gives a shadow offset of about 1 % of the distance between a caster and what is behind it. The
   camera does not sway while the player stands, so neither do the shadows. Third person: the game's own place on the
   body, as it is.
3. **What does not block it:** every instance under the player's third-person or first-person root
   (`MovedUnderPlayer`) carries the mask bit `rtp::MASK_PLAYER` (0x40) alone while the light is on. Every ray includes
   that bit (`g_rtBody`, `RT_BODY_ALL` / `RT_BODY_FP` in `rt_common.hlsli`; the older shaders trace with 0xeb, which has
   it; `fwd_rt.hlsli` now 0x41), so nothing else changes; the shadow rays toward the player's own light leave it out
   (and `MASK_PLAYERBODY` too). **In third person the body is therefore excluded as well**: the light sits on it, and
   rays stop only 16 units short of a lamp. The player-body shadow of `F4RHI_PLAYERSHADOW` is not brought back.
   Only instances within 300 units of the light or of the origin are looked at (the first-person tree is placed from
   the player's `Location`, so it lives near the origin).
4. **Soft edge:** a disc of radius 3 for this light alone, with the pass's one ray a pixel. The pass is told the light
   through one constant (`Constants::pad2` = 1 + index + radius / 64); no new pass, no new buffer.
5. **Flashlight:** the same light record becomes `LIGHT_SPOT | LIGHT_HEMI` (a pair no game light has): nothing behind,
   full strength inside 22 degrees, a smooth step to the spill level at 35, the spill fading to nothing at the side
   (`TorchCone` in `rt_lights.hlsl`, `rtp::PipboyCone` on the CPU). The same output as the sphere would be 11.7 times
   the strength on the axis; the default caps it at 4, so the flashlight sends out about a third of the sphere's
   light. The axis follows the view direction with a 0.07 s lag; a turn of more than 60 degrees in one frame is a cut.
   The indirect light's list (`ReadLights`) gets the same place, and for the flashlight the game's cone formula with
   exponent 1.5 (no spill). A light that is already a spot (a headlamp) is left as the game has it.

## 4. The log

`pip-boy light: mode ...` once at each change of mode, and every 600 lamp frames while the light is on:
`pip-boy light: on N frames of the last 600 (K in third person ...), position ..., offset from the eye ..., taken as
point / spot / a flashlight radius ..., source radius ...; rays excluded: player instances K; ... ms a frame on the CPU`.

## 5. Test aid

`pipboylight` in the `F4RHI_CONSOLE` list calls `PlayerCharacter::TogglePipboyLight` (0x140eb9380) with the player
pointer on the main thread, as the game's own key handler does, and logs whether the light is then on.

## 6. Offline results

`rhi\rt\test\lights_test.exe`, check 23 (`-pipboy` runs it alone), RTX 5090, 2560x1440 inside 3840x2160 targets, 17:31:
18 of 18 pass.

| Measure | Result |
|---|---|
| Pixels inside a shadow (brute force), light 12.8 units beside the eye / at the eye | 10,146 / 202 |
| Pass against brute force, 32 frames: the light beside the eye / as a flashlight | 0.09 % / 0.21 % (limit 3 %) |
| The player's box around the light: marked light against no box / unmarked light reaching the room | 0.000 % apart / 0.00 % |
| Another lamp behind the player still shadowed by the box: pass against brute force | 0.62 % |
| Change a frame over 12 frames, source radius 3: still / place swaying 0.4 units | 0.002 % / 0.043 % (raw: 0.031 % / 0.083 %) |
| Flashlight, the same: still / view direction swaying a quarter degree | 0.007 % / 0.204 % (raw: 0.173 % / 0.371 %) |
| Trace with 200 lamps and the player's, marked / not | 0.780 / 0.763 ms (whole pass 1.369 / 1.351 ms) |
| Flashlight against the cone's formula on the CPU; pixels behind it that get light | 0.14 % apart; 0 of 2,882,922 |

Also passed after the change: `lights_test` whole at 2560x1440 and 3840x2160, `rt_test` plain and `-scale`,
`build_refl.ps1 -Run`, `rhi\options\test\run.ps1`, `dll_test` (34 options, 19 menu rows; built by hand, no script
runs it). Not run: `rt_test -transmit / -contact / -time`, `build_rr.ps1`, `rhi\hitch\test`, `test_native.ps1`.

Not shown by any of it: the game (first run: section 7). The forward shaders' mask (`fwd_rt.hlsli`, 0x41) takes effect only when the
recovered forward shaders under `.local\` are built again; until then the player's marked shapes do not stop those
rays while the light is on.

## 7. After the first run in the game (branch `w3-pipboylight2`, 2026-12-25 evening)

The first build ran in the game at 17:48 (`BASELINE_CHECKS.md` R11) and did not pass. What was found, why, and what
changed:

1. **Arms, weapon and the power armour's frame whited out.** Cause: design decision 2 moved the light to a place 12.8
   units from the eye for *every* pixel. First-person pixels are 20 to 60 units from the eye, some of the frame nearer,
   so the light sat among them at nearly no distance - and a headlamp's cone, which in the game starts at the helmet
   and passes over the weapon, started beside it. The game's own draw (left column of the sheet
   `f4rhi_shots\pipboy\massfusion_crops_pattern_shadowedge_hand_1to1.png`) shows what the game's light gives them: for
   the headlamp, nothing visible. **Now (`F4RHI_PIPBOYLIGHT_FP=1`, default): first-person pixels are lit by the light
   where and as the game has it** - its place on the arms or the helmet, its own shape, the game's falloff, no torch
   cone, no gain - which is the same arithmetic the game's draw did (`Lamp()` is the game's light shader), unshadowed
   as before (`F4RHI_LIGHTSHADOWS_FP=0`). Every other pixel still gets the light from the pass's place. The game's
   record travels as one more record of the light buffer, after the box lights' (no cell's list holds it), its index
   in `Constants::pad1` (`rtp::PipboyOptions`; `LampAt` in `rt_lights.hlsl`). `0` gives them nothing of the light (the
   fallback if `1` still looks wrong), `2` is the first build.
2. **"rays excluded: player instances 0".** Cause: a bug of the first build. The line that decides whether a frame
   marks the player's instances (`g_pipTagNow`) and takes the count for the log stood inside the branch of
   `RayViewBuild` that runs only **without** `F4RHI_SCENEJOBS` / `F4RHI_RTWORKERS`. The play configuration has the
   workers on, so `hitch\scene_jobs.inl` never marked a rigid instance (weapon, armour pieces, the frame) and the count
   was never taken: skinned shapes were marked, but the log said 0. Nothing in it is particular to power armour. The
   line now stands before the branch.
3. **Only the headlamp could be tried.** `F4RHI_PIPBOYLIGHT_TEST=sphere` (off by default, logged, not for play) takes
   a spot of the player as a sphere of radius 800 before anything else looks at it, so shadows mode and flashlight mode
   run the paths the Pip-Boy's light runs. Its place is still the headlamp's (the helmet), not the wrist's.
4. **+0.22 ms in the lamp pass.** The light never had rays of its own: it is one more light in the weighting, and a
   pixel sends its one ray whatever was chosen. What it adds: it reaches every pixel of the view, so pixels that no
   lamp lit - and so sent nothing - now send a ray; pixels outside a cone sent one toward it too (the "nearest lamp"
   ray of unlit pixels); and - a guess, not measured - in the first build with the workers on (point 2) every ray
   toward the helmet ended among the unmarked rigid pieces of the armour around the light. Three changes:
   - point 2: the pieces are marked, and a marked instance is skipped by those rays without being entered;
   - no "nearest lamp" ray toward the player's own light (always);
   - `F4RHI_PIPBOYLIGHT_RAYS=2` (**default 1: off**): where the light gives a pixel more than half of its lamp light
     (decided from the weights, not from this frame's draw, so the mean is unchanged), the ray is sent every other
     frame on a chequerboard that swaps each frame, and between them the pixel hands on last frame's share at that
     surface - the denoised share, or, under Ray Reconstruction (where the pass keeps nothing between frames), last
     frame's one-ray estimate, which the pass then writes to a second texture in turn (`Passes::Lights`, `hold`). Only
     a pixel that sent its ray last frame is handed on, so nothing is older than one frame; a pixel whose surface was
     not there last frame sends its ray. At most half of those rays go, for three texture reads at the pixels that
     hold. In the test room, whose rays are cheap, that is a loss under Ray Reconstruction (table below); the game's
     rays cost several times more. Off until the game shows it pays.
   Whether the pass is under +0.1 ms in Mass Fusion is for the game to say.

Offline, `lights_test -pipboy`, RTX 5090, 2560x1440 inside 3840x2160 targets, 19:48: 25 of 25 pass (the 18 of
section 6, their figures within 0.01 of a point of that table, and):

| Measure | Result |
|---|---|
| 183,379 first-person pixels, light from the pass's place (`2`) / nothing (`0`) / the game's place, a lamp 300 units behind (`1`) | 0.400 a pixel, brightest 6.41 / sum 0 / 0.237 a pixel, brightest 3.25; 0.00000 % from a picture of that lamp alone |
| Every other pixel, the three compared | the same |
| Ray every other frame against every frame, 32 frames denoised, from brute force | 0.08 % / 0.08 % |
| The same raw, mean of 64 frames | 0.04 % / 0.04 % |
| Change a frame over 12 frames, every other / every frame | 0.002 % / 0.002 % (raw 0.015 % / 0.031 %); light swaying 0.044 % (raw 0.062 %) |
| Trace, the player's light alone in the room, every frame / every other | denoised 0.153 / 0.154 ms; raw 0.111 / 0.140 ms (whole pass 0.141 / 0.170 ms) |

The last row is why `F4RHI_PIPBOYLIGHT_RAYS` defaults to 1: in this room a ray costs less than looking last frame's
share up. The game's +0.22 ms was not reproduced outside the game.

For the game: `F4RHI_PIPBOYSHADOW=1` (the headlamp as a spot); the same with `F4RHI_PIPBOYLIGHT_TEST=sphere`;
`F4RHI_PIPBOYLIGHT_MODE=flashlight` with `F4RHI_PIPBOYLIGHT_TEST=sphere`; one of them again with
`F4RHI_PIPBOYLIGHT_RAYS=2`. If the hand is still wrong: `F4RHI_PIPBOYLIGHT_FP=0`.

Also passed on this state: `lights_test` whole at 2560x1440 in 3840x2160 targets (19:53, 62 s) and `rt_test` plain
(19:56, 122 s). `f4rhi.dll` builds. Not run (the card was in use by the game): `build_refl.ps1 -Run`,
`rhi\options\test\run.ps1`, `dll_test`, `rt_test -scale / -transmit / -contact / -time`, `lights_test` at 3840x2160,
`build_rr.ps1`, `rhi\hitch\test`, `test_native.ps1`.

## 8. The rework in the game (2026-12-25 evening)

3840 x 2160, play configuration, Mass Fusion lobby, one launch a row, light off then on; the character is in power armour.

| Run | Frame | Lamp trace | Result |
|---|---|---|---|
| `F4RHI_PIPBOYSHADOW=1`, the headlamp | 7.95 to 8.14 ms | 0.601 to 0.667 ms | 13 player instances left out (18 in third person); hand and weapon no longer white; third person good. Steadiness not measured: the camera moved during that burst |
| The same with `F4RHI_PIPBOYLIGHT_TEST=sphere` | 7.95 to 8.26 ms | 0.598 to 0.798 ms | 0.0 % change while standing; hand bright white |
| `F4RHI_PIPBOYLIGHT_MODE=flashlight` with `_TEST=sphere` | 7.96 to 8.35 ms | 0.597 to 0.874 ms | 0.0 % change while standing; good cone, floor seen at the feet; hand bright white |

The headlamp meets the +0.1 ms aimed at for the lamp pass; the round light and the flashlight do not. In the last two
rows the light's own place is the helmet's, not the wrist's, so the white hand may not appear with the real Pip-Boy
light: that is untested. `F4RHI_PIPBOYLIGHT_RAYS=2` was not run in the game; at 3840 x 2160 offline it costs more than
it saves (0.366 / 0.384 against 0.302 / 0.326 ms raw).

## 9. Black areas in the beam indoors (2026-12-26)

Reported from play: in Monsignor Plaza only parts of a room could be lit at a time. The light was right; its shadow
rays were stopped by the outdoor world, which stayed in the ray scene after the player went in. Fixed in the scene
(`F4RHI_KEEPABOVE`, `CHANGES.md` 3.3), so lamps and indirect light gain by it too. Pictures at five views of the
plaza, light on: black areas before, none after. A test that loads straight into an interior cannot show this fault:
the outdoor cells must have been loaded first.
