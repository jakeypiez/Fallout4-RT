# f4rhi 1.3: release notes

December 2026. For what the project is and how to build it, see [`README.md`](../../README.md). The notes of the versions before:
[1.2](RELEASE_NOTES_1.2.md), [1.0](RELEASE_NOTES_1.0.md). [`CHANGES.md`](../port/CHANGES.md) describes every change in detail
(section 1.5: what 1.3 added).

Like the versions before, this is **source only**: no game file, no executable, no third-party SDK file.

## New in 1.3

**Metal** (setting "Metal surfaces", off at first)

- The game never says which surface is metal, so steel was lit like painted wood. The renderer now works it out from the
  game's own material files, once for each file, as the game loads it.
- Bare metal reflects more strongly and in its own colour: steel, copper, brass, bronze, chrome. Paint, rust, dirt and wood on the same
  object are told apart pixel by pixel and stay as they were.
- It adds no rays and no extra step to the frame. See [`materials.md`](../port/materials.md).

**Ray-traced reflections on metal** (setting "Reflections: Metal", off at first)

- Metal mirrors what is really around it. All other surfaces keep the game's own reflections.
- The earlier attempt ("Lite") left a pattern of specks on dark metal. This one hands its rays to NVIDIA's Ray
  Reconstruction unfiltered, and the pattern is gone.
- Every pixel of metal gets a ray in each frame. The row "Metal reflection rays" goes down to one in two or one in four: cheaper, with a
  fine dark grain on bright metal.
- Needs "Metal surfaces" and Ray Reconstruction, so an NVIDIA RTX card. See [`rt_reflections.md`](../port/rt_reflections.md), section 9.

**The options window** (new, tried in one short session of play)

- Our settings have left the game's list and stand in a window of their own, on six pages. Beside every row stands what it does, what
  it costs, and which other setting it needs. "The options window" below describes it.
- In that session it opened from the main menu and from the pause menu, the pause menu went away, a setting was changed while the window
  was open, and play went on after it was closed. **Not confirmed yet:** F10, the mouse, a controller, and the picture on an HDR display.

**Smaller things**

- The frame counter (frames a second, frame time and a curve, top left) now has a row, "Frame counter" on the page "Performance". It is
  off at first. It is drawn under HDR as well.
