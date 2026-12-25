# What is this game copy, and can Install use it? Asked by "inFAMOUS 2.exe" as soon as a game is picked, before Install
# is pressed. It only looks: it changes, unpacks and decrypts nothing.
#   tools\check_game.ps1 -Game <folder | .iso | .pkg> [-Key <.dkey | .ird | .rap>] [-Out <file>]
# Lines on stdout, in UTF-8. Only what is known is said:
#   kind: folder | iso | pkg | psn-folder
#   title: BCES01143          region: Europe          name: inFAMOUS 2
#   encrypted: yes | no
#   result: ok | needs | no
#   key: found <file name> | missing | not needed     (a disc key, or the PSN version's license)
#   needs: disc-key  |  needs: rap <content id>       (with "result: needs")
#   problem: <what is wrong, and what to do>          (with "needs" and "no")
#   note: <one more thing to know>                    (none, one or more)
#   size: 8.9                                         (GB; last, and left out when counting takes longer than a second)
# -Out: the same lines go into this file too (UTF-8, no BOM, written line by line, others can read it meanwhile). Its last
# line is always "== exit <code>". Without -Out nothing is written.
# Exit code 0: checked, also when the game is no good. 1: the check itself went wrong: a "note:" says why, and there may
# be no "result:". Install then has to find out by itself, as before.
#
# The readers are those of the real install (tools\setup_common.ps1), so both see the same game. Where Install finds a
# fault only later (tools\setup_build.ps1, tools\game_source.py, tools\play.ps1), it is said here already.
# Whether a disc key or license is the right one is not checked here: only that there is one.
param([string]$Game = "", [string]$Key = "", [string]$Out = "")
$ErrorActionPreference = "Stop"
if ([Console]::IsOutputRedirected) { [Console]::OutputEncoding = New-Object Text.UTF8Encoding $false }
$root = Split-Path -Parent $PSScriptRoot

# endings browsers and download programs give a file until it is whole
$Unfinished = ".part", ".crdownload", ".download", ".partial", ".opdownload", ".!ut", ".!qb", ".bc!", ".aria2"
$Packed = ".zip", ".rar", ".7z"
$Archives = "core.psarc", "music.psarc", "install1/infamous1.psarc_s", "install2/infamous2.psarc_s"
$SearchMs = 800      # how long a folder without a game is searched for one deeper inside
$SizeMs = 1000       # how long a folder's files are counted

$log = $null
function Say([string]$Name, [string]$Text) {
    $line = "${Name}: " + ($Text -replace '[\r\n\t]+', ' ').Trim()
    if ($script:log) { $script:log.WriteLine($line) }
    $line
}

# ---------------------------------------------------------------- the answer

function New-Answer {
    [pscustomobject]@{ Result = "ok"; Kind = ""; Title = ""; Region = ""; Name = ""; Encrypted = ""; Key = ""; Needs = ""; Problem = ""
                       Notes = @(); SizeOf = ""; Tool = "" }   # (Tool: what ps3tool has to be able to do, "iso" or "psn-rap")
}
function Set-No($A, [string]$Why, [string]$Note = "") {
    $A.Result = "no"; $A.Key = ""; $A.Needs = ""; $A.Problem = $Why
    if ($Note) { $A.Notes += $Note }
    $A
}
function Set-Needs($A, [string]$What, [string]$Why, [string]$Note = "") {
    $A.Result = "needs"; $A.Key = "missing"; $A.Needs = $What; $A.Problem = $Why
    if ($Note) { $A.Notes += $Note }
    $A
}

