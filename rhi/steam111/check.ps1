# Check the most recent session. Only print aggregate evidence, never log lines or paths.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Game,
    [switch]$RequireWorld,
    [switch]$RequireExit
)
$ErrorActionPreference = 'Stop'
$proxy = Get-Item -LiteralPath (Join-Path $Game 'f4rt_111.log')
$rhi = Get-Item -LiteralPath (Join-Path $Game 'f4rhi.log')
$hooks = [IO.File]::ReadAllText($proxy.FullName)
$render = [IO.File]::ReadAllText($rhi.FullName)
function Require-Match([string]$Data, [string]$Pattern, [string]$Message) {
    if ($Data -notmatch $Pattern) { throw $Message }
}
Require-Match $hooks 'proxy attached to Fallout4\.exe 1\.11\.240\.0 ' 'No Steam 1.11.240 proxy startup.'
if ($hooks -match 'SIG MISMATCH|: FAILED|ERROR:') { throw 'Proxy error. Inspect f4rt_111.log before playing.' }
Require-Match $hooks 'IAT hook D3D11CreateDeviceAndSwapChain' 'Missing renderer binding.'
$count = [regex]::Matches($hooks, '(?:MidHook|Inline)\s+\S+\s+@0x[0-9a-fA-F]+: OK').Count
if ($count -ne 94) { throw "Expected 94 successful hooks, found $count. Check f4rt_111.log." }
Require-Match $render 'f4rhi loaded \(host target: 111,' 'Renderer did not identify the 1.11 host.'
Require-Match $render 'mode: native Direct3D 12' 'Native Direct3D 12 is missing.'
Require-Match $render 'shader package [^\r\n]+: 2016 entries,' 'Expected the 2,016-entry shader package.'
Require-Match $render '6 shaders with ray queries are in use' 'Water ray queries are inactive.'
Require-Match $render 'ray-traced sun shadows on' 'Ray-traced sun shadows are disabled.'
Write-Output "Steam 1.11.240.0 | $count hooks | Direct3D 12 | 2016 shaders | RT sun and water"
$rr = [regex]::Matches($render, 'DLSS Ray Reconstruction: [^\r\n]*?\((\d+) frames, (\d+) failed\)')
if ($rr.Count) {
    $frames = $rr[$rr.Count - 1].Groups[1].Value
    if ($rr | Where-Object { [int]$_.Groups[2].Value -gt 0 }) { throw 'Ray Reconstruction reported failed frames.' }
    Write-Output "Ray Reconstruction | $frames frames in last report | 0 failures"
}
if ($RequireWorld) {
    if (!$rr.Count -or [int]$frames -lt 1) { throw 'No Ray Reconstruction frame report. Stay in the world longer and try again.' }
    Require-Match $hooks 'Visibility: [1-9]\d* tiles' 'No world visibility dispatch recorded.'
    Require-Match $render 'textures: [1-9]\d* unpacked' 'No texture decompression recorded.'
    $transitions = [regex]::Matches($render, 'load hold: .*?\(nothing left to do\)').Count
    Write-Output "World visibility and texture streaming active | $transitions completed load holds"
}
if ($RequireExit) {
    Require-Match $render 'swap chain released' 'Missing swap-chain release. Quit the game normally and try again.'
    Write-Output 'Swap chain released'
}
