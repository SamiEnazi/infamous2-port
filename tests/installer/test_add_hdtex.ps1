# tools\add_hdtex.ps1 with small made-up zips, in work\tmp\cd\hdtex (removed at the end).
#   powershell -NoProfile -ExecutionPolicy Bypass -File tests\installer\test_add_hdtex.ps1
$ErrorActionPreference = "Stop"
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$base = Join-Path $repo "work\tmp\cd\hdtex"
if (Test-Path -LiteralPath $base) { Remove-Item -LiteralPath $base -Recurse -Force }
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
$script:bad = 0; $script:n = 0
function Check([bool]$Ok, [string]$What) { $script:n++; if (-not $Ok) { $script:bad++; "FAIL  $What" } }

function New-Zip([string]$Path, $Entries) {
    $fs = [IO.File]::Create($Path); $z = New-Object IO.Compression.ZipArchive($fs, [IO.Compression.ZipArchiveMode]::Create)
    foreach ($k in $Entries.Keys) { $s = $z.CreateEntry($k).Open(); $b = [Text.Encoding]::ASCII.GetBytes($Entries[$k]); $s.Write($b, 0, $b.Length); $s.Dispose() }
    $z.Dispose(); $fs.Dispose()
}
function New-Port([string]$Name) {
    $p = Join-Path $base $Name
    New-Item -ItemType Directory -Force -Path (Join-Path $p "tools"), (Join-Path $p "work") | Out-Null
    Copy-Item -LiteralPath (Join-Path $repo "tools\add_hdtex.ps1") -Destination (Join-Path $p "tools")
    Set-Content -LiteralPath (Join-Path $p "work\settings-moved-in.txt") -Value "done"
    $p
}
function Run([string]$Port, [string]$Zip) {
    $out = Join-Path $Port "work\out.txt"
    $lines = @(& powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $Port "tools\add_hdtex.ps1") -Zip $Zip -Out $out)
    $code = $LASTEXITCODE
    $raw = [IO.File]::ReadAllBytes($out)
    Check ($raw[0] -ne 0xEF) "-Out has no BOM"
    $file = @([IO.File]::ReadAllLines($out))
    Check ($file[-1] -eq "== exit $code") "-Out ends with == exit $code"
    Check (($file[0..($file.Count - 2)] -join "`n") -eq ($lines -join "`n")) "-Out has the same lines"
    New-Object psobject -Property @{ Code = $code; Lines = $lines; Text = ($lines -join "`n"); Last = $lines[-1] }
}
function Ini([string]$Port) { [IO.File]::ReadAllText((Join-Path $Port "settings.ini")) }

New-Item -ItemType Directory -Force -Path $base | Out-Null
$a = "0123456789abcdef.hd3"; $b = "fedcba9876543210.hd3"; $c = "00000000000000aa.skp"
$good = Join-Path $base "good pack.zip"
New-Zip $good ([ordered]@{ "hdtex/$a" = "A" * 5000; "hdtex/$b" = "B" * 3000; "hdtex/$c" = ""; "hdtex/readme.txt" = "x" })
$deep = Join-Path $base "deep.zip"
New-Zip $deep ([ordered]@{ "inFAMOUS2-port-HD-textures/hdtex/$a" = "A" * 10 })

# a good pack, settings kept byte for byte (BOM, LF, a non-English line)
$p = New-Port "good"
$ini = "$([char]0xFEFF)PS3_DISCORD=0`n# caf$([char]0xE9)`n  PS3_HDTEX=0`nPS3RECOMP_FPS_CAP=60"
[IO.File]::WriteAllText((Join-Path $p "settings.ini"), $ini, (New-Object Text.UTF8Encoding $false))
$r = Run $p $good
Check ($r.Code -eq 0 -and $r.Last -eq "== done") "good: done ($($r.Text))"
Check ($r.Text -match "progress: 100% unpacking the HD textures") "good: progress"
Check ((Get-ChildItem -LiteralPath (Join-Path $p "hdtex")).Count -eq 3) "good: the 3 pack files only"
$want = [Text.Encoding]::UTF8.GetBytes($ini.Replace("  PS3_HDTEX=0", "PS3_HDTEX=1"))
$have = [IO.File]::ReadAllBytes((Join-Path $p "settings.ini"))
Check ([Convert]::ToBase64String($have) -eq [Convert]::ToBase64String($want)) "good: settings.ini otherwise unchanged"

# again: files of the right size stay, a short one is written again, a leftover .part goes
$fa = Join-Path $p "hdtex\$a"; $fb = Join-Path $p "hdtex\$b"
(Get-Item -LiteralPath $fa).LastWriteTime = [datetime]"2001-01-01"
[IO.File]::WriteAllText($fb, "half"); [IO.File]::WriteAllText("$fb.part", "ha")
$r = Run $p $good
Check ($r.Code -eq 0) "again: done"
Check ((Get-Item -LiteralPath $fa).LastWriteTime.Year -eq 2001) "again: the whole file is skipped"
Check ((Get-Item -LiteralPath $fb).Length -eq 3000 -and -not (Test-Path -LiteralPath "$fb.part")) "again: the short file is written"

