# Makes the shader package from your own copy of Fallout 4 (1.10.163, or Steam 1.11.240 with -Steam111).
#
#   powershell -ExecutionPolicy Bypass -File devtools\shaders\build_package.ps1 -Game "D:\Games\Fallout 4" -Work D:\shader_work
#
#   -Game      the game's folder: `Data\Fallout4 - Shaders.ba2` in it is read, nothing in it is changed
#   -Work      a folder for everything in between (under 1 GB; it may be deleted afterwards). It and the packages are game
#              data: keep them outside the repository and share them with nobody. The same folder again carries on where a
#              run stopped; after a change of the tools or of the Windows SDK take a new one
#   -Out       the package (default: f4rhi_shaders.bin in the work folder)
#   -Classic   also the package Fallout Classic needs, f4rhi_shaders_classic.bin beside the first (classic branch only:
#              docs\classic\BUILDING.md)
#   -Jobs      compiles at a time (default: the processor's threads less two)
#   -Python    the Python to use, 3.10 or newer (default: the one on the path)
param([Parameter(Mandatory = $true)][string]$Game, [Parameter(Mandatory = $true)][string]$Work, [string]$Out = '', [switch]$Classic,
      [int]$Jobs = [Math]::Max(1, [Environment]::ProcessorCount - 2), [string]$Python = 'python', [switch]$Steam111)
$ErrorActionPreference = 'Stop'
if ($Steam111 -and $Classic) { throw 'Classic requires the older game and the classic branch.' }
$expectedHash = if ($Steam111) { '83c71550525a5ca952ba711c06f48679' } else { 'b8ddf1ce40d90636104f5b54f2f0b307' }
$expectedCount = if ($Steam111) { 2016 } else { 2013 }
$here = Split-Path -Parent $MyInvocation.MyCommand.Path

