# Maintainer build. Run after build.ps1 and keep all inputs and outputs out of git.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Dist,
    [Parameter(Mandatory)][string]$Dlss,
    [Parameter(Mandatory)][string]$Nvapi,
    [Parameter(Mandatory)][string]$Work
)
$ErrorActionPreference = 'Stop'
$repo = (Get-Item "$PSScriptRoot\..\..\..").FullName
$Work = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Work)
if (("$Work\").StartsWith("$repo\",[StringComparison]::OrdinalIgnoreCase)) {throw 'Choose -Work outside the repo.'}
$Dist = (Get-Item -LiteralPath $Dist).FullName
New-Item -ItemType Directory -Force -Path $Work | Out-Null
$stage = Join-Path $Work ([guid]::NewGuid().ToString('N'))
$payload = "$stage\payload"
New-Item -ItemType Directory -Path $payload -Force | Out-Null
function Get-PinnedFile($Name,$Url,$Expected) {
    $file = Join-Path $Work $Name
    if (!(Test-Path -LiteralPath $file)) { Invoke-WebRequest -Uri $Url -OutFile $file }
    if ((Get-FileHash -LiteralPath $file).Hash -ne $Expected) {throw "Unexpected digest for $Name"}
}
Get-PinnedFile 'py.zip' 'https://www.python.org/ftp/python/3.13.17/python-3.13.17-embed-amd64.zip' '9E35319BFFEDAB8B36AD44D8F377CB4F1733BCEC257A0B6D04D94F01486DDB38'
Get-PinnedFile 'dxc.zip' 'https://github.com/microsoft/DirectXShaderCompiler/releases/download/v1.8.2505.1/dxc_2025_07_14.zip' '9AD895A6B039E3A8F8C22A1009F866800B840A74B50DB9218D13319E215EA8A4'
Get-PinnedFile 'SafetyHook.txt' 'https://raw.githubusercontent.com/cursey/safetyhook/v0.9.0/LICENSE' '8D8291CAF1CEE26D23ACF3EB67C9F9A2D58F1C681B16A4FBE8CBFB9E3C0B5A9B'
Get-PinnedFile 'Zydis.txt' 'https://raw.githubusercontent.com/zyantific/zydis/v4.1.0/LICENSE' 'E5E99718209E94BAAF3E9CBF6F64AA3329C9E73C63B1AB47E10F29D81974E6F3'
Get-PinnedFile 'Zycore.txt' 'https://raw.githubusercontent.com/zyantific/zycore-c/v1.5.0/LICENSE' '7991EC4481A82C51D196F7440FDA34C578AAB51F8B9C7023935C6E03B57638BD'
Add-Type -AssemblyName System.IO.Compression.FileSystem
[IO.Compression.ZipFile]::ExtractToDirectory("$Work\py.zip","$payload\tools\python")
[IO.Compression.ZipFile]::ExtractToDirectory("$Work\dxc.zip","$stage\dxc")
foreach($sub in 'app','tools\dxc','tools\devtools\shaders','tools\rhi\fwd'){New-Item -Path "$payload\$sub" -ItemType Directory -Force | Out-Null}
foreach ($name in 'dxc.exe','dxcompiler.dll','dxil.dll') {Copy-Item -LiteralPath "$stage\dxc\bin\x64\$name" -Destination "$payload\tools\dxc"}
foreach ($name in 'dxbc','decompile','extract','fwd','package','pipeline','sdk','verify') {
    Copy-Item -LiteralPath "$repo\devtools\shaders\$name.py" -Destination "$payload\tools\devtools\shaders"
}
Copy-Item -LiteralPath "$repo\devtools\shader_inventory.py" -Destination "$payload\tools\devtools"
Copy-Item -LiteralPath "$PSScriptRoot\prepare.py" -Destination "$payload\tools"
foreach ($name in 'fwd_river','fwd_rt','fwd_water','fwd_waves') {
    Copy-Item -LiteralPath "$repo\rhi\fwd\$name.hlsli" -Destination "$payload\tools\rhi\fwd"
}
# A module missing from the list above would only show on the player's PC: load what prepare.py loads, with nothing but the payload.
$load = 'import sys; sys.path.insert(0, sys.argv[1]); import extract, pipeline, fwd, package, verify'
& "$payload\tools\python\python.exe" -I -B -c $load "$payload\tools\devtools\shaders"
if ($LASTEXITCODE) {throw 'The shader tools in the payload do not load. Is a module missing from the list?'}
# Only allow the two mod DLLs, matching release runtimes and the tracked default config.
foreach ($name in 'X3DAudio1_7.dll','f4rhi.dll') {
    $bytes = [IO.File]::ReadAllBytes("$Dist\$name")
    foreach ($enc in [Text.Encoding]::ASCII,[Text.Encoding]::Unicode,[Text.Encoding]::BigEndianUnicode) {
        if ($enc.GetString($bytes) -match '(?i)[a-z]:\\users\\') { throw "Private build path in $name" }
    }
    Copy-Item -LiteralPath "$Dist\$name" -Destination "$payload\app"
}
foreach ($name in 'nvngx_dlss.dll','nvngx_dlssd.dll','nvngx_dlssg.dll') {
    $file = "$Dlss\lib\Windows_x86_64\rel\$name"
    if ((Get-FileHash $file).Hash -ne (Get-FileHash "$Dist\$name").Hash) {throw "Runtime mismatch for $name"}
    $sig = Get-AuthenticodeSignature -LiteralPath $file
    if ($sig.Status -ne 'Valid' -or $sig.SignerCertificate.Subject -notmatch 'NVIDIA') {throw "Invalid vendor signature on $name"}
    Copy-Item -LiteralPath $file -Destination "$payload\app"
}
Copy-Item -LiteralPath "$PSScriptRoot\..\f4rhi.ini.example" -Destination "$payload\app\f4rhi.ini"
$terms = @(
    @('Fallout 4 RT 0.3.0',"$PSScriptRoot\NOTICES.txt"),
    @('NVIDIA RTX SDKs',"$Dlss\LICENSE.txt"),
    @('Microsoft DirectX Shader Compiler',"$stage\dxc\LICENSE-MS.txt"),
    @('Renderer and Steam runtime',"$repo\LICENSE-f4rhi.md"),
    @('NVIDIA NVAPI',"$Nvapi\License.txt"),
    @('SafetyHook',"$Work\SafetyHook.txt"),
    @('Zydis',"$Work\Zydis.txt"),
    @('Zycore',"$Work\Zycore.txt"),
    @('DirectX Shader Compiler redistributable',"$stage\dxc\LICENSE-LLVM.txt"),
    @('DXC headers',"$stage\dxc\LICENSE-MIT.txt"),
    @('CPython',"$payload\tools\python\LICENSE.txt")
)
$all = foreach ($part in $terms) { '===== ' + $part[0] + ' ====='; [IO.File]::ReadAllText($part[1]); '' }
[IO.File]::WriteAllLines("$stage\licenses.txt",$all,[Text.Encoding]::UTF8)
[IO.Compression.ZipFile]::CreateFromDirectory($payload,"$stage\payload.zip")
$out = "$Work\Fallout4-RT-0.3.0-Setup-x64.exe"
$csc = "$env:SystemRoot\Microsoft.NET\Framework64\v4.0.30319\csc.exe"
& "$PSScriptRoot\icon.ps1" -Out "$stage\app.ico"
& $csc "/win32icon:$stage\app.ico" /nologo /target:winexe /platform:x64 /optimize+ /debug- /utf8output /codepage:65001 "/win32manifest:$PSScriptRoot\app.manifest" "/out:$out" /r:System.IO.Compression.dll /r:System.IO.Compression.FileSystem.dll /r:System.Windows.Forms.dll /r:System.Drawing.dll "/resource:$stage\payload.zip,payload" "/resource:$stage\licenses.txt,licenses" "$PSScriptRoot\Setup.cs" "$PSScriptRoot\Window.cs"
if ($LASTEXITCODE) { throw 'Installer compilation failed.' }
$digest = (Get-FileHash -LiteralPath $out).Hash.ToLowerInvariant()
[IO.File]::WriteAllText("$Work\SHA256SUMS.txt","$digest  " + [IO.Path]::GetFileName($out) + [Environment]::NewLine,[Text.Encoding]::ASCII)
Get-Item -LiteralPath $out | Select-Object Name, Length
Write-Output $digest
