# Builds the offline test of the feedback occlusion culling into rhi\cull\test\out\ and (with -Run) runs it.
# It compiles the real rhi\cull\f4cull_core.cpp and its shaders (rhi\cull\*.hlsl), not a copy.
# usage: powershell -File rhi\cull\test\build.ps1 [-Run] [-- arguments of cull_test.exe]
param([switch]$Run, [string[]]$TestArgs = @())
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path; $cull = Split-Path -Parent $here
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
if (-not $vs) { throw 'Visual Studio C++ tools not found' }
$out = Join-Path $here 'out'; New-Item -ItemType Directory -Force $out | Out-Null
. (Join-Path $here '..\..\..\devtools\find_sdk.ps1')
$dxc = Find-SdkTool 'dxc.exe'
if (-not $dxc) { throw 'dxc.exe not found in the Windows SDK' }
function Compile-Shader([string]$file, [string]$profile, [string]$entry, [string]$name, [string]$header, [string[]]$defines) {
    $a = @('-nologo', '-T', $profile, '-E', $entry, '-O3', '-Vn', $name, '-Fh', (Join-Path $out $header))
    foreach ($d in $defines) { $a += @('-D', $d) }
    & $dxc.FullName @a $file | Out-Null
    if ($LASTEXITCODE) { throw "dxc failed on $file $entry ($LASTEXITCODE)" }
}
Compile-Shader (Join-Path $cull 'cull_hzb.hlsl')  'cs_6_0' 'main'   'kCullHzbMip0Cs' 'cull_hzb_mip0_cs.h' @('MIP0')
Compile-Shader (Join-Path $cull 'cull_hzb.hlsl')  'cs_6_0' 'main'   'kCullHzbDownCs' 'cull_hzb_down_cs.h' @()
Compile-Shader (Join-Path $cull 'cull_test.hlsl') 'cs_6_0' 'main'   'kCullTestCs'    'cull_test_cs.h'     @()
Compile-Shader (Join-Path $here 'draw.hlsl')      'vs_6_0' 'vsmain' 'kDrawVs'        'draw_vs.h'          @()
Compile-Shader (Join-Path $here 'draw.hlsl')      'ps_6_0' 'psmain' 'kDrawPs'        'draw_ps.h'          @()
$vars = '"' + $vs + '\VC\Auxiliary\Build\vcvars64.bat" >nul'
$cl = $vars + ' && cl /nologo /std:c++17 /O2 /MT /EHsc /W4 /I"' + $out + '" "' + $here + '\cull_test.cpp" "' + $cull + '\f4cull_core.cpp" /Fo"' + $out + '\\" /Fe"' + $out +
      '\cull_test.exe" /link /DEBUG:NONE d3d12.lib dxgi.lib'
cmd /c $cl
if ($LASTEXITCODE) { throw "build failed ($LASTEXITCODE)" }
if ($Run) { & (Join-Path $out 'cull_test.exe') @TestArgs; exit $LASTEXITCODE }
