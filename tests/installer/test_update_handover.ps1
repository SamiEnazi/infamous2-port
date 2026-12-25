# The update hands over to the new version's own updater, and an install without "inFAMOUS 2.exe" gets it.
#   powershell -NoProfile -ExecutionPolicy Bypass -File tests\installer\test_update_handover.ps1
# A small made-up port folder, a made-up release zip and a GitHub stand-in on 127.0.0.1 (python); no game, no build.
$ErrorActionPreference = "Stop"
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$t = Join-Path $repo "work\tmp\handover"
$bad = 0; $n = 0
function Check([string]$What, [bool]$Ok) { $script:n++; if (-not $Ok) { $script:bad++ }; "$(if ($Ok) { 'ok  ' } else { 'BAD ' }) $What" }
function Put([string]$Path, [string]$Text) { New-Item -ItemType Directory -Force (Split-Path -Parent $Path) | Out-Null; [IO.File]::WriteAllText($Path, $Text) }
if (Test-Path -LiteralPath $t) { Remove-Item -LiteralPath $t -Recurse -Force }
$old = '1' * 40; $new = '2' * 40
$scripts = "update_port.ps1", "setup_common.ps1", "setup_errors.ps1", "launcher.ps1", "port_paths.ps1", "safe_paths.ps1", "game_before.ps1"

