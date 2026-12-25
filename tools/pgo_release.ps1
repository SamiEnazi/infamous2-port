# (2026-12-07, work/maps/static-pgo/DESIGN.md) The MODULE profile ships too now: players' Setup never trains. After the
# merge this script writes <Out>-mod.proftext (tools\module_profile.py export: names, control-flow hashes and counts
# only), which goes into the engine zip: make_slim_assets.py ... --module-profile <Out>-mod.proftext. Train on the
# release's final lift (the players' lift is the same, byte for byte). PORT_TRAIN_PGO=0 = no training: the plain
# engine -> work\port\build-rel-eng and no module profile.
# Dev-side PGO training for both halves of the game (inf2-perf, 2026-11-27): the ENGINE profile can go into a
# release's prebuilt engine (PORT_ENGINE_PGO: ours, no game code in it); the MODULE profile (counts only) goes into
# the engine zip since 2026-12-07 (above; before, players trained their own: tools\pgo_train.ps1, now PORT_TRAIN_PGO=1).
#   powershell -File tools\pgo_release.ps1 [-Scenes opening,m06-evolution,...] [-Weights 2,4,...] [-Hold 100]
#                                          [-Out work\pgo\<name>] [-Use engine|both] [-SkipGen] [-SkipTrain] [-SkipUse]
#   Scene "flight" (2026-12-01): the thrusters flight route on a test save (main checkout work\scratch_rtfix\fly-test-1128.steps)
#   Scenes "beast" and "fight" (2026-12-17): Cole fighting, which no scene had: the Beast fight of the opening (main
#   checkout tools\fast_beast.steps, ~6 min) and the m08-bomb-scare save with Cole aiming and firing in bursts.
#   1. gen build: rebuild_win.py --only compile with PORT_PGO=gen and PORT_ENGINE_PGO=gen -> work\port\build-gen
#   2. one run per scene with that build (through tools\with_game_lock.ps1; one game at a time):
#      opening = tools\fast_combat.steps (a new game: title, montage, tutorial combat);
#      any other name = a checkpoint save in the main checkout's work\saves\<name>\gamedata (the game plays on from the save, no pad;
#      a copy of the save, the library is never written). The counters are written every 15 s
#      (PS3_PGO_DUMP_AT): the module's to LLVM_PROFILE_FILE, the engine's to PS3_PGO_ENGINE_FILE.
#   3. llvm-profdata merge per binary, <Out>-mod.profdata and <Out>-eng.profdata, each scene weighted so every
#      scene's total counts come out about equal. (specs, 2026-12-07) Default -Weights auto: the weights come from
#      each scene's own counts (llvm-profdata show's "Total count", per binary): weight = 8 x the largest scene's
#      total / this scene's total. Fixed weights (the old way, e.g. -Weights 2,4,4,16,3) were set for one run's
#      lengths; how many frames a scene plays in its fixed seconds follows whatever else the PC is doing, so the
#      mix drifted with the PC's load. Counts do not. One merged profile for both binaries is
#      NOT used: the hot/cold cut comes from the whole profile's totals, and the engine's counts (~3x the
#      module's in the opening) would make the module's game logic look colder.
#   4. use build. -Use engine (the default: what a release ships): PORT_ENGINE_PGO=use:<Out>-eng.profdata only, the
#      module plain -> work\port\build-pgo-eng. Its engine goes into the release's slim assets:
#      python -I tools\make_slim_assets.py --engine-dir work\port\build-pgo-eng --module work\port\build-pgo-eng\Infamous2Game.dll ...
#      -Use both (dev comparisons): PORT_PGO=use:<Out>-mod.profdata as well -> work\port\build-pgo
# Every run uses a copy of the shader cache (PS3RECOMP_VK_SHADER_CACHE; default work\scratch\vk_cache_run, which
# must exist): never the player's %LOCALAPPDATA% cache.
# Measured (29abb059, 2026-11-27, 13600K, fps runs alternating build by build): engine + module PGO m08 +4.4%, m07
# +12.7%, m04 (not trained) +11.7%; the engine alone m08 +0.5%, m07 +4.5%. Details: the commit adding this file.
# End to end (this script, defaults, 2026-11-27): 15 minutes with an up-to-date build-gen (a fresh one adds a full
# compile); its build-pgo-eng engine at m07 161.0 -> 167.9 fps
# (+4.3%, 1% lows 151.6 -> 159.7, 3 alternating rounds). m08's weight 16 was set for a 66 s training run; in this
# run m08 played its full ~100 s like the others, so 4 would even it out (not measured yet).
# (2026-12-14) BOTH module versions are trained: the normal one (v3, AVX2) and the older-CPU one (v2, SSE4.2). About 3,000
# functions have other control flow in the v2 compile, so counts trained on v3 alone did not fit them and they compiled
# without any. Each scene runs once a version (PS3_MODULE_ISA), the two profiles are merged: one function name holds one
# record per control-flow hash, and each compile takes the one that fits. The engine's counts come from the v3 runs.
# -Isa v3 = as before. -Use both builds both modules. Check: tools\module_profile.py check [--isa v2].
param(
    [string[]]$Scenes = @("opening", "m06-evolution", "m07-bertrand", "m08-bomb-scare", "ice-tower"),
    [string[]]$Weights = @("auto"),
    [int]$Hold = 100,
    [string]$Out = "",
    [string]$ShaderCache = "",
    [ValidateSet("engine", "both")][string]$Use = "engine",
    [string[]]$Isa = @("v3", "v2"),
    [switch]$SkipGen, [switch]$SkipTrain, [switch]$SkipUse
)
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
if ($Scenes.Count -eq 1 -and $Scenes[0] -match ',') { $Scenes = $Scenes[0] -split ',' }
# (2026-12-01) through powershell -File a list arrives as one "2,4,4" string, like -Scenes
if ($Weights.Count -eq 1 -and $Weights[0] -match ',') { $Weights = $Weights[0] -split ',' }
if ($Isa.Count -eq 1 -and $Isa[0] -match ',') { $Isa = $Isa[0] -split ',' }
if (@($Isa | Where-Object { $_ -notin "v3", "v2" }).Count -or $Isa[0] -ne "v3") { throw "-Isa is v3 or v3,v2" }
$autoW = $Weights.Count -eq 1 -and $Weights[0] -eq "auto"
if (-not $autoW) {
    $Weights = @($Weights | ForEach-Object { [int]$_ })
    if ($Weights.Count -ne $Scenes.Count) { throw "-Weights needs one weight per scene ($($Scenes.Count)), or auto" }
}
$pd = Join-Path $root "work\pgo"; New-Item -ItemType Directory -Force $pd | Out-Null
if (-not $Out) { $Out = Join-Path $pd ("rel-{0:yyyyMMdd}" -f (Get-Date)) }
# (2026-12-01) an absolute path: the use build runs from the build folder, where a relative -Out named nothing
$Out = [System.IO.Path]::GetFullPath((Join-Path (Get-Location) $Out))
if (-not $ShaderCache) { $ShaderCache = Join-Path $root "work\scratch\vk_cache_run" }
$trainPgo = $env:PORT_TRAIN_PGO -ne "0"
if ($trainPgo -and -not (Test-Path $ShaderCache)) { throw "no shader cache copy at $ShaderCache (copy one there; never point this at the player's cache)" }
$llp = Join-Path ([string](& python -I -c "import sys; sys.path.insert(0, r'$PSScriptRoot'); import port_paths; print(port_paths.get('llvm'))")).Trim() "bin\llvm-profdata.exe"
# the game lock, fast.ps1 and the checkpoint saves of the MAIN checkout (a worktree's own work\game.lock locks nothing others see)
$main = Split-Path -Parent ([string](& git -C $root rev-parse --path-format=absolute --git-common-dir)).Trim()
$lock = Join-Path $main "tools\with_game_lock.ps1"
$psx = "powershell"

