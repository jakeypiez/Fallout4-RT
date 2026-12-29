# Find-SdkTool 'dxc.exe': the newest copy of a Windows SDK tool (x64), wherever the SDK is installed. Dot-source this file.
# Places, all looked at: WindowsSdkDir (set in a Visual Studio command prompt), the folder the SDK's installer wrote to
# the registry, Program Files. The environment variable F4_WINDOWS_SDK names the folder by hand and is then the only
# place, e.g. $env:F4_WINDOWS_SDK = 'E:\Windows Kits\10' (the folder that holds bin, Include and Lib).
# devtools\shaders\sdk.py does the same for the Python tools.
function Find-SdkTool([string]$Name) {
    if ($env:F4_WINDOWS_SDK) { $roots = @($env:F4_WINDOWS_SDK) }
    else {
        $roots = @($env:WindowsSdkDir)
        foreach ($key in 'HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows Kits\Installed Roots', 'HKLM:\SOFTWARE\Microsoft\Windows Kits\Installed Roots') {
            $entry = Get-ItemProperty -LiteralPath $key -ErrorAction SilentlyContinue
            if ($entry) { $roots += $entry.KitsRoot10 }
        }
        $roots += "${env:ProgramFiles(x86)}\Windows Kits\10", "$env:ProgramFiles\Windows Kits\10"
    }
    $roots = @($roots | Where-Object { $_ } | ForEach-Object { $_.TrimEnd('\') } | Select-Object -Unique)
    $found = foreach ($root in $roots) { Get-ChildItem -Path "$root\bin\*\x64\$Name" -ErrorAction SilentlyContinue }
    $newest = $found | Sort-Object { $v = $null; if ([version]::TryParse($_.Directory.Parent.Name, [ref]$v)) { $v } else { [version]'0.0' } } | Select-Object -Last 1
    if (-not $newest) {
        throw ("$Name not found. Looked for bin\<version>\x64\$Name under: $($roots -join '; '). Install the Windows 10/11 SDK (a part of the " +
               "Visual Studio installer), or name its folder: `$env:F4_WINDOWS_SDK = 'E:\Windows Kits\10'")
    }
    $newest
}