# one folder level more; never played: Auto, and the pack stays the player's choice
$p = New-Port "new player"
$r = Run $p $deep
Check ($r.Code -eq 0 -and (Test-Path -LiteralPath (Join-Path $p "hdtex\$a"))) "deep: flat in hdtex"
Check ((Ini $p) -eq "PS3_QUALITY_PRESET=auto`r`nPS3_HDTEX=1`r`nPS3_QUALITY_HAND=hdtex`r`n") "new player: $(Ini $p)"

# Auto with rows already the player's
$p = New-Port "auto"
[IO.File]::WriteAllText((Join-Path $p "settings.ini"), "PS3_QUALITY_PRESET=auto`r`nPS3_QUALITY_HAND=soft`r`n")
$r = Run $p $good
Check ((Ini $p) -eq "PS3_QUALITY_PRESET=auto`r`nPS3_QUALITY_HAND=soft,hdtex`r`nPS3_HDTEX=1`r`n") "auto: $(Ini $p)"

# a player with a save and no settings: no Auto
$p = New-Port "saved"
New-Item -ItemType Directory -Force -Path (Join-Path $p "game\gamedata\dev_hdd0\home\00000001\savedata\X") | Out-Null
$r = Run $p $good
Check ((Ini $p) -eq "PS3_HDTEX=1`r`n") "saved: $(Ini $p)"

# an older version's settings not copied in yet: no new settings.ini
$p = New-Port "old"
Remove-Item -LiteralPath (Join-Path $p "work\settings-moved-in.txt")
$app = Join-Path $base "appdata"; New-Item -ItemType Directory -Force -Path (Join-Path $app "inFAMOUS2-port") | Out-Null
Set-Content -LiteralPath (Join-Path $app "inFAMOUS2-port\settings.ini") -Value "A=1"
$was = $env:APPDATA; $env:APPDATA = $app
try { $r = Run $p $good } finally { $env:APPDATA = $was }
Check ($r.Code -eq 0 -and -not (Test-Path -LiteralPath (Join-Path $p "settings.ini")) -and $r.Text -match "F2 > Quality") "old: left to Play"

# what is refused
$p = New-Port "refused"
function Refused([string]$What, [string]$Zip, [string]$Says) {
    $r = Run $p $Zip
    Check ($r.Code -eq 1 -and $r.Last -like "== FAILED: *" -and $r.Last -match $Says) "$What -> $($r.Last)"
    Check (-not (Test-Path -LiteralPath (Join-Path $p "settings.ini")) -and -not (Test-Path -LiteralPath (Join-Path $p "hdtex\*.hd3"))) "$What : nothing written"
}
$z = Join-Path $base "other.zip"; New-Zip $z @{ "stuff/a.txt" = "x" }; Refused "another zip" $z "is not the HD texture pack"
$z = Join-Path $base "flat.zip"; New-Zip $z @{ $a = "x" }; Refused "no hdtex folder" $z "is not the HD texture pack"
$z = Join-Path $base "up.zip"; New-Zip $z ([ordered]@{ "hdtex/$a" = "x"; "hdtex/../../evil.txt" = "x" }); Refused "a path with .." $z "outside the port's folder"
$z = Join-Path $base "page.zip"; [IO.File]::WriteAllText($z, "<!DOCTYPE html><html>Google Drive - Virus scan warning</html>"); Refused "a web page" $z "web page"
$z = Join-Path $base "half.zip"; $all = [IO.File]::ReadAllBytes($good); [IO.File]::WriteAllBytes($z, [byte[]]$all[0..200]); Refused "half a zip" $z "broken or only partly"
$z = Join-Path $base "a.rar"; [IO.File]::WriteAllText($z, "Rar!xxxxxxxx"); Refused "a rar" $z "not a zip file"
$z = Join-Path $base "empty.zip"; [IO.File]::WriteAllText($z, ""); Refused "empty" $z "is empty"
Refused "missing" (Join-Path $base "no.zip") "not there"
$env:PORT_HDTEX_TEST_FREE = "1000"
try { Refused "a full drive" $good "Not enough free space" } finally { Remove-Item env:PORT_HDTEX_TEST_FREE }

# damaged data inside a zip whose list of files is whole
$z = Join-Path $base "damaged.zip"
$noise = -join (1..4000 | ForEach-Object { [char](33 + (($_ * 7919) % 90)) })
New-Zip $z @{ "hdtex/$a" = $noise }
$bytes = [IO.File]::ReadAllBytes($z); for ($i = 60; $i -lt 90; $i++) { $bytes[$i] = 0xFF }; [IO.File]::WriteAllBytes($z, $bytes)
$p = New-Port "damaged"
Refused "damaged inside" $z "broken or only partly"
Check (-not (Test-Path -LiteralPath (Join-Path $p "hdtex\*"))) "damaged: no .part left"

Remove-Item -LiteralPath $base -Recurse -Force
"add_hdtex: $($script:n - $script:bad) of $($script:n) checks passed"
exit [int]($script:bad -gt 0)