- The code of Fallout Classic is part of the module now, and off. To play it, use its branch,
  [`fallout-classic`](https://github.com/theSchizz92/Fallout4-RT/tree/fallout-classic): the pages and the settings for it are there.

**Added after the first upload** (28 December 2026)

- **Ray tracing on AMD cards is two to three times as fast.** All rays of a shader now share one ray query. Written and measured by
  StarMrGamer ([pull request 4](https://github.com/theSchizz92/Fallout4-RT/pull/4)) on a Radeon RX 7800 XT under Linux, 2560 x 1440 with FSR 4 Quality, version 1.2:

  | | Indirect light rays | Whole frame |
  |---|---|---|
  | Boston, Faneuil Hall | 8.0 to 2.5 ms | 18.4 to 13.0 ms |
  | Sanctuary | 8.2 to 2.6 ms | 17.9 to 12.1 ms |
  | Mass Fusion, indoors | 15.7 to 5.5 ms | 27.9 to 16.0 ms |

  On an RTX 5090 it changes neither the time (within 1 %) nor the picture (51 test pictures, the same byte for byte).
- **The build finds the Windows SDK on any drive** ([issue 6](https://github.com/theSchizz92/Fallout4-RT/issues/6)). It used to look under
  `C:\Program Files (x86)` only. `F4_WINDOWS_SDK` names the folder by hand.

- **Upscale before effects**, a new row on the page "Performance", off at first. It has a section of its own below.
- **HDR output has a row**, on the page "Picture". Until now HDR could only be switched off in `f4rhi.ini` or in Windows.

Everything else is as in 1.2.

## Upscale before effects

**What it does.** The world is drawn at a lower resolution, and the upscaler (DLSS, FSR or XeSS) makes the full-size picture from
several frames. Until now it did that near the end of the frame, when bloom had been added and the tone map had turned the scene's light
into screen brightness. The tone map cuts the darkest values to black, so the upscaler was averaging a picture that had already
lost something. With this row on, it gets the light as the renderer calculated it. Bloom, tone map and depth of field come afterwards,
at full size.

**What you see.**

- A steadier picture. The table shows how much less the dark parts flicker while you stand still.
- Smoother skies. A clear day sky was mostly two flat steps of blue; now it runs through all the shades between them.
- **Dark rooms look darker.** The old order turned black into dark grey. That grey was never in the scene. If it is too dark for you, raise
  "Fill light brightness" (page "Lamps") or set "Indoor light bounces" to Many (page "Ray tracing").

**How to try it.** Open the window with F10 or from Settings > Display, page "Performance", row "Upscale before effects". It works at once,
with a short hitch, so you can compare on the spot. In `f4rhi.ini` it is `F4RHI_DLSS_HDR=1`.

**What it costs.** RTX 5090, 3840 x 2160, DLSS Quality with Ray Reconstruction. The first three rows are with HDR, metal and its
reflections, the last one is with the settings 1.3 starts with and without HDR. "Flicker": the share of pixels in the dark parts of the
picture that jump by more than 4 of 255 steps from one frame to the next, standing still.

| Place | Frame, off | Frame, on | Flicker, off | Flicker, on |
|---|---|---|---|---|
| Mass Fusion, lobby | 11.1 ms | 11.4 to 11.5 ms | 0.116 % | 0.001 % |
| Diamond City at night | 9.5 to 9.6 ms | 9.8 to 9.9 ms | 0.127 % | 0.039 % |
| Concord, street by day | 8.1 to 8.3 ms | 8.4 ms | 0.006 % | 0.019 % (branches in the wind, drawn finer) |
| Red Rocket at noon | 7.9 ms | 8.3 ms | not measured | not measured |

With Ray Reconstruction it needs no more video memory if it is on when the game starts. Switched on later it takes about 130 MB.

**Why it is off at first.** It has been tried in short runs on one PC. The pause menu and the Pip-Boy are right. VATS, scopes, workbenches
and conversations have not been looked at with it. FSR and XeSS had one run each, outdoors and without HDR, and drew the same picture as
before. How it is built: [`dlss_hdr.md`](../port/dlss_hdr.md), sections 11 and 12.

## Measured

What metal reflections add to a frame. RTX 5090, 3840 x 2160, HDR, DLSS Balanced with Ray Reconstruction, all other defaults on:

| Place | One ray for 4 pixels | A ray for every pixel (default) |
|---|---|---|
| A petrol station outdoors | 0.24 ms | 0.27 ms |
| A large hall indoors (ArcJet) | 0.44 ms | 0.89 ms |
| A lobby full of metal (Mass Fusion; 7.8 ms without) | 0.55 ms | 1.06 ms |

It depends on how much metal is in view: sky, road and plants get no ray. At this resolution the reflections also take about 200 MB of
video memory.

On the walk through Boston that the README's table shows, at DLSS Quality with metal and its reflections on, one ray for 4 pixels: 7.9 ms on
average (126 fps), the slowest 1 % 10.1 and 10.7 ms. Two laps, not filmed; the table's own figures are 1.2's. The walk has not been timed with a
ray for every pixel. In one street on it, tracing took 0.34 to 0.53 ms that way, against 0.15 ms.

## Install

As the README says under "Build" and "Install".

### Coming from 1.2

1. Build `f4rhi.dll` again and copy it over the old one. **Your `Fallout4.exe` stays**: nothing in the game's part changed.
2. `f4rhi_shaders.bin` and `f4rhi_grass.bin` made for 1.2 stay valid.
3. Your `f4rhi.ini` keeps its choices. What is new starts at its default: metal, its reflections, Upscale before effects and the frame
   counter are off.
4. The first run can stutter where something new is drawn for the first time.

### Coming from an earlier upload of 1.3

Build `f4rhi.dll` again and copy it over the old one. The executable, the shader package, the grass file and your `f4rhi.ini` stay.

### Coming from 1.0

Build both parts again, `f4rhi.dll` and `Fallout4.exe`, and read "Coming from 1.0" in the [notes of 1.2](RELEASE_NOTES_1.2.md):
an old `f4rhi.ini` keeps the look of 1.0.

### Switching metal on

On the page "Reflections" of the options window set "Metal surfaces" to On and "Reflections" to Metal, then start the game again.
Without the window, the same two settings are lines in `f4rhi.ini`, a text file beside `f4rhi.dll` (make it if there is none):

```
F4RHI_METAL=1
F4RHI_RTREFLECT=metal
```

## The options window

**Opening.** Settings > Display has three rows of ours below the game's own: "DLSS quality (restart)", "DLSS frame generation (restart)" and "Ray
tracing options". The third always reads "Open": change it to either side, as you would change any other choice there, and the window opens.
(The game's list has no buttons.) During play F10 opens the window too.

**While it is open.** It stands on the left. In play the pause menu closes, the world stands still and stays in view on the right. Most
changes show at once. Rows marked "restart" take effect at the next start, and the foot of the window counts how many wait. A row that needs
another setting is grey until that one is on.

**Keys.**

| | Keyboard and mouse | Controller |
|---|---|---|
| Choose a row, change its value | arrow keys, or the mouse | stick or D-pad |
| Next value | Enter | A |
| Next page | Tab | LB, RB |
| Reset the page to its defaults (press twice) | R | X |
| Close | Esc or F10 | B |

**Files.** Choices are saved in `f4rhi.ini` beside `f4rhi.dll`. Delete that file to return to the defaults.

**Doing without it.** Set the environment variable `F4RHI_OPTIONS_WINDOW=0` before the game starts. (It is not read from `f4rhi.ini`.) All
rows are then in Settings > Display again, as in 1.2. A text file named `start.bat` in the game's folder does it:

```bat
set F4RHI_OPTIONS_WINDOW=0
start "" Fallout4.exe
```

The same list comes back by itself when the window cannot start; `f4rhi.log` then says why.

## Every setting, page by page

A dash marks a row that belongs to the one above it. "restart": takes effect at the next start. Costs are for a frame at 3840 x 2160
on an RTX 5090, where a whole frame takes 7 to 8 ms.

### Ray tracing

| Row | Default | |
|---|---|---|
| Ray-traced sun shadows (restart) | On | the game's own shadow maps cost more than the rays do |
| - Soft sun shadows (restart) | On | softer with the distance from what casts them |
| - Off-screen shadow distance | 10000 | how far away things outside the picture still cast shadows; 70 units are about a metre |
| Contact shadows (restart) | On | small shadows where things touch |
| Indirect light (restart) | On | light that bounces into the shade |
| - Bounced light strength | 2.3 | sunlight that comes back from sunlit walls and ground outdoors; 1 is the measured amount |
| - Bounced light colour (%) | 55 | 100: true to the light, walls look redder and more orange; 0: the hues of the original game in the shade |
| - Indoor light bounces | One | One / Many / Many, brighter; lifts dark interiors, 0.4 to 0.8 ms |
| Ray-traced ambient occlusion (restart) | Off | darker corners; hard to see while Indirect light is on |

### Reflections

| Row | Default | |
|---|---|---|
| Metal surfaces (restart) | **Off** | new in 1.3: bare metal is drawn as metal |
| Reflections (restart) | **Off** | Off / On / Lite / Metal. Metal is new in 1.3 and the one to use; it needs "Metal surfaces" and Ray Reconstruction |
| - Metal reflection rays | Every pixel | Every pixel / 1 in 2 / 1 in 4 |

### Lamps

| Row | Default | |
|---|---|---|
| Lamp shadows (restart) | On | |
| - Fill light brightness | 0.5 | the game's invisible helper lights; lower is darker |
| - Lamp fitting shadow length | 40 | how far a lamp's own housing shades its light |
| Pip-Boy light | Shadows | Game's own / Shadows / Flashlight; see "Known issues" |

### Air and water

| Row | Default | |
|---|---|---|
| God rays (restart) | On | |
| - God ray strength | 20 | |
| - Fog and sunbeams | Soft beams | Soft beams / Clear air. Clear air is the look of 1.0: no ground fog; the rows Ground fog, Fog amount and Sunbeam colour then rest |
| - Ground fog | 0.25 | drifting fog near the ground, lit where the sun reaches it |
| - Sunbeam colour | Half amber | White / Half amber / Amber; the original's beams are amber toward the sun |
| Fog amount, Fog brightness | 0.04, 0.6 | the outdoor distance fog; 1 is the game's own |
| Water waves | On | waves that run in from the sea; needs the optional shader package |
| Grass distance | Game's own | Game's own / Far / Farthest; needs `f4rhi_grass.bin`, made once with `devtools\build_grass.ps1` |

### Performance

| Row | Default | |
|---|---|---|
| DLSS quality (restart) | Quality | Off / Quality / Balanced / Performance / Native. Called "Upscaler quality" when FSR or XeSS is chosen |
| - Upscaler (restart) | DLSS | DLSS / FSR / XeSS; one that cannot run is replaced by one that can |
| - Ray Reconstruction (restart) | On | NVIDIA's denoiser for the ray-traced light; needs DLSS |
| - True colours in shade (%) | 60 | keeps yellow yellow and red from going deep where light is bounced; lower is more vivid |
| - Upscale before effects | **Off** | new in 1.3: steadier picture, darker dark rooms, 0.1 to 0.4 ms; see its section above |
| DLSS frame generation (restart) | Off | Off / 2x; needs `nvngx_dlssg.dll` beside the others. More pictures shown, about 10 ms more delay |
| Frame rate cap | Off | |
| NVIDIA Reflex (restart) | On | Off / On / On + Boost |
| Frame counter | Off | new row in 1.3 |

### Picture

| Row | Default | |
|---|---|---|
| First-person / Third-person / Hands and weapon FOV | the game's own | 70 to 130 degrees, each on its own |
| Classic view | Off | Fallout Classic; leave it off here (see "Smaller things" above) |
| HDR output (restart) | On | new row in 1.3. On: HDR while Windows has it on for the display. Off: the normal picture |
| - HDR colour match (%) | 100 | how far highlights under HDR keep the colour they have without it |
| Distant colour strength | 1.25 | colour of sunlit surfaces far away; 1 is the game's own |
| Fast Pip-Boy (keeps DLSS scale) | Pip-Boy | this row and the three below repair screens while DLSS is on |
| Full-size VATS and screen effects | On | |
| Sun glare hidden by buildings | On | |
| Full-size loading screens | On | the main menu too |

Settings > Gameplay has five more rows, all for Fallout Classic: they do nothing while "Classic view" is off.

[`release_defaults.md`](../port/release_defaults.md) lists all defaults and
section 4 of `CHANGES.md` every switch. What is in the table of `rhi\options\options.h` can stand in `f4rhi.ini`; every other switch is an environment
variable only.

## Changed since the first upload

- **A black patch over the Pip-Boy's screen** ([issue 5](https://github.com/theSchizz92/Fallout4-RT/issues/5)). Hands, guns and
  everything else within about two metres came out too dark as well. It showed with the game's own ambient occlusion on
  (`bSAOEnable=1` in `Fallout4Prefs.ini`, which every quality preset of the game sets) and NVIDIA's HBAO+ off. The fault was in our
  Direct3D 12 layer. Seen in the game with the old and the new code: gone, at the same frame time. To get it, build `f4rhi.dll`
  again; the executable stays as it is. With an older `f4rhi.dll`, `bSAOEnable=0` avoids it from the next start of the game.
- **Metal reflections: a ray for every pixel is the default** (it was one in four). It takes more of the frame; "Measured" above has both. A
  choice you have already saved in `f4rhi.ini` stays as it is.

## Known issues

New in 1.3:

- **The options window is new** and has been tried in one short session only ("New in 1.3" says what was seen). "Doing without it" above
  says how to get the old list back.
- The row in Settings > Display that opens the window was a check box in that session, and it stayed ticked. It is now a choice that reads
  "Open". This change has been compiled, but not run yet.
- **Upscale before effects is new**, and off. Its section above says where it has been tried and where not.
- The new row "HDR output" has been tested outside the game only. What it writes, `F4RHI_HDR=0`, has been run in the game.
- **Metal is worked out, not known.** A material can be taken for metal that is not, or the other way round. Materials that mods bring are
  judged by the same rules; no mod has been checked for it.
- **Metal reflections with fewer rays** ("1 in 2", "1 in 4") leave a fine dark grain on bright metal. "Every pixel" does not.
- **Metal reflections without Ray Reconstruction** fall back to a coarse form that speckles. Leave them off on a card without it.
- The choices "On" and "Lite" of Reflections are the old attempts: On was never run in the game, Lite leaves specks on dark metal.
- The offline tests of the ray passes have not been run again since the metal reflections got their present form.

As in 1.2:

- **Other makers' cards:** one AMD card is known to run it, a Radeon RX 7800 XT under Linux with FSR 4. Nobody has reported AMD under
  Windows, or an Intel card. We have only tried FSR 3.1 and XeSS on an NVIDIA card ourselves. FSR 3.1 can leave a short trail behind smoke,
  fire and leaves in the wind.
- **Dark surfaces under Ray Reconstruction**, dark metal indoors most of all, show single bright pixels for a frame
  and a slow warble. Known, not fixed.
- **Moving shadows from outside the view** move in steps of three frames (the shadow of somebody walking behind you).
- **Pip-Boy light: Shadows (the default) and Flashlight are lightly tested.** If the first-person hand comes out white,
  choose "Game's own".
- An access violation can be logged when the game is quit while someone is speaking. It is in the original game's
  own shutdown order and is left as it is.
- Two lines of the offline reflection test (`refl_test`) fail.
- The Pip-Boy, VATS, the pause menu, scopes and workbenches are checked by no automatic test.
- The fallbacks for other hardware (no Direct3D 12, no DXR 1.1, not an NVIDIA card, no HDR display, two adapters)
  are in the code and have not been run on such hardware.

Section 5 of `CHANGES.md` has the full list.

## Going back

- **To the game as it was:** put your original `Fallout4.exe` back and delete `f4rhi.dll`.
- **To the original renderer, keeping the rebuilt executable:** delete `f4rhi.dll`. The executable is then the game
  on Direct3D 11.
- **To 1.2:** the `f4rhi.dll` you built from it; the executable is the same.
- **To the defaults of 1.3:** delete `f4rhi.ini`.
- `f4rhi.ini`, `f4rhi.log` and `f4rhi_pipelines.bin*` are the module's own files and can be deleted at any time.