function Invoke-Build([string]$Dir, [string]$Pgo, [string]$EnginePgo, [bool]$V2 = $false) {
    # each module version is a lock job of its own, so a short job of someone else can go in between
    foreach ($part in $(if ($V2) { "compile v3", "module v2" } else { "compile v3" })) {
        $only, $ver = $part -split ' '
        $cmd = "Set-Location '$root'; " +
               "foreach (`$k in 'PORT_PGO','PORT_ENGINE_PGO','PORT_PGO_NAMES') { Remove-Item env:`$k -ErrorAction SilentlyContinue }; " +
               "`$env:PORT_BUILD = '$root\work\port\$Dir'; `$env:PORT_ENGINE_BUILD = '$root\work\port\$Dir'; " +
               "`$env:PORT_PGO = '$Pgo'; `$env:PORT_ENGINE_PGO = '$EnginePgo'; `$env:PORT_MODULE_ISA = '$ver'; " +
               "& python -I tools\rebuild_win.py --only $only; if (`$LASTEXITCODE) { throw 'build failed' }"
        & $psx -NoProfile -ExecutionPolicy Bypass -File $lock -Who "pgo_release build $Dir $ver" -Cmd $cmd
        if ($LASTEXITCODE) { throw "build $Dir ($ver) failed" }
    }
}

