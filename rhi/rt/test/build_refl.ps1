# Builds the ray-traced reflection pass's shaders (rhi\rt\rt_reflect.hlsl, dxc, cs_6_5) into headers and its
# standalone test program into rhi\out\rt\. Toolchain as rhi\build.ps1. Separate from build.ps1 / rt_test.cpp of this
# folder so that the reflection pass and the other passes can be changed without touching each other's test.
# -Run also runs the test from the repository root at 1920 x 1080 (pictures go to .local\refl_test\), then its timing
# part at 3840 x 2160 (refl_test.exe [folder] [-size W H] [-time]).
param([switch]$Run)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$rt = Split-Path -Parent $here
$root = Split-Path -Parent (Split-Path -Parent $rt)
$out = Join-Path $root 'rhi\out\rt'; New-Item -ItemType Directory -Force $out | Out-Null
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
if (-not $vs) { throw 'Visual Studio C++ tools not found' }
. (Join-Path $here '..\..\..\devtools\find_sdk.ps1')
$dxc = Find-SdkTool 'dxc.exe'
if (-not $dxc) { throw 'dxc.exe not found in the Windows SDK' }
. (Join-Path $rt 'one_query.ps1')

# file, entry point, name of the array and of the header (the first four are the ones rhi\build.ps1 builds for f4rhi.dll)
$shaders = @(
    @('rt_reflect.hlsl', 'trace', 'kRtReflTraceCs', 'rt_refl_trace_cs.h'), @('rt_reflect.hlsl', 'trace', 'kRtReflTraceLeanCs', 'rt_refl_trace_lean_cs.h'),
    @('rt_reflect.hlsl', 'temporal', 'kRtReflTemporalCs', 'rt_refl_temporal_cs.h'),
    @('rt_reflect.hlsl', 'atrous', 'kRtReflAtrousCs', 'rt_refl_atrous_cs.h'),
    @('rt_reflect.hlsl', 'resolve', 'kRtReflResolveCs', 'rt_refl_resolve_cs.h'),
    @('rt_reflect.hlsl', 'water', 'kRtReflWaterCs', 'rt_refl_water_cs.h'),
    @('test\refl_test.hlsl', 'gbuffer', 'kReflTestGbufferCs', 'refl_test_gbuffer_cs.h'),
    @('test\refl_test.hlsl', 'gmaterial', 'kReflTestGmaterialCs', 'refl_test_gmaterial_cs.h'),
    @('test\refl_test.hlsl', 'composite', 'kReflTestCompositeCs', 'refl_test_composite_cs.h'),
    @('test\refl_test.hlsl', 'reference', 'kReflTestReferenceCs', 'refl_test_reference_cs.h'))
foreach ($s in $shaders) {
    $one = @(OneQuery $s[3])
    & $dxc.FullName -nologo -T cs_6_5 -E $s[1] -O3 @one -Vn $s[2] -Fh (Join-Path $out $s[3]) (Join-Path $rt $s[0]) | Out-Null
    if ($LASTEXITCODE) { throw "dxc failed on $($s[0]) $($s[1]) ($LASTEXITCODE)" }
}
# rt_passes.cpp (the blue noise and the light grid come from it) needs the other passes' headers too
foreach ($s in @(@('rt_prep.hlsl', 'main', 'kRtPrepCs', 'rt_prep_cs.h'), @('rt_shadow.hlsl', 'main', 'kRtShadowCs', 'rt_shadow_cs.h'), @('rt_gi.hlsl', 'trace', 'kRtGiTraceCs', 'rt_gi_trace_cs.h'), @('rt_gi.hlsl', 'trace', 'kRtGiTraceLeanCs', 'rt_gi_trace_lean_cs.h'),
                     @('rt_gi.hlsl', 'upsample', 'kRtGiUpsampleCs', 'rt_gi_upsample_cs.h'), @('rt_denoise.hlsl', 'temporal', 'kRtTemporalCs', 'rt_temporal_cs.h'), @('rt_denoise.hlsl', 'atrous', 'kRtAtrousCs', 'rt_atrous_cs.h'),
                     @('rt_gi.hlsl', 'downsample', 'kRtGiDownsampleCs', 'rt_gi_downsample_cs.h'), @('rt_lights.hlsl', 'trace', 'kRtLightsTraceCs', 'rt_lights_trace_cs.h'), @('rt_lights.hlsl', 'accumulate', 'kRtLightsAccumulateCs', 'rt_lights_accumulate_cs.h'),
                     @('rt_lights.hlsl', 'resolve', 'kRtLightsResolveCs', 'rt_lights_resolve_cs.h'), @('rt_lights.hlsl', 'down', 'kRtLightsDownCs', 'rt_lights_down_cs.h'), @('rt_lights.hlsl', 'census', 'kRtLightsCensusCs', 'rt_lights_census_cs.h'), @('rt_lights.hlsl', 'walls', 'kRtLightsWallsCs', 'rt_lights_walls_cs.h'))) {
    if (Test-Path (Join-Path $out $s[3])) { continue }
    $one = @(OneQuery $s[3])
    & $dxc.FullName -nologo -T cs_6_5 -E $s[1] -O3 @one -Vn $s[2] -Fh (Join-Path $out $s[3]) (Join-Path $rt $s[0]) | Out-Null
    if ($LASTEXITCODE) { throw "dxc failed on $($s[0]) $($s[1]) ($LASTEXITCODE)" }
}

$vars = '"' + $vs + '\VC\Auxiliary\Build\vcvars64.bat" >nul'
$cl = $vars + ' && cl /nologo /std:c++17 /O2 /MT /EHsc /W4 /D_CRT_SECURE_NO_WARNINGS /I"' + $out + '" "' + $here + '\refl_test.cpp" "' + $rt + '\rt_reflect.cpp" "' + $rt + '\rt_passes.cpp" "' + $rt + '\rt_nrd.cpp" /Fo"' + $out + '\\" /Fe"' + $out +
      '\refl_test.exe" /link /DEBUG:NONE d3d12.lib dxgi.lib'
cmd /c $cl
if ($LASTEXITCODE) { throw "build failed ($LASTEXITCODE)" }
if ($Run) { Push-Location $root; try { & (Join-Path $out 'refl_test.exe'); if ($LASTEXITCODE) { throw "refl_test failed ($LASTEXITCODE)" }
    & (Join-Path $out 'refl_test.exe') -size 3840 2160 -time; if ($LASTEXITCODE) { throw "refl_test -time failed ($LASTEXITCODE)" } } finally { Pop-Location } }
