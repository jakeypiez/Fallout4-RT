# Build and stage locally. Never copy to the game or change its preferences.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Game,
    [Parameter(Mandatory)][string]$SafetyHook,
    [string]$Dlss,
    [string]$Nvapi,
    [string]$Work = (Join-Path $env:LOCALAPPDATA 'Fallout4-RT\1.11.240'),
    [ValidateRange(1,256)][int]$Jobs = [Math]::Max(1, [Environment]::ProcessorCount - 2),
    [string]$Python = 'python',
    [switch]$ProxyOnly,
    [string]$Store = 'Epic',        # another build than Steam's: the name in its address file
    [string]$AddressLibrary         # ... and the Address Library file, if it is not in the game's Data\F4SE\Plugins
)
$ErrorActionPreference = 'Stop'
$rhi = Split-Path -Parent $PSScriptRoot
$repo = Split-Path -Parent $rhi
$Game = (Get-Item -LiteralPath $Game).FullName
$exe = Join-Path $Game 'Fallout4.exe'
$steam = (Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash -eq 'FDCEF37AC1230AF6D0B0050EB2142B139EF3A867B37B9211FB6EDFCC646072F8'
$Work = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Work).TrimEnd('\')
foreach ($dir in @($Game, $repo)) {
    if (("$Work\").StartsWith("$dir\", [StringComparison]::OrdinalIgnoreCase)) {
        throw 'Choose a local -Work directory outside the repository and the game.'
    }
}
$sh = (Get-Item -LiteralPath $SafetyHook).FullName
Get-Item -LiteralPath "$sh\Zydis.c","$sh\Zydis.h","$sh\safetyhook.cpp","$sh\safetyhook.hpp" | Out-Null
$runtime = 'nvngx_dlss.dll','nvngx_dlssd.dll','nvngx_dlssg.dll'
if (-not $ProxyOnly) {
    if (-not $Dlss) { throw 'Pass -Dlss <path> unless -ProxyOnly is specified.' }
    $Dlss = (Get-Item -LiteralPath $Dlss).FullName
    $renderer = @{Dlss = $Dlss; Nvapi = "$PSScriptRoot\no-nvapi"}
    if ($Nvapi) {
        $renderer.Nvapi = (Get-Item -LiteralPath $Nvapi).FullName
        Get-Item -LiteralPath "$Nvapi\nvapi.h","$Nvapi\amd64\nvapi64.lib" | Out-Null
    }
    Get-Item -LiteralPath "$Game\Data\Fallout4 - Shaders.ba2",
        "$Dlss\include\nvsdk_ngx_helpers_dlssd.h","$Dlss\lib\Windows_x86_64\x64\nvsdk_ngx_s.lib" | Out-Null
    foreach ($name in $runtime) { Get-Item -LiteralPath "$Dlss\lib\Windows_x86_64\rel\$name" | Out-Null }
}
$vswhere = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vs) { throw 'Install Visual Studio C++ build tools for x64.' }
$vars = '"' + $vs + '\VC\Auxiliary\Build\vcvars64.bat" >nul'
$build = Join-Path $Work 'proxy'
$dist = Join-Path $Work 'dist'
New-Item -ItemType Directory -Force -Path $build,$dist | Out-Null
if (-not $steam) {   # stops here when a single address cannot be confirmed
    Write-Host "[0/3] Not the Steam 1.11.240.0 executable: making its address file ($Store)"
    $tool = @('-I', "$repo\devtools\addresses\make_addresses.py", '--exe', $exe, '--store', $Store, '--out', "$dist\f4rt_addresses")
    if ($AddressLibrary) { $tool += '--lib', $AddressLibrary }
    & $Python @tool | Out-Host
    if ($LASTEXITCODE) { throw 'No address file for this executable: see above.' }
}

Write-Host '[1/3] Building the x64 audio proxy'
Push-Location -LiteralPath $build
try {
    # Compile the amalgamation by relative path to keep private paths out of assertions.
    $vendor = Join-Path $build 'amalgamation'
    New-Item -ItemType Directory -Force -Path $vendor | Out-Null
    foreach ($name in 'safetyhook.cpp','safetyhook.hpp','Zydis.c','Zydis.h') {
        Copy-Item -LiteralPath "$sh\$name" -Destination $vendor -Force
    }
    $cpp = 'cl /nologo /std:c++latest /O2 /MT /EHsc /Iamalgamation '
    $sources = 'f4rt_hooks','hooks_aspect','hooks_dlss_ui','hooks_rt','hooks_textures','hooks_visibility','x3daudio_proxy' |
        ForEach-Object { '"' + $PSScriptRoot + '\' + $_ + '.cpp"' }
    $commands = @(
        'cl /nologo /O2 /MT /c /Iamalgamation amalgamation\Zydis.c',
        ($cpp + '/c amalgamation\safetyhook.cpp'),
        ($cpp + '/W3 /LD ' + ($sources -join ' ') + ' Zydis.obj safetyhook.obj /FeX3DAudio1_7.dll /link /DEF:"' + $PSScriptRoot + '\X3DAudio1_7.def" user32.lib')
    )
    foreach ($command in $commands) {
        cmd.exe /d /c "$vars && $command" | Out-Host
        if ($LASTEXITCODE) { throw "Proxy compilation failed ($LASTEXITCODE)." }
    }
} finally { Pop-Location }
if ($ProxyOnly) {
    Get-Item -LiteralPath "$build\X3DAudio1_7.dll"
    return
}

Write-Host '[2/3] Building the renderer'
& "$rhi\build.ps1" @renderer
Write-Host '[3/3] Building and verifying shaders from your game'
& "$repo\devtools\shaders\build_package.ps1" -Steam111 -Game $Game -Work "$Work\shaders" -Jobs $Jobs -Python $Python
Copy-Item -LiteralPath "$build\X3DAudio1_7.dll","$rhi\out\f4rhi.dll","$Work\shaders\f4rhi_shaders.bin" -Destination $dist -Force
foreach ($name in $runtime) { Copy-Item -LiteralPath "$rhi\out\$name" -Destination $dist -Force }
Copy-Item -LiteralPath "$PSScriptRoot\f4rhi.ini.example" -Destination "$dist\f4rhi.ini" -Force
Write-Host "Staged in $dist. Keep these files local. See README.md for installation."
