# Builds and runs dxil_test.exe: the shader model 6 builds of the GGX light shaders on Direct3D 12 against the shader
# model 5 builds on Direct3D 11. Uses the compiled shaders test\build.ps1 leaves in .local\ggx\out\cso; writes only
# under .local\ggx\dxil (ignored by git).
#
#   powershell -File rhi\lighting\test\build_dxil.ps1
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$lighting = Split-Path -Parent $here
$repo = Split-Path -Parent (Split-Path -Parent $lighting)
$local = Join-Path $repo '.local\ggx'
$out = Join-Path $local 'dxil'
New-Item -ItemType Directory -Force $out | Out-Null
if (-not (Test-Path (Join-Path $local 'out\cso\sun_spec.dxil'))) { throw 'run rhi\lighting\test\build.ps1 first: no compiled shaders in .local\ggx\out\cso' }
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
if (-not $vs) { throw 'Visual Studio C++ tools not found' }
$vars = '"' + $vs + '\VC\Auxiliary\Build\vcvars64.bat" >nul'
$build = $vars + ' && cl /nologo /std:c++17 /O2 /MT /EHsc /W3 /D_CRT_SECURE_NO_WARNINGS "' + $here + '\dxil_test.cpp" /Fo"' + $out + '\\" /Fe"' + $out +
         '\dxil_test.exe" /link /DEBUG:NONE d3d11.lib d3d12.lib dxgi.lib d3dcompiler.lib'
cmd /c $build
if ($LASTEXITCODE) { throw "dxil test build failed ($LASTEXITCODE)" }
. (Join-Path $here '..\..\..\devtools\find_sdk.ps1')
$dxc = Find-SdkTool 'dxc.exe'
$vsSource = Join-Path $out 'fullscreen_vs.hlsl'
[IO.File]::WriteAllText($vsSource, 'float4 main(uint id : SV_VertexID) : SV_Position { return float4(id == 1 ? 3.0 : -1.0, id == 2 ? -3.0 : 1.0, 0.5, 1.0); }')
& $dxc.FullName -nologo -T vs_6_0 -E main -Fo (Join-Path $out 'fullscreen_vs.dxil') $vsSource
if ($LASTEXITCODE) { throw 'dxc failed: vertex shader' }
& (Join-Path $out 'dxil_test.exe') $lighting (Join-Path $local 'sh') $out (Join-Path $local 'out\cso') (Join-Path $out 'fullscreen_vs.dxil')
if ($LASTEXITCODE) { throw "dxil_test reported failures; see $out\dxil_report.txt" }