# The game's title, region and name. "" when Install takes this title, else why not.
function Set-Title($A, [string]$Title, $Sfo) {
    $A.Title = $Title
    $A.Name = if ($Sfo) { (([string]$Sfo["TITLE"]) -replace "[$([char]0x2122)$([char]0xAE)]", "" -replace '\s+', ' ').Trim() } else { "" }
    $known = if ($Title) { $script:KnownTitles[$Title] } else { "" }
    if ($known) {
        $A.Region = ($known -split ' ')[0]; $A.Name = "inFAMOUS 2"
        if ($script:TestedTitles -notcontains $Title) { $A.Notes += "Few players have tried this edition so far. Please tell us on the port's GitHub page how it goes." }
        return ""
    }
    if ($A.Name -match '^infamous 2( \(digital\))?$') {
        $A.Notes += "These editions work: $(($script:KnownTitles.Keys | Sort-Object | ForEach-Object { "$_ ($($script:KnownTitles[$_]))" }) -join ', ')."
        return "This edition of inFAMOUS 2 ($Title) is not known to the port yet. Please tell us about it on the port's GitHub page."
    }
    if ($A.Name -eq "infamous") { return "This is the first inFAMOUS, not inFAMOUS 2." }
    if ($A.Name -or $Title) { return "This is $(if ($A.Name) { $A.Name } else { $Title }), not inFAMOUS 2." }
    "This copy doesn't say which game it is. Copy your game again."
}

# ---------------------------------------------------------------- small helpers

function Format-Gb([double]$Bytes) { ($Bytes / 1GB).ToString("0.0", [Globalization.CultureInfo]::InvariantCulture) }
function Format-Size([double]$Bytes) {
    if ($Bytes -ge 0.05GB) { "$(Format-Gb $Bytes) GB" } else { "$([math]::Max(1, [math]::Ceiling($Bytes / 1MB))) MB" }
}
# a big-endian number out of a package's header
function Read-Big([byte[]]$B, [int]$At) { [double]$v = 0; for ($i = 0; $i -lt 8; $i++) { $v = $v * 256 + $B[$At + $i] }; $v }
function Test-Zero([byte[]]$B) { foreach ($x in $B) { if ($x) { return $false } }; [bool]$B.Length }

# Why Windows did not let a file or folder be read, for the player
function Get-ReadProblem($Err, [string]$Name) {
    $e = $Err.Exception.GetBaseException()
    if ($e -is [UnauthorizedAccessException]) { return "Windows doesn't let the port read $Name. Copy your game to a folder of your own, and choose it there." }
    if (($e.HResult -band 0xFFFF) -in 32, 33) { return "Another program has $Name open. Close it, or wait until its download or copy is done, then choose the file again." }
    "$Name can't be read: $($e.Message.Trim().TrimEnd('.')). Copy your game to another drive, and choose it there."
}

# ---------------------------------------------------------------- the key of a disc image, the license of a PSN copy

