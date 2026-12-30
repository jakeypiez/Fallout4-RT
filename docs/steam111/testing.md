# Steam 1.11.240.0 test notes

[Install and build](../../README.md) · [Session checker](../../rhi/steam111/check.ps1) · [Display options harness](../../rhi/options/test/run.ps1)

## Scope

The reference setup used Windows x64, an RTX 4090, HDR10, DLSS Quality with Ray Reconstruction, Reflex, a 120 FPS cap and borderless output at the desktop’s physical resolution. Frame generation was off. Tests included a new world entered from the console and disposable copies of two Vault 88 saves.

| Check | Observation |
| --- | --- |
| Executable | Steam 1.11.240.0, SHA-256 `FDCEF37AC1230AF6D0B0050EB2142B139EF3A867B37B9211FB6EDFCC646072F8` |
| Shader build | 2,016 packaged entries, including six water shaders with ray queries. Two clean builds produced identical packages. |
| Startup | 95 successful inline and mid-function hooks, plus the device creation binding. Native Direct3D 12 and HDR10 enabled. |
| Vault-Tec Workshop | Reproduced a load stall before the fix. Three sessions with copies of an exit save and a manual save in Vault 88 loaded after the fix. Each displayed the pause menu and exited with code 0. The last run used the exact output of the packaged installer and reported 2,430 Ray Reconstruction frames with zero failures. |
| Menu alignment | At 3024 × 1898 the pause menu’s green backing reached both brackets after the aspect fix. |
| Offline setup | The packaged installer prepared and checked 2,016 shaders. Tested version rejection, loader collision, install, repeat-install refusal and removal with preference restoration in a separate test folder. |
| Traversal | Sanctuary → Museum of Freedom → Valentine Detective Agency → Sanctuary. All three loading holds completed with the scene ready. |
| Rendering | The last periodic Ray Reconstruction report on the fork build showed 4,830 frames and zero failures. This counts evaluated frames, not frame rate. |
| Streaming and timing | Six visibility tiles, four texture helpers and fractional script time carried between updates. |
| Interface | Opened and closed the pause menu. The separate display-options test passed for 40 rows (46 since the merge of upstream 1.3). |
| Validation | The build rejected a different executable. The checker rejected test logs with a missing hook, a failed Ray Reconstruction frame or a missing swap-chain release. |

This is a smoke test on one system. It does not establish long-session stability, quest progression, compatibility with other saves or support for mod managers and other renderers. Some shutdowns took around 30 seconds after the quit command. Wait for the process to exit before relaunching or replacing any files.

### Vault 88 regression

The save loader waited for the resource queue to empty. Its event queries used `DONOTFLUSH` while the loading screen was parked, leaving a pending command list without a submission fence. The Steam proxy now flushes the immediate context under the existing renderer lock in this drain loop, at most once every 16 ms. The engine continues to check actual GPU completion. No save records are patched.

To repeat the test, load a disposable copy of a save made inside Vault 88. Confirm that the room and HUD appear, pause and resume, then quit. Check for `SaveLoad::Drain` in `f4rt_111.log` and a final `swap chain released` in `f4rhi.log`.

### Vault 88 travel and frame pacing

The original scene pool could keep the caller asleep until the next timer tick after a helper finished. The last chunk now wakes the caller waiting on the outstanding count. Run `rhi\hitch\test\build.ps1 -Only pool` to include the delayed-worker test. On the reference PC, the mean delay after the helper finished fell from about 14.6 ms to under 0.01 ms in two sets of 96 passes.

Two background sessions used fresh copies of the same save, autosaves off and the same 120 FPS cap. Each session ran three loops through Sanctuary, Diamond City Market, Boston Common, Goodneighbor and the Castle. Console commands positioned the player near doors, activated the doors and triggered fast travel. Two returns went through Quincy Quarries and one used the Vault 88 marker. Both sessions finished all 23 transitions and released the swap chain. Neither reported a Ray Reconstruction failure.

| Measured views | Original | Updated |
| --- | ---: | ---: |
| Average FPS | 86.8 | 112.3 |
| 1% low FPS | 31.6 | 74.7 |
| Frames over 33.33 ms | 327 | 17 |
| FPS in the original room after returning | 64.6 | 104.6 |

