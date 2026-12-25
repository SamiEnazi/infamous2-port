# Puts the HD texture pack the player downloaded (README.md, "HD Texture Pack support") into <port>\hdtex and turns it
# on in settings.ini. It downloads nothing: it only takes the zip it is given.
#   tools\add_hdtex.ps1 -Zip <the downloaded zip> [-Out <file that gets the same lines>]
# Lines: "progress: n% unpacking the HD textures", last "== done" or "== FAILED: <why + what to do>".
# -Out: the lines in that file too (UTF-8, flushed one by one), then "== exit <code>".
# Stopped half-way? Run it again: a file that is there with the right size is skipped, a half-written one is *.part.
param([string]$Zip = "", [string]$Out = "")
$ErrorActionPreference = "Stop"
if ([Console]::IsOutputRedirected) { try { [Console]::OutputEncoding = [Text.Encoding]::UTF8 } catch {} }
$root = Split-Path -Parent $PSScriptRoot
$script:outLog = $null
$script:code = 1

function Say([string]$Line) {
    Write-Output $Line
    if ($script:outLog) { try { $script:outLog.WriteLine($Line) } catch {} }
}
function Stop-Add([string]$Why) { throw (New-Object System.ApplicationException $Why) }

$again = "Download it again from the link in the README, wait until the browser says it is finished, and choose the new file."
$notPack = "Choose the HD texture pack's zip, the one from the link in the README (about 894 MB)."

# settings.ini, as the window's settings do it (tools\installer\settings.cpp): every other line stays byte for byte
function Set-HdSetting {
    $ini = Join-Path $root "settings.ini"
    $latin = [Text.Encoding]::GetEncoding(28591)   # one byte = one character: nothing is re-encoded
    $text = ""
    if (Test-Path -LiteralPath $ini) { $text = $latin.GetString([IO.File]::ReadAllBytes($ini)) }
    # settings of an older version that Play still has to copy in: a new settings.ini here would keep them out
    elseif ($env:APPDATA -and -not (Test-Path -LiteralPath (Join-Path $root "work\settings-moved-in.txt")) -and
            (Test-Path -LiteralPath (Join-Path $env:APPDATA "inFAMOUS2-port\settings.ini"))) { return $false }
    $nl = if ($text -match "`n" -and $text -notmatch "`r`n") { "`n" } else { "`r`n" }
    $lines = New-Object System.Collections.Generic.List[string]   # each with its own line end
    foreach ($m in [regex]::Matches($text, "[^\n]*\n|[^\n]+$")) { $lines.Add($m.Value) }
    $bom = "(?:\xEF\xBB\xBF)?"
    function Get-Ini([string]$Key) {
        foreach ($l in $lines) { if ($l -cmatch "^$bom[ \t]*$Key=([^\r\n]*)") { return $Matches[1].Trim() } }
        ""
    }
    function Put-Ini([string]$Key, [string]$Value) {
        $done = $false
        for ($i = 0; $i -lt $lines.Count; $i++) {
            if ($lines[$i] -cmatch "^($bom)[ \t]*$Key=[^\r\n]*(\r?\n)?$") { $lines[$i] = "$($Matches[1])$Key=$Value$($Matches[2])"; $done = $true }
        }
        if ($done) { return }
        if ($lines.Count -and $lines[$lines.Count - 1] -notmatch "\n$") { $lines[$lines.Count - 1] += $nl }
        $lines.Add("$Key=$Value$nl")
    }
    # a player who has never played gets the Auto quality preset from tools\play.ps1, but only while settings.ini has
    # no line of its own: writing ours would take that away, so it is written here too
    $real = @($lines | Where-Object { $_.Trim() -and $_ -notmatch "^$bom\s*([#;\[]|(PS3_DISCORD|PS3_UPDATE_CHECK|PS3_MENU_LANG|PS3_(VOICE_|TEXT_)?LANG)\s*=)" })
    $saves = Join-Path $root "game\gamedata\dev_hdd0\home\00000001\savedata"
    if (-not $real.Count -and -not (Get-ChildItem -LiteralPath $saves -Directory -ErrorAction SilentlyContinue)) { Put-Ini "PS3_QUALITY_PRESET" "auto" }
    Put-Ini "PS3_HDTEX" "1"
    # Auto keeps its hands off the rows the player chose (else it would turn the pack off again)
    if ((Get-Ini "PS3_QUALITY_PRESET") -ieq "auto") {
        $hand = Get-Ini "PS3_QUALITY_HAND"
        if (",$hand," -cnotlike "*,hdtex,*") { Put-Ini "PS3_QUALITY_HAND" $(if ($hand) { "$hand,hdtex" } else { "hdtex" }) }
    }
    $tmp = "$ini.new"
    [IO.File]::WriteAllBytes($tmp, $latin.GetBytes(($lines -join "")))
    if (Test-Path -LiteralPath $ini) { [IO.File]::Replace($tmp, $ini, [NullString]::Value) } else { [IO.File]::Move($tmp, $ini) }
    $true
}

