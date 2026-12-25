# The work behind Setup.exe, Setup.cmd and RecompLauncher.cmd (also usable on its own). v0.6.0, the slim Setup:
#   1. check this PC and the game                                    (tools\setup_common.ps1)
#   2. the port's tools: the prebuilt engine, clang + lld, an embeddable Python (and pycryptodome), about 110 MB from
#      the GitHub release in tools\slim_assets.json, SHA-256 checked, into tools-cache\slim\ (tools\slim_tools.ps1).
#      The 2 GB build tools of v0.5.x (MSVC, the Windows SDK, CMake, Ninja, full LLVM) are deleted when found.
#      As soon as Python is there, your game starts to go INTO the port's folder (game\disc: a copy of the game folder,
#      the disc image extracted, the PSN package unpacked; tools\game_source.py), so the folder can be moved or copied
#      to another drive or PC and plays. That is about 9 GB: it goes on beside steps 2 to 8, which don't need it, and
#      step 9 waits for the rest of it (tools\setup_copy.ps1). Only a PSN package is waited for before step 4: the
#      program to translate is in it.
#   3. the game's 1.04 update and the PS3 firmware files into game\: the port's own, else RPCS3's copies when it has
#      them, else Sony's own servers, unpacked with tools\ps3tool.py (tools\sony_files.py). The game's own 2.4 GB HDD
#      install is not needed: the engine reads those files from the port's copy of the game (engine: ppu_fs_install.h).
#   4. decrypt the 1.04 EBOOT (tools\ps3tool.py, else RPCS3, or your own decryptor: tools\decrypt.ps1)
#                                                                    -> eboot\EBOOT_upd104.elf
#   5. (the build's Python: the embeddable one from step 2)   6. (SDL3, Vulkan, glslang: not needed, the engine is prebuilt)
#   7. (the shortcut's icon: in step 9)
#   8. translate the game and compile it into the game module beside the engine
#                                                                    -> work\port\build\Infamous2Game.dll (+ the engine)
#   9. the rest of the copy, your DLC, the shortcut's icon from the player's own ICON0.PNG (work\icon\app.ico),
#      "inFAMOUS 2.exe" for an install that has none or an older one (tools\launcher.ps1), a desktop shortcut
#  10. with -Cleanup: delete what only this build needed (tools\setup_cleanup.ps1). The port's tools (about 220 MB
#      unpacked) and the build files stay for the next update: an update that changes a few files then downloads only
#      a changed tool and rebuilds only what changed, in minutes. -NoBuildCache (or PORT_BUILD_CACHE=0:
#      tools\recomplauncher.ps1 and Setup.exe --prepare, for RecompLauncher) deletes them too.
#   tools\setup_build.ps1 -Source <game folder | .iso | .pkg> [-DiscKey <file>] [-Rap <file>] [-Rpcs3 <RPCS3 folder>]
#                         [-NoShortcut] [-Cleanup] [-NoBuildCache] [-Pgo] [-KeepGameLink] [-NoAsk] [-Jobs <n>]
# -Disc is the old name of -Source (Setup.exe 0.5.x, which runs this script when it updates an install in place, and
# Setup.cmd); -AcceptMsvcLicense is taken and ignored (nothing of Microsoft's is downloaded any more).
# The step numbers stay those of v0.5.x (10, or 12 with a training run), so a Setup.exe 0.5.x reads this script's progress.
# PGO without a training run here (2026-12-07, work\maps\static-pgo\DESIGN.md): the game module is compiled with the
# release's module profile, trained once on the port's PC (tools\pgo_release.ps1) and shipped inside the prebuilt
# engine's zip (Infamous2Game.proftext, SHA-256 checked with it; tools\module_profile.py). Every supported copy has
# the same 1.04 code, so the profile fits the player's lift. Nothing of the game runs during Setup; -Pgo ("Optimise
# for this PC") changes nothing any more. PORT_SHIPPED_PGO=0 = a build without the profile.
# PORT_TRAIN_PGO=1 with -Pgo = the old profile-guided optimisation trained on this PC (kept behind the switch), 12 steps
# (steps 1-7 as above):
#   8. translate the game, then compile a training build (instrumented) -> work\port\build-train
#   9. train it: the game plays by itself in a window for a few minutes, sound off (tools\pgo_train.ps1)
#  10. compile the game with what it learned   11. a desktop shortcut   12. cleaning up
# PGO never makes Setup fail: when the training build, the training or the optimised compile fails, the game is
# compiled the normal way and the line "  pgo: not used: <why>" says why (Setup.exe shows it). Updates: the profile
# is kept (work\pgo-setup\setup-<time>.profdata, never published) and the new version is compiled with it; when hot
# code changed since the training, Setup trains again.
# An install of v0.5.x whose game\disc is a link to the player's game folder: the folder is copied in (Setup asks
# once, shows the size; -NoAsk or PORT_SETUP_NO_ASK=1: copied without asking; -KeepGameLink: the link stays, and the
# port's folder then still needs the player's game folder where it is). The player's folder is never changed.
# Lines for the installers and tools\recomplauncher.ps1: "== [n/10] <step>", "  progress: <n>% <what>" (of the step),
# "  copy: <n>% <what>" (of the game's files, beside the steps), "== FAILED: <why>", "  needs: disc-key" /
# "  needs: rap <content id>" (Setup asks for that file and runs this again with -DiscKey / -Rap).
param(
    [string]$Source = "",
    [string]$Disc = "",
    [string]$DiscKey = "",
    [string]$Rap = "",
    [string]$Rpcs3 = "",          # optional: RPCS3's update, firmware and license files are used when it has them
    [switch]$NoShortcut,
    [switch]$AcceptMsvcLicense,   # (ignored)
    [switch]$Cleanup,
    [switch]$NoBuildCache,
    [switch]$Pgo,
    [switch]$KeepGameLink,
    [switch]$NoAsk,
    [int]$Jobs = 0              # compile jobs at once; 0 = from the cores and free memory (setup_common.ps1 Get-BuildJobs)
)
$ErrorActionPreference = "Stop"
# Setup.exe reads these lines through a pipe, in UTF-8 (a console keeps its own code page)
if ([Console]::IsOutputRedirected) { [Console]::OutputEncoding = [Text.Encoding]::UTF8 }
# the reason lands in the log Setup shows, in words for the player (tools\setup_errors.ps1); the copy beside the build ends
trap {
    if (Get-Command Stop-GameCopy -ErrorAction SilentlyContinue) { Stop-GameCopy }
    if (Get-Command Get-StopLines -ErrorAction SilentlyContinue) { Get-StopLines $_ $script:stepNow $root } else { "== FAILED: $_" }
    exit 1
}
$root = Split-Path -Parent $PSScriptRoot
. (Join-Path $PSScriptRoot "setup_errors.ps1")
$stepNow = "before its first step"
. (Join-Path $PSScriptRoot "setup_common.ps1")
. (Join-Path $PSScriptRoot "slim_tools.ps1")
. (Join-Path $PSScriptRoot "shortcut.ps1")
. (Join-Path $PSScriptRoot "launcher.ps1")
. (Join-Path $PSScriptRoot "setup_copy.ps1")
. (Join-Path $PSScriptRoot "game_before.ps1")
# The old game stays at hand until this one is whole (a game chosen anew: a new install, nothing to go back to)
try {
    if ($Source -and $Source.TrimEnd('\') -notin (Join-Path $root "game\disc"), (Join-Path $root "game\psn")) { Complete-GameBefore $root }
    elseif (-not (Test-GameBeforeBusy $root)) { if (Get-GameBefore $root) { Set-GameBefore $root (Get-GameBefore $root) } else { Save-GameBefore $root } }
} catch { "  note: the game from before is not kept ($($_.Exception.Message))" }
. (Join-Path $PSScriptRoot "setup_shaders.ps1")
$sw = [Diagnostics.Stopwatch]::StartNew()
# the training run on this PC only with PORT_TRAIN_PGO=1 (the old way); else the release's shipped module profile
$trainPgo = $Pgo -and ($env:PORT_TRAIN_PGO -eq "1")
$nSteps = if ($trainPgo) { 12 } else { 10 }
function Step([int]$n, [string]$text) { $script:stepNow = "in step $n of $nSteps ($($text -replace '\s*[(:].*$', ''))"; "== [$n/$nSteps] $text   ($([int]$sw.Elapsed.TotalMinutes) min so far)" }
# Native tools (python, robocopy) write progress and warnings to stderr; under "Stop" with the output redirected to
# Setup's log, Windows PowerShell would turn the first such line into a failure. Run them under "Continue", keep
# their lines, judge them by exit code.
function Invoke-Native([scriptblock]$Cmd) {
    $eap = $ErrorActionPreference; $ErrorActionPreference = "Continue"
    try { & $Cmd 2>&1 | ForEach-Object { "    $_" } } finally { $ErrorActionPreference = $eap }
}
function Copy-Tree([string]$Src, [string]$Dst, [string]$What) {
    Remove-Junction $Dst   # an older Setup linked it
    "  copying $What"
    # PARAM.SFO last: it says that the folder is there, also after a stop half-way
    Invoke-Native { robocopy $Src $Dst /E /XF PARAM.SFO /NFL /NDL /NJH /NJS /NP } | Out-Null
    if ($LASTEXITCODE -ge 8) { throw "copying $Src failed (robocopy $LASTEXITCODE)" }
    $sfo = Join-Path $Src "PARAM.SFO"
    if (Test-Path -LiteralPath $sfo) { Copy-Item -LiteralPath $sfo -Destination (Join-Path $Dst "PARAM.SFO") -Force }
}
# GitHub #19, #34: a port folder whose name the build tools can't take ("E:\Decomps & Recomps\...", another alphabet,
# a long path) is built through a junction with a plain name (tools\safe_paths.ps1 Get-BuildRoot): this script runs
# again from there, so every path from here on is plain. The files stay where they are; nothing is copied.
if (-not $env:PORT_REAL_ROOT) {
    $buildRoot = Get-BuildRoot $root -Create
    if ($buildRoot -ne $root) {
        "  your port folder: $root"
        "  built through $buildRoot (a link with a plain name: the build tools can't take every folder name)"
        $env:PORT_REAL_ROOT = $root
        try { & (Join-Path $buildRoot "tools\setup_build.ps1") @PSBoundParameters } finally { Remove-Item env:PORT_REAL_ROOT -ErrorAction SilentlyContinue }
        exit $LASTEXITCODE
    }
}
$realRoot = Get-RealRoot
$game = Join-Path $root "game"
$discDir = Join-Path $game "disc"
if (-not $Source) { $Source = $Disc }
$nameOf = { param($p) foreach ($r in $root, $realRoot) { if ($p -and ($p.TrimEnd('\') -eq "$r\game\disc" -or $p.TrimEnd('\') -eq "$r\game\psn")) { return $true } }; $false }
# The port's own game\disc given (Setup.exe 0.5.x updating in place passes it), or nothing (Setup.cmd after an
# install): the copy in it, or the player's folder an old link points to.
$link = Get-Item -LiteralPath $discDir -Force -ErrorAction SilentlyContinue
$isLink = $link -and ($link.Attributes -band [IO.FileAttributes]::ReparsePoint)
$linkTarget = if ($isLink -and @($link.Target)[0]) { ([string]@($link.Target)[0]).TrimEnd('\') } else { $null }
if ($linkTarget) {
    # v0.5.5's frame around a PSN folder (game\psn\PS3_GAME -> the player's title folder)
    $pj = Get-Item -LiteralPath (Join-Path $linkTarget "PS3_GAME") -Force -ErrorAction SilentlyContinue
    if ((& $nameOf $linkTarget) -and $pj -and ($pj.Attributes -band [IO.FileAttributes]::ReparsePoint) -and @($pj.Target)[0]) { $linkTarget = ([string]@($pj.Target)[0]).TrimEnd('\') }
}
if (-not $Source -or (& $nameOf $Source)) {
    $Source = if ($linkTarget) { $linkTarget } else { $discDir }
    # Setup was stopped (closed, a crash, a power cut) before the game was copied in whole: it goes on with the copy the
    # player chose then, never with half a game
    $had = Get-OwnCopy $root; $before = Read-SetupPick $root
    if ($before -and -not $DiscKey) { $DiscKey = $before.DiscKey }
    if ($before -and -not $Rap) { $Rap = $before.Rap }
    if ($had -ne "whole" -and $before) { $Source = $before.Source; "  Setup was stopped before it was done: it goes on with the game you chose, $Source" }
    elseif ($had -eq "part") {
        throw ("the copy of your game in the port's folder is not whole: Setup was stopped before it was done, and the game you chose then is not where it was. " +
               "Choose your game again (its folder, .iso or .pkg). What was copied already is kept")
    }
}
if ((Test-Path -LiteralPath $Source -PathType Container)) { $Source = (Resolve-Path -LiteralPath $Source).ProviderPath.TrimEnd('\') }   # (ProviderPath: .Path of a \\server\folder is no path a program can open)
elseif (Test-Path -LiteralPath $Source -PathType Leaf) { $Source = (Resolve-Path -LiteralPath $Source).ProviderPath }
if ($Rpcs3) {
    if (Test-Path -LiteralPath (Join-Path $Rpcs3 "rpcs3.exe")) { $Rpcs3 = (Resolve-Path -LiteralPath $Rpcs3).ProviderPath.TrimEnd('\') }
    else { "  note: no rpcs3.exe in ${Rpcs3}: RPCS3 is not used"; $Rpcs3 = "" }
}
$src = Get-GameSource $Source $Rpcs3
if ($src.Kind -eq "folder" -and $src.Folder) { $Source = $src.Folder }
# no RPCS3 named, and the digital game chosen lies in one: its license is there too
# (tools\recomplauncher.ps1, which sets PORT_BUILD_CACHE=0, has looked for it already: no -Rpcs3 from there means none, or --no-rpcs3)
if (-not $Rpcs3 -and $env:PORT_SETUP_NO_RPCS3 -ne "1" -and $env:PORT_BUILD_CACHE -ne "0") {
    $Rpcs3 = [string](Get-Rpcs3OfGame $Source)
    if ($Rpcs3) { "  RPCS3: your game is in its folder ($Rpcs3): its license, update and firmware are used where they are there" }
}
# (GitHub #89) Is an old link the game this run works with? Not when its folder is gone (it was inside an RPCS3
# folder that was removed since, or on a drive that is not there) and the player chose another copy now.
$linkIsSource = $false
if ($isLink -and $linkTarget -and $Source -and (Test-Path -LiteralPath $linkTarget -PathType Container)) {
    $st = ([string]$Source).TrimEnd('\')
    $linkIsSource = ($st -ieq $linkTarget) -or $st.StartsWith($linkTarget + '\', [StringComparison]::OrdinalIgnoreCase)
}
# A link whose folder is not there any more (an install of v0.5.x linked RPCS3's folders): the link itself is
# removed, never a folder; what it stood for is then got the normal way. Says so in one line.
function Remove-DeadLink([string]$Link, [string]$What) {
    $i = Get-Item -LiteralPath $Link -Force -ErrorAction SilentlyContinue
    if (-not $i -or -not ($i.Attributes -band [IO.FileAttributes]::ReparsePoint)) { return }
    $t = [string]@($i.Target)[0]
    if ($t -and (Test-Path -LiteralPath $t)) { return }
    Remove-Junction $Link
    "  note: $What was a link to $(if ($t) { $t } else { 'a folder' }), which is not there any more (RPCS3 removed?): skipped, the link is removed"
}
if (-not $Rap -and $src.Title -like "NP*") {
    $cid0 = if ($src.ContentId) { $src.ContentId } elseif ($src.Sfo) { [string]$src.Sfo["CONTENT_ID"] } else { "" }
    $near = Find-RapNear $Source $cid0
    if ($near) { $Rap = $near; "  your license: $(Split-Path -Leaf $near), next to your game" }
}

Step 1 "checking"
# (GitHub #156) the game still open from this folder holds its engine files, so the compile cannot replace them
# (WinError 32 at the end of a 20-minute build); say so now instead
$running = @(Get-Process Infamous2Recomp -ErrorAction SilentlyContinue |
             Where-Object { $_.Path -and $_.Path.StartsWith($root, [StringComparison]::OrdinalIgnoreCase) })
if ($running.Count) { throw "the game is still open from this folder (Infamous2Recomp.exe): close it, then press Try again" }
foreach ($sub in @(@("engine", "CMakeLists.txt"), @("base", "infamous2-lle\CMakeLists.txt"))) {
    if (-not (Test-Path -LiteralPath (Join-Path (Join-Path $root $sub[0]) $sub[1]))) {
        throw "$($sub[0])\$($sub[1]) is missing: download the port again (or 'git clone')"
    }
    "  $($sub[0]): ok"
}
# Files of an earlier version this one has not (Setup.exe's update and a zip unpacked over the folder delete nothing
# outside engine\ and base\): tools\after_update.py, in step 2, once the port's Python is there.
"  your game: $Source ($($src.Kind)$(if ($src.Layout) { ', ' + $src.Layout })$(if ($src.Title) { ', ' + $src.Title }))"
$rows = Get-SetupChecks -Disc $Source -Rpcs3 $Rpcs3 -DiscKey $DiscKey -Rap $Rap
foreach ($r in $rows) { "  {0,-5} {1}: {2}" -f $(if ($r.Ok -eq $true) { "ok" } elseif ($r.Ok -eq $false) { "MISS" } else { "note" }), $r.Name, $r.Detail }
"  time: $(($rows | Where-Object { $_.Name -eq 'Time' }).Detail)"   # ("inFAMOUS 2.exe" shows it)
$miss = @($rows | Where-Object { $_.Ok -eq $false })
if ($miss | Where-Object { $_.Name -eq "Disc key" }) { "  needs: disc-key" }
if ($miss | Where-Object { $_.Name -eq "License (.rap)" }) { "  needs: rap $($src.ContentId)" }
if ($miss) { throw "fix the MISS items first: $(($miss | ForEach-Object { $_.Name + ': ' + $_.Detail }) -join '; ')" }
$title = $src.Title
$isPsn = $title -like "NP*"
# config.local.json keeps no path of this PC (the folder may be moved or copied): an "rpcs3" an older Setup wrote goes
$cfgPath = Join-Path $root "config.local.json"
if ((Test-Path -LiteralPath $cfgPath) -and -not (Test-Path -LiteralPath (Join-Path $root "PLAN.md"))) {
    try {
        $cfg = [ordered]@{}
        (Get-Content -LiteralPath $cfgPath -Raw | ConvertFrom-Json).psobject.Properties | ForEach-Object { $cfg[$_.Name] = $_.Value }
        $abs = @($cfg.Keys | Where-Object { $_ -ne "decryptor" -and $cfg[$_] -is [string] -and [IO.Path]::IsPathRooted([string]$cfg[$_]) })
        if ($abs.Count) {
            foreach ($k in $abs) { $cfg.Remove($k) }
            if ($cfg.Count) { [IO.File]::WriteAllText($cfgPath, ($cfg | ConvertTo-Json)) } else { Remove-Item -LiteralPath $cfgPath -Force }
            "  config.local.json: no paths of this PC kept ($($abs -join ', '))"
        }
    } catch { "  note: config.local.json could not be read ($_)" }
}
if ($Rpcs3) { $env:PORT_RPCS3 = $Rpcs3 }   # for this build only (tools\rebuild_win.py, tools\decrypt.ps1)

Step 2 "the port's tools: the prebuilt engine, clang + lld and Python (about 110 MB, nothing is installed)"
Remove-OldBuildTools
Install-SlimTools python, pycrypto
$py = (Get-SlimPaths).Python
$crypto = Test-Path -LiteralPath (Join-Path (Get-SlimDir python) "Lib\site-packages\Crypto")
"  Python: $py$(if ($crypto) { ' (with pycryptodome)' } else { ' (no pycryptodome: unpacking Sony''s files takes a few minutes longer)' })"
# After an update (Setup.exe on this folder, F2 > Update, RecompLauncher): what an older version left that would change
# how this one builds or plays -- port files it no longer has, the old training's profiles, test lines in settings.ini
# that a later version made pointless -- cleaned or taken out, once, each said in one line (tools\after_update.py).
# The player's saves, chosen settings, game copy, HD pack, mods and input.toml stay. Never a reason to stop.
$eap = $ErrorActionPreference; $ErrorActionPreference = "Continue"
# (GitHub #58) RPCS3's folder too: it looks there for inFAMOUS 1's trophies ("Continue your story")
$auArgs = @("--root", $root); if ($Rpcs3) { $auArgs += @("--rpcs3", $Rpcs3) }
try { & $py -I (Join-Path $PSScriptRoot "after_update.py") @auArgs 2>&1 | ForEach-Object { "$_" } }
catch { "  after-update: note: not run ($_)" } finally { $ErrorActionPreference = $eap }

# your game's files: everything that can stop the copy before it starts, then the copy, beside all that follows
# links an older Setup made into an RPCS3 that is gone now (GitHub #89): removed before anything is put there
foreach ($dl in @(@("dev_hdd0", "game\dev_hdd0"), @("dev_flash", "game\dev_flash"))) { Remove-DeadLink (Join-Path $game $dl[0]) $dl[1] }
foreach ($dl in @(Get-ChildItem -LiteralPath (Join-Path $game "dev_hdd0\game") -Directory -Force -ErrorAction SilentlyContinue)) { Remove-DeadLink $dl.FullName "game\dev_hdd0\game\$($dl.Name)" }
New-Item -ItemType Directory -Force (Join-Path $game "dev_hdd0\game"), (Join-Path $game "gamedata") | Out-Null
$keepMark = Join-Path $root "work\setup-keep-link"
$ps3tool = Join-Path $PSScriptRoot "ps3tool.py"
# tools\ps3tool.py first (a release zip comes without it: from GitHub): game_source.py needs it for a .pkg
$eap = $ErrorActionPreference; $ErrorActionPreference = "Continue"
$toolWhy = ""
try { & $py -I (Join-Path $PSScriptRoot "sony_files.py") ps3tool --root $root 2>&1 | ForEach-Object { $s = "$_"; if ($s -match 'from GitHub \((.+)\)\s*$') { $toolWhy = $Matches[1] -replace '^<urlopen error (.*)>$', '$1' }; "  $s" } } finally { $ErrorActionPreference = $eap }
# not there, and nothing else can do its work (the game's code unlocked already, RPCS3, the player's own decryptor): said
# now, before 9 GB are copied
if (-not (Test-Path -LiteralPath $ps3tool) -and -not (Test-Path -LiteralPath (Join-Path $root "eboot\EBOOT_upd104.elf")) -and -not $Rpcs3) {
    $ownTool = $false
    try { . (Join-Path $PSScriptRoot "decrypt.ps1"); $ownTool = [bool](Get-DecryptorTemplate) } catch {}
    if (-not $ownTool) {
        throw ("one small file is missing: tools\ps3tool.py, which unpacks and decrypts your game's files. Setup gets it from the port's " +
               "GitHub page, and GitHub could not be reached$(if ($toolWhy) { " ($toolWhy)" }). Check your internet connection (and any VPN, firewall or web filter), " +
               "then press Try again. Or get the file with your browser from https://github.com/SamiEnazi/infamous2-port/blob/main/tools/ps3tool.py (its button " +
               "'Download raw file'), put it into the port's folder tools, and press Try again.")
    }
}
# Before anything large is copied: can this ps3tool do what this pick needs (tools\setup_common.ps1 Get-Ps3ToolModes)?
# An encrypted disc image needs its "iso" mode, a PSN copy its license lookup ("psn-rap": tools\game_source.py modes),
# or RPCS3 holding the license. Both are there in the current ps3tool; an older one stops here with what to do. A
# file it can't use is never asked for, and nothing is copied for a game that can't be unlocked afterwards.
if (($src.Kind -eq "iso" -and $src.Encrypted) -or ($isPsn -and -not (Test-Path -LiteralPath (Join-Path $root "eboot\EBOOT_upd104.elf")))) {
    $modes = Get-Ps3ToolModes
    if ($null -eq $modes) { $modes = @() }
    if ($modes -notcontains $(if ($src.Kind -eq "iso") { "iso" } else { "psn-rap" }) -and (Test-Path -LiteralPath $ps3tool)) {
        # an older one, left there by a zip unpacked over an old folder: the newest from GitHub takes its place (offline: it stays)
        "  the ps3tool in this folder is an older one: getting the newest"
        Move-Item -LiteralPath $ps3tool "$ps3tool.old" -Force
        $eap = $ErrorActionPreference; $ErrorActionPreference = "Continue"
        try { & $py -I (Join-Path $PSScriptRoot "sony_files.py") ps3tool --root $root 2>&1 | ForEach-Object { "  $_" } } finally {
            $ErrorActionPreference = $eap
            if (Test-Path -LiteralPath $ps3tool) { Remove-Item -LiteralPath "$ps3tool.old" -Force } else { Move-Item -LiteralPath "$ps3tool.old" $ps3tool -Force }
        }
        $modes = Get-Ps3ToolModes
        if ($null -eq $modes) { $modes = @() }
    }
    "  this ps3tool offers: $(if ($modes.Count) { $modes -join ', ' } else { '(nothing it could say)' })"
    if ($src.Kind -eq "iso" -and $src.Encrypted) {
        if ($modes -notcontains "iso") { throw $script:IsoCant }
        # (no key given: ps3tool looks beside the image and inside it first; "needs: disc-key" only when it finds none)
    }
    if ($isPsn) {
        $ownTool = $false
        try { . (Join-Path $PSScriptRoot "decrypt.ps1"); $ownTool = [bool](Get-DecryptorTemplate) } catch {}
        $cidP = if ($src.ContentId) { $src.ContentId } elseif ($src.Sfo) { [string]$src.Sfo["CONTENT_ID"] } else { "" }
        $licRp = if ($Rpcs3 -and $cidP) { Find-DigitalLicense $Rpcs3 $cidP } else { $null }
        $licOwn = $cidP -and (Test-Path -LiteralPath (Join-Path $game "gamedata\dev_hdd0\home\00000001\exdata\$cidP.rap"))
        if ($ownTool) { "  your PSN copy: unlocked by your own decryptor (config.local.json)" }
        elseif ($modes -contains "psn-rap") {
            # (a .rap beside the game is found by Find-RapNear above; RPCS3's exdata by ps3tool itself)
            if (-not $Rap -and -not $licOwn -and -not $licRp) { "  needs: rap $cidP"; throw "the PSN version's code is unlocked with your license for it: Setup needs your $cidP.rap file" }
        }
        elseif ($licRp) { "  your PSN copy: unlocked through RPCS3, which holds your license ($(Split-Path -Leaf $licRp)); the ps3tool in this folder is an older one that can't use a license file" }
        else { throw (Get-PsnCant $title) }
    }
}
if ($isLink -and -not $linkIsSource) {
    # (GitHub #89) the link is not the game chosen now: it is removed (never the folder it pointed to) and the chosen
    # game is copied in below, as on a first install. Keeping it left game\disc without a game.
    "  note: game\disc was a link to $(if ($linkTarget) { $linkTarget } else { 'a folder' }), $(if ($linkTarget -and (Test-Path -LiteralPath $linkTarget)) { 'not the game chosen now' } else { 'which is not there any more (RPCS3 removed?)' }): the link is removed and your game is copied into the port's folder"
    Remove-Junction $discDir
    $psnFrame = Join-Path $game "psn"
    if (Test-Path -LiteralPath $psnFrame) { Remove-Junction (Join-Path $psnFrame "PS3_GAME"); Remove-Item -LiteralPath $psnFrame -Force -Recurse -ErrorAction SilentlyContinue }
    Remove-Item -LiteralPath $keepMark -Force -ErrorAction SilentlyContinue
    $isLink = $false
}
if ($isLink) {
    # an install of v0.5.x: game\disc is a link to the player's game folder
    $keep = $KeepGameLink -or (Test-Path -LiteralPath $keepMark)
    if (-not $keep) {
        $gb = 0
        try { $gb = [math]::Round(((Get-ChildItem -LiteralPath $Source -Recurse -File -Force -ErrorAction Stop | Measure-Object Length -Sum).Sum) / 1GB, 1) } catch {}
        $yes = $true
        if (-not $NoAsk -and $env:PORT_SETUP_NO_ASK -ne "1" -and [Environment]::UserInteractive) {
            try {
                Add-Type -AssemblyName System.Windows.Forms
                $owner = New-Object System.Windows.Forms.Form
                $owner.TopMost = $true; $owner.ShowInTaskbar = $false; $owner.StartPosition = "CenterScreen"; $owner.Size = New-Object System.Drawing.Size(1, 1)
                $owner.Show(); $owner.Hide()
                $ans = [System.Windows.Forms.MessageBox]::Show($owner,
                    ("From this version on, the port keeps its own copy of your game, so its folder can be moved or copied to another " +
                     "drive or PC and still play.`n`nCopy your game folder ($gb GB) into the port's folder now?`n`n$Source`n`nYour folder is not changed. " +
                     "No: the port keeps using it where it is (and asks no more)."),
                    "inFAMOUS 2 PC port - Setup", [System.Windows.Forms.MessageBoxButtons]::YesNo, [System.Windows.Forms.MessageBoxIcon]::Question)
                $owner.Dispose()
                $yes = $ans -eq [System.Windows.Forms.DialogResult]::Yes
            } catch { $yes = $true }
        }
        if (-not $yes) {
            New-Item -ItemType Directory -Force (Split-Path -Parent $keepMark) | Out-Null
            Set-Content -LiteralPath $keepMark -Value "The player kept game\disc as a link to his game folder ($(Get-Date -Format s))"
            $keep = $true
        }
    }
    if ($keep) { "  your game: game\disc stays a link to $Source (the port's folder needs it there: delete work\setup-keep-link and run Setup to copy it in)" }
    else {
        "  your game: game\disc was a link to $Source; copying it in ($gb GB), your folder stays as it is"
        Remove-Junction $discDir
        $psnFrame = Join-Path $game "psn"
        if (Test-Path -LiteralPath $psnFrame) { Remove-Junction (Join-Path $psnFrame "PS3_GAME"); Remove-Item -LiteralPath $psnFrame -Force -Recurse -ErrorAction SilentlyContinue }
    }
}
$hdd = Get-Rpcs3Dir $Rpcs3 "dev_hdd0" "game\$title\PARAM.SFO"
# The game copies 2.4 GB of its files to the HDD on its first boot (<title>_INSTALL). The port reads them from its own copy
# of the game instead (engine: runtime\ppu\ppu_fs_install.h), so nothing is copied, except when that can't be: the game's
# folder stays elsewhere as a link (on another drive the game still installs itself), or its archives are unpacked.
# Then RPCS3's copy is taken if there is one.
$instDst = Join-Path $game "dev_hdd0\game\${title}_INSTALL"
$inst = if ($hdd) { Join-Path $hdd "game\${title}_INSTALL" } else { $null }
if ($inst -and -not (Test-Path -LiteralPath $inst)) { $inst = $null }
$packed = $true
if (Test-Path -LiteralPath $Source -PathType Container) {
    $packed = @("PS3_GAME\USRDIR", "USRDIR", ".") | Where-Object { Test-Path -LiteralPath (Join-Path $Source "$_\cache\psarc\install2\infamous2.psarc_s") }
}
if ($packed -and -not ($isLink -and $keep)) {
    if ($inst -or -not (Test-Path -LiteralPath $instDst)) { "  the game's HDD install (2.4 GB): not needed, its files are read from the port's copy of your game" }
    $inst = $null
}
$copying = -not ($isLink -and $keep)
$pickFile = Join-Path $root "work\setup-source.txt"
if ($copying) {
    if (-not (& $nameOf $Source)) {   # (for the next start, should this one be stopped: Read-SetupPick)
        New-Item -ItemType Directory -Force (Split-Path -Parent $pickFile) | Out-Null
        # (paths only: a disc key given as digits is not written down)
        $keyAt = if ($DiscKey -and (Test-Path -LiteralPath $DiscKey -PathType Leaf)) { $DiscKey } else { "" }
        [IO.File]::WriteAllLines($pickFile, [string[]]@($Source, $keyAt, $Rap))
    }
    $gsArgs = @("-I", "-X", "utf8", (Join-Path $PSScriptRoot "game_source.py"), "import", $Source, "--game", $game, "--ps3tool", $ps3tool, "--python", $py)
    if ($DiscKey) { $gsArgs += @("--disc-key", $DiscKey) }
    if ($Rap) { $gsArgs += @("--rap", $Rap) }
    if ($inst) { $gsArgs += @("--install-from", $inst, "--install-to", $instDst) }
    Start-GameCopy $py ($gsArgs + "--side")
    # the port's own copy (an update): looked through in a moment, and nothing else touches it meanwhile
    if (& $nameOf $Source) { Wait-GameCopy }
}
Install-SlimTools toolchain, engine
$slim = Get-SlimPaths
"  engine: $($slim.Engine)"
"  clang + lld: $($slim.Llvm)"

Step 3 "the game's update and the PS3 firmware files (from RPCS3 when it has them, else from Sony's servers)"
Update-GameCopy
# The update and the firmware files: the port's own copies (an earlier Setup), else RPCS3's, else Sony's servers.
$updDst = Join-Path $game "dev_hdd0\game\$title"
$flashDst = Join-Path $game "dev_flash"
function Test-Update([string]$Dir) {
    $sfo = Join-Path $Dir "PARAM.SFO"
    if (-not (Test-Path -LiteralPath $sfo) -or -not (Test-Path -LiteralPath (Join-Path $Dir "USRDIR\EBOOT.BIN"))) { return $false }
    $v = (Read-Sfo $sfo)["APP_VER"]
    $v -eq "01.04" -or ($isPsn -and $v -eq "01.03")
}
function Test-Firmware([string]$Flash) {
    $Flash -and -not (@("liblv2", "libsysmodule", "libsre") | Where-Object { -not (Test-Path -LiteralPath (Join-Path $Flash "sys\external\$_.sprx")) })
}
$sony = @()
$rpUpd = if ($hdd) { Join-Path $hdd "game\$title" } else { $null }
$updFrom = $updDst   # where the program to translate is read from
if ($isPsn) {
    # the PSN copy is its own update (01.03): game_source.py makes game\dev_hdd0\game\<ID> from it at its end. Until
    # then the chosen folder has the same files; out of a package they come with the copy. An old link install: its
    # folder, copied
    if ($copying) {
        $own = if ($src.Kind -eq "folder") { Get-GameRoot $Source } else { $null }
        if ($own -and (Test-Update $own)) { $updFrom = $own }
        else { "  the program to translate is in your package: waiting until it is unpacked"; Wait-GameCopy }
    }
    elseif (-not (Test-Update $updDst) -and (Test-Update $Source)) { Copy-Tree $Source $updDst "your PSN copy's own folder as the game's update" }
    if (-not (Test-Update $updFrom)) { throw "the PSN copy is not version 01.03 (the port needs the PSN version's last update)" }
    "  the PSN copy's update: the game's own folder (game\dev_hdd0\game\$title)"
}
elseif (Test-Update $updDst) { "  the 1.04 update: already in game\dev_hdd0\game\$title" }
elseif ($rpUpd -and (Test-Update $rpUpd)) { Copy-Tree $rpUpd $updDst "the 1.04 update from RPCS3 (0.2 GB)" }
else { $sony += "update" }
if (Test-Firmware $flashDst) { "  the PS3 firmware files: already in game\dev_flash" }
elseif ($Rpcs3 -and (Test-Firmware (Get-Rpcs3Dir $Rpcs3 "dev_flash")) -and ((Get-FirmwareVersion (Get-Rpcs3Dir $Rpcs3 "dev_flash")) -in @($null, "4.93"))) {
    # (RPCS3's firmware only when it is the 4.93 the port is made with, or does not say: another version comes from Sony)
    # only the three modules the build translates, as from Sony (the game itself opens nothing else in dev_flash)
    $rf = Get-Rpcs3Dir $Rpcs3 "dev_flash"
    New-Item -ItemType Directory -Force (Join-Path $flashDst "sys\external") | Out-Null
    foreach ($m in "liblv2", "libsysmodule", "libsre") { Copy-Item -LiteralPath (Join-Path $rf "sys\external\$m.sprx") -Destination (Join-Path $flashDst "sys\external\$m.sprx") -Force }
    "  the PS3 firmware modules: copied from RPCS3 ($rf)"
}
else { $sony += "firmware" }
if ($sony.Count) {
    "  from Sony's servers: $($sony -join ' and ') (RPCS3 $(if ($Rpcs3) { 'does not have them' } else { 'is not used' }))"
    $what = if ($sony.Count -eq 2) { "all" } else { $sony[0] }
    $sArgs = @("-I", "-X", "utf8", (Join-Path $PSScriptRoot "sony_files.py"), $what, "--root", $root, "--title", $title)
    # PORT_SONY_DOWNLOADS=<folder>: Sony's files are looked for there first and kept there (tests, offline installs)
    if ($env:PORT_SONY_DOWNLOADS) { $sArgs += @("--downloads", $env:PORT_SONY_DOWNLOADS, "--keep-downloads") }
    $why = $null
    Invoke-Program $py $sArgs | ForEach-Object { $s = "$_"; if ($s -match '^\s*error:\s*(.+)$') { $why = $Matches[1].Trim() }; "  $s" }
    if ($script:ProgramExit) {
        throw ("getting the game's $($sony -join ' and ') from Sony's servers failed: $why. Check your internet connection and run " +
               "Setup again: it goes on where it stopped. (Only if Sony's servers can't be reached from your network at all: " +
               "an RPCS3 on this PC that has the game's 1.04 update and firmware 4.93 installed works too, Setup copies them from it.)")
    }
}
Step 4 "decrypting the game's 1.04 EBOOT (tools\ps3tool.py, else RPCS3, or your own decryptor: tools\decrypt.ps1)"
Update-GameCopy
$eb = Join-Path $root "eboot"
New-Item -ItemType Directory -Force $eb | Out-Null
$elf = Join-Path $eb "EBOOT_upd104.elf"
if (-not (Test-Path -LiteralPath $elf)) {
    . (Join-Path $PSScriptRoot "decrypt.ps1")
    $script:DecryptorTemplate = Get-DecryptorTemplate
    $bin = Join-Path $eb "EBOOT_upd104.BIN"
    Copy-Item -LiteralPath (Join-Path $updFrom "USRDIR\EBOOT.BIN") -Destination $bin -Force
    # the content ID the EBOOT's license is named after: the EBOOT's own (its NPD header), else PARAM.SFO's. (GitHub
    # #173 #175: the PSN copy's PARAM.SFO had no CONTENT_ID, the license was copied as ".rap" and ps3tool never saw it)
    $cid = if ($isPsn) { Get-NpdContentId $bin } else { "" }
    if ($isPsn -and -not $cid) { $cid = [string](Read-Sfo (Join-Path $updFrom "PARAM.SFO"))["CONTENT_ID"] }
    $ex = Join-Path $game "gamedata\dev_hdd0\home\00000001\exdata"
    if ($isPsn -and $Rap) {
        # the player's license, kept where a PS3 (and RPCS3) keeps it: copied as a file under its own name (it may be
        # named for another code of the same game; ps3tool tries it first and keeps it only if it unlocks the EBOOT)
        New-Item -ItemType Directory -Force $ex | Out-Null
        $keep = Join-Path $ex (Split-Path -Leaf $Rap)
        if (-not (Test-Path -LiteralPath $keep) -or -not (Get-Item -LiteralPath $keep).FullName.Equals((Get-Item -LiteralPath $Rap).FullName, [StringComparison]::OrdinalIgnoreCase)) {
            Copy-Item -LiteralPath $Rap -Destination $keep -Force
        }
        $script:Ps3ToolRap = $keep
    } elseif ($isPsn -and $cid) {
        $own = Join-Path $ex "$cid.rap"
        if (Test-Path -LiteralPath $own) { $script:Ps3ToolRap = $own }
    }
    if ($isPsn) {
        # every folder that may hold the license, for ps3tool to try each .rap in: the port's own exdata, then
        # RPCS3's (wherever its dev_hdd0 is: vfs.yml), where File > Install Packages/Raps/Edats puts them, and the
        # folder of the game the player chose (a .rap kept beside it, whatever its name)
        $near = if ($Source -and (Test-Path -LiteralPath $Source -PathType Container)) { @($Source, (Split-Path -Parent $Source)) } elseif ($Source) { @(Split-Path -Parent $Source) } else { @() }
        $env:PS3_RAP_DIR = (@($ex) + @(Get-Rpcs3Exdata $Rpcs3) + @($near | Where-Object { $_ })) -join ';'
        if ($Rpcs3) { $env:PS3_RPCS3_DIR = $Rpcs3 }
    }
    $firstDefault = @(Get-DefaultDecryptors) | Select-Object -First 1
    $usesRpcs3 = if ($script:DecryptorTemplate) { $script:DecryptorTemplate -match "rpcs3" } else { $null -ne $firstDefault -and $firstDefault -eq "" }
    if ($usesRpcs3 -and (Get-Process rpcs3 -ErrorAction SilentlyContinue)) { throw "close RPCS3 first (it decrypts one file per start)" }
    # (under another name until it is whole: a stop half-way leaves no half program that the next start would take)
    $elfNew = Join-Path $eb "EBOOT_upd104.new.elf"
    try { Invoke-Decryptor -InPath $bin -OutPath $elfNew; Move-Item -LiteralPath $elfNew -Destination $elf -Force }
    catch {
        if ($isPsn) {
            # a PSN EBOOT (NPDRM) is unlocked only with the player's own license for it (GitHub #40 #173 #175)
            if (-not $Rap) { "  needs: rap $cid" }
            $file = if ($cid) { "the file $cid.rap" } else { "its .rap file" }
            $where = if ($Rpcs3) { "$Rpcs3\dev_hdd0\home\00000001\exdata" } else { "RPCS3's folder, in dev_hdd0\home\00000001\exdata" }
            throw ("your PSN copy's EBOOT could not be unlocked: it needs your license for this game, $file. " +
                   $(if ($Rap) { "The .rap you chose ($(Split-Path -Leaf $Rap)) does not unlock it, and neither does any other .rap Setup found. " } else { "" }) +
                   "RPCS3 keeps its licenses in ${where}: if the game starts in RPCS3, the right file is there; choose it with Try again. " +
                   "(Details: $($_.Exception.Message.Trim()))")
        }
        throw "decrypting the game's EBOOT failed: $($_.Exception.Message)"
    }
}
"  $elf"

Step 5 "the build's Python"
"  ready: $py (the embeddable Python, from step 2)"
Step 6 "SDL3, Vulkan headers and glslang"
"  not needed: the engine comes prebuilt (tools-cache\slim\engine)"

Step 7 "the shortcut's icon"
"  later: from your copy's ICON0.PNG, when your game's files are all here"
Update-GameCopy

# The player's build: the lift and the game module with the slim tools only (no MSVC, CMake or Ninja); the engine is
# the release's (copied beside the module). With the build files of an earlier build (an update): a translation step
# whose inputs did not change is skipped, and only what changed is compiled again (tools\rebuild_win.py PORT_LIFT_REUSE).
$env:PORT_LIFT_REUSE = "1"
$env:PORT_ENGINE_EXE = $slim.Engine
$env:PORT_LLVM = $slim.Llvm
$env:PORT_PYTHON = $py
# (specs) compile jobs from the cores and the free memory Windows reports (Get-BuildJobs); -Jobs / PORT_JOBS override
# PORT_JOBS set by the player (a cooler, slower build; GitHub #139) counts for the translation too, which else takes every thread
if (-not $env:PORT_LIFT_JOBS) { if ($Jobs -gt 0) { $env:PORT_LIFT_JOBS = "$Jobs" } elseif ($env:PORT_JOBS) { $env:PORT_LIFT_JOBS = $env:PORT_JOBS } }
# started again after a step that stood still (tools\run_steps.ps1): half of the threads, which needs half of the memory
if (-not $env:PORT_LIFT_JOBS -and $env:PORT_SETUP_AGAIN) { $env:PORT_LIFT_JOBS = "$([Math]::Max(1, [int][Math]::Floor([Environment]::ProcessorCount / 2)))" }
$bj = Get-BuildJobs $Jobs
$env:PORT_JOBS = [string]$bj.Jobs
"  build jobs: $($bj.Why)"
foreach ($k in "PORT_TK", "PORT_DIR", "PORT_BUILD", "PORT_ENGINE_BUILD", "PORT_ENGINE_PGO", "PORT_PGO") { Remove-Item "env:$k" -ErrorAction SilentlyContinue }
$playerSteps = "inputs,port,firmware,ppu,spu,jobs,compile"
$exe = Join-Path $root "work\port\build\Infamous2Recomp.exe"
$dll = Join-Path $root "work\port\build\Infamous2Game.dll"
# the game module in a folder: the default (x86-64-v3) one or, on a processor without AVX2, the v2 one (tools\build_module.py --isa)
function Test-Module([string]$Dir) { (Test-Path -LiteralPath (Join-Path $Dir "Infamous2Game.dll")) -or (Test-Path -LiteralPath (Join-Path $Dir "Infamous2Game_v2.dll")) }
# why the build stopped: what its last lines mean, else its own last word
$script:buildTail = New-Object System.Collections.Generic.Queue[string]; $script:buildPart = ""
function Show-Build { process { if ("$_" -match '^\[(\w+)\]$') { $script:buildPart = $Matches[1] }; $script:buildTail.Enqueue("$_"); if ($script:buildTail.Count -gt 150) { [void]$script:buildTail.Dequeue() }; "    $_" } }
function Get-BuildStop {
    $t = @($script:buildTail)
    $why = Get-PlainWhy $t
    if (-not $why) {
        $own = @($t | Where-Object { $_ -match '^\s*FAILED: (.+)$' } | ForEach-Object { ($_ -replace '^\s*FAILED: ', '').Trim() }) | Select-Object -Last 1
        $why = "translating or compiling the game did not work$(if ($own) { " ($own)" })"
    }
    "$why. $($script:SetupHelp), or ask on the port's GitHub page and add $(Get-SetupLogName) and the newest file in work\logs"
}
$rebuild = Join-Path $PSScriptRoot "rebuild_win.py"
if (-not $trainPgo) {
    # the release's module profile (text, beside the engine) -> work\pgo-setup\release-<sha>.profdata, the form clang
    # reads; a new name for new counts, so a changed profile compiles the module again
    $mp = Join-Path (Split-Path -Parent $slim.Engine) "Infamous2Game.proftext"
    $usePgo = $null; $why = $null
    if ($env:PORT_SHIPPED_PGO -eq "0") { $why = "PORT_SHIPPED_PGO=0" }
    elseif (-not (Test-Path -LiteralPath $mp)) { $why = "this release's engine has no module profile" }
    elseif (-not $slim.Profdata) { $why = "the port's clang has no llvm-profdata.exe" }
    else {
        $pdir = Join-Path $root "work\pgo-setup"
        $pd = Join-Path $pdir ("release-{0}.profdata" -f (Get-FileHash -LiteralPath $mp -Algorithm SHA256).Hash.Substring(0, 12))
        if (-not (Test-Path -LiteralPath $pd)) {
            Invoke-Native { & $py -I (Join-Path $PSScriptRoot "module_profile.py") prepare --text $mp --out $pd --llvm-profdata $slim.Profdata }
            if ($LASTEXITCODE -or -not (Test-Path -LiteralPath $pd)) { $why = "its module profile could not be read"; Remove-Item -LiteralPath $pd -ErrorAction SilentlyContinue }
        }
        if (-not $why) {
            $usePgo = "use:$pd"
            Get-ChildItem -LiteralPath $pdir -Filter "release-*.profdata" -File -ErrorAction SilentlyContinue |
                Where-Object { $_.FullName -ne $pd } | Remove-Item -Force -ErrorAction SilentlyContinue
        }
    }
    Step 8 "translating the game and compiling it (the long part)"
    "  compile log: work\logs\module.log"
    if ($usePgo) { $env:PORT_PGO = $usePgo }
    try { Invoke-Program $py @("-I", "-X", "utf8", $rebuild, "--only", $playerSteps) | Show-Build; $rc = $script:ProgramExit }
    finally { Remove-Item env:PORT_PGO -ErrorAction SilentlyContinue }
    if ($rc -and $usePgo -and $script:buildPart -eq "compile") {   # PGO never makes Setup fail
        "  note: compiling with the release's module profile did not work: compiling the game the normal way"
        $why = "the compile with it failed (work\logs\module.log)"; $usePgo = $null
        Invoke-Program $py @("-I", "-X", "utf8", $rebuild, "--only", "compile") | Show-Build; $rc = $script:ProgramExit
    }
    if ($rc) {
        if ("$($script:buildTail)" -match 'is not the v1\.04 code' -and (Test-Path -LiteralPath (Join-Path $updFrom "USRDIR\EBOOT.BIN"))) {
            Remove-Item -LiteralPath $elf -Force   # (made again from the update at the next try, instead of stopping here for ever)
            throw "the game's decrypted program was damaged or of another version. $($script:SetupHelp), or ask on the port's GitHub page and add $(Get-SetupLogName)"
        }
        throw (Get-BuildStop)
    }
    if ($usePgo) { "  pgo: used (the release's profile, trained once on the port's PC; nothing ran here)" }
    else { "  pgo: not used: $why" }
} else {
    Wait-GameCopy   # (the training plays the game)
    # rebuild_win.py with PORT_PGO / PORT_BUILD set for this one call; its lines go on to Setup and into $script:rbOut
    function Invoke-Rebuild([string[]]$RbArgs, [string]$PgoMode, [string]$BuildDir) {
        $keep = @{ PORT_PGO = $env:PORT_PGO; PORT_BUILD = $env:PORT_BUILD }
        $script:rbOut = @(); $script:rbRc = 1
        try {
            if ($PgoMode) { $env:PORT_PGO = $PgoMode } else { Remove-Item env:PORT_PGO -ErrorAction SilentlyContinue }
            if ($BuildDir) { $env:PORT_BUILD = $BuildDir } else { Remove-Item env:PORT_BUILD -ErrorAction SilentlyContinue }
            Invoke-Native { & $py -I -X utf8 $rebuild @RbArgs } | ForEach-Object { $script:rbOut += $_; $_ }
            $script:rbRc = $LASTEXITCODE
        } finally {
            foreach ($k in @($keep.Keys)) {
                if ($null -ne $keep[$k]) { Set-Item "env:$k" $keep[$k] } else { Remove-Item "env:$k" -ErrorAction SilentlyContinue }
            }
        }
    }
    $llvmProf = $slim.Profdata
    function Test-Profile([string]$Path) {   # this LLVM reads it
        $eap = $ErrorActionPreference; $ErrorActionPreference = "Continue"
        try { & $llvmProf show $Path 2>&1 | Out-Null; $ok = ($LASTEXITCODE -eq 0) } catch { $ok = $false } finally { $ErrorActionPreference = $eap }
        $ok
    }
    $train = Join-Path $root "work\port\build-train"
    $trainExe = Join-Path $train "Infamous2Recomp.exe"
    $pgoDir = Join-Path $root "work\pgo-setup"
    # tests (tools\setup_exe\README.md): PORT_PGO_TEST=fail:llvm | fail:trainbuild | fail:compile | stale | stopafter:<s>,
    # PORT_PGO_KEEP_TRAIN=1 keeps the training build; PORT_PGO_TRAIN=opening|save|opening,save picks the runs
    $test = [string]$env:PORT_PGO_TEST
    $why = $null; $used = $null; $pd = $null; $fallback = $false
    if ($test -eq "fail:llvm") { $llvmProf = $null }
    if (-not $llvmProf) { $why = "the port's clang has no llvm-profdata.exe" }
    $kept = $null
    if ($llvmProf) {
        $kept = Get-ChildItem -LiteralPath $pgoDir -Filter "setup-*.profdata" -File -ErrorAction SilentlyContinue | Sort-Object Name | Select-Object -Last 1
        if ($kept -and -not (Test-Profile $kept.FullName)) {
            "  the last training's profile ($($kept.Name)) cannot be read by this LLVM: training again"
            Remove-Item -LiteralPath $kept.FullName -Force -ErrorAction SilentlyContinue; $kept = $null
        }
    }
    if ($kept) { Step 8 "translating the game, then compiling it with what the last training on this PC learned" }
    elseif ($why) { Step 8 "translating the game" }
    else { Step 8 "translating the game, then compiling a training build" }
    Invoke-Native { & $py -I -X utf8 $rebuild --only "inputs,port,firmware,ppu,spu,jobs" }
    if ($LASTEXITCODE) { throw (Get-BuildStop) }
    if ($kept) {
        "  compile log: work\logs\module.log"
        Invoke-Rebuild @("--only", "compile") ("use:" + $kept.FullName) ""
        if ($script:rbRc -eq 0 -and (Test-Module (Split-Path $dll))) {
            $fallback = $true
            $stale = @($script:rbOut | Where-Object { $_ -match 'PGO WARNING|-- retrain when these are hot' })
            if (-not $stale.Count -and $test -ne "stale") { $used = "the training of $($kept.LastWriteTime.ToString('yyyy-MM-dd')) still fits this version" }
            else { "  hot code changed since the last training: training again (the game just built stays if that does not work)" }
        } else { "  compiling with the last training failed: training again" }
    }
    if (-not $used -and -not $why) {
        foreach ($m in "Infamous2Game.dll", "Infamous2Game_v2.dll") { Remove-Item -LiteralPath (Join-Path $train $m) -ErrorAction SilentlyContinue }   # never train an older one
        "  compile log: work\logs\module-build-train.log"
        Invoke-Rebuild @("--only", "compile") "gen" $train
        if ($script:rbRc -or -not (Test-Module $train) -or -not (Test-Path -LiteralPath $trainExe) -or $test -eq "fail:trainbuild") {
            $why = "the training build did not compile (work\logs\module-build-train.log)"
        }
    }
    Step 9 $(if ($used) { "training: not needed ($used)" } elseif ($why) { "training: skipped" }
             else { "training the build on your PC (the game plays by itself in a window: please don't touch it)" })
    if (-not $used -and -not $why) {
        New-Item -ItemType Directory -Force $pgoDir | Out-Null
        # a new name every time: a profile at the same path whose content changed would not rebuild anything
        $pd = Join-Path $pgoDir ("setup-{0:yyyyMMdd-HHmmss}.profdata" -f (Get-Date))
        $runs = if ($env:PORT_PGO_TRAIN) { $env:PORT_PGO_TRAIN } else { "opening,save" }
        $stopAfter = if ($test -match '^stopafter:(\d+)$') { [int]$Matches[1] } else { 0 }
        $psExe = Join-Path $env:WINDIR "System32\WindowsPowerShell\v1.0\powershell.exe"
        $tOut = @()
        Invoke-Native { & $psExe -NoProfile -ExecutionPolicy RemoteSigned -File (Join-Path $PSScriptRoot "pgo_train.ps1") -Exe $trainExe -Profdata $pd -LlvmProfdata $llvmProf -Runs $runs -StopAfter $stopAfter } |
            ForEach-Object { $tOut += $_; $_ }
        if ($LASTEXITCODE -or -not (Test-Path -LiteralPath $pd)) {
            $w = @($tOut | ForEach-Object { if ("$_" -match '^\s*why:\s*(.+)$') { $Matches[1].Trim() } }) | Select-Object -Last 1
            $why = "the training run gave nothing usable: $(if ($w) { $w } else { 'see the lines above' })"
            Remove-Item -LiteralPath $pd -ErrorAction SilentlyContinue; $pd = $null
        }
    } elseif (-not $used) { "  skipped: $why" }
    if ($env:PORT_PGO_KEEP_TRAIN -ne "1") { try { Remove-Tree $train } catch { "  note: could not delete $train ($_)" } }   # the training build is never the game
    if ($used) { Step 10 "compiling the game, optimised for this PC: done in step 8" }
    else {
        Step 10 $(if ($pd) { "compiling the game, optimised for this PC" } else { "compiling the game" })
        $built = $false
        if ($pd) {
            "  compile log: work\logs\module.log"
            Invoke-Rebuild @("--only", "compile") ("use:" + $pd) ""
            if ($script:rbRc -or $test -eq "fail:compile") { $why = "the optimised compile failed (work\logs\module.log)" }
            else { $built = $true; $used = "trained on this PC now" }
        }
        if (-not $built) {
            if ($fallback -and -not $pd) { $used = "the last training, partly out of date: $why" }
            else {
                "  note: Optimise for this PC did not work this time ($why): compiling the game the normal way"
                "  compile log: work\logs\module.log"
                Invoke-Rebuild @("--only", "compile") "" ""
                if ($script:rbRc) { throw (Get-BuildStop) }
            }
        }
    }
    if ($used) {
        "  pgo: used ($used)"
        if ($pd -and $used -like "trained*") {
            Get-ChildItem -LiteralPath $pgoDir -Filter "setup-*.profdata" -File -ErrorAction SilentlyContinue |
                Where-Object { $_.FullName -ne $pd } | Remove-Item -Force -ErrorAction SilentlyContinue
        }
    } else { "  pgo: not used: $why" }
}
# (GitHub #40) the game program and its module are there and not empty: here, and again at the very end
function Assert-GameFiles {
    $gone = @(Get-MissingGameFiles (Split-Path $exe))
    if (-not $gone.Count) { return }
    foreach ($l in (Get-MissingGameHelp $realRoot $gone) -split "`n") { "  $l" }
    throw "antivirus: the game was built, but $($gone -join ' and ') $(if ($gone.Count -gt 1) { 'are' } else { 'is' }) gone from work\port\build: most likely your antivirus removed it. Add the port's folder ($realRoot) as an exclusion in Windows Security (Virus & threat protection > Manage settings > Exclusions), restore it from Protection history if it is there, then run Setup again"
}
Assert-GameFiles

Step ($nSteps - 1) "the rest of your game's files, and the desktop shortcut"
Wait-GameCopy
if ($inst -and -not (Test-Path -LiteralPath $instDst)) { Copy-Tree $inst $instDst "the game's HDD install from RPCS3 (2.4 GB)" }   # (an old link install)
if ($isPsn -and -not (Test-Update $updDst)) { throw "the PSN copy's update folder, game\dev_hdd0\game\$title, is not complete. Press Try again: Setup puts it together again" }
# DLC (GitHub #48, #56): the game's unlock files (...\USRDIR\dlc\ulf\unlock_*.edat, tools\port_paths.ps1). Copied
# from RPCS3 when it has them, on a first install and on every later run, wherever the update came from (Sony's
# update has none), and from the drop folder <port>\dlc (the launcher does that too, at each start). Files only
# ever get added: the install's dlc folder is never deleted. Nothing here can make Setup fail.
try {
    $dlcDst = Join-Path $updDst "USRDIR\dlc"
    $rpDlcHdd = if ($Rpcs3) { Get-Rpcs3Dir $Rpcs3 "dev_hdd0" "game\$title\USRDIR\dlc" } else { $null }
    $rpDlc = if ($rpDlcHdd) { Join-Path $rpDlcHdd "game\$title\USRDIR\dlc" } else { $null }
    $nRp = 0; $nDrop = 0
    if ($rpDlc -and @(Get-DlcFiles $rpDlc).Count) { $nRp = Copy-DlcTree $rpDlc $dlcDst }
    $drop = New-DlcDropFolder $root
    $nDrop = Copy-DlcDrop $drop (Join-Path $dlcDst "ulf")
    $dlcHave = @(Get-DlcFiles $dlcDst)
    if ($dlcHave.Count) {
        $from = @($(if ($nRp) { "$nRp copied from RPCS3 ($rpDlc)" }), $(if ($nDrop) { "$nDrop copied from the dlc folder" })) | Where-Object { $_ }
        "  DLC: $($dlcHave.Count) unlock file(s) in game\dev_hdd0\game\$title\USRDIR\dlc$(if ($from) { ' (' + ($from -join ', ') + ')' })"
        $lic = Get-DlcNeedLicense $dlcHave
        # (GitHub #183) the game only checks that an unlock file is there and opens: a license-bound one unlocks too
        if ($lic) { "  note: $lic of the DLC files are bound to a license (.rap): they unlock as they are, no need to decrypt them" }
        $badArc = @(Get-BadUpdateArchives $updDst)
        if ($badArc.Count -and -not (Test-UnpackedCopy (Join-Path $root "game"))) { "  note: game\dev_hdd0\game\$title\USRDIR\patch\psarc lacks a readable $($badArc -join ', '): most DLC skins (Kevin Butler, Reaper, the amps) are in patch1.psarc_s, so with it missing Cole is invisible in them. Install the game's last update in RPCS3 and run Setup again" }
    }
    else { "  DLC: none found (optional: install it in RPCS3 and run Setup again, or put its unlock files, *.edat, in the port's dlc folder)" }
} catch { "  note: the DLC files could not be copied ($_): the game plays without them" }
$iconRoot = Get-GameRoot $discDir   # ($null: game\disc holds no game; never a reason to stop here)
if ($iconRoot) { try { & (Join-Path $PSScriptRoot "make_icon.ps1") -Icon0 (Join-Path $iconRoot "ICON0.PNG") } catch { "  no icon: $_ (the game still builds)" } }
else { "  no icon: no game found in game\disc (the game still builds)" }

Update-PortLauncher $realRoot (Split-Path $slim.Engine)   # (before the shortcut, which opens it)
if (-not $NoShortcut) {
    # tools\play.ps1 makes it again at each start when the port's folder was moved or copied (work\shortcut.txt)
    $lnkPath = New-PortShortcut $realRoot
    "  $lnkPath"
} else { "  skipped (-NoShortcut)" }

Step $nSteps "cleaning up, then the game's shaders"
if ($Cleanup) { & (Join-Path $PSScriptRoot "setup_cleanup.ps1") -KeepBuildCache:(-not $NoBuildCache -and $env:PORT_BUILD_CACHE -ne "0") }
else { "  kept the build tools and files (no -Cleanup): tools\setup_cleanup.ps1 deletes them" }
# (GitHub #40) last: the game is still there a few seconds later (antivirus removes a new program shortly after it is
# written; Setup said "ready to play" once while it was already gone)
Start-Sleep -Seconds 5
Assert-GameFiles
Remove-Item -LiteralPath $pickFile -Force -ErrorAction SilentlyContinue   # done: nothing to go on with
Complete-GameBefore $root
"  the game: work\port\build\Infamous2Recomp.exe and its game module are there"
# from here on the install is complete: stopped, skipped or not possible, the shaders are only a convenience
Invoke-ShaderStep $root
"== done in $([int]$sw.Elapsed.TotalMinutes) min: play with the desktop shortcut or 'Play inFAMOUS 2.cmd'. Everything the game needs is in this folder (copy or move it anywhere)."
exit 0
