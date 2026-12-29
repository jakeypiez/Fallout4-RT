# Builds dxil_test: the test's own shaders with fxc (DXBC) and dxc (DXIL, twice with different flags), and the test
# program, which includes the layer (rhi\native\n11.cpp). Everything goes to .local\dxil_test\ (ignored by git).
param([string]$Out = (Join-Path (Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path))) '.local\dxil_test'))
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
. (Join-Path $here '..\..\devtools\find_sdk.ps1')
$kit = Find-SdkTool 'dxc.exe'
if (-not $kit) { throw 'dxc.exe not found in the Windows SDK' }
$dxc = $kit.FullName; $fxc = Join-Path $kit.DirectoryName 'fxc.exe'
New-Item -ItemType Directory -Force $Out, (Join-Path $Out 'od'), (Join-Path $Out 'o3') | Out-Null
$src = Join-Path $here 'shaders\test.hlsl'
$shaders = @(@('VSMain', 'vs'), @('PSMain', 'ps'), @('PSMark', 'ps'), @('PSBad', 'ps'), @('CSMain', 'cs'))
foreach ($s in $shaders) {
    & $fxc /nologo /T "$($s[1])_5_0" /E $s[0] /O3 /Fo (Join-Path $Out "$($s[0]).dxbc") $src | Out-Null
    if ($LASTEXITCODE) { throw "fxc failed for $($s[0])" }
    foreach ($set in @(@('od', '-Od'), @('o3', '-O3'))) {
        & $dxc -nologo -T "$($s[1])_6_5" -E $s[0] $set[1] -DMARK -Fo (Join-Path $Out "$($set[0])\$($s[0]).dxil") $src | Out-Null
        if ($LASTEXITCODE) { throw "dxc failed for $($s[0]) ($($set[1]))" }
    }
}
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
if (-not $vs) { throw 'Visual Studio C++ tools not found' }
$cmd = '"' + $vs + '\VC\Auxiliary\Build\vcvars64.bat" >nul && cl /nologo /std:c++17 /O2 /Zi /MT /EHsc /W3 "' + $here + '\dxil_test.cpp" /Fo"' + $Out + '\\" /Fd"' + $Out + '\dxil_test_cl.pdb" /Fe"' + $Out +
       '\dxil_test.exe" /link /DEBUG /PDB:"' + $Out + '\dxil_test.pdb" d3d12.lib dxgi.lib d3d11.lib d3dcompiler.lib user32.lib'
cmd /c $cmd
if ($LASTEXITCODE) { throw "build failed ($LASTEXITCODE)" }
Get-ChildItem $Out -Recurse -File -Include *.dxbc, *.dxil, dxil_test.exe | Select-Object @{ n = 'file'; e = { $_.FullName.Substring($Out.Length + 1) } }, Length