# Is the file $File long enough to be one at all? (Only its length is looked at. A license has 16 bytes; a disc key 16
# bytes or 32 digits; an .ird more.)
function Test-KeySize([string]$File, [switch]$License) {
    $n = (Get-Item -LiteralPath $File -Force).Length
    if ($License) { $n -eq 16 } else { $n -ge 16 }
}
function Set-DiscKey($A, [string]$Iso, [string]$Key) {
    $file = $null
    if ($Key -and $Key -notlike "*.rap") { $file = $Key }   # (run_steps.ps1 hands an .rap over as a license)
    if (-not $file) { $file = Find-DiscKeyNear $Iso }
    if (-not $file) { foreach ($e in ".dkey", ".key", ".ird") { if (Test-Path -LiteralPath "$Iso$e" -PathType Leaf) { $file = "$Iso$e"; break } } }   # (ps3tool takes game.iso.dkey too)
    $A.Tool = "iso"
    if ($file -and (Test-KeySize $file)) { $A.Key = "found $(Split-Path -Leaf $file)"; $A.Notes += "Whether this key fits your disc is checked first thing after you press Install."; return $A }
    if ($file) { return (Set-Needs $A "disc-key" "$(Split-Path -Leaf $file) is too short to be a disc key. Choose this disc's key file: .dkey or .ird.") }
    # a 3K3Y image says in its first sectors that it carries its key; ps3tool takes it from there
    $fs = [IO.File]::OpenRead($Iso)
    try { $mark = [Text.Encoding]::ASCII.GetString((Read-IsoBytes $fs 0xF70 16)) } finally { $fs.Close() }
    if ($mark -in "Encrypted 3K BLD", "Encrypted 3K ISO") { $A.Key = "found in the image itself"; return $A }
    $other = @(Get-ChildItem -LiteralPath (Split-Path -Parent $Iso) -File -ErrorAction SilentlyContinue | Where-Object { $_.Extension -in ".dkey", ".ird" })
    Set-Needs $A "disc-key" "This disc image is encrypted, and its key was not found inside it or next to it. Choose the key file: .dkey or .ird. It was made when the disc was copied." `
        $(if ($other.Count) { "There is a key file with another name next to it: $($other[0].Name). Choose it if it belongs to this disc." })
}
# $Source: the game's folder or the .pkg
function Set-License($A, [string]$Source, [string]$ContentId, [string]$Key, [string]$Rpcs3) {
    . (Join-Path $PSScriptRoot "decrypt.ps1")   # (here, not at the top: it has variables In and Out of its own)
    if ((Test-Path -LiteralPath (Join-Path $root "eboot\EBOOT_upd104.elf")) -or (Get-DecryptorTemplate)) { $A.Key = "not needed"; return $A }
    $A.Tool = "psn-rap"
    $own = if ($ContentId) { Join-Path $root "game\gamedata\dev_hdd0\home\00000001\exdata\$ContentId.rap" } else { "" }
    $file = if ($Key -like "*.rap") { $Key } else { Find-RapNear $Source $ContentId }
    if (-not $file -and $own -and (Test-Path -LiteralPath $own)) { $file = $own }
    if ($file -and (Test-KeySize $file -License)) { $A.Key = "found $(Split-Path -Leaf $file)"; return $A }
    if ($file) { return (Set-Needs $A "rap $ContentId" "$(Split-Path -Leaf $file) is not a license file (one has 16 bytes). Choose the .rap file your PS3 or RPCS3 uses for this game.") }
    $there = Find-DigitalLicense $(if ($Rpcs3) { $Rpcs3 } else { Get-Rpcs3OfGame $Source }) $ContentId   # (as tools\setup_build.ps1)
    if ($there) { $A.Key = "found $(Split-Path -Leaf $there)"; $A.Tool = ""; return $A }
    # not where Install looks by itself, but perhaps where the player has it
    $maybe = Find-DigitalLicense (Get-Rpcs3OfGame $Source) $ContentId
    $note = if ($maybe) { "Your RPCS3 has it: choose $maybe." }
    else {
        $dir = if (Test-Path -LiteralPath $Source -PathType Container) { $Source } else { Split-Path -Parent $Source }
        $x = @(foreach ($d in $dir, (Split-Path -Parent $dir)) { if ($d) { Get-ChildItem -LiteralPath $d -File -Filter "*.rap" -ErrorAction SilentlyContinue } })
        if ($x.Count) { "There is a license with another name next to it: $($x[0].Name). Choose it if it belongs to this game." }
    }
    Set-Needs $A "rap $ContentId" "The digital (PSN) version is unlocked with your own license for it. Choose your $ContentId.rap file, the one your PS3 or RPCS3 uses for this game." $note
}
# ---------------------------------------------------------------- a file: .iso, .pkg, or something else

# How many bytes a disc image lacks: 0 when every file in it is there. An image that is only shorter than its volume
# descriptor says (its empty end was left out) lacks nothing.
function Get-IsoMissing([string]$Iso) {
    $have = (Get-Item -LiteralPath $Iso -Force).Length
    $fs = [IO.File]::OpenRead($Iso)
    try {
        $d = Read-IsoBytes $fs 32768 2048
        if ($d.Length -lt 2048 -or [Text.Encoding]::ASCII.GetString($d, 1, 5) -ne "CD001") { return 0 }
        $miss = [long][BitConverter]::ToUInt32($d, 80) * 2048 - $have
        if ($miss -le 0) { return 0 }
        $top = Find-IsoEntry $Iso ""
        if (-not $top) { return $miss }
        $todo = New-Object Collections.Queue; $todo.Enqueue($top); $seen = @{}
        while ($todo.Count) {
            $e = $todo.Dequeue()
            if ($seen[$e.Lba]) { continue }
            $seen[$e.Lba] = $true
            if ([long]$e.Lba * 2048 + $e.Size -gt $have) { return $miss }
            $b = Read-IsoBytes $fs ([long]$e.Lba * 2048) ([int][Math]::Min($e.Size, 4MB))
            $at = 0
            while ($at + 33 -lt $b.Length) {
                if ($b[$at] -eq 0) { $at = ([Math]::Floor($at / 2048) + 1) * 2048; continue }   # (the rest of a sector)
                $lba = [BitConverter]::ToUInt32($b, $at + 2); $size = [BitConverter]::ToUInt32($b, $at + 10)
                if ($size -and [long]$lba * 2048 + $size -gt $have) { return $miss }
                if (($b[$at + 25] -band 2) -and -not ($b[$at + 32] -eq 1 -and $b[$at + 33] -le 1)) { $todo.Enqueue(@{ Lba = $lba; Size = $size }) }   # (not "." and "..")
                $at += $b[$at]
            }
        }
        0
    } finally { $fs.Close() }
}

function Get-IsoAnswer($A, [string]$Path, [string]$Key) {
    $src = Get-GameSource $Path
    $A.Kind = "iso"
    $miss = Get-IsoMissing $Path
    if ($miss) { return (Set-No $A "This disc image is not complete: $(Format-Size $miss) of it are missing. Wait until its download or copy is done, or copy it again.") }
    if ($src.Problem -like "*can't be read (*") { return (Set-No $A "This disc image can't be read. Copy it to another drive, or copy the disc again.") }
    if ($src.Problem) { return (Set-No $A "This disc image is not a PS3 game disc.") }
    $why = if ($src.Sfo) { Set-Title $A $src.Title $src.Sfo } else { "" }
    if ($why) { return (Set-No $A $why) }
    $A.Encrypted = if ($src.Encrypted) { "yes" } else { "no" }
    # The game's main archives. Without them, or with other files in their place, the game does not start (tools\play.ps1).
    $gone = @(); $bad = @(); $blank = $false
    foreach ($f in $Archives) {
        $h = Read-IsoHead $Path "PS3_GAME/USRDIR/cache/psarc/$f" 2048
        if ($null -eq $h) { if ($f -notlike "install*") { $gone += $f } }
        elseif (Test-Zero $h) { $blank = $true }
        elseif (-not $src.Encrypted -and [Text.Encoding]::ASCII.GetString($h, 0, [Math]::Min(4, $h.Length)) -ne "PSAR") { $bad += $f }
    }
    if ($blank) { return (Set-No $A "This disc image is not complete: parts of it are still empty. Wait until its download or copy is done, or copy it again.") }
    if ($src.Sfo -and $gone.Count) { return (Set-No $A "This disc image is missing some of the game's files ($($gone -join ', ')). Copy the disc again.") }
    if ($bad.Count) { return (Set-No $A "This disc image is damaged ($($bad -join ', ') can't be read). Copy the disc again.") }
    if ($src.Encrypted) { return (Set-DiscKey $A $Path $Key) }
    $A.Key = "not needed"
    $A
}

function Get-PkgAnswer($A, [string]$Path, [string]$Key, [string]$Rpcs3) {
    $A.Kind = "pkg"
    $src = Get-GameSource $Path
    if (-not $src.ContentId) { return (Set-No $A "This is not a PS3 package.") }
    $A.Encrypted = "yes"
    $why = Set-Title $A $src.Title $null
    if ($why) { return (Set-No $A "This package ($($src.ContentId)) is not one of the inFAMOUS 2 packages the port knows. Choose the package of the game itself.") }
    if ($src.Problem) {   # (a disc's title: there is no package of the disc game itself)
        return (Set-No $A "This package is an update or DLC for the disc version, not the game. Choose your game's folder or its .iso: the port gets the updates by itself." `
                         "For DLC, put its *.edat files into the port's folder dlc, or install the package in RPCS3.")
    }
    $fs = [IO.File]::OpenRead($Path)
    try { $h = Read-IsoBytes $fs 0 0x30; $have = $fs.Length } finally { $fs.Close() }
    $data = Read-Big $h 0x28; $end = (Read-Big $h 0x20) + $data
    if ($end -gt $have) { return (Set-No $A "This package is not complete: $(Format-Size ($end - $have)) of it are missing. Wait until its download is done, or download it again from your PlayStation account.") }
    # the game itself has about 9 GB; its update and its DLC have the same title in their packages, but are small
    if ($data -lt 1GB) { return (Set-No $A "This package is only an update or DLC for the PSN version ($(Format-Size $data)), not the game. Choose the package of the game itself.") }
    $A.Notes += "The port needs version 01.03 of the PSN game. Which version is in the package shows only when it is unpacked."
    Set-License $A $Path $src.ContentId $Key $Rpcs3
}