# the release: this copy's updater, and a build script that only says how it was called
$z = Join-Path $t "release"
foreach ($s in $scripts) { if (Test-Path -LiteralPath (Join-Path $repo "tools\$s")) { Put (Join-Path $z "tools\$s") ([IO.File]::ReadAllText((Join-Path $repo "tools\$s"))) } }
Put (Join-Path $z "tools\update_port.ps1") ([IO.File]::ReadAllText((Join-Path $repo "tools\update_port.ps1")).Replace('"  the new version''s own updater goes on from here"', '"  HANDED OVER"'))
Put (Join-Path $z "tools\setup_build.ps1") "`"BUILD `$args`"; exit 0`n"
foreach ($f in "tools\after_update.py", "tools\slim_assets.json", "engine\CMakeLists.txt", "base\infamous2-lle\CMakeLists.txt", ".port-files") { Put (Join-Path $z $f) "new" }
Put (Join-Path $z "port-version.txt") "Release v9.9.9 (test)`nSamiEnazi/infamous2-port $new`n"
Put (Join-Path $z "inFAMOUS 2.exe") "new program"
Put (Join-Path $z "SDL3.dll") "new dll"
$zip = Join-Path $t "inFAMOUS2-port-v9.9.9-Windows-full.zip"
Add-Type -AssemblyName System.IO.Compression.FileSystem
[IO.Compression.ZipFile]::CreateFromDirectory($z, $zip)
$sum = (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash.ToLowerInvariant()

$port = 8791
$api = Join-Path $t "web"
Put (Join-Path $api "repos\SamiEnazi\infamous2-port\releases\latest") (@{ tag_name = "v9.9.9"; assets = @(@{ name = Split-Path -Leaf $zip; size = (Get-Item -LiteralPath $zip).Length; digest = "sha256:$sum"; browser_download_url = "http://127.0.0.1:$port/dl.zip" }) } | ConvertTo-Json -Depth 5)
Copy-Item -LiteralPath $zip -Destination (Join-Path $api "dl.zip")
$srv = Start-Process python -ArgumentList "-I", "-m", "http.server", "$port", "--bind", "127.0.0.1", "--directory", "`"$api`"" -PassThru -WindowStyle Hidden
Start-Sleep -Seconds 2
$env:PORT_SETUP_API = "http://127.0.0.1:$port"
try {
    # the player's folder: this version's updater, their save, settings and an older program; a name with a space and an accent
    $p = Join-Path $t "my g$([char]0xE1)me"
    foreach ($s in $scripts) { if (Test-Path -LiteralPath (Join-Path $repo "tools\$s")) { Put (Join-Path $p "tools\$s") ([IO.File]::ReadAllText((Join-Path $repo "tools\$s"))) } }
    Put (Join-Path $p "port-version.txt") "Release v0.7.2 (test)`nSamiEnazi/infamous2-port $old`n"
    Put (Join-Path $p "settings.ini") "PS3_AUDIO_VOLUME=40"
    Put (Join-Path $p "game\gamedata\dev_hdd0\home\00000001\savedata\S1\DATA") "my save"
    Put (Join-Path $p "engine\old_file.c") "gone in the new version"
    Put (Join-Path $p "inFAMOUS 2.exe") "old program"
    Put (Join-Path $p "Setup.exe") "the first Setup.exe"
    $out = & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $p "tools\update_port.ps1") -Root $p -NoShortcut 2>&1 | ForEach-Object { "$_" }
    $rc = $LASTEXITCODE
    Set-Content -LiteralPath (Join-Path $t "out.txt") -Value $out -Encoding utf8
    Check "the update ends well (exit $rc)" ($rc -eq 0)
    Check "the new version's updater did the rest" (@($out | Where-Object { $_ -match 'HANDED OVER' }).Count -eq 1)
    Check "the new version's build ran once, with its switches" (@($out | Where-Object { $_ -match 'BUILD -NoAsk -Cleanup -NoShortcut' }).Count -eq 1)
    Check "the new files are in place" ([IO.File]::ReadAllText((Join-Path $p "engine\CMakeLists.txt")) -eq "new")
    Check "the program is the new one, the old one moved aside" ([IO.File]::ReadAllText((Join-Path $p "inFAMOUS 2.exe")) -eq "new program" -and @(Get-ChildItem -LiteralPath (Join-Path $p "work\update\before") -Filter "*inFAMOUS 2.exe").Count -eq 1)
    Check "Setup.exe is left alone" ([IO.File]::ReadAllText((Join-Path $p "Setup.exe")) -eq "the first Setup.exe")
    Check "files the new version has not are gone" (-not (Test-Path -LiteralPath (Join-Path $p "engine\old_file.c")))
    Check "the save and the settings are as they were" ([IO.File]::ReadAllText((Join-Path $p "game\gamedata\dev_hdd0\home\00000001\savedata\S1\DATA")) -eq "my save" -and [IO.File]::ReadAllText((Join-Path $p "settings.ini")) -eq "PS3_AUDIO_VOLUME=40")
    Check "a copy of the save was made" (@(Get-ChildItem -LiteralPath (Join-Path $p "saves-backup") -Recurse -Filter DATA).Count -eq 1)
    Check "the version file is the new one" ([IO.File]::ReadAllText((Join-Path $p "port-version.txt")).Contains($new))
    Check "the unpacked copy is gone" (-not (Test-Path -LiteralPath (Join-Path $p "work\update\new")))

    # an update that is cut off while the game is built, then Play, then Try again
    $b = Join-Path $p "work\port\build"; $v = Join-Path $p "port-version.txt"
    function Game { "$([IO.File]::ReadAllText("$b\Infamous2Recomp.exe"))/$([IO.File]::ReadAllText("$b\Infamous2Game.dll"))" }
    function Again([string]$Build) {   # the new version's build does this
        [IO.File]::WriteAllText((Join-Path $z "tools\setup_build.ps1"), $Build, (New-Object Text.UTF8Encoding $true))   # (the folder's name has an accent)
        Remove-Item -LiteralPath $zip; [IO.Compression.ZipFile]::CreateFromDirectory($z, $zip); Copy-Item -LiteralPath $zip -Destination (Join-Path $api "dl.zip") -Force
        $j = Join-Path $api "repos\SamiEnazi\infamous2-port\releases\latest"; $o = [IO.File]::ReadAllText($j) | ConvertFrom-Json
        $o.assets[0].size = (Get-Item -LiteralPath $zip).Length; $o.assets[0].digest = "sha256:" + (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash.ToLowerInvariant(); Put $j ($o | ConvertTo-Json -Depth 5)
        $script:said = & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $p "tools\update_port.ps1") -Root $p -NoShortcut 2>&1 | ForEach-Object { "$_" }
        $LASTEXITCODE
    }
    . (Join-Path $repo "tools\game_before.ps1")
    Put "$b\Infamous2Recomp.exe" "old engine"; Put "$b\Infamous2Game.dll" "old module"; Put $v "Release v0.7.2 (test)`nSamiEnazi/infamous2-port $old`n"
    # (the build puts the new engine in, then the updater is ended with it, as by a power cut)
    $cut = "[IO.File]::WriteAllText('$b\Infamous2Recomp.exe', 'new engine'); Stop-Process -Id (Get-CimInstance Win32_Process -Filter ""ProcessId=`$PID"").ParentProcessId -Force; exit 1"
    $rc = Again $cut; Start-Sleep 1
    Check "cut off: half of the game is new ($(Game))" ($rc -ne 0 -and (Game) -eq "new engine/old module" -and [IO.File]::ReadAllText($v).Contains($new))
    Check "nobody is at work on it any more, and the old game is known" (-not (Test-GameBeforeBusy $p) -and [bool](Get-GameBefore $p))
    $rc = Again $cut
    Check "cut off again: the copy is still the whole old game" ([IO.File]::ReadAllText((Get-GameBefore $p) + "\Infamous2Recomp.exe") -eq "old engine")
    $k = Restore-GameBefore $p
    Check "Play: the old game is back ($k files), with its version number" ((Game) -eq "old engine/old module" -and [IO.File]::ReadAllText($v).Contains($old) -and -not (Get-GameBefore $p))
    $rc = Again "[IO.File]::WriteAllText('$b\Infamous2Recomp.exe', 'new engine'); exit 1"
    Check "a build that fails: the old game and its version number are back" ($rc -ne 0 -and (Game) -eq "old engine/old module" -and [IO.File]::ReadAllText($v).Contains($old) -and -not (Get-GameBefore $p))
    $rc = Again "[IO.File]::WriteAllText('$b\Infamous2Recomp.exe', 'new engine'); [IO.File]::WriteAllText('$b\Infamous2Game.dll', 'new module'); exit 0"
    Check "then a good one: the new game, the new number, nothing left over" ($rc -eq 0 -and (Game) -eq "new engine/new module" -and [IO.File]::ReadAllText($v).Contains($new) -and -not (Test-Path -LiteralPath (Get-BeforeMark $p)))

    # an older updater, which knows nothing of this: the new build script keeps the old game itself
    $q = Join-Path $t "older"; $b = "$q\work\port\build"; $v = "$q\port-version.txt"
    Put "$b\Infamous2Recomp.exe" "old engine"; Put "$b\Infamous2Game_v2.dll" "old module"; Put $v "Release v9.9.9 (test)`nSamiEnazi/infamous2-port $new`n"
    Put "$q\work\after-update.txt" "settings_level=2`nport=Release v0.7.1 (test) | SamiEnazi/infamous2-port $old`n"
    Save-GameBefore $q; Put "$b\Infamous2Recomp.exe" "new engine"; $k = Restore-GameBefore $q
    Check "an older version's updater, cut off: the old game and its number are back" ($k -eq 2 -and [IO.File]::ReadAllText("$b\Infamous2Recomp.exe") -eq "old engine" -and [IO.File]::ReadAllText($v) -match "^Release v0.7.1 \(test\)\s+SamiEnazi/infamous2-port $old\s*$")
    Complete-GameBefore $q
    Check "and the next good end puts the new number in, and keeps no copy" ([IO.File]::ReadAllText($v).Contains($new) -and -not (Test-Path -LiteralPath "$q\work\update\game-before"))
    Put "$q\work\after-update.txt" "port=Release v9.9.9 (test) | SamiEnazi/infamous2-port $new`n"; Save-GameBefore $q
    Check "the same version once more: no copy is made" (-not (Test-Path -LiteralPath (Get-BeforeMark $q)))

    # tools\launcher.ps1: an install of Setup.exe has no program of its own
    . (Join-Path $repo "tools\launcher.ps1")
    $e = Join-Path $t "slim"; Put (Join-Path $e "launcher\inFAMOUS 2.exe") "program from the engine zip"; Put (Join-Path $e "SDL3.dll") "dll"
    $q = Join-Path $t "old install"; Put (Join-Path $q "Setup.exe") "x"
    $keep = $env:RECOMPLAUNCHER
    $env:RECOMPLAUNCHER = "1"; $o = @(Update-PortLauncher $q $e); Check "RecompLauncher's installs get none" (-not $o.Count -and -not (Test-Path -LiteralPath (Join-Path $q "inFAMOUS 2.exe")))
    $env:RECOMPLAUNCHER = $keep
    $o = @(Update-PortLauncher $q $e); Check "an old install gets it" (($o -join "") -match 'is new in this folder' -and [IO.File]::ReadAllText((Join-Path $q "inFAMOUS 2.exe")) -eq "program from the engine zip" -and (Test-Path -LiteralPath (Join-Path $q "SDL3.dll")))
    $o = @(Update-PortLauncher $q $e); Check "a second time changes nothing" (-not $o.Count)
    New-Item -ItemType Directory -Force (Join-Path $q "x") | Out-Null
    $o = @(Update-PortLauncher $q (Join-Path $t "nothing here")); Check "an engine zip without it is no trouble" (-not $o.Count)
    # real programs with real version numbers, while the old one runs
    $py = @(Get-ChildItem -LiteralPath $env:WINDIR\System32 -Filter "where.exe"); $newer = Join-Path $env:WINDIR "System32\cmd.exe"
    $r = Join-Path $t "running"; New-Item -ItemType Directory -Force $r | Out-Null
    [IO.File]::Copy($newer, (Join-Path $r "inFAMOUS 2.exe")); Put (Join-Path $r "SDL3.dll") "dll"
    $o = @(Update-PortLauncher $r $e); Check "a newer one is never replaced by an older one" (-not $o.Count)
} finally {
    Remove-Item env:PORT_SETUP_API -ErrorAction SilentlyContinue
    Stop-Process -Id $srv.Id -Force -ErrorAction SilentlyContinue
}
"$n checks, $bad bad"
if (-not $bad) { Remove-Item -LiteralPath $t -Recurse -Force }
exit $bad
