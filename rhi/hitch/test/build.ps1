# Builds rhi\out\hitch_test.exe (rhi\hitch\test\hitch_test.cpp: a cell change replayed through f4rhi.dll, and the scene
# build's steady cost) and, with -Run, runs the configurations of docs\port\hitches.md and prints their RESULT lines.
# f4rhi.dll must have been built (rhi\build.ps1). The card is whichever adapter's name holds -Adapter.
#
#   powershell -File rhi\hitch\test\build.ps1 [-Run] [-Adapter 5090] [-Only burst|steady|cull|same|hold|pso|plan] [-NoBuild]
param([switch]$Run, [string]$Adapter = '5090', [string]$Only = '', [switch]$NoBuild)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$out = Join-Path (Split-Path -Parent (Split-Path -Parent $here)) 'out'
if (-not $NoBuild) {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    $vs = & $vswhere -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
    if (-not $vs) { throw 'Visual Studio C++ tools not found' }
    $build = '"' + $vs + '\VC\Auxiliary\Build\vcvars64.bat" >nul && cl /nologo /std:c++17 /O2 /MT /EHsc /W3 "' + $here + '\hitch_test.cpp" /Fo"' + $out + '\\" /Fe"' + $out +
             '\hitch_test.exe" /link /DEBUG:NONE /DYNAMICBASE:NO /BASE:0x140000000 d3d11.lib dxgi.lib d3dcompiler.lib user32.lib'
    cmd /c $build
    if ($LASTEXITCODE) { throw "hitch_test build failed ($LASTEXITCODE)" }
}
if (-not $Run) { return }
if ($Only -eq 'pool') {
    # hitch-s1c: the helper pool's hand-out of chunks, old against new, on the processor alone (no graphics card):
    # the old one must hang or run a chunk twice within the time, the new one must not
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    $vs = & $vswhere -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
    cmd /c ('"' + $vs + '\VC\Auxiliary\Build\vcvars64.bat" >nul && cl /nologo /std:c++17 /O2 /MT /EHsc /W3 "' + $here + '\pool_test.cpp" /Fo"' + $out + '\\" /Fe"' + $out + '\pool_test.exe" /link /DEBUG:NONE')
    if ($LASTEXITCODE) { throw "pool_test build failed ($LASTEXITCODE)" }
    & (Join-Path $out 'pool_test.exe') tail
    if ($LASTEXITCODE) { throw "Delayed scene job did not complete ($LASTEXITCODE)" }
    $bad = 0
    # (four threads at below-normal priority on the last two logical processors: see pool_test.cpp. Not during a timing run of the game all the same.)
    foreach ($h in '1', '2') {
        & (Join-Path $out 'pool_test.exe') old 60 $h | Where-Object { $_ -match '^RESULT' }; $oldCode = $LASTEXITCODE
        & (Join-Path $out 'pool_test.exe') new 30 $h | Where-Object { $_ -match '^RESULT|log:' }; $newCode = $LASTEXITCODE
        "RESULT pool, $h helpers: the old hand-out " + $(if ($oldCode) { 'failed as in the game' } else { 'did NOT fail in 60 s' }) + '; the new one ' + $(if ($newCode) { 'FAILED' } else { 'passed' })
        if ($newCode) { $bad++ }
    }
    if ($bad) { exit 1 }
    return
}

$switches = 'F4RHI_EMISSIVE_LIGHTS', 'F4RHI_PSOSPEC', 'F4RHI_SMOOTH', 'F4RHI_SCENEJOBS', 'F4RHI_RTWORKERS', 'F4RHI_RELEASETHREAD', 'F4RHI_CASTER_THREAD', 'F4RHI_BLASMS', 'F4RHI_BLASNEAR', 'F4RHI_SCENEPREP', 'F4RHI_SWEEPMS', 'F4RHI_READASYNC', 'F4RHI_SCENERING', 'F4RHI_STATICCHECK',
            'F4RHI_CASTERCULL', 'F4RHI_LIFEGUARD', 'F4RHI_MOVEDTOL', 'F4RHI_GEOCHECK', 'F4RHI_SCENECHECK', 'F4RHI_RELEASEMS', 'F4RHI_PSOASYNC', 'F4RHI_LOADHOLD', 'F4RHI_BLASRATE', 'F4RHI_SOFTSHADOWS', 'F4RHI_BLASBATCH', 'F4RHI_PSOPLAN', 'F4RHI_PSOPLAN_HOLD', 'F4RHI_HDR', 'F4RHI_NOREFIT', 'N11_DRED'