function Get-FullPath([string]$Path) {
    $full = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Path)
    if ($full.Length -gt 3) { $full.TrimEnd('\') } else { $full }
}
function Invoke-Tool([string]$What, [string[]]$Arguments) {
    "== $What"
    $from = Get-Date
    & $Python -I (Join-Path $here $Arguments[0]) @($Arguments | Select-Object -Skip 1)
    if ($LASTEXITCODE) { throw "$What failed (exit code $LASTEXITCODE)" }
    '   {0:0} s' -f ((Get-Date) - $from).TotalSeconds
}
function Get-EntryCount([string]$Package) {     # the header of a package: 8 bytes of name, version, number of entries
    $file = [IO.File]::OpenRead($Package)
    try { $head = New-Object byte[] 16; [void]$file.Read($head, 0, 16); [BitConverter]::ToUInt32($head, 12) } finally { $file.Dispose() }
}

$Game = Get-FullPath $Game; $Work = Get-FullPath $Work
$Out = if ($Out) { Get-FullPath $Out } else { Join-Path $Work 'f4rhi_shaders.bin' }
$classicOut = Join-Path (Split-Path -Parent $Out) 'f4rhi_shaders_classic.bin'
if ($Classic -and $Out -eq $classicOut) { throw '-Out names the first package; the classic one is written beside it as f4rhi_shaders_classic.bin' }

# what is needed, before anything is written
$archive = Join-Path $Game 'Data\Fallout4 - Shaders.ba2'
if (-not (Test-Path -LiteralPath $archive)) { throw "no ${archive}: -Game is the folder with Fallout4.exe and Data in it" }
if (-not (Get-Command $Python -ErrorAction SilentlyContinue)) { throw "no '$Python': install Python 3.10 or newer, or name it with -Python" }
& $Python -I -c 'import sys; sys.exit(sys.version_info < (3, 10))'
if ($LASTEXITCODE) { throw "'$Python' is not a working Python 3.10 or newer" }
$dxc = Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\bin\*\x64\dxc.exe" -ErrorAction SilentlyContinue | Sort-Object FullName | Select-Object -Last 1
$fxc = Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\bin\*\x64\fxc.exe" -ErrorAction SilentlyContinue | Select-Object -Last 1
if (-not $dxc -or -not $fxc) { throw 'no dxc.exe or no fxc.exe: install the Windows 10/11 SDK (10.0.26100 is the one this was made with)' }
if (-not (Test-Path (Join-Path $dxc.DirectoryName 'dxil.dll'))) { throw "no dxil.dll beside $($dxc.FullName): without it the shaders are not signed and Direct3D 12 refuses them" }
if ((& $dxc.FullName -help) -join ' ' -notmatch 'ps_6_5') { throw "$($dxc.FullName) does not know shader model 6.5: install a newer Windows SDK (10.0.26100 is the one this was made with)" }
if ($Classic -and -not (Test-Path (Join-Path $here 'cut.py'))) { throw '-Classic needs cut.py, which only the classic branch has' }
"compiler: $($dxc.FullName) ($($dxc.VersionInfo.FileVersion)), $Jobs at a time"

$started = Get-Date
$before = $env:F4SHADER_WORK
$env:F4SHADER_WORK = $Work
try {
    Invoke-Tool 'the shaders out of the game''s archive' @('extract.py', '--game', $Game, '--out', $Work)
    $found = if ((Get-Content (Join-Path $Work 'manifest.json') -TotalCount 5) -join ' ' -match '"md5": "([0-9a-f]{32})"') { $Matches[1] }
    if ($found -ne $expectedHash) { throw "Unexpected shader archive (MD5 $found, expected $expectedHash). Check the game version and shader mods." }
    Invoke-Tool 'bytecode to HLSL' @('pipeline.py', 'decompile')
    Invoke-Tool 'HLSL built again (fxc and dxc)' @('pipeline.py', 'compile', '--jobs', "$Jobs")
    Invoke-Tool 'the water shaders with the traced sun: edit' @('fwd.py', 'write', '--families', 'Water')
    Invoke-Tool 'the same: compile' @('fwd.py', 'compile', '--jobs', "$Jobs")
    Invoke-Tool 'the same: against the plain rebuild' @('fwd.py', 'static')
    Invoke-Tool 'the package' @('package.py', 'build', '--work', $Work, '--fwd', 'fwd/dxil', '--out', $Out)
    $n = Get-EntryCount $Out
    if ($n -ne $expectedCount) { & $Python -I (Join-Path $here 'pipeline.py') failures; throw "Expected $expectedCount shaders in $Out, found $n." }
    if ($Steam111) { Invoke-Tool 'Verify Steam 1.11 package' @('package.py', 'check', $Out) }
    if ($Classic) {
        Invoke-Tool 'the classic package: shaders that can be cut open' @('cut.py', '--base', $Out, '--work', $Work, '--also', (Join-Path $Work 'fwd\hlsl'), '--temp', (Join-Path $Work 'cut'), '--out', $classicOut, '--jobs', "$Jobs")
        Invoke-Tool 'the classic package: check' @('package.py', 'check', $classicOut)
        $n = Get-EntryCount $classicOut
        if ($n -ne 2500) { throw "$classicOut has $n shaders, not 2500: see what cut.py says above" }
    }
} finally { $env:F4SHADER_WORK = $before }
''
'done in {0:0.0} minutes' -f ((Get-Date) - $started).TotalMinutes
foreach ($p in @($Out) + @(if ($Classic) { $classicOut })) { '{0}  {1:0.0} MB' -f $p, ((Get-Item -LiteralPath $p).Length / 1MB) }
if ($Classic) { 'Copy ONE of them beside Fallout4.exe, under the name f4rhi_shaders.bin: the second for Fallout Classic, the first for the renderer without it.' }
else { 'Copy it beside Fallout4.exe, under the name f4rhi_shaders.bin.' }
'Made from your game: do not share.'