Each session included 27 timed views totaling about 476 seconds, excluding loads and captures. The 1% low is 1,000 divided by the 99th percentile frame time in milliseconds. The second session had more pipelines cached at startup. Idle camera angles and NPCs varied. The last two laps alone averaged 84.5 and 112.4 FPS respectively. Occasional spikes up to 77 ms remained in the updated session.

### Vault 88 white spots

In a near-black room of the same save, the raw bounce light held about 7,500 lone bright pixels a frame. The game’s bloom runs before Ray Reconstruction and turned the brightest into glowing discs, at new places every frame. Turning bounce light off left 1. Turning lamp shadows off left about 5,500. Rare samples are now averaged over time and the surface before the game sees them. The measurements below are from disposable copies of the save at 2015 × 1263 to 3024 × 1898, with old and new handling switched within one session where a comparison needed it.

| Same view | Raw | Averaged |
| --- | ---: | ---: |
| Lone bright pixels a frame | 7,530 | 1 |
| Mean linear brightness, darker half | 0.00060 | 0.00099 |
| Median frame time without the FPS cap | 6.9 ms | 7.5 ms |

Mean brightness stayed within 0.1% in Sanctuary at noon and 1.3% in the Dugout Inn. Tests covered standing still and turning. Walking, and how quickly bounce light follows a lamp being switched, were not measured. [Cause, method and switches](../port/CHANGES.md#310-dlss-ray-reconstruction-hdr-reflex).

### Ray tracing quality and path tracing

Average frame times without the FPS cap, camera still, at 3024 × 1898 with HDR10, DLSS Quality and Ray Reconstruction on an RTX 4090. Each value is one run of about three seconds in a disposable copy of the save.

| View | Standard | Ultra | Path tracing |
| --- | ---: | ---: | ---: |
| Vault 88, dark corner | 7.2 ms | 10.3 ms | 12.3 ms |
| Vault 88, second view | 7.2 ms | 10.7 ms | 13.7 ms |
| Vault 111, cryo room | 7.8 ms | 12.1 ms | 15.2 ms |
| Mass Fusion lobby | 10.0 ms | 18.4 ms | 23.8 ms |
| Dugout Inn | 6.7 ms | 8.7 ms | 10.8 ms |
| Sanctuary at noon | 8.1 ms | 11.9 ms | 12.6 ms |

Pictures were checked at rest, after sudden turns and during a slow turn, and in two of the rooms without Ray Reconstruction. The setting was changed in the game’s own menu from Standard to Path tracing and back. It applied at once and was still set after reopening the menu.

Offline, the light of the traced paths stayed within 0.1% of an independent reference for one to eight bounces. In a dark room with one small lamp, averaging rare reflection samples took lone bright pixels from 2,711 a frame to 0 and kept the mean light within 1.4%. Sheen from a small lamp on a dark surface builds up over about 0.4 s after a fast turn, longer at low frame rates.

Long sessions, combat, weather and other graphics cards were not tested. Four offline checks fail as they did in 0.1.1: three time limits (two for ReSTIR, one for the lamp pass) and one reflection check on a car roof. [Method and limits](../port/rt_path.md).

### Merge of upstream 1.3

Checked on the same PC and settings as above, on disposable copies of the Vault 88 save. All sessions exited with code 0 and left the saves unchanged.

| Frame time, camera still | Standard | Ultra | Path tracing |
| --- | ---: | ---: | ---: |
| Vault 88, dark corner | 6.5 ms (0.2.0: 7.2) | 9.5 ms (10.3) | 11.4 ms (12.3) |
| Vault 111, cryo room | 7.1 ms (7.8) | 11.3 ms (12.1) | 14.2 ms (15.2) |
| Dugout Inn | 5.9 ms (6.7) | 8.0 ms (8.7) | 10.1 ms (10.8) |
| Sanctuary at noon | 7.4 ms (8.1) | 11.4 ms (11.9) | 11.9 ms (12.6) |

The 0.2.0 values come from an earlier session, and Sanctuary’s weather differed between them.

- **Menu:** all 45 rows were reached with a pretend controller, and changing Ray tracing quality to Path tracing applied at once. Upstream’s options window reports that it is not for this version and stays off.
- **Pip-Boy:** the screen was readable with `bSAOEnable=1`.
- **Upscale before effects:** switched on and off while playing, with the Pip-Boy open and closed.
- **Frame counter:** switched on while playing and drawn at the top left under HDR.
- **Metal surfaces with Reflections: Metal:** 878 material files read, none unreadable, 256 judged as metal. The test view marked a steel trailer and the rifle in Sanctuary and left the house alone. A frame took 8.0 ms in the Vault 88 corner and 8.1 ms in Sanctuary on Standard.

### Version 0.3.0

The merge above plus the changes below, on the same PC and settings.

**Offline checks.** All pass on the RTX 4090. Nine failed before:

- **Five in the Direct3D layer’s suite** (creating, releasing or losing the device). RivaTuner Statistics Server, part of MSI Afterburner, hooks into the test program and keeps the device in use. The test now keeps such hooks out: 114 of 114 scenarios pass, with and without worker threads. Nothing in the renderer changed for this.
- **One reflection check on a car roof.** Open floor with crates or pillars on three sides was taken for the top of an object and got reflections. Fixed. It only affects **Reflections: Lite**.
- **Three time limits.** They were set on an RTX 5090. The passes are now faster, but an RTX 4090 still misses at least two of the three, so the tests hold it to limits of its own: what it takes plus about a tenth. Other cards are timed but not judged.

**Speed.** Smoothing of rare bright bounce light, two runs of each build, camera still, no FPS cap:

| View | That step, before | After | Whole frame, before | After |
| --- | ---: | ---: | ---: | ---: |
| Vault 88, Standard | 0.53 ms | 0.44 ms | 6.50 ms | 6.40 ms |
| Vault 88, Ultra | not measured | 0.51 ms | 9.50 ms | 9.25 ms |
| Sanctuary, Standard | 0.40 ms | 0.35 ms | 7.38 ms | 7.44 ms |
| Sanctuary, Ultra | 0.58 ms | 0.40 ms | 11.34 ms | 11.20 ms |

The picture is the same: the Ray Reconstruction test gives identical picture figures with both sets of shaders.

**Metal reflection rays.** Frame time with **Reflections: Metal**:

| View | Every pixel | 1 in 2 | 1 in 4 |
| --- | ---: | ---: | ---: |
| Vault 88 | 7.8 ms | 6.9 ms | 6.8 ms |
| Mass Fusion lobby | 10.7 ms | 9.7 ms | 9.4 ms |
| Sanctuary at noon | 8.1 ms | 7.7 ms | 7.7 ms |

The cheaper settings lose light on dim metal: a vent in Vault 88 came out 10% darker at 1 in 2 and 14% darker at 1 in 4. Rare bright rays are averaged only with a ray for every pixel, which remains the default.

**HDR output off.** Vault 88, the Mass Fusion lobby and Sanctuary on Standard and Path tracing looked as they do with HDR on. Frames took 0.1 to 0.2 ms less in Vault 88 and Sanctuary on Standard (one run).

**Frame generation (2x).** None of 9,372 generated pictures failed. Pictures arrived every 4.5 ms in Vault 88 and Sanctuary, and varied by 2 to 4% while the view was steady. Generated pictures were compared with the frames on either side during a turn in three places: no tearing, ghosting or damage to the HUD. Not tested in combat.

**Half an hour without a break.** Six places, ten times each, with 60 loading screens. Every round turned and walked. Ray tracing quality changed with every round, and outdoors the hour and weather did too.

- 143,430 frames went through Ray Reconstruction with 0 failures. The game closed normally and the saves were unchanged.
- Memory rose for the first two rounds (11.6 to about 15 GB for the process, 7.1 to about 10 GB on the card), then stayed level for the other eight.
- The last round ran as fast as the first: 8.3 ms in all six places on Standard, which is the 120 FPS cap. The pictures of both rounds match.
- Twice, in rounds 5 and 7, a spot in Vault 111 ran slower for some seconds: 20.4 ms on Ultra, where other rounds took 13 to 14, and 11.4 ms on Standard. The ray tracing steps took no longer than usual then, and the log shows nothing out of the ordinary. The cause was not found. In 18 more measurements at that spot on Ultra, every one gave 12.8 to 12.9 ms.

**Reflections: Lite.** Pictures from before and after the change look the same in four places, and frame times are level. None of these places showed the floor fault, so the fix is confirmed by the offline check only.

### Version 0.3.1

Fixes for light that leaked and for dots seen while moving, and faster path tracing. Same PC and settings, on disposable copies of a save in Diamond City.

**Light through roofs and walls.** Two causes, both fixed: lamps that throw a pattern were drawn by the game without shadows, and a lamp close to a wall lit the room behind it.

- A ceiling fan was set up under a roof with a platform above. Its light no longer reaches the platform, and it still lights its own room. Klaxon and fire barrel patterns still show.
- Eight places where a lamp lit through a wall no longer do: Pickman Gallery, Saugus Ironworks, Croup Manor, Andrew Station, Layton Towers, Diamond City Security, Shaw High School and Cambridge.
- [Causes, method and limits](../port/rt_lights.md).

**Dots while moving.** Checked by walking in Diamond City with DLSS off and on Quality.

- DLSS off: white dots on the held rifle and sleeve are gone. Bounced light there restarted from a single ray at every step.
- DLSS Quality: pale flecks no longer crawl over dim walls. A test build of this fix took the spots on the open walls from 8.7 to 0.9 a picture, counted standing still. The released build uses other settings. While walking, 4.2% of the fine detail on such a wall changes between its pictures, against 4.1% with this averaging switched off.
- Part of these spots was the game’s own floating dust. It is hidden while bounced light is traced. The Windows environment variable `F4RHI_DUST=100` brings it back.
- With DLSS off, averaging rare bright samples added about 0.8 ms a frame, and dark rooms lit by one small lamp can look brighter: that light was being lost before.

**Speed.** Median frame time, one run of each version, camera still, no FPS cap, DLSS Quality with Ray Reconstruction at 3024 × 1898:

| View | Path tracing, 0.3.0 | 0.3.1 | Standard, 0.3.0 | 0.3.1 |
| --- | ---: | ---: | ---: | ---: |
| Diamond City | 22.2 ms | 18.0 ms | 11.1 ms | 10.7 ms |
| Concord museum | 19.9 ms | 14.5 ms | 9.6 ms | 8.9 ms |
| Sanctuary at noon | 11.9 ms | 10.9 ms | 8.3 ms | 8.4 ms |
| Cambridge at night | 14.2 ms | 12.3 ms | 9.3 ms | 9.0 ms |

Runs differ by up to about 1 ms, so the Standard column and Sanctuary show no certain change. Most of the gain comes from tracing the second bounce only where it can matter. Mean brightness and the change between pictures stayed as they were. [Details](../port/rt_path.md).

**Offline checks.** All pass, with new ones for the patterned lamps, the walls near a lamp, a moving camera and the second bounce.

Long sessions and combat were not tested with this version.

## Repeat the checks

From the repository root, set `$game` to your installation directory. Run the options test after building.

```powershell
.\rhi\options\test\run.ps1 -Out "$env:TEMP\fo4rt-options" -Dll "$game\f4rhi.dll"
```

For an optional repeat of the traversal, use a disposable session. Open the console from the main menu, enter `coc SanctuaryExt` and wait for the scene to settle. Turn the camera, then enter `coc ConcordMuseum01`, `coc DmndValentines01` and `coc SanctuaryExt` separately. Let each interior finish loading. Toggle pause twice and quit normally. Run the checker before the next launch replaces the logs.

```powershell
.\rhi\steam111\check.ps1 -Game $game -RequireWorld -RequireExit
```

The default check covers startup. `-RequireWorld` looks for visibility, texture decompression and a Ray Reconstruction report. `-RequireExit` looks for swap-chain release. Check the process exit code separately when running automated tests.

## Troubleshooting

| Symptom | Action |
| --- | --- |
| Game version or shader archive rejected | Confirm the Steam build and restore its original shader archive. Use a new work folder after changing game or SDK versions. |
| No new `f4rt_111.log` | Confirm the proxy sits beside the executable, the version matches and no competing loader occupies the same file. |
| `SIG MISMATCH` or `FAILED` | Disable the proxy, check for game updates and overlapping mods, then retry on the tested build. |
| Doubled menu or cropped output | Match `iSize W` and `iSize H` to the physical desktop, use borderless mode and check the `Physical pixels` line in the proxy log. Near-16:10 displays (such as 3024x1898) automatically select the 16:10 menu glass/layout and fit the flat-glass `Interface3D` camera frustums 1:1 to the screen. |
| No Ray Reconstruction statistics | Enter an exterior, wait at least 30 seconds and check the NVIDIA runtime files, driver and DLSS settings. The title screen alone is insufficient. |

When sharing a problem, include the game build, GPU, driver, relevant settings and a short redacted log excerpt. Keep full logs, crash dumps, game archives, extracted shaders and saves private.
