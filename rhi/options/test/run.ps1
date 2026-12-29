# Builds and runs the offline test of the settings store in a scratch folder (default: %TEMP%\f4rhi_options_test).
# No GPU, no game, nothing written outside the scratch folder.
# It also builds dll_test.cpp and runs it on a copy of the built f4rhi.dll (-Dll; skipped with a note when there is none):
# the exports, every row of the game's menu, and that every live option is applied at once; and window_test.cpp, the
# options window driven by made-up keys and clicks, its pages drawn into pictures.
param([string]$Out = (Join-Path $env:TEMP 'f4rhi_options_test'), [string]$Dll = '')
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
if (-not $vs) { throw 'Visual Studio C++ tools not found' }
New-Item -ItemType Directory -Force $Out | Out-Null
$ini = Join-Path $Out 'f4rhi.ini'; if (Test-Path $ini) { Remove-Item $ini -Confirm:$false }
cmd /c ('"' + $vs + '\VC\Auxiliary\Build\vcvars64.bat" >nul && cl /nologo /std:c++17 /O2 /MT /EHsc /W4 "' + $here + '\options_test.cpp" /Fo"' + $Out + '\\" /Fe"' + $Out + '\options_test.exe"')
if ($LASTEXITCODE) { throw "build failed ($LASTEXITCODE)" }
$exe = Join-Path $Out 'options_test.exe'; $failed = 0
foreach ($n in 'F4RHI_DLSS', 'F4RHI_GODRAYS_SCALE', 'F4RHI_SHADOWS', 'F4RHI_PLAYERSHADOW', 'F4RHI_INI') { Remove-Item "env:$n" -ErrorAction SilentlyContinue }
$env:F4RHI_GI = '1'; $env:F4RHI_TESTONLY = '7'
& $exe 1; if ($LASTEXITCODE) { $failed++ }
Add-Content -Path $ini -Value 'SomethingElse=5' -Encoding ascii
& $exe 2; if ($LASTEXITCODE) { $failed++ }
$text = Get-Content $ini -Raw
if ($text -notmatch 'SomethingElse=5' -or $text -notmatch 'F4RHI_PLAYERSHADOW=1' -or $text -notmatch 'F4RHI_DLSS=balanced' -or $text -notmatch 'F4RHI_GI=restir') { Write-Host 'FAIL: f4rhi.ini after phase 2 lacks a line'; $failed++ }
$env:F4RHI_INI = '0'
& $exe 3; if ($LASTEXITCODE) { $failed++ }
if ((Get-Content $ini -Raw) -ne $text) { Write-Host 'FAIL: f4rhi.ini changed under F4RHI_INI=0'; $failed++ }
Remove-Item env:F4RHI_INI, env:F4RHI_GI, env:F4RHI_TESTONLY
if (-not $Dll) { $Dll = Join-Path (Split-Path -Parent (Split-Path -Parent $here)) 'out\f4rhi.dll' }
if (Test-Path $Dll) {
    $two = Join-Path $Out 'dll'; New-Item -ItemType Directory -Force $two | Out-Null; $ini2 = Join-Path $two 'f4rhi.ini'; if (Test-Path $ini2) { Remove-Item $ini2 -Confirm:$false }; Copy-Item $Dll (Join-Path $two 'f4rhi.dll') -Force
    cmd /c ('"' + $vs + '\VC\Auxiliary\Build\vcvars64.bat" >nul && cl /nologo /std:c++17 /O2 /MT /EHsc /W4 "' + $here + '\dll_test.cpp" /Fo"' + $two + '\\" /Fe"' + $two + '\dll_test.exe"')
    if ($LASTEXITCODE) { throw "build failed ($LASTEXITCODE)" }
    & (Join-Path $two 'dll_test.exe'); if ($LASTEXITCODE) { $failed++ }
    cmd /c ('"' + $vs + '\VC\Auxiliary\Build\vcvars64.bat" >nul && cl /nologo /std:c++17 /O2 /MT /EHsc /W4 "' + $here + '\window_test.cpp" /Fo"' + $two + '\\" /Fe"' + $two + '\window_test.exe"')
    if ($LASTEXITCODE) { throw "build failed ($LASTEXITCODE)" }
    & (Join-Path $two 'window_test.exe'); if ($LASTEXITCODE) { $failed++ }
} else { Write-Host "no f4rhi.dll at $Dll, so the exports and the menu rows were NOT tested" }
Write-Host '--- f4rhi.ini as saved:'; Write-Host $text
if ($failed) { throw "options test: $failed failure(s)" } else { Write-Host 'options test: all phases passed' }
