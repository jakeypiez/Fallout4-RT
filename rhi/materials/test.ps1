# Builds and runs the tests of the metal rules (no game needed). -Files: a file of material files, see metalrules_test.cpp.
param([string]$Out = "$env:TEMP\f4materials_test", [string]$Files = '', [string]$List = '')
$ErrorActionPreference = 'Stop'; New-Item -ItemType Directory -Force $Out | Out-Null
$env:PATH = "C:\Program Files (x86)\Microsoft Visual Studio\Installer;$env:PATH"; $vs = & vswhere.exe -latest -products * -property installationPath
cmd /c "`"$vs\VC\Auxiliary\Build\vcvars64.bat`" >nul && cl /nologo /O2 /W4 /EHsc /std:c++17 `"$PSScriptRoot\metalrules_test.cpp`" /Fe:`"$Out\metalrules_test.exe`" /Fo:`"$Out\\`""
if ($LASTEXITCODE) { throw 'not built' }
if ($Files) { & "$Out\metalrules_test.exe" $Files $List } else { & "$Out\metalrules_test.exe" }
exit $LASTEXITCODE
