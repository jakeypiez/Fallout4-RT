# What a build with NRD needs besides the library itself, written into -Out (rhi\out\rt): called by rhi\build.ps1 -Nrd
# and rhi\rt\test\build.ps1 -Nrd. Reads the NRD SDK's sources (-Sdk, default C:\F4Toolchain\nrd), copies nothing of them.
#   NRDConfig.hlsli    the encodings NRD.hlsli is compiled with. Taken from -Lib\gen when rhi\rt\nrd\build_nrd.ps1 has
#                      built the library there (so shaders and library agree), else NRD's CMake defaults.
#   rt_nrd_config.h    the same two encodings for rt_nrd.cpp, which refuses a library built with others
#   rt_nrd_*_cs.h      the passes of rhi\rt\rt_nrd.hlsl (dxc, cs_6_5)
# Returns the folder holding NRDConfig.hlsli. docs\port\rt_nrd.md.
param([Parameter(Mandatory)][string]$Out, [string]$Sdk = 'C:\F4Toolchain\nrd', [string]$Lib = 'C:\F4Toolchain\nrd_build')
$ErrorActionPreference = 'Stop'
$rt = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
if (-not (Test-Path (Join-Path $Sdk 'Include\NRD.h')) -or -not (Test-Path (Join-Path $Sdk 'Shaders\NRD.hlsli'))) { throw "the NRD SDK's sources are not at $Sdk (Include\NRD.h, Shaders\NRD.hlsli)" }
. (Join-Path $rt '..\..\devtools\find_sdk.ps1')
$dxc = Find-SdkTool 'dxc.exe'
if (-not $dxc) { throw 'dxc.exe not found in the Windows SDK' }
$cfgDir = Join-Path $Out 'nrdcfg'; New-Item -ItemType Directory -Force $cfgDir | Out-Null
$cfg = Join-Path $cfgDir 'NRDConfig.hlsli'; $built = Join-Path $Lib 'gen\NRDConfig.hlsli'
if (Test-Path $built) { [IO.File]::WriteAllText($cfg, [IO.File]::ReadAllText($built)) }
else {
    [IO.File]::WriteAllText($cfg, "// Written by rhi\rt\nrd\prepare.ps1: the defaults of NRD's CMakeLists.txt (no library built by build_nrd.ps1 was found).`n" +
        "#define NRD_NORMAL_ENCODING 2`n#define NRD_ROUGHNESS_ENCODING 1`n#define NRD_SUPPORTS_VIEWPORT_OFFSET 0`n#define NRD_SUPPORTS_CHECKERBOARD 1`n" +
        "#define NRD_SUPPORTS_HISTORY_CONFIDENCE 1`n#define NRD_SUPPORTS_DISOCCLUSION_THRESHOLD_MIX 1`n#define NRD_SUPPORTS_ANTIFIREFLY 1`n#define NRD_SUPPORTS_QUAD_INTRINSICS 1`n#define REBLUR_PERFORMANCE_MODE 0`n")
}
$text = [IO.File]::ReadAllText($cfg)
$n = [regex]::Match($text, '#define\s+NRD_NORMAL_ENCODING\s+(\d+)'); $r = [regex]::Match($text, '#define\s+NRD_ROUGHNESS_ENCODING\s+(\d+)')
if (-not $n.Success -or -not $r.Success) { throw "$cfg does not define the two encodings" }
[IO.File]::WriteAllText((Join-Path $Out 'rt_nrd_config.h'), "// Written by rhi\rt\nrd\prepare.ps1 from NRDConfig.hlsli.`n#define RTNRD_NORMAL_ENCODING $($n.Groups[1].Value)`n#define RTNRD_ROUGHNESS_ENCODING $($r.Groups[1].Value)`n")
foreach ($s in @(@('guides', 'kRtNrdGuidesCs', 'rt_nrd_guides_cs.h'), @('sigma_in', 'kRtNrdSigmaInCs', 'rt_nrd_sigma_in_cs.h'), @('sigma_out', 'kRtNrdSigmaOutCs', 'rt_nrd_sigma_out_cs.h'), @('radiance_out', 'kRtNrdRadianceOutCs', 'rt_nrd_radiance_out_cs.h'), @('radiance_in', 'kRtNrdRadianceInCs', 'rt_nrd_radiance_in_cs.h'))) {
    & $dxc.FullName -nologo -T cs_6_5 -E $s[0] -O3 -I (Join-Path $Sdk 'Shaders') -I $cfgDir -Vn $s[1] -Fh (Join-Path $Out $s[2]) (Join-Path $rt 'rt_nrd.hlsl') | Out-Null
    if ($LASTEXITCODE) { throw "dxc failed on rt_nrd.hlsl $($s[0]) ($LASTEXITCODE)" }
}
$cfgDir
