# Builds fwd_test: the test's own shaders with fxc (DXBC) and dxc (DXIL; PSSun also with the ray query of
# rhi\fwd\fwd_rt.hlsli), and the test program, which includes the layer (rhi\native\n11.cpp). Everything goes to
# .local\fwd_test\ (ignored by git). -Run runs it on the NVIDIA adapter and on WARP.
param([string]$Out = (Join-Path (Split-Path -Parent (Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)))) '.local\fwd_test'), [switch]$Run)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
. (Join-Path $here '..\..\..\devtools\find_sdk.ps1')
$kit = Find-SdkTool 'dxc.exe'
if (-not $kit) { throw 'dxc.exe not found in the Windows SDK' }
$dxc = $kit.FullName; $fxc = Join-Path $kit.DirectoryName 'fxc.exe'
New-Item -ItemType Directory -Force $Out | Out-Null
$src = Join-Path $here 'fwd_test.hlsl'; $inc = Split-Path -Parent $here
foreach ($s in @(@('VSMain', 'vs'), @('PSSun', 'ps'), @('PSPlain', 'ps'))) {
    & $fxc /nologo /T "$($s[1])_5_0" /E $s[0] /O3 /Fo (Join-Path $Out "$($s[0]).dxbc") $src | Out-Null
    if ($LASTEXITCODE) { throw "fxc failed for $($s[0])" }
    & $dxc -nologo -T "$($s[1])_6_5" -E $s[0] -Od -Fo (Join-Path $Out "$($s[0]).dxil") $src | Out-Null
    if ($LASTEXITCODE) { throw "dxc failed for $($s[0])" }
}
& $dxc -nologo -T ps_6_5 -E PSSun -Od -DFWD -I $inc -Fo (Join-Path $Out 'PSSun_fwd.dxil') $src | Out-Null
if ($LASTEXITCODE) { throw 'dxc failed for PSSun with the ray query' }
& $dxc -nologo -T ps_6_5 -E PSSun -Od -DFWD -DF4FWD_OFF -I $inc -Fo (Join-Path $Out 'PSSun_off.dxil') $src | Out-Null
if ($LASTEXITCODE) { throw 'dxc failed for PSSun with F4FWD_OFF' }
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
if (-not $vs) { throw 'Visual Studio C++ tools not found' }
$cmd = '"' + $vs + '\VC\Auxiliary\Build\vcvars64.bat" >nul && cl /nologo /std:c++17 /O2 /Zi /MT /EHsc /W3 "' + $here + '\fwd_test.cpp" /Fo"' + $Out + '\\" /Fd"' + $Out + '\fwd_test_cl.pdb" /Fe"' + $Out +
       '\fwd_test.exe" /link /DEBUG /PDB:"' + $Out + '\fwd_test.pdb" d3d12.lib dxgi.lib d3d11.lib d3dcompiler.lib user32.lib'
cmd /c $cmd
if ($LASTEXITCODE) { throw "build failed ($LASTEXITCODE)" }
if ($Run) {
    $bad = 0
    foreach ($a in 'NVIDIA', 'Basic Render') {
        $env:N11_TEST_ADAPTER = $a
        & (Join-Path $Out 'fwd_test.exe') | Select-Object -Last 3
        if ($LASTEXITCODE) { $bad++ }
    }
    Remove-Item Env:N11_TEST_ADAPTER -ErrorAction SilentlyContinue
    if ($bad) { exit 1 }
}