function Add-Pack {
    if (-not $Zip) { Stop-Add "No file was chosen. $notPack" }
    $file = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Zip)
    if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { Stop-Add "The file is not there: $file. $notPack" }
    $name = Split-Path -Leaf $file
    $head = New-Object byte[] 64
    $fs = New-Object IO.FileStream($file, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::ReadWrite)
    try { $n = $fs.Read($head, 0, 64) } finally { $fs.Dispose() }
    $start = [Text.Encoding]::ASCII.GetString($head, 0, $n)
    if ($n -lt 4) { Stop-Add "$name is empty: the download did not finish. $again" }
    if ($start.TrimStart([char]0xFEFF, [char]0x3F, ' ', "`r", "`n", "`t").StartsWith("<")) { Stop-Add "$name is a web page, not the pack: Google Drive did not send the file. $again" }
    if ($start.StartsWith("Rar!") -or $start.StartsWith("7z")) { Stop-Add "$name is not a zip file. $notPack" }
    if (-not $start.StartsWith("PK")) { Stop-Add "$name is not a zip file, or the download is broken. $again" }

    Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
    try { $za = [IO.Compression.ZipFile]::OpenRead($file) }
    catch {
        $in = $_.Exception; while ($in.InnerException) { $in = $in.InnerException }
        # (0x80070083: a file too short to hold a zip's end)
        if ($in -is [IO.InvalidDataException] -or $in.HResult -eq 0x80070083) { Stop-Add "The zip is broken or only partly downloaded. $again" }
        throw
    }
    try {
        $take = @{}   # file name -> entry
        foreach ($e in $za.Entries) {
            $p = $e.FullName.Replace('\', '/')
            if ($p.StartsWith('/') -or $p.Contains(':') -or $p -match '(^|/)\.\.(/|$)') {
                Stop-Add "$name holds a file that would land outside the port's folder, so nothing was unpacked. $notPack"
            }
            if ($p -match '^([^/]+/)?hdtex/[0-9a-f]{16}\.(hd3|skp)$') { $take[$e.Name.ToLowerInvariant()] = $e }
        }
        if (-not @($take.Keys | Where-Object { $_.EndsWith(".hd3") }).Count) {
            Stop-Add "$name is not the HD texture pack: it has no hdtex folder with textures in it. $notPack"
        }

        $dest = Join-Path $root "hdtex"
        $total = [long]0; $need = [long]0
        foreach ($k in $take.Keys) {
            $e = $take[$k]; $total += $e.Length
            $f = New-Object IO.FileInfo (Join-Path $dest $k)
            if (-not ($f.Exists -and $f.Length -eq $e.Length)) { $need += $e.Length }
        }
        $drive = [IO.Path]::GetPathRoot($root)
        $free = [long]-1
        try { $free = (New-Object IO.DriveInfo $drive).AvailableFreeSpace } catch {}
        if ($env:PORT_HDTEX_TEST_FREE) { $free = [long]$env:PORT_HDTEX_TEST_FREE }   # (tests\installer)
        if ($need -gt 0 -and $free -ge 0 -and $free -lt $need + 256MB) {
            Stop-Add ([string]::Format([Globalization.CultureInfo]::InvariantCulture,
                "Not enough free space on {0}: the textures need {1:0.0} GB and {2:0.0} GB is free. Free some space, then add the pack again.",
                $drive.TrimEnd('\'), ($need + 256MB) / 1GB, $free / 1GB))
        }
        New-Item -ItemType Directory -Force -Path $dest | Out-Null

        $got = [long]0; $shown = -1
        foreach ($k in ($take.Keys | Sort-Object)) {
            $e = $take[$k]
            $to = Join-Path $dest $k
            $f = New-Object IO.FileInfo $to
            if (-not ($f.Exists -and $f.Length -eq $e.Length)) {
                $part = "$to.part"
                try {
                    $src = $e.Open()
                    try {
                        $dst = [IO.File]::Create($part)
                        try { $src.CopyTo($dst, 1MB); $wrote = $dst.Length } finally { $dst.Dispose() }
                    } finally { $src.Dispose() }
                    if ($wrote -ne $e.Length) { Stop-Add "The zip is broken or only partly downloaded. $again" }
                    if (Test-Path -LiteralPath $to) { Remove-Item -LiteralPath $to -Force }
                    [IO.File]::Move($part, $to)
                } catch {
                    $in = $_.Exception; while ($in.InnerException) { $in = $in.InnerException }
                    Remove-Item -LiteralPath $part -Force -ErrorAction SilentlyContinue
                    if ($in -is [IO.InvalidDataException]) { Stop-Add "The zip is broken or only partly downloaded. $again" }
                    throw
                }
            }
            $got += $e.Length
            $pct = if ($total -gt 0) { [int][math]::Floor($got * 100.0 / $total) } else { 100 }
            if ($pct -ne $shown) { $shown = $pct; Say "progress: $pct% unpacking the HD textures" }
        }
    } finally { $za.Dispose() }

    $on = $false
    try { $on = Set-HdSetting }
    catch { Stop-Add "The textures are unpacked, but settings.ini could not be written. Turn them on in the game: F2 > Quality > HD texture pack." }
    if ($on) { Say "The HD textures are in and turned on. If the game is running, close it and start it again." }
    else { Say "The HD textures are in. Turn them on in the game: F2 > Quality > HD texture pack." }
    Say "== done"
}

try {
    if ($Out) {
        try {
            $path = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out)
            $stream = New-Object IO.FileStream($path, [IO.FileMode]::Create, [IO.FileAccess]::Write, [IO.FileShare]::ReadWrite)
            $script:outLog = New-Object IO.StreamWriter($stream, (New-Object Text.UTF8Encoding $false))
            $script:outLog.AutoFlush = $true
        } catch { Write-Output "could not write $Out" }
    }
    Add-Pack
    $script:code = 0
} catch {
    $x = $_.Exception
    $in = $x; while ($in.InnerException) { $in = $in.InnerException }
    $hr = "0x{0:X8}" -f $in.HResult
    $why = if ($x -is [System.ApplicationException]) { $x.Message }
           elseif ($hr -in "0x80070070", "0x80070027") { "The drive with the port's folder is full. Free some space, then add the pack again." }
           elseif ($hr -in "0x80070020", "0x80070021") { "Another program holds a file open. Close the game, wait until the download is finished, then add the pack again." }
           elseif ($in -is [UnauthorizedAccessException]) { "Windows did not let us write in the port's folder. Close the game, check that the folder is one of your own (not Program Files), then add the pack again." }
           else { "The textures could not be unpacked: $($in.Message.Trim()) Add the pack again: it goes on where it stopped." }
    Say "== FAILED: $why"
} finally {
    if ($script:outLog) {
        try { $script:outLog.WriteLine("== exit $($script:code)"); $script:outLog.Dispose() } catch {}
    }
}
exit $script:code
