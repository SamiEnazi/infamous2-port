# tools\check_game.ps1 on small made-up games: no real game needed, nothing outside -Work is touched.
#   powershell -NoProfile -ExecutionPolicy Bypass -File tests\installer\test_check_game.ps1 [-Only <words in a case's name>]
#       [-Work <folder>] [-Keep] [-Real <a real game folder, .iso or .pkg>]
# Each case picks something, as the installer's window does (a PowerShell of its own, with -Out), and names the lines that
# must come. Then the real Install is asked about the same pick (Get-SetupChecks of tools\setup_common.ps1, and
# tools\game_source.py when there is a Python): "ok" must be something Install takes, "no" something it refuses. Cases
# where Install finds the fault only later, or not at all, are marked with -Later and why.
# -Real: only shows what is said about that game, and how long it takes. Read only.
param([string]$Only = "", [string]$Work = "", [switch]$Keep, [string]$Real = "")
$ErrorActionPreference = "Stop"
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if (-not $Work) { $Work = Join-Path $repo "work\tmp\a" }
$ps = Join-Path $PSHOME "powershell.exe"
$script:bad = 0; $script:ran = 0; $script:times = @()

# ---------------------------------------------------------------- made-up games

function Put([string]$Path, $Bytes) {
    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($Path))
    if ($Bytes -is [string]) { $Bytes = [Text.Encoding]::ASCII.GetBytes($Bytes) }
    [IO.File]::WriteAllBytes($Path, [byte[]]$Bytes)
}
function New-Sfo([hashtable]$V) {
    $keys = New-Object IO.MemoryStream; $data = New-Object IO.MemoryStream; $idx = New-Object IO.MemoryStream
    $w = New-Object IO.BinaryWriter $idx
    foreach ($k in ($V.Keys | Sort-Object)) {
        $b = [Text.Encoding]::UTF8.GetBytes([string]$V[$k]) + [byte]0
        $w.Write([uint16]$keys.Length); $w.Write([uint16]0x0204); $w.Write([uint32]$b.Length); $w.Write([uint32]$b.Length); $w.Write([uint32]$data.Length)
        $n = [Text.Encoding]::ASCII.GetBytes($k) + [byte]0
        $keys.Write($n, 0, $n.Length); $data.Write($b, 0, $b.Length)
    }
    $at = 20 + $idx.Length; $o = New-Object IO.MemoryStream; $w = New-Object IO.BinaryWriter $o
    $w.Write([byte[]](0, 0x50, 0x53, 0x46, 1, 1, 0, 0)); $w.Write([uint32]$at); $w.Write([uint32]($at + $keys.Length)); $w.Write([uint32]$V.Count)
    $w.Write($idx.ToArray()); $w.Write($keys.ToArray()); $w.Write($data.ToArray())
    , $o.ToArray()
}
$two = "inFAMOUS$([char]0x2122) 2"
$arcs = "core.psarc", "music.psarc", "install1/infamous1.psarc_s", "install2/infamous2.psarc_s"
# path -> bytes of a disc: PS3_GAME\...
function Get-DiscFiles([string]$Title = "BCES01143", [string]$Name = $two, [string]$Head = "PSAR", [string[]]$Without = @()) {
    $f = [ordered]@{ "PS3_DISC.SFB" = ".SFB"; "PS3_GAME/PARAM.SFO" = (New-Sfo @{ TITLE_ID = $Title; TITLE = $Name; APP_VER = "01.00" }); "PS3_GAME/USRDIR/EBOOT.BIN" = "SCE" }
    foreach ($a in $arcs) { if ($Without -notcontains $a) { $f["PS3_GAME/USRDIR/cache/psarc/$a"] = $Head + ("x" * 3000) } }
    $f
}
function New-Folder([string]$Dir, $Files) { foreach ($k in $Files.Keys) { Put (Join-Path $Dir ($k -replace '/', '\')) $Files[$k] }; $Dir }
function Get-PsnFiles([string]$Title = "NPUA80638", [string]$Ver = "01.03", [string[]]$Without = @(), [string]$Cid = "UP9000-NPUA80638_00-TEST000000000001") {
    $v = @{ TITLE_ID = $Title; TITLE = "inFamous 2 (Digital)"; APP_VER = $Ver }; if ($Cid) { $v.CONTENT_ID = $Cid }
    $f = [ordered]@{ "PARAM.SFO" = (New-Sfo $v); "USRDIR/EBOOT.BIN" = "SCE" }
    foreach ($a in "core.psarc", "music.psarc") { $f["USRDIR/cache/psarc/$a"] = "PSAR" + ("x" * 3000) }
    foreach ($w in $Without) { $f.Remove($w) }
    $f
}
# A tiny ISO 9660 image: one sector per folder. -Sectors: what the volume descriptor claims; -Mark: text at 0xF70 (3K3Y)
function New-Iso([string]$File, $Files, [long]$Sectors = 0, [string]$Mark = "") {
    $dirs = New-Object Collections.ArrayList; [void]$dirs.Add("")
    foreach ($k in $Files.Keys) { $p = ""; foreach ($x in @($k -split '/')[0..(@($k -split '/').Count - 2)]) { if ($k -notmatch '/') { break }; $p = if ($p) { "$p/$x" } else { $x }; if ($dirs -notcontains $p) { [void]$dirs.Add($p) } } }
    $lba = 18; $at = @{}
    foreach ($d in $dirs) { $at["/$d"] = $lba; $lba++ }
    $body = @{}
    foreach ($k in $Files.Keys) { $b = $Files[$k]; if ($b -is [string]) { $b = [Text.Encoding]::ASCII.GetBytes($b) }; $body[$k] = [byte[]]$b; $at[$k] = $lba; $lba += [Math]::Ceiling($b.Length / 2048) }
    $img = New-Object byte[] ($lba * 2048)
    $rec = {
        param([byte[]]$Name, [int]$At, [int]$Size, [bool]$Dir)
        $n = 33 + $Name.Length; if ($n % 2) { $n++ }
        $r = New-Object byte[] $n; $r[0] = $n
        [BitConverter]::GetBytes([uint32]$At).CopyTo($r, 2); [BitConverter]::GetBytes([uint32]$Size).CopyTo($r, 10)
        if ($Dir) { $r[25] = 2 }; $r[32] = $Name.Length; $Name.CopyTo($r, 33)
        , $r
    }
    $vd = 16 * 2048; $img[$vd] = 1; [Text.Encoding]::ASCII.GetBytes("CD001").CopyTo($img, $vd + 1)
    [BitConverter]::GetBytes([uint32]$(if ($Sectors) { $Sectors } else { $lba })).CopyTo($img, $vd + 80)
    (& $rec ([byte[]]@(0)) $at["/"] 2048 $true).CopyTo($img, $vd + 156)
    $img[17 * 2048] = 255; [Text.Encoding]::ASCII.GetBytes("CD001").CopyTo($img, 17 * 2048 + 1)
    foreach ($d in $dirs) {
        $o = $at["/$d"] * 2048
        $up = if ($d -match '/') { $d -replace '/[^/]*$', '' } else { "" }
        $list = @(, (& $rec ([byte[]]@(0)) $at["/$d"] 2048 $true)) + @(, (& $rec ([byte[]]@(1)) $at["/$up"] 2048 $true))
        foreach ($x in $dirs) { if ($x -and $(if ($x -match '/') { $x -replace '/[^/]*$', '' } else { "" }) -eq $d) { $list += , (& $rec ([Text.Encoding]::ASCII.GetBytes((($x -split '/')[-1]).ToUpper())) $at["/$x"] 2048 $true) } }
        foreach ($k in $Files.Keys) { if ($(if ($k -match '/') { $k -replace '/[^/]*$', '' } else { "" }) -eq $d) { $list += , (& $rec ([Text.Encoding]::ASCII.GetBytes((($k -split '/')[-1]).ToUpper() + ";1")) $at[$k] $body[$k].Length $false) } }
        foreach ($r in $list) { ([byte[]]$r).CopyTo($img, $o); $o += $r.Length }
    }
    foreach ($k in $Files.Keys) { $body[$k].CopyTo($img, $at[$k] * 2048) }
    if ($Mark) { [Text.Encoding]::ASCII.GetBytes($Mark).CopyTo($img, 0xF70) }
    Put $File $img
    $File
}
# A package: only its header. $Data: how much its header says it holds; $Length: how long the file is (an empty, sparse one)
function New-Pkg([string]$File, [string]$Cid, [double]$Data, [double]$Length = 0) {
    $h = New-Object byte[] 0x100
    [byte[]](0x7F, 0x50, 0x4B, 0x47, 0x80, 0, 0, 1) | ForEach-Object { $i = 0 } { $h[$i++] = $_ }
    foreach ($p in @(@(0x20, 0x100), @(0x28, $Data), @(0x18, ($Data + 0x100)))) { $b = [BitConverter]::GetBytes([uint64]$p[1]); [Array]::Reverse($b); $b.CopyTo($h, $p[0]) }
    [Text.Encoding]::ASCII.GetBytes($Cid).CopyTo($h, 0x30)
    Put $File $h
    [void](& fsutil.exe sparse setflag $File 2>&1)
    $s = [IO.File]::Open($File, "Open", "Write"); try { $s.SetLength([long]$(if ($Length) { $Length } else { $Data + 0x100 })) } finally { $s.Close() }
    $File
}

# ---------------------------------------------------------------- one case

function ConvertTo-Arg([string]$S) { '"' + ($S -replace '(\\*)$', '$1$1') + '"' }
# check_game.ps1 as the window starts it: @{ Lines (stdout); File (-Out's lines); Exit; Ms }
function Invoke-Check([string]$Game, [string]$Key = "", [string]$From = $port, [switch]$Watch) {
    $o = Join-Path $Work "answer $([char]0x6F22).txt"
    if (Test-Path -LiteralPath $o) { Remove-Item -LiteralPath $o }
    $i = New-Object Diagnostics.ProcessStartInfo $ps
    $i.Arguments = "-NoProfile -ExecutionPolicy Bypass -File $(ConvertTo-Arg (Join-Path $From 'tools\check_game.ps1')) -Game $(ConvertTo-Arg $Game) $(if ($Key) { "-Key $(ConvertTo-Arg $Key)" }) -Out $(ConvertTo-Arg $o)"
    $i.UseShellExecute = $false; $i.RedirectStandardOutput = $true; $i.RedirectStandardError = $true; $i.StandardOutputEncoding = New-Object Text.UTF8Encoding $false; $i.CreateNoWindow = $true
    $sw = [Diagnostics.Stopwatch]::StartNew()
    $p = [Diagnostics.Process]::Start($i); $err = $p.StandardError.ReadToEndAsync(); $all = $p.StandardOutput.ReadToEndAsync()
    $peeks = 0
    while ($Watch -and -not $p.HasExited) {   # (the window reads the file while the script still writes it)
        if (Test-Path -LiteralPath $o) { $s = [IO.File]::Open($o, "Open", "Read", "ReadWrite"); $s.Close(); $peeks++ }
    }
    $p.WaitForExit(); $ms = $sw.ElapsedMilliseconds
    $raw = if (Test-Path -LiteralPath $o) { [IO.File]::ReadAllBytes($o) } else { New-Object byte[] 0 }
    @{ Lines = @($all.Result -split "`r?`n" | Where-Object { $_ }); File = @([Text.Encoding]::UTF8.GetString($raw) -split "`r?`n" | Where-Object { $_ }); Bom = ($raw.Length -gt 2 -and $raw[0] -eq 0xEF)
       Exit = $p.ExitCode; Err = $err.Result.Trim(); Ms = $ms; Peeks = $peeks }
}
# What Install says about the same pick at its first step, and game_source.py when it copies: "" = takes it, "key" = asks
# for a key or license, else why not
function Get-InstallSays([string]$Game, [string]$Key) {
    if (-not $Game) { return "no game" }
    $p = $Game.TrimEnd('\')
    if (Test-Path -LiteralPath $p) { $p = (Resolve-Path -LiteralPath $p).ProviderPath }   # (as setup_build.ps1 does)
    $s = Get-GameSource $p $script:rp
    if ($s.Kind -eq "folder" -and $s.Folder) { $p = $s.Folder }
    $rap = if ($Key -like "*.rap") { $Key } else { "" }; $dkey = if ($Key -and -not $rap) { $Key } else { "" }
    if (-not $rap -and $s.Title -like "NP*") { $rap = [string](Find-RapNear $p $s.ContentId) }
    $from = if ($script:rp) { $script:rp } else { Get-Rpcs3OfGame $p }   # (as tools\setup_build.ps1)
    $rows = Get-SetupChecks -Disc $p -Rpcs3 $from -DiscKey $dkey -Rap $rap
    $mine = @($rows | Where-Object { $_.Name -match '^Game|^Digital game|^Disc key|^License' })
    $no = @($mine | Where-Object { $_.Ok -eq $false })
    if ($no.Count) { return $(if ($no[0].Name -match '^License|^Disc key') { "key" } else { "$($no[0].Name): $($no[0].Detail)" }) }
    if ($script:python) {
        $eap = $ErrorActionPreference; $ErrorActionPreference = "Continue"
        $env:PYTHONIOENCODING = "utf-8"
        $j = & $script:python -I (Join-Path $port "tools\game_source.py") info $p --json 2>$null
        $ErrorActionPreference = $eap
        $x = "$j" | ConvertFrom-Json
        if ($x.problem) { return "game_source.py: $($x.problem)" }
    }
    if (@($mine | Where-Object { $_.Name -match '^Disc key|^License' -and $null -eq $_.Ok -and $_.Detail -notlike "not needed*" }).Count) { return "key" }   # (asked for in step 2)
    ""
}
# Case <name> <pick> <lines that must come, with wildcards> [-Key] [-Not <lines that must not>] [-Later <why Install is not asked>]
function Case([string]$Name, [string]$Game, [string[]]$Want, [string]$Key = "", [string[]]$Not = @(), [string]$Later = "", [int]$Limit = 5000) {
    if ($Only -and $Name -notlike "*$Only*") { return }
    $script:ran++; $why = @()
    $r = Invoke-Check $Game $Key
    foreach ($w in $Want) { if (-not @($r.Lines | Where-Object { $_ -like $w }).Count) { $why += "no line like: $w" } }
    foreach ($w in $Not) { if (@($r.Lines | Where-Object { $_ -like $w }).Count) { $why += "unwanted line: $w" } }
    if ($r.Exit) { $why += "exit code $($r.Exit)" }
    if ($r.Err) { $why += "stderr: $($r.Err)" }
    if ($r.Bom) { $why += "-Out has a BOM" }
    if (($r.File -join "|") -cne ((@($r.Lines) + "== exit $($r.Exit)") -join "|")) { $why += "-Out is not the same: $($r.File -join ' | ')" }
    if (@($r.Lines | Where-Object { $_ -notmatch '^(kind|title|region|name|encrypted|result|key|needs|problem|note|size): \S' }).Count) { $why += "a line of another form" }
    $res = @($r.Lines | Where-Object { $_ -like "result: *" })
    if ($res.Count -ne 1) { $why += "$($res.Count) result lines" }
    if ([bool]@($r.Lines | Where-Object { $_ -like "problem: *" }).Count -ne ($res[0] -ne "result: ok")) { $why += "problem line and result don't fit" }
    if ([bool]@($r.Lines | Where-Object { $_ -like "needs: *" }).Count -ne ($res[0] -eq "result: needs")) { $why += "needs line and result don't fit" }
    if ($r.Ms -gt $Limit) { $why += "took $($r.Ms) ms" }
    $script:times += [pscustomobject]@{ Ms = $r.Ms; Name = $Name }
    if (-not $Later) {
        $says = Get-InstallSays $Game $Key
        $as = if (-not $says) { "result: ok" } elseif ($says -eq "key") { "result: needs" } else { "result: no" }
        if ($as -ne $res[0]) { $why += "Install: $(if ($says) { $says } else { 'takes it' })" }
    }
    if ($why.Count) { $script:bad++; "FAIL  $Name"; $why | ForEach-Object { "        $_" }; $r.Lines | ForEach-Object { "      | $_" } }
    else { "ok    $Name  ($($r.Ms) ms)" }
}
function Check([string]$Name, [bool]$Ok, [string]$More = "") { if ($Only -and $Name -notlike "*$Only*") { return }; $script:ran++; if ($Ok) { "ok    $Name" } else { $script:bad++; "FAIL  $Name  $More" } }

# ---------------------------------------------------------------- the made-up port folder

if ($Real) {
    $port = $repo; [void][IO.Directory]::CreateDirectory($Work)
    foreach ($i in 1, 2) { $r = Invoke-Check $Real; "--- $($r.Ms) ms, exit $($r.Exit)"; $r.Lines; $r.Err }
    if (-not $Keep) { Remove-Item -LiteralPath $Work -Recurse -Force }
    exit 0
}
if (Test-Path -LiteralPath $Work) { Remove-Item -LiteralPath $Work -Recurse -Force }
$port = Join-Path $Work "port"; $g = Join-Path $Work "games"
[void][IO.Directory]::CreateDirectory((Join-Path $port "tools"))
Get-ChildItem -LiteralPath (Join-Path $repo "tools") -File | Where-Object { $_.Extension -in ".ps1", ".json" -or $_.Name -eq "game_source.py" } | Copy-Item -Destination (Join-Path $port "tools")
$env:APPDATA = Join-Path $Work "appdata"; $env:LOCALAPPDATA = Join-Path $Work "localappdata"   # (an RPCS3 of this PC plays no part)
[void][IO.Directory]::CreateDirectory($env:APPDATA); [void][IO.Directory]::CreateDirectory($env:LOCALAPPDATA)
Get-ChildItem env: | Where-Object { $_.Name -like "PORT_*" } | ForEach-Object { Remove-Item "env:$($_.Name)" }
. (Join-Path $port "tools\setup_common.ps1")
function Get-SetupTime { "" }   # (Get-SetupChecks' slow question about this PC: not needed here)
$rp = ""
$python = @(Get-Command python.exe -ErrorAction SilentlyContinue | Where-Object { $_.Source -notlike "*WindowsApps*" })[0]; $python = if ($python) { $python.Source } else { "" }
if (-not $python) { "note: no Python: tools\game_source.py is not asked" }
$rap = [byte[]](1..16); $cid = "UP9000-NPUA80638_00-TEST000000000001"; $hex = "00112233445566778899AABBCCDDEEFF"
$ready = "result: ok", "title: BCES01143", "region: Europe", "name: inFAMOUS 2"

try {
    # --- disc folders
    $disc = New-Folder "$g\disc one\game" (Get-DiscFiles)
    Case "disc folder" $disc ($ready + "kind: folder", "encrypted: no", "key: not needed", "size: *") -Not "note: *" -Limit 2000
    Case "disc folder, with a backslash" "$disc\" $ready -Limit 2000
    Case "PS3_GAME itself" "$disc\PS3_GAME" $ready -Not "note: *"
    Case "folder above" "$g\disc one" ($ready + "note: The game was found in *\disc one\game.")
    Case "folder far above" (Split-Path -Parent (New-Folder "$g\far\a\b\c" (Get-DiscFiles)) | Split-Path -Parent) @("result: no", "problem: The game is deeper inside this folder. Choose this instead: $g\far\a\b\c") -Limit 2000
    Case "folder inside the game" "$disc\PS3_GAME\USRDIR" "result: no", "problem: This is only a part of the game. Choose the whole folder instead: $disc"
    Case "one file of the game" "$disc\PS3_GAME\USRDIR\EBOOT.BIN" "result: no", "problem: This is only one file of the game. Choose the whole folder instead: $disc"
    $odd = "$g\$([char]0x0418)$([char]0x0433)$([char]0x0440)$([char]0x044B) & [in] 100% (caf$([char]0xE9)) $([char]0x0644)$([char]0x0639)$([char]0x0628)$([char]0x0629) $([char]0x6F22)'s"
    Case "unusual letters" (New-Folder "$odd\d" (Get-DiscFiles)) $ready
    Case "unusual letters, said back" $odd ($ready + "note: The game was found in $([WildcardPattern]::Escape($odd))\d.")
    foreach ($t in "BCES01144", "BCES01229", "BCUS98125", "BCAS20181") { Case "title $t" (New-Folder "$g\t\$t" (Get-DiscFiles $t)) "result: ok", "title: $t", "region: *" }
    Case "encrypted folder" (New-Folder "$g\enc" (Get-DiscFiles -Head "????")) "result: no", "encrypted: yes", "problem: The game's files in this folder are still encrypted*", "note: If you have the disc's .iso*"
    Case "archives missing" (New-Folder "$g\miss" (Get-DiscFiles -Without "music.psarc", "install1/infamous1.psarc_s")) "result: no", "problem: This copy is missing some of the game's files (music.psarc, install1\infamous1.psarc_s). Copy the whole game again."
    $un = Get-DiscFiles -Without $arcs[2], $arcs[3]; $un["PS3_GAME/USRDIR/all_shaders.xpps"] = "x"
    Case "unpacked by a mod tool" (New-Folder "$g\unpacked" $un) $ready
    $half = Get-DiscFiles; $half.Remove("PS3_GAME/PARAM.SFO")
    Case "no PARAM.SFO" (New-Folder "$g\half" $half) "result: no", "problem: This copy is not complete (PS3_GAME\PARAM.SFO is missing)*"
    $in = [ordered]@{}; $all = Get-DiscFiles; foreach ($k in $all.Keys) { if ($k -like "PS3_GAME/*") { $in[$k.Substring(9)] = $all[$k] } }
    Case "PS3_GAME under another name" (New-Folder "$g\renamed" $in) "result: no", "problem: These are the files of the game's PS3_GAME folder*"
    $upd = [ordered]@{ "PARAM.SFO" = (New-Sfo @{ TITLE_ID = "BCES01143"; TITLE = $two; APP_VER = "01.04" }); "USRDIR/EBOOT.BIN" = "SCE" }
    Case "only the update" (New-Folder "$g\upd\BCES01143" $upd) "result: no", "problem: This is only the game's update*"

    # --- other games
    Case "the first inFAMOUS" (New-Folder "$g\one" (Get-DiscFiles "BCES00609" "inFAMOUS$([char]0x2122)")) "result: no", "title: BCES00609", "problem: This is the first inFAMOUS, not inFAMOUS 2."
    Case "another game" (New-Folder "$g\other" (Get-DiscFiles "BCES00001" "Some Game`nWith two lines")) "result: no", "name: Some Game With two lines", "problem: This is Some Game With two lines, not inFAMOUS 2."
    Case "unknown edition" (New-Folder "$g\edition" (Get-DiscFiles "BCES09999")) "result: no", "problem: This edition of inFAMOUS 2 (BCES09999) is not known*", "note: These editions work: *BCES01143 (Europe disc)*"
    [void](New-Folder "$g\many\a other" (Get-DiscFiles "BCES00001" "Some Game")); [void](New-Folder "$g\many\inFAMOUS 2" (Get-DiscFiles))
    Case "two games in a folder" "$g\many" "result: ok", "note: The game was found in $g\many\inFAMOUS 2."

    # --- disc images
    $iso = New-Iso "$g\iso\game.iso" (Get-DiscFiles)
    Case "iso" $iso ($ready + "kind: iso", "encrypted: no", "key: not needed", "size: *")
    Case "folder with only an iso" "$g\iso" "result: no", "problem: The game is in this folder as a file. Choose the file itself: $iso"
    Case "iso two folders down" (Split-Path -Parent (Split-Path -Parent (New-Iso "$g\deepiso\a\b\game.iso" (Get-DiscFiles)))) "result: no", "problem: The game is deeper inside this folder. Choose this instead: *\game.iso"
    $locked = Get-DiscFiles -Head "????"
    $lone = New-Iso "$g\k0\locked.iso" $locked
    Case "encrypted iso, no key" $lone "result: needs", "title: BCES01143", "encrypted: yes", "key: missing", "needs: disc-key", "problem: This disc image is encrypted*", "size: *"
    Put "$g\k0\my key.dkey" $hex
    Case "encrypted iso, a key of another name" $lone "result: needs", "note: There is a key file with another name next to it: my key.dkey.*"
    Case "encrypted iso, key given" $lone "result: ok", "key: found my key.dkey" -Key "$g\k0\my key.dkey"
    Case "encrypted iso, a license given" $lone "result: needs", "needs: disc-key" -Key (& { Put "$g\k0r\x.rap" $rap; "$g\k0r\x.rap" })
    foreach ($e in ".dkey", ".ird") { $f = New-Iso "$g\k$e\locked.iso" $locked; Put "$g\k$e\locked$e" $hex; Case "encrypted iso, $e beside it" $f "result: ok", "encrypted: yes", "key: found locked$e", "note: Whether this key fits*" }
    $f = New-Iso "$g\k2\locked.iso" $locked; Put "$f.dkey" $hex
    Case "encrypted iso, locked.iso.dkey" $f "result: ok", "key: found locked.iso.dkey" -Later "ps3tool finds this one itself; the first step doesn't say so"
    $f = New-Iso "$g\k3\locked.iso" $locked; Put "$g\k3\locked.dkey" ""
    Case "encrypted iso, empty key file" $f "result: needs", "problem: locked.dkey is too short to be a disc key*" -Later "ps3tool refuses it"
    Case "encrypted iso with its key inside (3K3Y)" (New-Iso "$g\k4\locked.iso" $locked -Mark "Encrypted 3K BLD") "result: ok", "key: found in the image itself" -Later "ps3tool finds this one itself"
    Case "iso of another game" (New-Iso "$g\i2\x.iso" (Get-DiscFiles "BCES00001" "Some Game")) "result: no", "problem: This is Some Game, not inFAMOUS 2."
    Case "iso that is no PS3 disc" (New-Iso "$g\i3\x.iso" ([ordered]@{ "SETUP.EXE" = "MZ" })) "result: no", "problem: This disc image is not a PS3 game disc."
    $whole = [IO.File]::ReadAllBytes($iso)
    Put "$g\i4\x.iso" $whole[0..($whole.Length - 5000)]
    Case "iso cut short" "$g\i4\x.iso" "result: no", "problem: This disc image is not complete: 1 MB of it are missing*" -Later "the copy stops at the end of the file"
    Put "$g\i5\x.iso" $whole[0..50000]
    Case "iso cut short early" "$g\i5\x.iso" "result: no", "problem: This disc image is not complete*" -Later "the copy stops at the end of the file"
    Case "iso without its empty end" (New-Iso "$g\i6\x.iso" (Get-DiscFiles) -Sectors 4000000) $ready
    $f = New-Iso "$g\i7\x.iso" (Get-DiscFiles -Head ([string][char]0 * 4)); $b = [IO.File]::ReadAllBytes($f); for ($i = 0; $i -lt $b.Length; $i++) { if ($b[$i] -eq 0x78) { $b[$i] = 0 } }; [IO.File]::WriteAllBytes($f, $b)
    Case "iso with parts not downloaded yet" $f "result: no", "problem: This disc image is not complete: parts of it are still empty*" -Later "Install takes it for an encrypted one and asks for a key"
    Case "iso without the archives" (New-Iso "$g\i8\x.iso" (Get-DiscFiles -Without "core.psarc")) "result: no", "problem: This disc image is missing some of the game's files (core.psarc)*" -Later "Install builds it; play.ps1 then refuses to start"
    Put "$g\i9\x.iso" (New-Object byte[] 200000)
    Case "iso of zeros" "$g\i9\x.iso" "result: no", "problem: This disc image is not complete: parts of it are still empty*"
    Put "$g\i10\x.iso" ("nothing " * 20000)
    Case "iso that is something else" "$g\i10\x.iso" "result: no", "problem: This file can't be read as a disc image*"

    # --- packages
    Case "game package, no license" (New-Pkg "$g\p1\game.pkg" $cid 8.9GB) "result: needs", "kind: pkg", "title: NPUA80638", "region: USA", "name: inFAMOUS 2", "key: missing", "needs: rap $cid", "problem: The digital (PSN) version*Choose your $cid.rap file*", "size: 8.9"
    Case "game package, license given" "$g\p1\game.pkg" "result: ok", "key: found any.rap" -Key (& { Put "$g\p1r\any.rap" $rap; "$g\p1r\any.rap" })
    $f = New-Pkg "$g\p2\game.pkg" $cid 8.9GB; Put "$g\p2\$cid.rap" $rap
    Case "game package, license beside it" $f "result: ok", "key: found $cid.rap"
    Case "folder with only a package" "$g\p2" "result: no", "problem: The game is in this folder as a file. Choose the file itself: $f"
    Case "package cut short" (New-Pkg "$g\p3\game.pkg" $cid 8.9GB 4GB) "result: no", "problem: This package is not complete: 4.9 GB of it are missing*" -Later "ps3tool stops, or writes half files"
    Case "package of the PSN update" (New-Pkg "$g\p4\upd.pkg" $cid 200MB) "result: no", "problem: This package is only an update or DLC for the PSN version (0.2 GB)*" -Later "Install unpacks and builds it, without the game's archives"
    Case "package of the disc's update" (New-Pkg "$g\p5\upd.pkg" "EP9000-BCES01143_00-TEST000000000001" 200MB) "result: no", "problem: This package is an update or DLC for the disc version*", "note: For DLC*"
    Case "package of another game" (New-Pkg "$g\p6\x.pkg" "EP0001-NPEB00001_00-TEST000000000001" 2GB) "result: no", "problem: This package (EP0001-NPEB00001_00-TEST000000000001) is not one of*"
    Put "$g\p7\x.pkg" "not a package at all"
    Case "not a package" "$g\p7\x.pkg" "result: no", "problem: This is not a PS3 package."

    # --- the PSN version's folder
    $psn = New-Folder "$g\psn\NPUA80638" (Get-PsnFiles)
    Case "PSN folder, no license" $psn "result: needs", "kind: psn-folder", "title: NPUA80638", "region: USA", "encrypted: no", "needs: rap $cid", "size: *" -Limit 2000
    Case "PSN folder above, no license" "$g\psn" "result: needs", "note: The game was found in $psn."
    Put "$g\psn\UP9000-NPUA99999_00-TEST000000000001.rap" $rap
    Case "PSN folder, a license of another name" $psn "result: needs", "note: There is a license with another name next to it: UP9000-NPUA99999_00-TEST000000000001.rap.*"
    Case "PSN folder, license given" $psn "result: ok", "key: found UP9000-NPUA99999_00-TEST000000000001.rap" -Key "$g\psn\UP9000-NPUA99999_00-TEST000000000001.rap"
    Case "PSN folder, a disc key given" $psn "result: needs", "needs: rap $cid" -Key "$g\k0\my key.dkey"
    Case "PSN folder that doesn't say its content ID" (New-Folder "$g\psn8\NPUA80638" (Get-PsnFiles -Cid "")) "result: needs", "needs: rap", "problem: *Choose your .rap file*"
    $p2 = New-Folder "$g\psn2\NPUA80638" (Get-PsnFiles); Put "$g\psn2\$cid.rap" $rap
    Case "PSN folder, license beside it" $p2 "result: ok", "key: found $cid.rap", "size: *"
    Put "$g\psn2b\$cid.rap" "12345"; [void](New-Folder "$g\psn2b\NPUA80638" (Get-PsnFiles))
    Case "PSN folder, a broken license" "$g\psn2b\NPUA80638" "result: needs", "problem: $cid.rap is not a license file*" -Later "ps3tool refuses it"
    Case "PSN folder, version 01.00" (New-Folder "$g\psn3\NPEA00318" (Get-PsnFiles "NPEA00318" "01.00")) "result: no", "title: NPEA00318", "region: Europe", "problem: This PSN copy is version 01.00, and the port needs 01.03*"
    Case "PSN folder, no EBOOT.BIN" (New-Folder "$g\psn4\NPUA80638" (Get-PsnFiles -Without "USRDIR/EBOOT.BIN")) "result: no", "problem: This PSN copy is not complete (USRDIR\EBOOT.BIN is missing)*"
    Case "PSN folder without its archives" (New-Folder "$g\psn5\NPUA80638" (Get-PsnFiles -Without "USRDIR/cache/psarc/core.psarc")) "result: no", "problem: This copy is missing some of the game's files (core.psarc)*" -Later "Install builds it; play.ps1 then refuses to start"
    Case "PSN edition the port doesn't know" (New-Folder "$g\psn6\NPEA00319" (Get-PsnFiles "NPEA00319")) "result: no", "problem: This edition of inFAMOUS 2 (NPEA00319) is not known*"
    $hand = [ordered]@{}; $pf = Get-PsnFiles; foreach ($k in $pf.Keys) { $hand["PS3_GAME/$k"] = $pf[$k] }
    Case "PSN copy in a PS3_GAME folder made by hand" (New-Folder "$g\psn7" $hand) "result: needs", "kind: psn-folder", "needs: rap $cid"
    # a game in RPCS3's own folder: its license is there too
    $emu = "$g\RPCS3"; Put "$emu\rpcs3.exe" "MZ"; Put "$emu\dev_hdd0\home\00000001\exdata\$cid.rap" $rap
    $inEmu = New-Folder "$emu\dev_hdd0\game\NPUA80638" (Get-PsnFiles)
    Case "PSN game in RPCS3" $inEmu "result: ok", "key: found $cid.rap"
    Case "RPCS3's own folder" $emu "result: ok", "note: The game was found in $inEmu."
    [IO.File]::WriteAllText((Join-Path $port "config.local.json"), (@{ rpcs3 = $emu } | ConvertTo-Json)); $rp = $emu
    Case "PSN game in RPCS3, which the port knows" $inEmu "result: ok", "key: found $cid.rap"
    Remove-Item -LiteralPath (Join-Path $port "config.local.json"); $rp = ""
    Put (Join-Path $port "eboot\EBOOT_upd104.elf") "ELF"
    Case "PSN folder, unlocked by an install before" $psn "result: ok", "key: not needed"
    Remove-Item -LiteralPath (Join-Path $port "eboot") -Recurse

    # --- a ps3tool.py that is there already: an old one is no reason to refuse a game: the install gets the newest
    if ($python) {
        $py = Join-Path $port "tools-cache\slim\python"; [void][IO.Directory]::CreateDirectory($py)
        $base = [IO.Path]::GetDirectoryName((& $python -I -c "import sys; print(sys._base_executable)"))
        Copy-Item -LiteralPath "$base\Lib\venv\scripts\nt\python.exe" -Destination $py; Put "$py\pyvenv.cfg" "home = $base`n"
        foreach ($t in @(@("old", "decrypt,pkg,pup"), @("new", "decrypt,pkg,pup,iso"))) {
            Put (Join-Path $port "tools\ps3tool.py") "print('usage: ps3tool.py {$($t[1])}')`n"
            $w = @("result: ok"); $l = if ($t[0] -eq "old") { "setup_build.ps1 gets the newest one" } else { "" }
            Case "$($t[0]) ps3tool, encrypted iso" $lone $w -Key "$g\k0\my key.dkey" -Later $l
            Case "$($t[0]) ps3tool, PSN folder" $p2 $w -Later $l
        }
        Remove-Item -LiteralPath (Join-Path $port "tools-cache") -Recurse; Remove-Item -LiteralPath (Join-Path $port "tools\ps3tool.py")
    }

    # --- not a game at all
    foreach ($z in @(@("zip", [byte[]](0x50, 0x4B, 3, 4, 0, 0)), @("rar", [byte[]](0x52, 0x61, 0x72, 0x21, 0x1A, 7)), @("7z", [byte[]](0x37, 0x7A, 0xBC, 0xAF, 0x27, 0x1C)))) {
        Put "$g\z$($z[0])\game.$($z[0])" $z[1]
        Case "packed: $($z[0])" "$g\z$($z[0])\game.$($z[0])" "result: no", "problem: This is a packed file*"
    }
    Put "$g\zz\game.iso" ([byte[]](0x50, 0x4B, 3, 4) + (New-Object byte[] 5000))
    Case "a zip named .iso" "$g\zz\game.iso" "result: no", "problem: This is a packed file*"
    Case "folder with only a zip" "$g\zzip" "result: no", "problem: There is a packed file in this folder (game.zip)*"
    Put "$g\dl\game.iso.crdownload" "abc"
    Case "unfinished download" "$g\dl\game.iso.crdownload" "result: no", "problem: This file is not finished yet (.crdownload)*"
    Case "folder with an unfinished download" "$g\dl" "result: no", "problem: There is an unfinished file in this folder (game.iso.crdownload)*"
    Put "$g\dl2\game.iso" ""; Put "$g\dl2\game.iso.part" "abc"
    Case "empty iso beside its .part" "$g\dl2\game.iso" "result: no", "problem: This file is still being downloaded*"
    Put "$g\dl3\game.iso" ""
    Case "empty file" "$g\dl3\game.iso" "result: no", "problem: This file is empty (0 bytes)*"
    Case "a key picked as the game" "$g\k0\my key.dkey" "result: no", "problem: This is a key file, not the game*"
    Put "$g\txt\a.txt" "hello"
    Case "a text file" "$g\txt\a.txt" "result: no", "problem: This is not a PS3 game*"
    Case "folder without a game" "$g\txt" "result: no", "problem: No PS3 game here. Choose the folder that holds PS3_GAME.", "note: The PSN version's folder*"
    foreach ($x in "a.zip", "b.exe.crdownload", "c.txt", "d.txt") { Put "$g\mixed\$x" "hello" }
    Case "folder full of other things" "$g\mixed" "result: no", "problem: No PS3 game here*"
    Put "$g\mixed\inFAMOUS 2 (Europe).7z" "hello"
    Case "folder full of other things, the game packed" "$g\mixed" "result: no", "problem: There is a packed file in this folder (inFAMOUS 2 (Europe).7z)*"
    [void][IO.Directory]::CreateDirectory("$g\empty")
    Case "empty folder" "$g\empty" "result: no", "problem: This folder is empty*"
    Case "missing file" "$g\nothing\game.iso" "result: no", "problem: game.iso is not there any more*"
    Case "missing drive" "$(@('Q','R','X','B') | Where-Object { -not (Test-Path "${_}:\") } | Select-Object -First 1):\game.iso" "result: no", "problem: game.iso is not there any more*"
    Case "nothing picked" "" "result: no", "problem: No game is chosen yet*"
    Case "path too long" "$g\$('long folder name ' * 16)\game.iso" "result: no", "problem: The path of game.iso is too long*"
    $s = [IO.File]::Open($iso, "Open", "ReadWrite", "None")
    try { Case "file open elsewhere" $iso "result: no", "problem: Another program has game.iso open*" } finally { $s.Close() }
    $deny = New-Iso "$g\deny\game.iso" (Get-DiscFiles)
    $acl = Get-Acl -LiteralPath $deny
    $rule = New-Object Security.AccessControl.FileSystemAccessRule ([Security.Principal.WindowsIdentity]::GetCurrent().User, "ReadData", "Deny")
    $acl.AddAccessRule($rule); Set-Acl -LiteralPath $deny $acl
    try { Case "file that may not be read" $deny "result: no", "problem: Windows doesn't let the port read game.iso*" } finally { [void]$acl.RemoveAccessRule($rule); Set-Acl -LiteralPath $deny $acl }

    # --- the network, without a drive letter
    $unc = "\\localhost\" + $disc.Substring(0, 1) + "`$" + $disc.Substring(2)
    $reach = try { Test-Path -LiteralPath $unc } catch { $false }
    Case "network path" $unc $(if ($reach) { $ready } else { "result: no" }) -Later $(if ($reach) { "" } else { "\\localhost can't be reached here" })

    # --- the port's own copy
    $own = Join-Path $port "game\disc"
    [void](New-Folder $own (Get-DiscFiles))
    Case "the port's own copy" $own $ready
    Put "$own\.port-source.json" '{ "complete": false }'
    Case "own copy not whole, the pick is gone" $own "result: no", "problem: The copy of your game in the port's folder is not whole*" -Later "setup_build.ps1 stops before the checks"
    Put (Join-Path $port "work\setup-source.txt") "$lone`r`n$g\k0\my key.dkey`r`n`r`n"
    Case "own copy not whole, goes on with the pick" $own "result: ok", "kind: iso", "key: found my key.dkey", "note: Setup was stopped before it was done. It goes on with the game you chose then: $lone" -Later "setup_build.ps1 takes the pick from before"

    # --- the script itself
    $r = Invoke-Check $iso "" $port -Watch
    Check "-Out can be read meanwhile" ($r.Peeks -gt 0 -and $r.File[-1] -eq "== exit 0") "$($r.Peeks) looks, $($r.File -join ' | ')"
    $before = @(Get-ChildItem -LiteralPath $port -Recurse -File | ForEach-Object { "$($_.FullName) $($_.Length) $($_.LastWriteTimeUtc.Ticks)" })
    [void](& $ps -NoProfile -ExecutionPolicy Bypass -File (Join-Path $port "tools\check_game.ps1") -Game $psn)
    $after = @(Get-ChildItem -LiteralPath $port -Recurse -File | ForEach-Object { "$($_.FullName) $($_.Length) $($_.LastWriteTimeUtc.Ticks)" })
    Check "nothing is written in the port's folder" (($before -join "|") -eq ($after -join "|"))
    $broken = Join-Path $Work "broken"; [void][IO.Directory]::CreateDirectory("$broken\tools")
    Copy-Item -LiteralPath (Join-Path $port "tools\check_game.ps1") -Destination "$broken\tools"; Put "$broken\tools\setup_common.ps1" "throw 'made to fail'"
    $r = Invoke-Check $iso "" $broken
    Check "an unexpected error" ($r.Exit -eq 1 -and $r.File[-1] -eq "== exit 1" -and $r.Lines.Count -eq 1 -and $r.Lines[0] -like "note: This game could not be checked now (made to fail)*") ($r.File -join " | ")
    Check "every disc title has its update packages" (-not @($KnownTitles.Keys | Where-Object { $_ -like "BC*" -and $SonyUpdates -notcontains $_ }).Count)
} finally {
    if (-not $Keep) { Remove-Item -LiteralPath $Work -Recurse -Force -ErrorAction SilentlyContinue }
}
"slowest: " + (($times | Sort-Object Ms -Descending | Select-Object -First 4 | ForEach-Object { "$($_.Name) $($_.Ms) ms" }) -join ", ")
"$ran cases, $bad failed"
exit $(if ($bad) { 1 } else { 0 })
