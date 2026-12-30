# Windows release packaging

Players can [download the installer](https://github.com/jakeypiez/Fallout4-RT/releases/tag/v0.3.1). The following steps are for maintainers.

## Create a build

Start with the [Steam source build](../../../README.md#build). Keep the game, SDKs, build products and release workspace outside the checkout. Use PowerShell 7 on Windows x64 with .NET Framework 4.8 and the x64 C# compiler included with Windows.

Run this from the repo root, in the session where you defined the `$build` parameter table. The tested release includes NVAPI for Reflex.

```powershell
.\rhi\steam111\setup\package.ps1 -Dist (Join-Path $build.Work 'dist') -Dlss $build.Dlss -Nvapi $build.Nvapi -Work 'D:\Builds\FO4-Release'
```

The packager verifies pinned downloads of the [CPython 3.13.17 Windows embeddable package](https://www.python.org/downloads/release/python-31317/), the [DirectX Shader Compiler 1.8.2505.1 redistributable](https://github.com/microsoft/DirectXShaderCompiler/releases/tag/v1.8.2505.1) and license texts. It verifies the NVIDIA release DLL signatures, copies the two mod DLLs and embeds the tracked default configuration. The installer shows the bundled licenses and credits before installation.

The release has two assets. Upload only `Fallout4-RT-0.3.1-Setup-x64.exe` and `SHA256SUMS.txt`. Never upload the staging directory, local shader cache, developer SDKs, game executable, saves, logs or the developer build’s `dist` folder.

## What runs on the player's machine

- `Window.cs` locates Steam libraries and lets the player pick a different folder. `Setup.cs` checks the executable and shader archive hashes and refuses conflicting files before touching preferences.
- The tools run in a temporary directory. `prepare.py` uses the same extraction, HLSL, water and package verification code as the source build. It skips the diagnostic FXC compile and explicitly selects the two fallback variants that pass uses. `package.ps1` loads these tools from the payload alone and stops if a module is missing.
- Setup checks 2,016 entries and six ray-query shaders. It verifies each installed file and copies the loader last. The toolchain is removed after setup.
- Installation records and preference backups are local to the current Windows account and game directory. Removal checks file hashes, preserves edited files and restores only unchanged display keys. Generated runtime logs and pipeline caches may remain.

## Before publishing

Test version rejection and conflicting files in an isolated folder. Compare preferences before and after an install and removal. Repeat after changing an unrelated setting and the FPS cap. Test a copy of a Vault 88 save with the generated shader package and check the [runtime evidence](../../../docs/steam111/testing.md). Test the public download against the published SHA-256.