function Invoke-Config([string]$name, [hashtable]$set, [string[]]$arguments) {
    foreach ($s in $switches) { Remove-Item "Env:$s" -ErrorAction SilentlyContinue }
    foreach ($k in $set.Keys) { Set-Item "Env:$k" $set[$k] }
    $env:N11_TEST_ADAPTER = $Adapter
    $log = Join-Path $out ("hitch_" + $arguments[0] + '_' + $name + '.log')
    Push-Location $out; try { & (Join-Path $out 'hitch_test.exe') @arguments > $log } finally { Pop-Location }
    $code = $LASTEXITCODE
    Copy-Item (Join-Path $out 'f4rhi.log') ($log -replace '\.log$', '.f4rhi.log') -Force -ErrorAction SilentlyContinue
    "--- $($arguments -join ' ') [$name]" + $(if ($set.Count) { ' ' + (($set.Keys | Sort-Object | ForEach-Object { "$_=$($set[$_])" }) -join ' ') } else { '' }) + $(if ($code) { " EXIT CODE $code" } else { '' })
    Get-Content $log | Where-Object { $_ -match '^RESULT|SCENE BUILD|POOL|^SAME|^GLOW|held|^PASS|^FAIL' }
    foreach ($s in $switches) { Remove-Item "Env:$s" -ErrorAction SilentlyContinue }
    return
}
$soft = @{ F4RHI_SOFTSHADOWS = '1' }   # the rhi\rt passes on: instance records and per-triangle attributes are part of the build, as in the play configuration
function With([hashtable]$more) { $h = @{}; foreach ($k in $soft.Keys) { $h[$k] = $soft[$k] }; foreach ($k in $more.Keys) { $h[$k] = $more[$k] }; $h }
if (-not $Only -or $Only -eq 'burst') {
    Invoke-Config 'base'     (With @{}) @('burst')
    Invoke-Config 'batch'    (With @{ F4RHI_BLASBATCH = '1' }) @('burst')
    Invoke-Config 'blasms'   (With @{ F4RHI_BLASBATCH = '1'; F4RHI_BLASMS = '1.5'; F4RHI_BLASNEAR = '1' }) @('burst')
    Invoke-Config 'prep'     (With @{ F4RHI_BLASBATCH = '1'; F4RHI_SCENEPREP = '1'; F4RHI_BLASMS = '1.5'; F4RHI_BLASNEAR = '1' }) @('burst')
    Invoke-Config 'release'  (With @{ F4RHI_RELEASEMS = '1' }) @('burst')
    Invoke-Config 'sweep'    (With @{ F4RHI_SWEEPMS = '0.5' }) @('burst')
    Invoke-Config 'pso2'     (With @{ F4RHI_PSOASYNC = '2' }) @('burst')
    Invoke-Config 'jobs'     (With @{ F4RHI_SCENEJOBS = '3'; F4RHI_CASTER_THREAD = '1'; F4RHI_SCENERING = '3' }) @('burst')
    Invoke-Config 'smooth'   (With @{ F4RHI_SMOOTH = '1'; F4RHI_RELEASEMS = '1'; F4RHI_PSOASYNC = '2' }) @('burst')
}
if (-not $Only -or $Only -eq 'hold') {
    Invoke-Config 'smooth'   (With @{ F4RHI_SMOOTH = '1'; F4RHI_RELEASEMS = '1'; F4RHI_LOADHOLD = '5' }) @('hold')
}
if (-not $Only -or $Only -eq 'steady') {
    foreach ($n in '15000', '25000') {
        Invoke-Config "base_$n"   (With @{}) @('steady', '-n', $n)
        Invoke-Config "thread_$n" (With @{ F4RHI_CASTER_THREAD = '1' }) @('steady', '-n', $n)
        Invoke-Config "jobs_$n"   (With @{ F4RHI_SCENEJOBS = '3' }) @('steady', '-n', $n)
        Invoke-Config "r1_$n"     (With @{ F4RHI_SCENEJOBS = '3'; F4RHI_CASTER_THREAD = '1' }) @('steady', '-n', $n)
        Invoke-Config "r2_$n"     (With @{ F4RHI_SCENERING = '3' }) @('steady', '-n', $n)
        Invoke-Config "r1r2_$n"   (With @{ F4RHI_SCENEJOBS = '3'; F4RHI_CASTER_THREAD = '1'; F4RHI_SCENERING = '3' }) @('steady', '-n', $n)
        Invoke-Config "check8_$n" (With @{ F4RHI_SCENEJOBS = '3'; F4RHI_CASTER_THREAD = '1'; F4RHI_SCENERING = '3'; F4RHI_STATICCHECK = '8' }) @('steady', '-n', $n)
    }
}
if (-not $Only -or $Only -eq 'cull') {
    Invoke-Config 'full' (With @{ F4RHI_SCENEJOBS = '3' }) @('cull')
    Invoke-Config 'cull' (With @{ F4RHI_SCENEJOBS = '3'; F4RHI_CASTERCULL = '1' }) @('cull')
}
if (-not $Only -or $Only -eq 'notes') {
    Invoke-Config 'smooth'  (With @{ F4RHI_SMOOTH = '1'; F4RHI_RTWORKERS = 'auto' }) @('notes')   # registrations noted, destroyed, made again: every order round the feed's scan
}
if (-not $Only -or $Only -eq 'stress') {
    # hitch-s1b: geometries destroyed by another thread while the feed, the read-ahead and the instance walk run
    Invoke-Config 'smooth'  (With @{ F4RHI_SMOOTH = '1'; F4RHI_RTWORKERS = 'auto' }) @('stress')
    Invoke-Config 'single'  (With @{}) @('stress')
    Invoke-Config 'jobs'    (With @{ F4RHI_RTWORKERS = '4'; F4RHI_SCENERING = '3' }) @('stress')
    Invoke-Config 'noguard' (With @{ F4RHI_SMOOTH = '1'; F4RHI_RTWORKERS = 'auto'; F4RHI_LIFEGUARD = '0' }) @('stress')
}
if (-not $Only -or $Only -eq 'lifetime') {
    # hitch-s1b: a cell change with everything of F4RHI_SMOOTH on, the GPU kept behind the processor (-lag: 64 MB copies at
    # the end of every build's list) and F4RHI_SCENECHECK proving, before every top-level build, that each instance names
    # a structure that is alive and where its table says, and that nothing is released or rewritten under a list in flight
    Invoke-Config 'smooth_lag'  (With @{ F4RHI_SMOOTH = '1'; F4RHI_RELEASEMS = '1'; F4RHI_SCENECHECK = '1' }) @('burst', '-frames', '700', '-lag', '6')
    Invoke-Config 'ring2_lag'   (With @{ F4RHI_SMOOTH = '1'; F4RHI_SCENERING = '2'; F4RHI_SWEEPMS = '4'; F4RHI_SCENECHECK = '1' }) @('burst', '-old', '12000', '-new', '12000', '-frames', '900', '-lag', '12')
    Invoke-Config 'single_chk'  (With @{ F4RHI_SCENECHECK = '1' }) @('burst', '-frames', '700')
    Invoke-Config 'auto_chk'    (With @{ F4RHI_SMOOTH = '1'; F4RHI_RELEASEMS = '1'; F4RHI_RTWORKERS = 'auto'; F4RHI_SCENECHECK = '1' }) @('burst', '-frames', '700')   # hitch-s1c: the configuration of the hang in the game (the program's watchdog ends a build that does not come back)
    Invoke-Config 'smooth_chk'  (With @{ F4RHI_SMOOTH = '1'; F4RHI_RTWORKERS = 'auto'; F4RHI_SCENECHECK = '1' }) @('stress', '-frames', '800')
}
if (-not $Only -or $Only -eq 'garbage') {
    # hitch-s1b: meshes of random bits and of random positions, objects under a transform that is none: none of it is built
    Invoke-Config 'check2' (With @{ F4RHI_SMOOTH = '1'; F4RHI_GEOCHECK = '2'; F4RHI_SCENECHECK = '1' }) @('garbage')
    Invoke-Config 'check1' (With @{ F4RHI_SCENECHECK = '1' }) @('garbage')
}
if ($Only -eq 'skin') {
    # hitch-s1d: skinned stand-ins refitted every frame beside batched static builds, counts changing under one key, the scene traced every frame (only when asked for)
    Invoke-Config 'smooth'  (With @{ F4RHI_SMOOTH = '1'; F4RHI_RTWORKERS = '3'; N11_DRED = '1' }) @('skin')
    Invoke-Config 'chk'     (With @{ F4RHI_SMOOTH = '1'; F4RHI_RTWORKERS = '3'; N11_DRED = '1'; F4RHI_SCENECHECK = '1' }) @('skin', '-frames', '500')
    Invoke-Config 'norefit' (With @{ F4RHI_SMOOTH = '1'; F4RHI_RTWORKERS = '3'; N11_DRED = '1'; F4RHI_NOREFIT = '1' }) @('skin', '-frames', '500')
    Invoke-Config 'nobatch' (With @{ F4RHI_SMOOTH = '1'; F4RHI_RTWORKERS = '3'; N11_DRED = '1'; F4RHI_BLASBATCH = '0' }) @('skin', '-frames', '500')
}
if (-not $Only -or $Only -eq 'moved') {
    Invoke-Config 'bytes' (With @{ F4RHI_RTWORKERS = '4' }) @('moved')
    Invoke-Config 'tol0'  (With @{ F4RHI_RTWORKERS = '4'; F4RHI_MOVEDTOL = '0' }) @('moved')
    Invoke-Config 'tol'   (With @{ F4RHI_MOVEDTOL = '0.01' }) @('moved')
}
if (-not $Only -or $Only -eq 'workers') {
    # F4RHI_RTWORKERS: the same instance records whatever the count (20,000 geometries, a quarter of them replaced on the way), then the cost
    $first = $null
    foreach ($w in '0', '1', '2', '8', 'auto') {
        Invoke-Config "w$w" (With @{ F4RHI_RTWORKERS = $w }) @('same', '-n', '20000')
        $s = Get-Content (Join-Path $out "hitch_same_w$w.log") | Where-Object { $_ -match '^SAME' }
        # against 0: the same records as a set (the single path walks the table in its list's order, the pool by bucket); among 1, 2, 8, auto: the same order too
        $set = $s -replace ', in their order.*$', ''
        if ($null -eq $first) { $first = $set } elseif ($s.Count -lt 8 -or (Compare-Object $first $set)) { "RESULT workers: FAILED, F4RHI_RTWORKERS=$w does not give the instance records of 0"; exit 1 }
        if ($w -eq '1') { $order = $s } elseif ($w -ne '0' -and (Compare-Object $order $s)) { "RESULT workers: FAILED, F4RHI_RTWORKERS=$w does not give the records in the order of 1"; exit 1 }
    }
    'RESULT workers: PASS at all ' + $first.Count + ' frames compared: F4RHI_RTWORKERS=1, 2, 8 and auto give the same instance records in the same order; 0 (the single path) the same records in another order'
    foreach ($n in '15000', '25000') { foreach ($w in '0', '1', '2', '4', '8', 'auto') {
        Invoke-Config "w${w}_$n" (With @{ F4RHI_RTWORKERS = $w; F4RHI_SCENERING = '3' }) @('steady', '-n', $n)
    } }
}
if (-not $Only -or $Only -eq 'pso') {
    # the pipeline cache file of the test (beside hitch_test.exe) across runs: written, read, damaged; with and without speculation
    $cache = Join-Path $out 'f4rhi_pipelines.bin'
    Remove-Item $cache -ErrorAction SilentlyContinue
    Invoke-Config 'first'  (With @{}) @('pso', '-part', '1')
    "  cache file: $([math]::Round((Get-Item $cache).Length / 1MB, 2)) MB"
    Copy-Item $cache "$cache.keep" -Force
    Invoke-Config 'second' (With @{}) @('pso', '-part', '2')
    Copy-Item "$cache.keep" $cache -Force
    Invoke-Config 'spec'   (With @{ F4RHI_PSOSPEC = '1000' }) @('pso', '-part', '2')
    Copy-Item "$cache.keep" $cache -Force
    Invoke-Config 'pairs'  (With @{ F4RHI_PSOSPEC = '1000' }) @('pso', '-part', '2', '-pairs', '1')
    "  cache file after the speculative run: $([math]::Round((Get-Item $cache).Length / 1MB, 2)) MB"
    Invoke-Config 'third'  (With @{}) @('pso', '-part', '2')
    # a damaged file: the second half overwritten with noise
    $b = [IO.File]::ReadAllBytes("$cache.keep"); $r = New-Object Random 7; for ($i = [int]($b.Length / 2); $i -lt $b.Length; $i += 97) { $b[$i] = $r.Next(256) }; [IO.File]::WriteAllBytes($cache, $b)
    Invoke-Config 'damaged' (With @{ F4RHI_PSOSPEC = '1000' }) @('pso', '-part', '2', '-pairs', '1')
    Remove-Item "$cache.keep" -ErrorAction SilentlyContinue
}
if (-not $Only -or $Only -eq 'plan') {
    # the first-launch plan (F4RHI_PSOPLAN, rhi\native\n11_plan.h): a plan made from the test's own pipelines, compiled
    # behind the held present, every draw then served from the plan's store; a second launch compiles nothing
    $cache = Join-Path $out 'f4rhi_pipelines.bin'
    foreach ($f in $cache, "$cache.plan", "$cache.plan.idx", "$cache.plan.miss", (Join-Path $out 'f4rhi_pso_plan.bin')) { Remove-Item $f -ErrorAction SilentlyContinue }
    Invoke-Config 'make'   (With @{}) @('plan', '-part', '1')
    Remove-Item $cache -ErrorAction SilentlyContinue
    Invoke-Config 'first'  (With @{ F4RHI_PSOPLAN = '1' }) @('plan', '-part', '2')
    "  store: $([math]::Round((Get-Item "$cache.plan").Length / 1MB, 2)) MB, index $((Get-Item "$cache.plan.idx").Length) bytes"
    Invoke-Config 'second' (With @{ F4RHI_PSOPLAN = '1' }) @('plan', '-part', '3')
    Remove-Item $cache -ErrorAction SilentlyContinue   # the store alone, the picture not held: compiled nothing, every draw from the store
    Invoke-Config 'store'  (With @{ F4RHI_PSOPLAN = '1'; F4RHI_PSOPLAN_HOLD = '0' }) @('plan', '-part', '3')
    # The same with HDR output (F4RHI_HDR=force: an HDR10 swap chain whatever the display reports; rhi\hdr). The game-facing
    # back buffer is then R16G16B16A16 float, so the pipelines that draw into it differ from the SDR ones: the plan is made
    # again from an HDR run. The hold draws its bar into that float buffer and each of its presents goes through the
    # encoding pass once (SwapChain::Present); the log must show the hold and no failure of the pass.
    foreach ($f in $cache, "$cache.plan", "$cache.plan.idx", "$cache.plan.miss", (Join-Path $out 'f4rhi_pso_plan.bin')) { Remove-Item $f -ErrorAction SilentlyContinue }
    Invoke-Config 'make_hdr'  (With @{ F4RHI_HDR = 'force' }) @('plan', '-part', '1')
    Remove-Item $cache -ErrorAction SilentlyContinue
    Invoke-Config 'first_hdr' (With @{ F4RHI_PSOPLAN = '1'; F4RHI_HDR = 'force' }) @('plan', '-part', '2')
    $hdrLog = Join-Path $out 'hitch_plan_first_hdr.f4rhi.log'
    $hdrOn = Select-String -Path $hdrLog -Pattern 'HDR output: on, (HDR10|scRGB)' -Quiet
    $held = Select-String -Path $hdrLog -Pattern 'pso plan: the picture was held for' -Quiet
    $bad = @(Select-String -Path $hdrLog -Pattern 'the picture is not shown|the encoding pass could not draw|no encoding pass was given|was left out')
    if ($hdrOn -and $held -and -not $bad.Count) { 'PASS  plan with HDR output: the swap chain is HDR10, the picture was held behind the bar and every present of the hold was encoded' | Tee-Object -FilePath (Join-Path $out 'hitch_plan_hdrcheck.log') }
    else { "FAIL  plan with HDR output: HDR on $hdrOn, held $held, failures of the encoding pass or refused copies $($bad.Count)" | Tee-Object -FilePath (Join-Path $out 'hitch_plan_hdrcheck.log'); $bad | Select-Object -First 4 | ForEach-Object { '      ' + $_.Line } }    foreach ($f in $cache, "$cache.plan", "$cache.plan.idx", "$cache.plan.miss", (Join-Path $out 'f4rhi_pso_plan.bin')) { Remove-Item $f -ErrorAction SilentlyContinue }
    if (Select-String -Path (Join-Path $out 'hitch_plan_*.log') -Pattern '^FAIL' -Quiet) { 'RESULT plan: FAILED'; exit 1 } else { 'RESULT plan: PASS' }
}
if (-not $Only -or $Only -eq 'same') {
    Invoke-Config 'one'  (With @{}) @('same')
    Invoke-Config 'jobs' (With @{ F4RHI_SCENEJOBS = '3' }) @('same')
    $a = Get-Content (Join-Path $out 'hitch_same_one.log') | Where-Object { $_ -match '^SAME' } | ForEach-Object { $_ -replace ', in their order.*$', '' }; $b = Get-Content (Join-Path $out 'hitch_same_jobs.log') | Where-Object { $_ -match '^SAME' } | ForEach-Object { $_ -replace ', in their order.*$', '' }
    if ($a.Count -ge 8 -and -not (Compare-Object $a $b)) { 'RESULT same: PASS, the instance records of F4RHI_SCENEJOBS=3 are those of the single-threaded build at all ' + $a.Count + ' frames compared' } else { 'RESULT same: FAILED, the two builds differ'; exit 1 }
    # The light classes' glowing shapes (rt_lightclass.h; collected by the scene build's walk) and the classes of 512 bare
    # lights from them: the same with the helpers' walk as with the single-threaded one at every frame compared, and the
    # same again under F4RHI_SMOOTH once the scene has settled (its caster feed registers on its own thread, so only the
    # last frame is compared). The helpers' walk once collected none: every light "unknown" in the game under SMOOTH.
    Invoke-Config 'smooth' (With @{ F4RHI_SMOOTH = '1' }) @('same')
    $ga = @(Get-Content (Join-Path $out 'hitch_same_one.log') | Where-Object { $_ -match '^GLOW' }); $gb = @(Get-Content (Join-Path $out 'hitch_same_jobs.log') | Where-Object { $_ -match '^GLOW' }); $gs = @(Get-Content (Join-Path $out 'hitch_same_smooth.log') | Where-Object { $_ -match '^GLOW' })
    $some = $ga.Count -ge 8 -and $ga[-1] -match ': [1-9]\d* glowing shapes \(known 1\)' -and $ga[-1] -match ' [1-9]\d* fixture, [1-9]\d* fill, 0 unknown'
    if ($some -and -not (Compare-Object $ga $gb) -and $gs.Count -eq $ga.Count -and $gs[-1] -eq $ga[-1]) { 'RESULT glow: PASS, the glowing shapes and the classes from them are the same with F4RHI_SCENEJOBS=3 at all ' + $ga.Count + ' frames and with F4RHI_SMOOTH=1 at the last: ' + ($ga[-1] -replace '^GLOW frame \d+: ', '') }
    else { 'RESULT glow: FAILED: single ' + $ga[-1] + ' | jobs ' + $gb[-1] + ' | smooth ' + $gs[-1]; exit 1 }
    # F4RHI_EMISSIVE_LIGHTS=1 (rt\rt_emissive.h, docs\port\rt_emissive.md): the lights made of the glowing shapes that have
    # no light of the test's beside them, and the instance records with them (INST_NOGLOW on the shapes that are lit), must
    # be the same with the helpers' walk as with the single-threaded one. The build's time is printed, not judged.
    Invoke-Config 'emit' (With @{ F4RHI_EMISSIVE_LIGHTS = '1' }) @('same')
    $ea = @(Get-Content (Join-Path $out 'hitch_same_emit.log') | Where-Object { $_ -match '^(SAME|EMISSIVE)' } | ForEach-Object { $_ -replace ', in their order.*$', '' -replace '; EMISSIVETIME.*$', '' }); $et = @(Get-Content (Join-Path $out 'hitch_same_emit.log') | Where-Object { $_ -match 'EMISSIVETIME' })
    Copy-Item (Join-Path $out 'hitch_same_emit.log') (Join-Path $out 'hitch_same_emit_one.log') -Force
    Invoke-Config 'emit' (With @{ F4RHI_EMISSIVE_LIGHTS = '1'; F4RHI_SCENEJOBS = '3' }) @('same')
    $eb = @(Get-Content (Join-Path $out 'hitch_same_emit.log') | Where-Object { $_ -match '^(SAME|EMISSIVE)' } | ForEach-Object { $_ -replace ', in their order.*$', '' -replace '; EMISSIVETIME.*$', '' })
    $le = @($ea | Where-Object { $_ -match '^EMISSIVE' }); $last = if ($le.Count) { $le[-1] } else { '' }
    $lit = $le.Count -ge 8 -and $last -match '^EMISSIVE frame \d+: [1-9]\d* lights' -and $last -match ' [1-9]\d* with a lamp, [1-9]\d* instances left out'
    if ($lit -and -not (Compare-Object $ea $eb)) { 'RESULT emissive: PASS, lights and records are the same with F4RHI_SCENEJOBS=3 at all ' + $le.Count + ' frames compared: ' + ($last -replace '^EMISSIVE frame \d+: ', '') + ($et[-1] -replace '^.*; EMISSIVETIME', ';') }
    else { 'RESULT emissive: FAILED: single ' + $last + ' | jobs ' + @($eb | Where-Object { $_ -match '^EMISSIVE' })[-1]; exit 1 }
}