if (-not $trainPgo) {
    "pgo_release: no training (PORT_TRAIN_PGO=0): the plain engine, and players' Setup gets no module profile"
    if (-not $SkipUse) { Invoke-Build "build-rel-eng" "" "" }
    "  done: $root\work\port\build-rel-eng\Infamous2Recomp.exe -> python -I tools\make_slim_assets.py --engine-dir work\port\build-rel-eng --module work\port\build-rel-eng\Infamous2Game.dll --launcher 'work\installer\inFAMOUS 2.exe' ..."
    exit 0
}
if (-not $SkipGen) { Invoke-Build "build-gen" "gen" "gen" ($Isa -contains "v2") }
$exe = Join-Path $root "work\port\build-gen\Infamous2Recomp.exe"

if (-not $SkipTrain) {
    $cdir = Join-Path $main "work\checkpoints"; New-Item -ItemType Directory -Force $cdir | Out-Null
    foreach ($s in $Scenes) {
        $sceneEnv = ""
        if ($s -eq "opening") { $steps = Join-Path $main "tools\fast_combat.steps" }
        elseif ($s -eq "flight") {
            # (2026-12-01) Static Thrusters flight over the city on a test save copy (the draw thread's busiest
            # gameplay: ~9k draws a frame); a private route of the main checkout
            $steps = Join-Path $main "work\scratch_rtfix\fly-test-1128.steps"
            if (-not (Test-Path $steps)) { throw "no flight route at $steps" }
            $sceneEnv = "`$env:PS3_CHEAT_THRUSTFLY = '1'; "
        }
        elseif ($s -eq "beast") { $steps = Join-Path $main "tools\fast_beast.steps"; if (-not (Test-Path $steps)) { throw "no Beast fight route at $steps" } }
        elseif ($s -eq "fight") {
            $steps = Join-Path $cdir "pgo-$s.steps"
            $pad = @(for ($t = 0; $t -lt $Hold / 2.5; $t++) { if ($t) { "0x400:1,0xC00:1.5" } else { "w3:0x400:1,0xC00:1.5" } }) -join ','   # L1 1 s, L1 + R1 1.5 s
            @("#! seconds $($Hold + 270)", "#! savefrom work\saves\m08-bomb-scare\gamedata", "#! worldmark 30", "#! windows 5:$($Hold - 1)",
              "#! pad $pad", "anchorfile 240", "at $Hold", "close") | Set-Content -Encoding ascii $steps
        }
        else {
            if (-not (Test-Path (Join-Path $main "work\saves\$s\gamedata"))) { throw "no checkpoint work\saves\$s\gamedata" }
            # as tools\test_from_save.ps1 makes them: anchor = the first world frame 30 s after the first present
            $secs = 30 + $Hold + 240
            $steps = Join-Path $cdir "pgo-$s.steps"
            @("#! seconds $secs", "#! savefrom work\saves\$s\gamedata", "#! worldmark 30", "#! windows 2:$($Hold - 1)",
              "anchorfile $($secs - $Hold - 10)", "at $Hold", "close") | Set-Content -Encoding ascii $steps
        }
        foreach ($i in $Isa) {
        $sfx = $(if ($i -eq "v3") { "" } else { "-$i" })
        $mod = Join-Path $pd "$s$sfx-mod.profraw"; $eng = Join-Path $pd "$s$sfx-eng.profraw"
        Remove-Item $mod, $eng -ErrorAction SilentlyContinue
        $tag = "pgo-$s$sfx-$(Get-Date -Format yyyyMMdd-HHmmss)"
        $dump = (@(for ($t = 30; $t -lt 1200; $t += 15) { $t }) -join ',')
        $cmd = $sceneEnv + "`$env:PS3_MODULE_ISA = '$i'; `$env:PS3RECOMP_VK_SHADER_CACHE = '$ShaderCache'; `$env:LLVM_PROFILE_FILE = '$mod'; " +
               "`$env:PS3_PGO_ENGINE_FILE = '$eng'; `$env:PS3_PGO_DUMP_AT = '$dump'; " +
               "& '$main\tools\fast.ps1' -Tag $tag -Steps '$steps' -NoPictureCheck -Exe '$exe'"
        "  train ${s}: $tag"
        & $psx -NoProfile -ExecutionPolicy Bypass -File $lock -Who "pgo_release train $s" -Cmd $cmd | Select-Object -Last 2
        foreach ($f in $mod, $eng) {
            & $llp show $f *> $null
            if ($LASTEXITCODE) { throw "$f is missing or unreadable (a write cut off by the close: run the scene again)" }
        }
        # the run must have used the version it trains (a missing v2 dll would train v3 twice, silently)
        $log = Join-Path $main "native\recordings\$tag\stderr.log"
        $ranV2 = [bool](Select-String -Path $log -Pattern "\[cpu\] game module for x86-64-v2" -Quiet)
        if ($ranV2 -ne ($i -eq "v2")) { throw "$tag did not run the $i module (stderr.log's [cpu] lines)" }
        }
    }
}

