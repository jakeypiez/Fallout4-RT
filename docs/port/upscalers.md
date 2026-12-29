# AMD FSR and Intel XeSS beside NVIDIA DLSS (`F4RHI_UPSCALER`)

The upscaler's place in the frame can be taken by any of three: NVIDIA's DLSS (the default), AMD's FSR or Intel's XeSS.
The setting "Upscaler" chooses which; "DLSS quality" (`F4RHI_DLSS`; called "Upscaler quality" with FSR or XeSS) names the mode for all
of them. Both are on the page "Performance" of the options window and need a restart. Native mode (Direct3D 12) only.

## Which card runs what

| | NVIDIA RTX | AMD | Intel | What it is there |
|---|---|---|---|---|
| DLSS | yes | no | no | with Ray Reconstruction, which also denoises the traced light |
| FSR | yes | yes | yes | AMD's library picks: its machine-learning model where the card has one, version 3.1 elsewhere |
| XeSS | yes | yes (shader model 6.4) | yes | Intel's own path on Intel cards, a general one elsewhere |

One that cannot run (its file is missing, the card or the driver refuses) is replaced by one that can: DLSS first; where
there is no DLSS, XeSS on an Intel card and FSR on any other, then the remaining one. The log says which and why
(`upscaler:` lines).

With FSR or XeSS the traced light goes through this project's own denoiser, because Ray Reconstruction belongs to DLSS.

## How it is built

- `rhi/upscale/f4up.h`, `f4up.cpp`: one class for both makers. It is filled from the same `f4dlss::Inputs` as DLSS, so
  jitter, motion-vector scale, render rectangle and history resets are described in one place.
- `rhi/upscale/up_convert.hlsl`: two small passes round the model. The game's colour is display-encoded where the
  upscaler sits; both models want linear light, so it is decoded before and encoded after. The depth goes from the
  24-bit depth-stencil format to one float, because FSR has no name for that format.
- `rhi/upscale/upscale_glue.inl`: which upscaler the run uses, and the frame's call.
- Render sizes: 1.5, 1.7 and 2 a side for quality, balanced and performance with both. (Intel's newer names mean 1.7, 2
  and 2.3; the older table is asked for, so that a mode means the same whoever's upscaler runs.)
- Texture mip bias and jitter length follow the render size as with DLSS.
- The libraries are loaded at run time from beside the executable, never from elsewhere; nothing of the SDKs is linked.
  Without an SDK folder `rhi/build.ps1` builds all the same and the option then says "this build has no FSR / XeSS".

## Files

| File | From | Size |
|---|---|---|
| `amd_fidelityfx_loader_dx12.dll`, `amd_fidelityfx_upscaler_dx12.dll` | FidelityFX SDK 2.4.0, `Kits\FidelityFX\signedbin` | 0.04 + 57.7 MB |
| `libxess.dll` | XeSS SDK 3.0.2, `bin` | 77.8 MB |

Both licences allow passing these files on unchanged, with the maker's copyright notice and terms beside them
(FidelityFX SDK `docs\license.md`; XeSS SDK `LICENSE.txt`). They are not in this repository.

## Switches

| Switch | Values | Default |
|---|---|---|
| `F4RHI_UPSCALER` | `dlss`, `fsr`, `xess` | `dlss` |
| `F4RHI_UPSCALER_SHARPEN` | 0 to 1: FSR's own sharpening pass | 0 |
| `F4RHI_UPSCALER_CHECK` | 1: the maker's checks of its inputs, in the log | 0 |
| `F4RHI_UPSCALER_TEST` | `nodlss`: as if DLSS could not run; `intel`: that, and as if the card were Intel's. For trying the fallback on an NVIDIA card | unset |

## Measured

GeForce RTX 5090, 3840 x 2160 from 2561 x 1440 (quality), the play configuration of 2026-12-26, one launch each. Sanctuary at 9:00:

| | DLSS + Ray Reconstruction | FSR 3.1.6 | XeSS 2.0.2 |
|---|---|---|---|
| Frame, average | 8.50 ms | 6.36 ms | 6.38 to 6.53 ms |
| Slowest 1 % | 10.32 ms | 7.33 ms | 8.07 to 8.75 ms |
| The upscaler on the card | not timed separately | 0.53 to 0.55 ms | 1.29 to 1.30 ms |
| The upscaler on the processor | - | 0.09 ms | 0.15 ms |

The Concord museum, HDR output on:

| | DLSS + Ray Reconstruction | FSR 3.1.6 | XeSS 2.0.2 |
|---|---|---|---|
| Frame, average | 10.24 ms | 7.40 ms | 7.75 ms |
| Slowest 1 % | 11.30 ms | 8.38 ms | 8.70 ms |
| The upscaler on the card | not timed separately | 0.55 ms | 1.27 ms |
| Video memory the library reports | 675 MB | 310 MB | 250 MB |

6.35 ms is the frame limit of the test display, so the FSR and XeSS averages may be lower without it. The columns do not
compare the upscalers alone: Ray Reconstruction also denoises and has the indirect light traced at more points (1.85 ms
against 0.52 ms), while the other two run the project's own denoiser. In the pictures all three are steady on thin
branches; FSR trails a little more on leaves in the wind; colours in shade are stronger with Ray Reconstruction than
with the project's own denoiser.

## Not covered

- We have no AMD or Intel card. FSR's machine-learning model has therefore never been seen here, only version 3.1. StarMrGamer runs it (FSR 4)
  on a Radeon RX 7800 XT under Linux.
- No reactive mask is given to FSR 3.1: smoke, fire and leaves in the wind can leave a short trail.
- Frame generation and low latency (Anti-Lag 2, XeLL) of these makers are not built in; Reflex and DLSS frame
  generation remain NVIDIA's.
