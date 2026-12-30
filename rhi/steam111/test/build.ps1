# Builds hooks_test.exe and runs it on a Fallout4.exe (read only, never started). -Dist: what build.ps1 staged (f4rhi.dll, f4rt_addresses).
[CmdletBinding()]
param([Parameter(Mandatory)][string]$Game, [Parameter(Mandatory)][string]$Dist, [Parameter(Mandatory)][string]$Work)
$ErrorActionPreference = 'Stop'
$vs = & (Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe') -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'Install Visual Studio C++ build tools for x64.' }
New-Item -ItemType Directory -Force $Work | Out-Null; $Work = (Get-Item $Work).FullName; $port = Split-Path -Parent $PSScriptRoot
$src = (@("$PSScriptRoot\hooks_test.cpp") + @('f4rt_hooks', 'hooks_aspect', 'hooks_dlss_ui', 'hooks_rt', 'hooks_textures', 'hooks_visibility' | ForEach-Object { "$port\$_.cpp" }) | ForEach-Object { '"' + $_ + '"' }) -join ' '
cmd /c ('"' + $vs + '\VC\Auxiliary\Build\vcvars64.bat" >nul && cl /nologo /std:c++latest /O2 /MT /EHsc /W3 /I"' + $PSScriptRoot + '" /FI"' + $PSScriptRoot + '\test_image.h" ' + $src + ' /Fo"' + $Work + '\\" /Fe"' + $Work + '\hooks_test.exe" /link user32.lib')
if ($LASTEXITCODE) { throw "hooks_test build failed ($LASTEXITCODE)" }
Copy-Item "$Dist\f4rhi.dll" $Work -Force
if (Test-Path "$Dist\f4rt_addresses") { 
    Copy-Item "$Dist\f4rt_addresses" $Work -Recurse -Force
    # two files the search must get past: one for another executable, one for this one but cut off
    $real = Get-ChildItem "$Dist\f4rt_addresses\*.txt" | Select-Object -First 1; $lines = [IO.File]::ReadAllLines($real.FullName)
    [IO.File]::WriteAllLines("$Work\f4rt_addresses\0-other.txt", @($lines[0], 'game Other 1.11.999.0', 'image 11111111 22222222 03333333') + $lines[3..($lines.Count - 1)])
    [IO.File]::WriteAllLines("$Work\f4rt_addresses\0-damaged.txt", $lines[0..50])
}
Push-Location $Work; try { & .\hooks_test.exe "$Game\Fallout4.exe"; $code = $LASTEXITCODE } finally { Pop-Location }
# the diagnostic switches in f4rhi.ini, on the real card with a hidden window: once with them, once without
cmd /c ('"' + $vs + '\VC\Auxiliary\Build\vcvars64.bat" >nul && cl /nologo /std:c++17 /O2 /MT /EHsc /W3 "' + $PSScriptRoot + '\diag_test.cpp" /Fo"' + $Work + '\\" /Fe"' + $Work + '\diag_test.exe"')
if ($LASTEXITCODE) { throw "diag_test build failed ($LASTEXITCODE)" }
foreach ($on in $true, $false) {
    $two = "$Work\diag_$(if ($on) { 'on' } else { 'off' })"; New-Item -ItemType Directory -Force $two | Out-Null; Copy-Item "$Dist\f4rhi.dll", "$Dist\f4rhi_shaders.bin" $two -Force
    Set-Content "$two\f4rhi.ini" ('F4RHI_FPSCAP=120', "F4RHI_D3D12_DEBUG=$([int]$on)", "N11_DRED=$([int]$on)", 'F4RHI_DLSS=0') -Encoding ascii
    & "$Work\diag_test.exe" $two; $ran = $LASTEXITCODE; $log = Get-Content "$two\f4rhi.log" -Raw
    $want = [ordered]@{ 'taken from the file' = 'diagnostics on from f4rhi\.ini: F4RHI_D3D12_DEBUG N11_DRED'; 'the checks are on' = 'Direct3D 12 debug layer on'; 'the history is on' = 'command history and page-fault records on \(N11_DRED\)'; 'the last message is kept' = 'd3d12 \[at the loss\]: \S' }
    foreach ($k in $want.Keys) { $ok = !$ran -and (($log -match $want[$k]) -eq $on); if (!$ok) { $code = 1 }; '{0,-66} {1}' -f "diagnostics $(if ($on) { 'on' } else { 'off' }): $k", $(if ($ok) { 'ok' } else { 'FAILED' }) }
    $ok = $log -match 'device lost, noticed'; if (!$ok) { $code = 1 }; '{0,-66} {1}' -f '    the loss is reported', $(if ($ok) { 'ok' } else { 'FAILED' })
}
exit $code