foreach ($b in "mod", "eng") {
    $names = @($Scenes); if ($b -eq "mod" -and $Isa -contains "v2") { $names += @($Scenes | ForEach-Object { "$_-v2" }) }
    $files = @($names | ForEach-Object { Join-Path $pd "$_-$b.profraw" })
    if ($autoW) {
        # (specs) equal totals per scene from the counts themselves (what ran), never from how long a scene ran
        $tot = @(foreach ($f in $files) {
            $m = (& $llp show $f | Select-String 'Total count:\s*(\d+)' | Select-Object -First 1)
            if (-not $m) { throw "no total count in $f" }
            [double]$m.Matches[0].Groups[1].Value
        })
        $mx = ($tot | Measure-Object -Maximum).Maximum
        $w = @(foreach ($t in $tot) { [int][math]::Max(1, [math]::Min(1000, [math]::Round(8 * $mx / [math]::Max($t, 1)))) })
        "  $b weights (auto, equal totals): " + ((0..($names.Count - 1) | ForEach-Object { "$($names[$_]) $($w[$_])" }) -join ", ")
    } else { $w = @($Weights); if ($names.Count -gt $Scenes.Count) { $w += @($Weights) } }
    $in = @(for ($i = 0; $i -lt $names.Count; $i++) { "--weighted-input=$($w[$i]),$($files[$i])" })
    & $llp merge -o "$Out-$b.profdata" @in
    if ($LASTEXITCODE) { throw "merge $b failed" }
    "  $Out-$b.profdata: " + ((& $llp show "$Out-$b.profdata" | Select-String 'Total functions|Total count') -join '; ')
}

# (2026-12-07) the module profile players get, in text form (checked: names, hashes, counts only)
& python -I (Join-Path $PSScriptRoot "module_profile.py") export --profdata "$Out-mod.profdata" --out "$Out-mod.proftext" --llvm-profdata $llp
if ($LASTEXITCODE) { throw "module profile export failed" }
if ($Use -eq "both") { $useDir = "build-pgo"; $modPgo = "use:$Out-mod.profdata" } else { $useDir = "build-pgo-eng"; $modPgo = "" }
if (-not $SkipUse) { Invoke-Build $useDir $modPgo "use:$Out-eng.profdata" ($Use -eq "both" -and $Isa -contains "v2") }
"  done: $root\work\port\$useDir\Infamous2Recomp.exe (profiles $Out-mod.profdata / -eng.profdata)"
"  release assets: python -I tools\make_slim_assets.py --engine-dir work\port\$useDir --module work\port\$useDir\Infamous2Game.dll --module-profile $Out-mod.proftext --launcher 'work\installer\inFAMOUS 2.exe' ..."

