# Builds rhi\out\rt\rr_test.exe: DLSS Ray Reconstruction against the own denoiser plus DLSS Super Resolution
# (rr_test.cpp; docs\port\dlss_rr.md section 6). First rt\test\build.ps1 (the passes' shaders and rt_test's, which
# rr_test.cpp includes), then the guide pass, rr_test's own shaders and the program, linked with NGX from the DLSS SDK
# folder. NVIDIA's nvngx_dlss.dll and nvngx_dlssd.dll are copied beside the program (rhi\out is not committed).
# -Run runs it from the repository root (pictures and NGX's logs go to .local\rr_test\); -Quick: the still scene only;
# -Specks: the dark scene of rr_test_specks.inl instead (half-resolution indirect light, F4RHI_RR_GIHALF=1 against 2).
# -Spec: rr_test_spec.inl instead (how a reflection term traced on a coarse grid should be handed to Ray Reconstruction).
param([string]$Dlss = 'C:\F4Toolchain\DLSS', [switch]$Run, [switch]$Quick, [switch]$Specks, [switch]$Spec, [switch]$NoPasses)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$rt = Split-Path -Parent $here
$rhi = Split-Path -Parent $rt
$root = Split-Path -Parent $rhi
$out = Join-Path $root 'rhi\out\rt'; $dlssOut = Join-Path $root 'rhi\out\dlss'; New-Item -ItemType Directory -Force $out, $dlssOut | Out-Null
foreach ($f in 'include\nvsdk_ngx_helpers_dlssd_d3d.h', 'lib\Windows_x86_64\x64\nvsdk_ngx_s.lib', 'lib\Windows_x86_64\rel\nvngx_dlss.dll', 'lib\Windows_x86_64\rel\nvngx_dlssd.dll') {
    if (-not (Test-Path (Join-Path $Dlss $f))) { throw "missing from the DLSS SDK folder: $f (the SDK is https://github.com/NVIDIA/DLSS)" } }
if (-not $NoPasses) { & (Join-Path $here 'build.ps1') }   # -NoPasses: the passes' and rt_test's shader headers are already in rhi\out\rt
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
if (-not $vs) { throw 'Visual Studio C++ tools not found' }
. (Join-Path $here '..\..\..\devtools\find_sdk.ps1')
$dxc = Find-SdkTool 'dxc.exe'
if (-not $dxc) { throw 'dxc.exe not found in the Windows SDK' }
& $dxc.FullName -nologo -T cs_6_0 -E main -O3 -Vn kRrGuidesCs -Fh (Join-Path $dlssOut 'rr_guides_cs.h') (Join-Path $rhi 'dlss\rr_guides.hlsl') | Out-Null
if ($LASTEXITCODE) { throw "dxc failed on dlss\rr_guides.hlsl ($LASTEXITCODE)" }
foreach ($s in @(@('gbuffer', 'kRrTestGbufferCs', 'rr_test_gbuffer_cs.h'), @('gbuffer_material', 'kRrTestMaterialCs', 'rr_test_material_cs.h'), @('tonemap', 'kRrTestTonemapCs', 'rr_test_tonemap_cs.h'),
                     @('accumulate', 'kRrTestAccumulateCs', 'rr_test_accumulate_cs.h'), @('resolve', 'kRrTestResolveCs', 'rr_test_resolve_cs.h'), @('spec_add', 'kRrTestSpecAddCs', 'rr_test_specadd_cs.h'))) {
    & $dxc.FullName -nologo -T cs_6_5 -E $s[0] -O3 -Vn $s[1] -Fh (Join-Path $out $s[2]) (Join-Path $here 'rr_test.hlsl') | Out-Null
    if ($LASTEXITCODE) { throw "dxc failed on rr_test.hlsl $($s[0]) ($LASTEXITCODE)" }
}
$vars = '"' + $vs + '\VC\Auxiliary\Build\vcvars64.bat" >nul'
$cl = $vars + ' && cl /nologo /std:c++17 /O2 /MT /EHsc /W3 /D_CRT_SECURE_NO_WARNINGS /I"' + $out + '" /I"' + $dlssOut + '" /I"' + $Dlss + '\include" "' + $here + '\rr_test.cpp" "' + $rt + '\rt_passes.cpp" "' + $rt + '\rt_nrd.cpp" "' + $rhi + '\dlss\f4rr.cpp" /Fo"' + $out + '\\" /Fe"' + $out +
      '\rr_test.exe" /link /DEBUG:NONE d3d12.lib dxgi.lib d3d11.lib user32.lib advapi32.lib "' + $Dlss + '\lib\Windows_x86_64\x64\nvsdk_ngx_s.lib"'
cmd /c $cl
if ($LASTEXITCODE) { throw "build failed ($LASTEXITCODE)" }
Copy-Item (Join-Path $Dlss 'lib\Windows_x86_64\rel\nvngx_dlss.dll'), (Join-Path $Dlss 'lib\Windows_x86_64\rel\nvngx_dlssd.dll') $out -Force   # NVIDIA's runtimes, loaded by NGX from beside the program
if ($Run) { Push-Location $root; try { if ($Specks) { & (Join-Path $out 'rr_test.exe') .local\rr_test_specks -specks } elseif ($Spec) { & (Join-Path $out 'rr_test.exe') .local\rr_test_spec -spec } elseif ($Quick) { & (Join-Path $out 'rr_test.exe') -quick } else { & (Join-Path $out 'rr_test.exe') }; if ($LASTEXITCODE) { throw "rr_test failed ($LASTEXITCODE)" } } finally { Pop-Location } }