function Get-FileAnswer($A, [string]$Path, [string]$Key, [string]$Rpcs3) {
    $name = Split-Path -Leaf $Path; $ext = [IO.Path]::GetExtension($Path).ToLowerInvariant()
    $A.SizeOf = $Path
    if ($Unfinished -contains $ext) { return (Set-No $A "This file is not finished yet ($ext). Wait until its download or copy is done, then choose the finished file.") }
    if (-not (Get-Item -LiteralPath $Path -Force).Length) {
        $A.SizeOf = ""
        if (Test-Path -LiteralPath "$Path.part") { return (Set-No $A "This file is still being downloaded. Wait until that is done, then choose it again.") }
        return (Set-No $A "This file is empty (0 bytes). Download or copy it again.")
    }
    try { $fs = [IO.File]::OpenRead($Path); try { $h = Read-IsoBytes $fs 0 16; $vol = Read-IsoBytes $fs 32768 65536 } finally { $fs.Close() } }
    catch { return (Set-No $A (Get-ReadProblem $_ $name)) }
    $start = [BitConverter]::ToString($h)
    if ($start -like "7F-50-4B-47*") { return (Get-PkgAnswer $A $Path $Key $Rpcs3) }
    if ($vol.Length -ge 6 -and [Text.Encoding]::ASCII.GetString($vol, 1, 5) -eq "CD001") { return (Get-IsoAnswer $A $Path $Key) }
    # none that Install takes: what is it?
    if ($start -like "50-4B-*" -or $start -like "52-61-72-21*" -or $start -like "37-7A-BC-AF*" -or $Packed -contains $ext) {
        return (Set-No $A "This is a packed file (zip, rar or 7z). Unpack it first, then choose the folder or the .iso that comes out.")
    }
    if ($ext -in ".dkey", ".ird", ".key", ".rap") { return (Set-No $A "This is a key file, not the game. Choose the game first: its folder, its .iso or its .pkg file.") }
    $in = Get-GameAround (Split-Path -Parent $Path)
    if ($in) { return (Set-No $A "This is only one file of the game. Choose the whole folder instead: $in") }
    if ($ext -eq ".pkg") { $A.Kind = "pkg"; return (Set-No $A "This is not a PS3 package.") }
    if ($ext -ne ".iso") { return (Set-No $A "This is not a PS3 game. Choose the game's folder, its .iso or its .pkg file.") }
    $A.Kind = "iso"
    if (Test-Zero $vol) { return (Set-No $A "This disc image is not complete: parts of it are still empty. Wait until its download or copy is done, or copy it again.") }
    Set-No $A "This file can't be read as a disc image. Copy the disc again, as an .iso file."
}

