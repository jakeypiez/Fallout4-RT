# Builds rhi\out\stage\stage_test.exe (stage_test.cpp: the three stages of F4RHI_DLSS_HDR driven without the game) and with
# -Run runs it, once with Super Resolution and once with Ray Reconstruction. Needs rhi\out\f4rhi.dll (rhi\build.ps1) and an RTX card.
#   powershell -File rhi\dlss\test\build_stage.ps1 [-Run] [-Time] [-Dlss <the DLSS SDK>]
# -Time: at 3840x2160 both orders are timed as well (some ten seconds; nothing else should use the card).
param([switch]$Run, [switch]$Time, [string]$Dlss = 'C:\F4Toolchain\DLSS')
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$rhi = Split-Path -Parent (Split-Path -Parent $here)
$out = Join-Path $rhi 'out\stage'; New-Item -ItemType Directory -Force $out | Out-Null
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
if (-not $vs) { throw 'Visual Studio C++ tools not found' }
cmd /c ('"' + $vs + '\VC\Auxiliary\Build\vcvars64.bat" >nul && cl /nologo /std:c++17 /O2 /MT /EHsc /W3 /D_CRT_SECURE_NO_WARNINGS "' + $here + '\stage_test.cpp" /Fo"' + $out + '\\" /Fe"' + $out + '\stage_test.exe" /link /DEBUG:NONE d3d11.lib d3dcompiler.lib user32.lib')
if ($LASTEXITCODE) { throw "build failed ($LASTEXITCODE)" }
Copy-Item (Join-Path $rhi 'out\f4rhi.dll'), (Join-Path $Dlss 'lib\Windows_x86_64\rel\nvngx_dlss.dll'), (Join-Path $Dlss 'lib\Windows_x86_64\rel\nvngx_dlssd.dll') $out -Force
if (-not $Run -and -not $Time) { exit 0 }
$bad = 0; Push-Location $out
try {
    foreach ($a in @(), @('-rr')) { $say = $a; & .\stage_test.exe @say; if ($LASTEXITCODE) { $bad++ }; if ($Time) { $say = @($a) + '-time'; & .\stage_test.exe @say; if ($LASTEXITCODE) { $bad++ } } }
} finally { Pop-Location }
if ($bad) { exit 1 }
