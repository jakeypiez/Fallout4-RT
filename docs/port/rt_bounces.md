# Multi-bounce indirect light: a world-space radiance cache (check R10)

Written 2026-12-24 on branch `w3-bounce` (worktree `<worktrees>\bounce`, based on `w3-restirgi`). **Built and tested
outside the game only; nothing here has run in the game.** Off unless `F4RHI_GI_BOUNCES` or `F4RHI_GI_CACHE` is set:
without them no frame is attached to the cache and both indirect passes shade their hits as before.

Since 2026-12-29 there is a second way to more bounces, tested in the game: path tracing (`F4RHI_RTQUALITY=path`,
`rt_path.md`), which traces them and does not use this cache.

Files: `rhi\rt\rt_cache.hlsli` (lookup), `rhi\rt\rt_cache.hlsl` (update pass), `rhi\rt\rt_cache.h/.cpp`
(`rtp::RadianceCache`), tests `rhi\rt\test\bounce_test.inl`, `bounce_test.hlsl`. Pictures named below are written by
the test to `<worktrees>\bounce\.local\rt_test\` (not committed).

## 1. What was wrong, and what is asked

The indirect pass traces one ray a pixel and lights its hit with shadow rays: one bounce. Further bounces came only
from last frame's picture, and only when the hit was on screen (`RT_FLAG_FEEDBACK`, `RT_FLAG_LIT`); a hit off screen
got a fixed share of the game's ambient (`F4RHI_GI_FLOOR`). So a room lit through a doorway by a lamp the camera
cannot see got one bounce and a guess, and the light changed as the camera turned. Asked: every bounce, on screen
or not, at no more than 0.5 ms over the existing pass at 3840x2160.

## 2. Design, and why

**A spatial hash of cells at surfaces, not probes.** Probes in a grid (DDGI-like) store light at points in the air
and interpolate between them; in this game's interiors (walls 8 to 16 units thick, rooms back to back) a probe
within reach of a surface is as often on the other side of its wall, which `rt_next.md` 4.5 already gave as the
reason against them, and the usual cure (a depth map a probe and a Chebyshev test) costs memory and still leaks
at thin walls. A hash keyed on the hit's own position has cells only where there are surfaces, needs no placement
or volume, costs nothing where nothing is asked for, and its one leak case (a cell's cube holding surface on both
sides of a wall) can be tested exactly with one ray. No SDK is used; the code is this project's.

**A cell** is a cube of space (edge 16 units within 1024 units of the camera, doubling with each doubling of the
distance, 8 levels) together with one of six directions (the largest axis of the surface normal). It holds one
colour: the cosine-weighted mean of the radiance arriving at the surfaces in it that face that way, lights' direct
light not included. That is the quantity the indirect pass itself puts out, at a place in the world instead of at
a pixel. A hit then reflects `albedo x (its direct light, by shadow rays as before + the cell's colour)`.

**Leaks.** Each cell has an anchor, the point that made it. A hit may use a cell only if a ray from the hit reaches
the anchor (both lifted off their surfaces by the ray bias). A hit that cannot see the anchor founds or uses the
cell's second tenant (same cube and direction, its own key and anchor); one that sees neither gets no answer and
falls back to what it had before. Only points that passed the test are offered to a cell as places to trace its
light from, so no cell mixes two sides of a wall. The anchor ray is the cache's main cost at a hit, so a cell that
has gone 15 updates without a failed test is "open" and seven hits in eight use it unchecked; the first failure
closes it. The price is a one-off gap, measured in section 4; `F4RHI_GI_CACHE_VIS=2` puts the ray at every hit.

**Update.** One compute dispatch a frame over the table ("gi cache update" to the passes' timing hook). A cell that
was asked for this frame or last sends cosine-distributed rays from the point a hit offered (up to 8 a cell; 65536 a
frame in all, by stride when more cells are live than the budget), shades their hits with the same `Shade()` (no
screen-space sources; the hit reads the cache again, which is where the further bounces come from: one more bounce
each update), and averages over `history` updates. A cell not asked for 600 frames is freed. A cell not updated for
8 frames restarts its average. The table is in a space where the world stands still (scene space + PosAdjust).

**Use.** `Shade()` in `rt_gi.hlsl` is the one place both passes shade hits. Mode 1: the cache only where the screen
has no answer. Mode 2: at every hit (last frame's picture not used). Both are free of double counting by
construction: a hit takes its further bounces from the screen or from the cache, never both, and the cache never
holds direct light, which the hit adds itself.

**Energy.** The look control (`F4RHI_GI_CACHE_SCALE`) multiplies what the passes' hits take from the cache; the
cache's own loop never sees it, so no value makes it run away.

## 3. Bounces: what the cache is worth

Two rooms of albedo about 0.7 joined by a doorway in an 8-unit wall, a spot lamp in room A pointing away from the
door; references path-traced with 1, 2, 4, 8, 16 bounces (256 paths a pixel). "Worth" is the bounce count whose
reference has the same mean. Trace grid of 2560x1440, 300 still frames.

Seen from room B (lit only through the doorway; references 0.0409 / 0.0829 / 0.1449 / 0.2067 / 0.2303):

| | mean | worth, after denoiser | worth, before denoiser | from the 16-bounce reference, 16x16 blocks |
|---|---|---|---|---|
| old pass, one bounce | 0.0306 | 0.7 | 1.0 | 0.867 |
| old pass + last frame's light on screen | 0.0435 | 1.0 | 1.5 | 0.811 |
| old pass, cache holding one bounce (`BOUNCES=2`) | 0.0671 | 1.5 | 2.0 | 0.709 |
| old pass, cache at screen misses (mode 1) | 0.1799 | 5.9 | 16 | 0.219 |
| old pass, cache at every hit (mode 2) | 0.2078 | 8.3 | 16 | 0.098 |
| ReSTIR + last frame's light on screen | 0.0620 | 1.4 | 1.4 | 0.731 |
| ReSTIR, cache mode 1 | 0.2255 | 13.9 | 15.0 | 0.024 |
| ReSTIR, cache mode 2 | 0.2242 | 13.4 | 15.8 | 0.028 |

In room A with the lamp's light behind the camera (references 0.867 / 1.537 / 2.316 / 2.807 / 2.914): without the
cache 1.5 bounces (both passes); cache mode 2: old pass 11.5 (16 before its denoiser), 0.018 from the reference in
blocks; ReSTIR 13.9, 0.008. Room B's side of the dividing wall, which no single bounce reaches (reference with one
bounce 0.00000, with sixteen 0.10826): the cache gives 0.10726.

**The cache is worth 16 bounces** (the whole series, to the reference's noise) in what the passes produce; what
reaches the picture is 13 to 14 under ReSTIR and 8 to 12 under the old pass. The loss in the old pass is its
denoiser, not the cache: it also loses a quarter of a plain one-bounce picture in this dark room (0.0306 against the
reference's 0.0409, 0.0408 before the denoiser). That is `rt_denoise.hlsl` (not changed here); see section 7.

Pictures: `bounce_roomB_reference_1/2/4/16.png`, `bounce_roomB_one.png`, `_feedback.png`, `_cache_misses.png`,
`_cache.png`, `_cache_restir.png`, `_cells.png` (the cache alone at the visible surface); the same with `behind`.

Physical limit worth knowing before judging pictures: all bounces together are at most `1 / (1 - albedo)` times
the first (x2 at albedo 0.5, x3.3 at 0.7). Real multi-bounce brightens a room by that factor at most, and less
where light escapes. If a darker room is expected to become bright, that is the look control, not physics.

## 4. Leaks and the furnace

**Door shut** (room B sealed and unlit; floor, ceiling and long walls run under the dividing wall, so cells lie
across it; the cache is first filled from room A, then seen from B):

| mean light in room B | old pass | ReSTIR |
|---|---|---|
| with the anchor test | 0.000022 | 0.000000 |
| without it (`_VIS=0`) | 0.001208 | 0.000782 |
| (door open) | 0.2078 | 0.2242 |

First frame seen from B, before the denoiser (the open-cell gap): 0.000001 (old), 0.000004 (ReSTIR); 0.000000 with
the ray at every hit; 0.0327 without the anchor test. Pictures: `bounce_door_shut_roomB.png`,
`bounce_door_shut_roomB_no_visibility_test.png`.

**Furnace** (closed room, every surface reflecting 0.8 and giving off 0.2; the answer is 1, one bounce gives 0.2):

| | cells: mean / largest | pass before denoiser: mean / largest pixel | denoised mean, 400 frames |
|---|---|---|---|
| old pass, mode 1 | 0.9984 / 0.9995 | 0.9990 / 0.9995 | 0.957 |
| old pass, mode 2 | 0.9992 / 0.9995 | 0.9993 / 0.9995 | 0.978 |
| ReSTIR, mode 1 | 0.9976 / 0.9990 | 0.9855 / (estimate) | 0.978 |
| ReSTIR, mode 2 | 0.9974 / 0.9985 | 0.9943 / (estimate) | 0.990 |

The cache converges to the analytic value from below and no cell exceeds it. Holding one bounce: 0.3598 (analytic
0.36). Look control x2: 1.798 (analytic 1.8), cells still at most 0.9995. ReSTIR's single pixels before its
denoiser are reservoir estimates with noise (up to 16 in one pixel; its denoised pixels reached 1.037), as without
the cache. The denoised means stay under 1: section 7.

Lit picture and cache together (`RT_FLAG_LIT`, mode 1): 0.1797 against 0.0434 without the cache and a reference of
0.2303: nothing counted twice.

## 5. Response and steadiness

Room B again, where every bit of light is a second or later bounce: the slowest case there is (each bounce is one
more update away, and at albedo 0.7 the series is long). Share of the light that has to go still in the picture:

| frames after | 1 | 2 | 4 | 8 | 16 | 32 | 64 | 128 |
|---|---|---|---|---|---|---|---|---|
| lamp off, no cache (old pass, feedback) | 0.52 | 0.30 | 0.17 | 0.11 | 0.09 | 0.07 | 0.05 | 0.03 |
| lamp off, cache, history 2 | 0.89 | 0.84 | 0.75 | 0.55 | 0.24 | 0.05 | 0.006 | 0.001 |
| lamp off, cache, history 4 (default) | 0.91 | 0.88 | 0.82 | 0.71 | 0.47 | 0.19 | 0.03 | 0.004 |
| lamp off, cache, history 8 | 0.92 | 0.90 | 0.87 | 0.80 | 0.67 | 0.43 | 0.17 | 0.03 |
| lamp off, ReSTIR + cache, history 4 | 0.97 | 0.88 | 0.81 | 0.68 | 0.44 | 0.18 | 0.03 | 0.001 |
| door shut, cache, history 4 | 0.61 | 0.58 | 0.51 | 0.37 | 0.20 | 0.07 | 0.014 | 0.003 |
| door shut, ReSTIR + cache, history 4 | 0.66 | 0.56 | 0.47 | 0.35 | 0.20 | 0.07 | 0.012 | 0.000 |

So with the default a lamp switched off in the next room is half gone after 16 frames and four fifths after 32; a
door shut is four fifths gone after 16. **This is slower than without the cache** (which had far less light to
lose: 0.0435 against 0.205). In a room the lamp lights directly, the first bounce (most of the light) follows as
before, in the passes' own time; only the further bounces take this long. `F4RHI_GI_CACHE_HISTORY` is the control:
2 halves the times and raises the cells' own frame-to-frame change from 0.11 to 0.21; time of day is far slower than
any of these.

Still view (room B), change of the denoised picture from one frame to the next: old pass 0.0098 without the cache,
0.0044 with; ReSTIR 0.0038 and 0.0028. The cache makes the picture steadier, not less: its noise is at a hit, a
bounce away from the eye, and the denoisers were already there.

Walk from room A through the doorway into B (5 units a frame, 120 frames): the walk's picture against the picture
after standing 200 frames at the same place, at four stops: means within 4.6 % (old) and 2.0 % (ReSTIR), 0.03 to
0.05 apart in blocks. New cells get their light within the frames the denoiser needs anyway.

## 6. Cost and memory

3840x2160 output (trace grid 1920x1080), RTX 5090 **shared with the running game and other tests**; least of three
rounds of 16 frames; GPU time of the whole indirect pass, ms:

| scene | pass | no cache | mode 1 | mode 2 | update alone |
|---|---|---|---|---|---|
| two rooms | old | 0.857 | 0.967 (+0.11) | 0.975 (+0.12) | 0.065 |
| | ReSTIR | 0.983 | 1.101 (+0.12) | 1.107 (+0.12) | 0.066 |
| | ReSTIR, 2560x1440 in 3840x2160 targets | 0.441 | 0.531 (+0.09) | 0.534 (+0.09) | 0.065 |
| interior, 64 lamps | old | 1.005 | 1.195 (+0.19) | 1.202 (+0.20) | 0.137 |
| | ReSTIR | 1.231 | 1.401 (+0.17) | 1.439 (+0.21) | 0.13 to 0.16 |
| | ReSTIR, 2560x1440 in 3840x2160 | 0.604 | 0.775 (+0.17) | 0.783 (+0.18) | 0.153 |
| street, 1.3 M triangles, 64 lamps | old | 1.434 | 1.719 (+0.29) | 1.726 (+0.29) | 0.123 |
| | ReSTIR | 1.667 | 2.010 (+0.34) | 2.007 (+0.34) | 0.124 |
| | ReSTIR, 2560x1440 in 3840x2160 | 0.797 | 1.000 (+0.20) | 1.018 (+0.22) | 0.121 |

Worst +0.34 ms; the 0.5 ms budget holds. Earlier runs the same day on the same shared card gave +0.29 to +0.33 for
the street with one outlier of +0.68 in a single round; with the anchor ray at every hit +0.39 to +0.48.

Memory: one buffer, 48 bytes a cell; default 2^19 cells = **24 MB** (`F4RHI_GI_CACHE_CELLS`). In use: two rooms
40 000 cells (32 000 live), interior 27 000 (17 000), street 160 000 to 177 000 (65 000 to 79 000). No textures.
The update's cost is set by the ray budget and the scan of the table, not by the picture's size.

## 7. Limits and findings

- **Not run in the game.** Section 8.
- **The denoisers hide part of it.** `rt_denoise.hlsl`'s history (16-bit float) settles under a rising value: the
  old pass shows 0.957 to 0.978 of a furnace the pass itself gets right to 0.999, ReSTIR's shorter history 0.978 to
  0.990; and in a dark room lit by rare bright samples the old pass's denoiser loses 10 to 25 % (it does so without
  the cache too). Suspected: the history's rounding and the clamp against bright single samples. Not looked into
  further and not changed; it is the first thing to fix if the old pass is to show the cache's full worth.
- **Response of further bounces is slow** (section 5). Inherent in one-bounce-an-update; the history control trades it.
- **The open-cell gap**: about seven hits in a cell across a wall may use the wrong side's light for one frame, once,
  when first hit from the far side. Measured at 5 parts in a million of the room's light. `_VIS=2` removes it for
  about 0.1 ms more in the heavy scene.
- **Cells are 16 units (23 cm) and one colour a direction**: no detail finer than that in the bounced light at a
  hit (the pixel's own first bounce keeps its detail), and a cell's light is the mean over its cube. Lookups are
  jittered so cells do not show as squares. Cells of 32 units measured slightly better and four times fewer;
  `F4RHI_GI_CACHE_CELL=32` is worth trying for cost.
- **A thin object inside a cell with both faces the same way** (two shelves 10 units apart) share a cell unless
  they cannot see each other; then the two tenants take them. Three such layers in one cube: the third gets no
  answer and falls back to the floor.
- **Moving objects** leave their cells behind (freed after 600 frames) and make new ones; their light is right but
  starts from nothing each time they move a cell on.
- **After a jump of more than 4000 units** (cell change) the cache is cleared with the passes' histories; it takes
  about a second to settle to within a few per cent (furnace: 0.91 at 64 frames, 0.96 at 128, old pass).
- The pipeline is made against the passes' root signature when first used and kept over a resize, which makes a new
  root signature of the same layout. Direct3D 12 accepts that; not exercised by the test (no resize in it).
- After the merge with `main`'s player-body mask (bit 0x10, `g_rtBody`): the cache has no `TraceRayInline` of its
  own, every ray goes through `rt_common.hlsli`'s functions; the update's rays keep the body in their mask.

## 8. The game's interior ambient

With `F4RHI_GI` on, the game's ambient (directional ambient of the cell or weather, `ambX/Y/Z/T`) no longer lights
pixels directly: the composite puts the traced light in its place (`rt_next.md` 4.6). It still enters the trace in
two ways: (a) a ray that leaves the world returns it (scaled by `F4RHI_GI_AMBSCALE`), rare in a closed interior;
(b) a hit with no further-bounce answer gets a share of it, `F4RHI_GI_FLOOR`, 0.25 indoors, as a stand-in for the
bounces that were missing. With the cache on, (b) is replaced wherever a cell has light, which is nearly
everywhere after the first second; so the stand-in goes by itself and nothing is counted twice. The cache's own
rays use the same rule, so ambient from (a) is bounced on like any light.

Should part be scaled down? In an interior the designers' ambient is itself a hand-made stand-in for bounced light,
so with real bounces (a) is the only place it still adds, and only through openings; that is defensible as sky.
What is more likely to look wrong is the game's **fill lights** (lights with no fixture, placed to fake bounce):
with real bounces they are counted on top. That is `F4RHI_LIGHTFILL` on `w3-lights`, not here. The switch here:
`F4RHI_GI_CACHE_AMB` multiplies (a) and what is left of (b) while the cache is on. **Default 1: unchanged.** 0 makes
the lamps, glowing surfaces and the sun the only light the trace has.

## 9. Switches

| switch | default | |
|---|---|---|
| `F4RHI_GI_BOUNCES` | 1 | 2: the cache holds one bounce (two in all); 3 or more, or `all`: every bounce. Needs `F4RHI_GI` (either pass) |
| `F4RHI_GI_CACHE` | (2 when bounces >= 2) | 1: cache only where the screen has no answer; 2: at every hit. Set alone: every bounce |
| `F4RHI_GI_CACHE_SCALE` | 1 | look control, not physical: multiplies the bounced term the passes take |
| `F4RHI_GI_CACHE_HISTORY` | 4 | updates averaged: response against steadiness |
| `F4RHI_GI_CACHE_AMB` | 1 | section 8 |
| `F4RHI_GI_CACHE_CELL`, `_CELLS`, `_BUDGET`, `_JITTER` | 16, 19, 65536, 0.5 | cell edge, log2 of cells (48 bytes each), rays a frame, lookup jitter |
| `F4RHI_GI_CACHE_VIS` | 1 | 0: no anchor test (leaks; for comparison). 2: the ray at every hit |
| `F4RHI_GI_CACHE_DEBUG` | 0 | 1: the old pass's result is the cache's light at the visible surface (magenta: none) |

Log line when on: "rt passes: radiance cache ready: ...".

## 10. In-game recipe (3840x2160; not run)

What only the game can show: whether its scenes (albedo from the colour table, the real light lists, doors as
separate objects, thin and one-sided walls, first-person body) behave like the test's; whether PosAdjust is the
right origin (cells must not swim when the camera moves: `F4RHI_GI_CACHE_DEBUG=1`, walk, and look for the light
pattern sliding over surfaces); cost at 3840x2160 with every feature of the play configuration on; and above all whether
the result looks right against the game's art, which was lit for no bounces.

Three interiors (editor ids from memory, to confirm with `help <name> 4 cell`): a vault (`Vault111Cryo`), a
Diamond City house (`DmndPlayerHouse`), the Concord museum (`ConcordMuseum01`). At each, the same save and view,
`F4RHI_DLSS=quality`, the play configuration otherwise:

| run | switches |
|---|---|
| A, GI off | (no `F4RHI_GI`) |
| B, one bounce | `F4RHI_GI=restir` |
| C, cache | `F4RHI_GI=restir`, `F4RHI_GI_BOUNCES=all` |

each once with the fills kept and, when `w3-lights` is merged, once with `F4RHI_LIGHTFILL=3`: six pictures a
place. Then:

1. Log has "radiance cache ready" and no "Init failed". `F4RHI_GI_CACHE_DEBUG=1` with `F4RHI_GI=1` once: surfaces
   show smooth light, little magenta after a second, nothing sliding as the camera moves.
2. C against B: corners and rooms the lamps do not reach directly are brighter, by no more than about
   `1/(1-albedo)`; nothing brighter than the lamp-lit surfaces. Turn the camera away from the lamps: C must not
   change, B does (that is the fault being fixed).
3. Leaks: stand in a dark room next to a lit one, door shut. No glow along the foot of the shared wall. Compare
   `F4RHI_GI_CACHE_VIS=0` to see what a leak would look like.
4. Response: open and shut a door on a lit room, switch a light (a terminal-controlled one, or `disable` a light
   reference). Expect about a third of a second at 60 frames a second for most of it; `_HISTORY=2` if it drags.
5. Fills removed (`F4RHI_LIGHTFILL=3`): is C enough by itself? If rooms are now too dark, `_CACHE_SCALE` 1.5 to 2
   is the look control; note the value that looks right, a place.
6. `F4RHI_GI_CACHE_AMB=0` at one place: what the ambient still adds.
7. GPU time of the indirect pass with and without C (GpuTimer span "gi cache update" and the pass's spans);
   pass: at most +0.5 ms.

## 11. In interiors only, on request (2026-12-26)

`F4RHI_GI_INDOORS` (live; menu row "Indoor light bounces": One / Many / Many, brighter; default One) uses the cache in
interiors and nowhere else. This is the first use of the cache that is offered to a player, and it has run in the
game.

- **Added, not put in place.** With the cache's answer in place of the ambient share, as sections 2 and 3 have it, the
  dark corners of Monsignor Plaza went from a mean of 10.1 to 1.7 (of 255): correct for the light the pass knows, and
  the opposite of the wish for lighter rooms. `RC_ADD` (`rt_cache.hlsli`, `addToAmbient`) keeps the ambient share and
  adds the cache's light to it. `F4RHI_GI_BOUNCES` and `F4RHI_GI_CACHE`, when set, still work as described above.
- **"Many, brighter"** takes the whole ambient share and multiplies the cache's light by `F4RHI_GI_INDOORS_BRIGHT` (2).
- **Cost** (3840 x 2160, one launch): frame 6.5 to 6.9 ms, with the flashlight 7.0 to 7.4; 24 MB of video memory
  whenever indirect light is on, used or not.
- The cache is emptied when the player enters another interior, since all interiors share one range of coordinates.