# ---------------------------------------------------------------- a folder

# The game's folder when $Dir is a folder inside it (PS3_GAME\USRDIR ...), else ""
function Get-GameAround([string]$Dir) {
    $p = $Dir
    for ($i = 0; $i -lt 5 -and $p; $i++) {
        $g = Get-GameRoot $p
        if ($g -and ("$Dir\").StartsWith("$g\", [StringComparison]::OrdinalIgnoreCase)) { return $p }
        $p = Split-Path -Parent $p
    }
    ""
}

# The first .iso or .pkg among $Files that Install could use: @{ File; Answer }. When none is good, the first one.
function Find-GameFile($Files, [string]$Rpcs3) {
    $first = $null; $sw = [Diagnostics.Stopwatch]::StartNew()
    foreach ($f in $Files) {
        if ($f.Extension -notin ".iso", ".pkg" -or $sw.ElapsedMilliseconds -gt $SearchMs) { continue }
        $x = @{ File = $f.FullName; Answer = (Get-FileAnswer (New-Answer) $f.FullName "" $Rpcs3) }
        if ($x.Answer.Result -ne "no") { return $x }
        if (-not $first) { $first = $x }
    }
    $first
}

# inFAMOUS 2 somewhere below $Top, up to 5 folders deep: its folder or its .iso / .pkg, else "". Links are not followed.
function Find-GameBelow([string]$Top, [string]$Rpcs3) {
    $sw = [Diagnostics.Stopwatch]::StartNew(); $files = @()
    $todo = New-Object Collections.Queue; $todo.Enqueue(@($Top, 0))
    while ($todo.Count -and $sw.ElapsedMilliseconds -lt $SearchMs) {
        $dir, $deep = $todo.Dequeue()
        if ($deep) {
            $g = Get-GameRoot $dir
            if ($g) {
                try { if ($script:KnownTitles[[string](Read-Sfo (Join-Path $g "PARAM.SFO"))["TITLE_ID"]]) { return $dir } } catch {}
                continue
            }
        }
        try {
            foreach ($e in (New-Object IO.DirectoryInfo $dir).EnumerateFileSystemInfos()) {
                if ($sw.ElapsedMilliseconds -gt $SearchMs) { break }
                if ($e -is [IO.FileInfo]) { if ($deep -and $e.Extension -in ".iso", ".pkg") { $files += $e } }
                elseif ($deep -lt 5 -and -not ($e.Attributes -band [IO.FileAttributes]::ReparsePoint)) { $todo.Enqueue(@($e.FullName, ($deep + 1))) }
            }
        } catch {}   # (a folder that may not be read)
    }
    $x = Find-GameFile $files $Rpcs3
    if ($x -and $x.Answer.Result -ne "no") { return $x.File }
    ""
}

# A folder Install would not take: why, and what to choose instead
function Get-FolderProblem($A, [string]$Path, $Src, [string]$Rpcs3) {
    try { $in = @((New-Object IO.DirectoryInfo "$Path\").GetFileSystemInfos() | Sort-Object Name) } catch { return (Set-No $A (Get-ReadProblem $_ "this folder")) }
    if (-not $in.Count) { return (Set-No $A "This folder is empty. Choose the folder that holds PS3_GAME, or the game's .iso or .pkg file.") }
    $files = @($in | Where-Object { $_ -is [IO.FileInfo] })
    $other = [bool]$Src.Sfo   # (another game: this folder itself, or the first one of several in it)
    if (-not $other -or $Src.Folder -like "$([WildcardPattern]::Escape($Path.TrimEnd('\')))\*") {
        $x = Find-GameFile $files $Rpcs3
        if ($x -and $x.Answer.Result -ne "no") { return (Set-No $A "The game is in this folder as a file. Choose the file itself: $($x.File)") }
        $around = if ($other) { "" } else { Get-GameAround $Path }
        if ($around) { return (Set-No $A "This is only a part of the game. Choose the whole folder instead: $around") }
        $below = Find-GameBelow $Path $Rpcs3
        if ($below) { return (Set-No $A "The game is deeper inside this folder. Choose this instead: $below") }
        if ($x -and -not $other) {   # (the only .iso or .pkg here is no good: what is wrong with it)
            $x.Answer.SizeOf = ""
            $x.Answer.Notes += "This is about the file $(Split-Path -Leaf $x.File) in this folder."
            return $x.Answer
        }
    }
    if ($other) { return (Set-No $A (Set-Title $A $Src.Title $Src.Sfo)) }
    if ($Src.Problem -like "*PARAM.SFO can't be read*") { return (Set-No $A "This copy is damaged or not complete (its PARAM.SFO can't be read). Copy the whole game again.") }
    # a PARAM.SFO right here, but no whole game
    $sfo = $null; try { $sfo = Read-Sfo (Join-Path $Path "PARAM.SFO") } catch {}
    if ($sfo) {
        $why = Set-Title $A ([string]$sfo["TITLE_ID"]) $sfo
        if ($why) { return (Set-No $A $why) }
        if ($A.Title -like "NP*") { return (Set-No $A "This PSN copy is not complete (USRDIR\EBOOT.BIN is missing). Copy the whole $($A.Title) folder again.") }
        if (Test-Path -LiteralPath (Join-Path $Path "USRDIR\cache\psarc\core.psarc")) { return (Set-No $A "These are the files of the game's PS3_GAME folder. Name this folder PS3_GAME again, then choose it.") }
        return (Set-No $A "This is only the game's update, as RPCS3 keeps it, not the game. Choose the folder that holds PS3_GAME, or the game's .iso.")
    }
    if (Test-Path -LiteralPath (Join-Path $Path "PS3_GAME") -PathType Container) { return (Set-No $A "This copy is not complete (PS3_GAME\PARAM.SFO is missing). Copy the whole game again.") }
    # (a folder full of other things says nothing about the game, unless a name does)
    $files = @($files | Where-Object { $in.Count -le 3 -or $_.Name -like "*infamous*" })
    foreach ($f in $files) { if ($Unfinished -contains $f.Extension.ToLowerInvariant()) { return (Set-No $A "There is an unfinished file in this folder ($($f.Name)), but no game yet. Wait until its download or copy is done.") } }
    foreach ($f in $files) { if ($Packed -contains $f.Extension.ToLowerInvariant()) { return (Set-No $A "There is a packed file in this folder ($($f.Name)), but no game. Unpack it first, then choose the folder or the .iso that comes out.") } }
    Set-No $A "No PS3 game here. Choose the folder that holds PS3_GAME." "The PSN version's folder is named NPUA80638 or NPEA00318. An .iso or a .pkg file works too."
}

function Get-FolderAnswer($A, [string]$Path, [string]$Key, [string]$Rpcs3) {
    $A.Kind = "folder"
    $src = Get-GameSource $Path $Rpcs3
    if ($src.Problem -or -not $script:KnownTitles[$src.Title]) { return (Get-FolderProblem $A $Path $src $Rpcs3) }
    [void](Set-Title $A $src.Title $src.Sfo)
    $gr = Get-GameRoot $src.Folder
    $psn = $src.Title -like "NP*"
    $A.SizeOf = if ($psn) { $gr } else { $src.Folder }
    if ($src.Folder.TrimEnd('\') -ne $Path.TrimEnd('\') -and (Split-Path -Leaf $Path) -ne "PS3_GAME") { $A.Notes += "The game was found in $($src.Folder)." }
    if ($psn) {
        $A.Kind = "psn-folder"
        if (-not (Get-DigitalGameDir $src.Folder $Rpcs3 $src.Title)) { return (Set-No $A "This PSN copy is not complete (USRDIR\EBOOT.BIN is missing). Choose the $($src.Title) folder itself.") }
        $ver = [string]$src.Sfo["APP_VER"]
        if ($ver -ne "01.03") { return (Set-No $A "This PSN copy is version $ver, and the port needs 01.03. Install the game's update in RPCS3 or on your PS3, then choose the $($src.Title) folder again.") }
    }
    # (Install asks this only for a disc copy; a PSN copy without these files is built, and then does not start: play.ps1)
    $gp = Get-GameFileProblems $src.Folder $src.Title
    if ($gp -like "*still encrypted*") {
        $A.Encrypted = "yes"
        return (Set-No $A "The game's files in this folder are still encrypted or damaged. The port needs a decrypted copy, the same kind RPCS3 uses." `
                         $(if (-not $psn) { "If you have the disc's .iso and its key file (.dkey or .ird), choose the .iso: the port decrypts it for you." }))
    }
    if ($gp) {
        $list = if ($gp -match '\(([^()]+) in [^()]+\)') { " ($($Matches[1]))" } else { "" }
        return (Set-No $A "This copy is missing some of the game's files$list. Copy the whole game again.")
    }
    $A.Encrypted = "no"
    if ($psn) { return (Set-License $A $src.Folder $src.ContentId $Key $Rpcs3) }
    $A.Key = "not needed"
    $A
}

# ---------------------------------------------------------------- what was picked

function Get-Answer([string]$Path, [string]$Key, [string]$Rpcs3) {
    $a = New-Answer
    if (-not $Path) { return (Set-No $a "No game is chosen yet. Choose the game's folder, its .iso or its .pkg file.") }
    # The port's own copy (an install again). When Setup was stopped before it was whole, Install goes on with the game
    # that was chosen then: tools\setup_build.ps1
    if ($Path.TrimEnd('\') -in (Join-Path $root "game\disc"), (Join-Path $root "game\psn") -and (Get-OwnCopy $root) -ne "whole") {
        $was = Read-SetupPick $root
        if ($was) {
            $a = Get-Answer $was.Source $(if ($Key) { $Key } elseif ($was.DiscKey) { $was.DiscKey } else { $was.Rap }) $Rpcs3
            $a.Notes += "Setup was stopped before it was done. It goes on with the game you chose then: $($was.Source)"
            return $a
        }
        if ((Get-OwnCopy $root) -eq "part") { return (Set-No $a "The copy of your game in the port's folder is not whole, because Setup was stopped. Choose your game again: its folder, .iso or .pkg.") }
    }
    $name = Split-Path -Leaf $Path; if (-not $name) { $name = $Path }
    $there = try { Test-Path -LiteralPath $Path } catch { $false }
    if (-not $there) {
        if ($Path.Length -ge 248) { return (Set-No $a "The path of $name is too long for Windows. Move your game to a folder with a short path, for example C:\Games, and choose it there.") }
        return (Set-No $a "$name is not there any more. Is its drive still connected?")
    }
    $a = if (Test-Path -LiteralPath $Path -PathType Container) { Get-FolderAnswer $a $Path $Key $Rpcs3 } else { Get-FileAnswer $a $Path $Key $Rpcs3 }
    if ($a.Result -ne "no") {
        try { if ((New-Object IO.DriveInfo ([IO.Path]::GetPathRoot($Path))).DriveType -eq "Network") { $a.Notes += "Your game is on a network drive: copying it into the port's folder can take longer." } } catch {}
    }
    $a
}

# GB of a file, or of a folder's files ("" when that takes too long)
function Get-SizeText([string]$Path) {
    if (Test-Path -LiteralPath $Path -PathType Leaf) { return (Format-Gb (Get-Item -LiteralPath $Path -Force).Length) }
    $sw = [Diagnostics.Stopwatch]::StartNew(); [long]$n = 0
    foreach ($f in (New-Object IO.DirectoryInfo "$Path\").EnumerateFiles("*", [IO.SearchOption]::AllDirectories)) {
        $n += $f.Length
        if ($sw.ElapsedMilliseconds -gt $SizeMs) { return "" }
    }
    Format-Gb $n
}

# a path as the player gave it, made whole; "" for none
function Get-WholePath([string]$P) {
    $P = $P.Trim().Trim('"')
    if (-not $P) { return "" }
    try { $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($P) } catch { $P }
}

$code = 0
try {
    if ($Out) {
        $fs = [IO.File]::Open((Get-WholePath $Out), [IO.FileMode]::Create, [IO.FileAccess]::Write, ([IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete))
        $log = New-Object IO.StreamWriter($fs, (New-Object Text.UTF8Encoding $false))
        $log.AutoFlush = $true
    }
    . (Join-Path $PSScriptRoot "setup_common.ps1")
    $pick = Get-WholePath $Game
    if ($pick.Length -gt 3) { $pick = $pick.TrimEnd('\') }
    $keyFile = Get-WholePath $Key
    if ($keyFile -and -not (Test-Path -LiteralPath $keyFile -PathType Leaf)) { $keyFile = "" }
    $rpcs3 = ""   # (the one tools\run_steps.ps1 hands to Install)
    try {
        $r = [string]([IO.File]::ReadAllText((Join-Path $root "config.local.json")) | ConvertFrom-Json).rpcs3
        if ($r -and (Test-Path -LiteralPath (Join-Path $r "rpcs3.exe"))) { $rpcs3 = $r }
    } catch {}

    $a = Get-Answer $pick $keyFile $rpcs3
    if ($a.Kind) { Say "kind" $a.Kind }
    if ($a.Title) { Say "title" $a.Title }
    if ($a.Region) { Say "region" $a.Region }
    if ($a.Name) { Say "name" $a.Name }
    if ($a.Encrypted) { Say "encrypted" $a.Encrypted }
    Say "result" $a.Result
    if ($a.Key) { Say "key" $a.Key }
    if ($a.Needs) { Say "needs" $a.Needs }
    if ($a.Problem) { Say "problem" $a.Problem }
    foreach ($n in $a.Notes) { Say "note" $n }
    if ($a.SizeOf) { $s = try { Get-SizeText $a.SizeOf } catch { "" }; if ($s) { Say "size" $s } }
} catch {
    $code = 1
    Say "note" "This game could not be checked now ($($_.Exception.GetBaseException().Message.Trim().TrimEnd('.'))). It is checked when you press Install."
} finally {
    if ($log) { $log.WriteLine("== exit $code"); $log.Close() }
}
exit $code
