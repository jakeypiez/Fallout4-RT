# Builds the culling prototype into rhi\proto\culling\out\ (same toolchain lookup as rhi\build.ps1).
# usage: powershell -File rhi\proto\culling\build.ps1 [-Run]   (-Run starts cull_proto.exe afterwards)
param([switch]$Run)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
if (-not $vs) { throw 'Visual Studio C++ tools not found' }
$out = Join-Path $here 'out'; New-Item -ItemType Directory -Force $out | Out-Null

$dxc = Get-ChildItem 'C:\F4Toolchain' -Recurse -Filter dxc.exe -ErrorAction SilentlyContinue | Where-Object { $_.FullName -match 'x64' } | Select-Object -First 1
. (Join-Path $here '..\..\..\devtools\find_sdk.ps1')
if (-not $dxc) { $dxc = Find-SdkTool 'dxc.exe' }
if (-not $dxc) { throw 'dxc.exe not found' }
function Compile-Shader([string]$file, [string]$profile, [string]$entry, [string]$name, [string[]]$defines) {
    $a = @('-nologo', '-T', $profile, '-E', $entry, '-O3', '-Vn', $name, '-Fh', (Join-Path $out ($name + '.h')))
    foreach ($d in $defines) { $a += @('-D', $d) }
    & $dxc.FullName @a (Join-Path $here $file) | Out-Null
    if ($LASTEXITCODE) { throw "dxc failed on $file $entry ($LASTEXITCODE)" }
}
Compile-Shader 'cull.hlsl' 'cs_6_0' 'main'   'kCullCs'     @()
Compile-Shader 'cull.hlsl' 'cs_6_0' 'main'   'kCullLeanCs' @('LEAN')
Compile-Shader 'hzb.hlsl'  'cs_6_0' 'Mip0'   'kHzbMip0Cs'  @()
Compile-Shader 'hzb.hlsl'  'cs_6_0' 'Down'   'kHzbDownCs'  @()
Compile-Shader 'draw.hlsl' 'vs_6_0' 'vsmain' 'kDrawVs'     @()
Compile-Shader 'draw.hlsl' 'vs_6_0' 'vsmain' 'kDrawLeanVs' @('LEAN')
Compile-Shader 'draw.hlsl' 'ps_6_0' 'psmain' 'kDrawPs'     @()

$vars = '"' + $vs + '\VC\Auxiliary\Build\vcvars64.bat" >nul'
$cl = $vars + ' && cl /nologo /std:c++17 /O2 /MT /EHsc /W4 /I"' + $out + '" "' + $here + '\cull_proto.cpp" /Fo"' + $out + '\\" /Fe"' + $out +
      '\cull_proto.exe" /link /DEBUG:NONE d3d12.lib dxgi.lib'
cmd /c $cl
if ($LASTEXITCODE) { throw "build failed ($LASTEXITCODE)" }
if ($Run) { & (Join-Path $out 'cull_proto.exe'); exit $LASTEXITCODE }
