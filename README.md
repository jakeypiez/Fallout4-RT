![Fallout 4 RT for Steam 1.11.240.0 — Direct3D 12, ray tracing and DLSS](docs/steam111/banner.svg)

**[Download the Windows installer · v0.3.1](https://github.com/jakeypiez/Fallout4-RT/releases/download/v0.3.1/Fallout4-RT-0.3.1-Setup-x64.exe)**  ·  [Release notes and SHA-256](https://github.com/jakeypiez/Fallout4-RT/releases/tag/v0.3.1)  ·  [Test results](docs/steam111/testing.md)

Run [theSchizz92’s Fallout4-RT renderer](https://github.com/theSchizz92/Fallout4-RT) with the **Steam 1.11.240.0** executable. Launch Fallout 4 normally through Steam. A small audio proxy forwards audio calls to Windows and connects the renderer at startup. The original executable stays on disk. No downgrade, replacement game executable or F4SE is required.

The renderer adds ray-traced sun and lamp shadows, indirect lighting, sun shafts, GGX highlights and DLSS Ray Reconstruction. Path tracing with reflections is available as an option in the game’s Display settings. This branch adapts camera data, HDR, motion vectors, display scaling, timing, loading and visibility for the newer game.

> [!IMPORTANT]
> **Experimental release for Windows x64 and Steam 1.11.240.0.** Use a supported NVIDIA RTX GPU with DXR 1.1, DLSS Ray Reconstruction and a recent driver. Tested on one RTX 4090. Back up your saves before trying it. Other game builds, mod lists and non-NVIDIA GPUs are untested here.

## Install

1. Run the Steam launcher once to create your preferences. Close Fallout 4 and the launcher.
2. Download **[Fallout4-RT-0.3.1-Setup-x64.exe](https://github.com/jakeypiez/Fallout4-RT/releases/download/v0.3.1/Fallout4-RT-0.3.1-Setup-x64.exe)**. The installer is unsigned. You can compare its SHA-256 against [the published checksum](https://github.com/jakeypiez/Fallout4-RT/releases/download/v0.3.1/SHA256SUMS.txt).
3. Confirm the folder containing `Fallout4.exe`, review the included licenses and choose **Install Fallout 4 RT**. Allow a few minutes and at least 1 GB of free space for temporary files. All tools are included. Setup prepares 2,016 shaders from your own game without an internet connection.
4. Start Fallout 4 through Steam and choose **Play**. Setup uses borderless desktop resolution and a 120 FPS cap. The launcher’s Options screen can reset display settings.

Keep the installer. To uninstall, close the game, run the same file and choose **Remove**. Setup records your display preferences, install log and license notices in `%LOCALAPPDATA%\Fallout4-RT\Steam111`. It leaves later edits to display settings in place. Saves and the original game executable stay untouched.

**Upgrading from an earlier version?** Close the game, run the new installer and choose **Remove**, then **Install Fallout 4 RT**. Removal keeps an edited `f4rhi.ini`. Move that file aside before installing and copy your settings back afterwards.

**Existing manual installation?** Setup stops if any destination file already exists. Back up your configuration and follow [manual removal](#manual-removal) before using the installer. Do not overwrite another mod’s loader. Keep generated shaders and game files private.

### What changed

**0.3.1**

- Lamps no longer shine through roofs and walls. Ceiling fans, fire barrels, caged bulbs and other lamps that throw a pattern now cast ray-traced shadows and keep their pattern. A lamp close to a wall no longer lights the room behind it. [How it works](docs/port/rt_lights.md)
- Removed the white dots and pale specks that showed on dim surfaces while walking. The game’s floating dust, which stood out against dark walls, is hidden while bounced light is traced. Set the Windows environment variable `F4RHI_DUST=100` to bring it back.
- Path tracing is faster: 18.0 ms a frame in Diamond City against 22.2 in 0.3.0, and 14.5 against 19.9 in the Concord museum. Standard is about as fast as before. [Measurements](docs/steam111/testing.md#version-031)

**0.3.0**

- Merged [upstream 1.3](docs/release/RELEASE_NOTES_1.3.md). Frames took 0.5 to 1.0 ms less than in 0.2.0 in the four places measured. [Measurements](docs/steam111/testing.md#merge-of-upstream-13)
- New rows in Settings > Display: **Metal surfaces** and **Reflections: Metal** (both off at first), **Upscale before effects**, **HDR output** and **Frame counter**.
- Includes upstream’s fix for the Pip-Boy screen going black while the game’s own ambient occlusion is on.
- Smoothing of rare bright bounce light takes 14 to 31% less time, with the same picture.
- Fixed small, sharp-edged patches of reflection on open floor near crates and pillars, with **Reflections: Lite**.
- Two parts of 1.3 do not run on Steam 1.11.240 and stay off: upstream’s separate options window (its settings are rows of the game’s Display settings here) and Fallout Classic.

**0.2.0**

- Added **Ray tracing quality** to Settings > Display, applied while the game runs. Standard is the picture and speed of 0.1.1. High and Ultra use more rays, which keeps interiors cleaner, most of all just after turning.
- Added **Path tracing** as the top step. It follows light for up to eight bounces and adds reflections on glossy surfaces. On an RTX 4090 at 3024 × 1898 with DLSS Quality, a frame took 11 to 24 ms, against 7 to 10 ms on Standard. [Measurements](docs/steam111/testing.md#ray-tracing-quality-and-path-tracing) · [How it works and what it leaves out](docs/port/rt_path.md)
- Rare bright reflection samples are averaged like the bounce light in 0.1.1, so reflections do not bring flickering dots back to dark rooms. This also applies to **Reflections: On** without path tracing.

**0.1.1**

- Removed flickering white spots in dark rooms with Ray Reconstruction. Rare bright bounce light samples are averaged before the game’s bloom sees them, which also restores light that was being lost in the darkest areas. It costs about 0.6 ms a frame on an RTX 4090. Set the Windows environment variable `F4RHI_RR_GIRARE=0` to turn it off. A line in `f4rhi.ini` has no effect on this switch.
- Improved frame pacing. The scene thread now wakes as soon as the last worker finishes.

**0.1.0**

- Fixed a loading stall in Vault 88 by submitting outstanding GPU events when the loading screen stops presenting.
- Aligned translucent green menu backgrounds with their frames on near-16:10 displays.
- Added offline setup and removal. No Visual Studio, Python installation or developer SDK is required to play.

## Build

Use **PowerShell 7 on Windows** with Git, Python 3.10+, Visual Studio 2022 C++ x64 tools and a Windows SDK with `fxc`, `dxc` and `dxil.dll`. The tested SDK was 10.0.26100.0. Use a GPU with DXR 1.1 and DLSS Ray Reconstruction for the tested configuration.

1. Download [SafetyHook v0.9.0](https://github.com/cursey/safetyhook/releases/tag/v0.9.0) and extract its amalgamated archive. Point `-SafetyHook` at the directory containing `safetyhook.cpp`, `safetyhook.hpp`, `Zydis.c` and `Zydis.h`.
2. Get the [NVIDIA DLSS SDK v310.9.16](https://github.com/NVIDIA/DLSS/tree/v310.9.16) with its Windows x64 release libraries. The [NVAPI SDK](https://github.com/NVIDIA/nvapi/tree/51e5aae4bc40c3ccd3fb7d4dfd94256e7bfc496e) enables Reflex. Omit `-Nvapi` to build without it.
3. Clone the renderer and tools. This sparse checkout skips the large inherited game source tree.

```powershell
git clone --depth 1 --filter=blob:none --sparse -b steam-1.11.240 https://github.com/jakeypiez/Fallout4-RT.git
Set-Location Fallout4-RT
git sparse-checkout set rhi devtools include docs
```

Edit the paths below for your installation. Choose a work directory outside the repository and game.

```powershell
$game = 'D:\SteamLibrary\steamapps\common\Fallout 4'
$build = @{
    Game       = $game
    Work       = 'D:\Builds\FO4-RT'
    SafetyHook = 'D:\SDK\safetyhook\amalgamated-dist'
    Dlss       = 'D:\SDK\DLSS'
    Nvapi      = 'D:\SDK\nvapi'
    Jobs       = 12
}
.\rhi\steam111\build.ps1 @build
```

The [build script](rhi/steam111/build.ps1) checks the executable SHA-256, builds the proxy and renderer, and verifies the local shader package. It stages seven files under `$build.Work\dist`. It leaves the game directory alone.

## Manual installation

1. Close Fallout 4 and its launcher. Back up `Fallout4Prefs.ini` under `Documents\My Games\Fallout4` and any files that already match the names below. If another mod owns `X3DAudio1_7.dll`, stop here. The proxy does not chain other loaders.
2. Copy the following files from `dist` beside `Fallout4.exe`. If you have a custom `f4rhi.ini`, merge the settings manually.

| File | Purpose |
| --- | --- |
| `X3DAudio1_7.dll` | Version-specific loader and audio forwarding |
| `f4rhi.dll` | Direct3D 12 renderer |
| `f4rhi_shaders.bin` | Shader package built from your local archive |
| `nvngx_dlss.dll`, `nvngx_dlssd.dll`, `nvngx_dlssg.dll` | NVIDIA runtime libraries. Frame generation stays off by default. |
| `f4rhi.ini` | 120 FPS cap. Lower `F4RHI_FPSCAP` if needed. |

3. In the existing `[Display]` section of `Fallout4Prefs.ini`, set these values. **Replace the example width and height with your desktop’s physical pixel dimensions.** This matters on displays with Windows scaling.

```ini
[Display]
bComputeShaderDeferredTiledLighting=0
sAntiAliasing=TAA
bBorderless=1
bFull Screen=0
iSize W=2560
iSize H=1440
iPresentInterval=0
```

4. Start the game through Steam and choose **Play**. The launcher’s Options screen can overwrite your preferences. Allow extra time for the first load.

## Verify

Enter the world, stay there for at least 30 seconds and exit normally. Look for `mode: native Direct3D 12` and `2016 entries` in `f4rhi.log` beside the game. If you have the source tree, you can also run the following with the same `$game` path.

```powershell
.\rhi\steam111\check.ps1 -Game $game -RequireWorld -RequireExit
```

The checker reads the latest `f4rt_111.log` and `f4rhi.log`. It expects the shipped profile. Custom settings that disable visibility workers, ray tracing or DLSS can change the expected results. [See troubleshooting and recorded tests](docs/steam111/testing.md).

## Manual removal

Close the game. Move **only this port’s** `X3DAudio1_7.dll` out of the game folder to disable the loader. Restore the display preferences you backed up. For a full removal, move the other files you installed out of the game folder and restore any files they replaced. Leave the Windows system audio DLL alone.

## Project map and credits

- [Steam loader and runtime hooks](rhi/steam111) · [Address table](rhi/f4_addrs.h) · [Shader tools](devtools/shaders) · [Renderer](rhi)
- [Windows installer source and packaging notes](rhi/steam111/setup)
- [theSchizz92/Fallout4-RT](https://github.com/theSchizz92/Fallout4-RT) provides the renderer and tools. The original [1.10.163 instructions](https://github.com/jakeypiez/Fallout4-RT/blob/f4rhi-1.3/README.md) are preserved on `f4rhi-1.3`.
- The upstream tree is based on [momusdigital/f4_decomp](https://github.com/momusdigital/f4_decomp). See [its original README](README_f4_decomp.md) and the [scope of the renderer’s MIT license](LICENSE-f4rhi.md).
- [SafetyHook](https://github.com/cursey/safetyhook), [Zydis](https://github.com/zyantific/zydis) and NVIDIA SDKs retain their own licenses. This is an unofficial community project.
