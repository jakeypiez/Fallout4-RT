# Builds rhi\out\dlss\hdr_test.exe: the upscaler before the post effects on linear HDR colour against behind them on
# tone-mapped colour (hdr_test.cpp; docs\port\dlss_hdr.md section 8).
#
# The test is rr_test.cpp's machinery (branch w3-rr: rhi\rt\test\rr_test.cpp, rhi\dlss\f4rr.*, f4dlss_inputs.h) with
# another post-processing stand-in and another set of pipelines. -RrTree names a checkout that has those files; the
# default is this tree once w3-rr is merged into it. Until then export one, for example
#     git archive --format=tar -o rr.tar w3-rr rhi ; tar -xf rr.tar -C <folder>      and pass   -RrTree <folder>
# That tree's own build_rr.ps1 is run first (it writes its shader headers into <RrTree>\rhi\out), then rr_test.cpp is cut
# at its main() into rr_test_body.h and compiled with hdr_test.cpp. NVIDIA's nvngx_dlss.dll and nvngx_dlssd.dll are copied
# beside the program (rhi\out is not committed). -Run runs it from this tree's root (pictures and NGX's logs go to
# .local\hdr_test\); -Quick: the still scene only, a short reference.
param([string]$Dlss = 'C:\F4Toolchain\DLSS', [string]$RrTree = '', [switch]$Run, [switch]$Quick)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$rhi = Split-Path -Parent (Split-Path -Parent $here)
$root = Split-Path -Parent $rhi
if (-not $RrTree) { $RrTree = $root }
$rrRhi = Join-Path $RrTree 'rhi'
$rrTest = Join-Path $rrRhi 'rt\test\rr_test.cpp'
if (-not (Test-Path $rrTest)) { throw "no rhi\rt\test\rr_test.cpp under $RrTree (the DLSS Ray Reconstruction branch w3-rr): pass -RrTree <a checkout or export of it>" }
& (Join-Path $rrRhi 'rt\test\build_rr.ps1') -Dlss $Dlss
$rrOut = Join-Path $rrRhi 'out\rt'; $rrDlssOut = Join-Path $rrRhi 'out\dlss'
$out = Join-Path $rhi 'out\dlss'; New-Item -ItemType Directory -Force $out | Out-Null
# rr_test.cpp up to its main()
$lines = [IO.File]::ReadAllLines($rrTest); $cut = -1
for ($i = 0; $i -lt $lines.Length; ++$i) { if ($lines[$i] -match '^int main\(') { $cut = $i; break } }
if ($cut -lt 0) { throw 'rr_test.cpp has no main() at the start of a line' }
[IO.File]::WriteAllLines((Join-Path $out 'rr_test_body.h'), $lines[0..($cut - 1)])
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
if (-not $vs) { throw 'Visual Studio C++ tools not found' }
. (Join-Path $here '..\..\..\devtools\find_sdk.ps1')
$dxc = Find-SdkTool 'dxc.exe'
if (-not $dxc) { throw 'dxc.exe not found in the Windows SDK' }
# the stand-in is compiled against the other tree's rt_common.hlsli (the root signature and constants its passes use)
& $dxc.FullName -nologo -T cs_6_5 -E post -O3 -Vn kHdrTestPostCs -I (Join-Path $rrRhi 'rt') -Fh (Join-Path $out 'hdr_test_post_cs.h') (Join-Path $here 'hdr_test.hlsl') | Out-Null
if ($LASTEXITCODE) { throw "dxc failed on hdr_test.hlsl ($LASTEXITCODE)" }
$vars = '"' + $vs + '\VC\Auxiliary\Build\vcvars64.bat" >nul'
# rr_test_body.h includes "rt_test.cpp" and "../../dlss/f4rr.h" as rr_test.cpp does: the first is found in rt\test, the
# second relative to rt\test as well (the include path's entry), so it resolves to the other tree's rhi\dlss
$cl = $vars + ' && cl /nologo /std:c++17 /O2 /MT /EHsc /W3 /D_CRT_SECURE_NO_WARNINGS /I"' + $out + '" /I"' + $rrOut + '" /I"' + $rrDlssOut + '" /I"' + $rrRhi + '\rt\test" /I"' + $Dlss + '\include" "' + $here + '\hdr_test.cpp" "' + $rrRhi + '\rt\rt_passes.cpp" "' + $rrRhi + '\rt\rt_nrd.cpp" "' + $rrRhi + '\dlss\f4rr.cpp" /Fo"' + $out + '\\" /Fe"' + $out +
      '\hdr_test.exe" /link /DEBUG:NONE d3d12.lib dxgi.lib d3d11.lib user32.lib advapi32.lib "' + $Dlss + '\lib\Windows_x86_64\x64\nvsdk_ngx_s.lib"'
cmd /c $cl
if ($LASTEXITCODE) { throw "build failed ($LASTEXITCODE)" }
Copy-Item (Join-Path $Dlss 'lib\Windows_x86_64\rel\nvngx_dlss.dll'), (Join-Path $Dlss 'lib\Windows_x86_64\rel\nvngx_dlssd.dll') $out -Force   # NVIDIA's runtimes, loaded by NGX from beside the program
if ($Run) { Push-Location $root; try { if ($Quick) { & (Join-Path $out 'hdr_test.exe') -quick } else { & (Join-Path $out 'hdr_test.exe') }; if ($LASTEXITCODE) { throw "hdr_test failed ($LASTEXITCODE)" } } finally { Pop-Location } }
