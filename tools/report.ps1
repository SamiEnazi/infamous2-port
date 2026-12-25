# A report of a stopped install, cleaned of private things, for a GitHub issue. It sends nothing.
#   tools\report.ps1 [-Open] [-Out <file that gets the same lines>]
# Writes work\report.txt and puts the whole report on the clipboard. Lines: "report: <path>", "link: <url>" (the
# "new issue" page with the main facts filled in, under 1,900 characters). The window opens the link itself; -Open
# (by hand) opens it in the default browser. The player pastes the report, reads it and presses Submit there.
# -Out: the lines in that file too (UTF-8, flushed one by one), then "== exit <code>".
param([switch]$Open, [string]$Out = "")
$ErrorActionPreference = "Stop"
if ([Console]::IsOutputRedirected) { try { [Console]::OutputEncoding = [Text.Encoding]::UTF8 } catch {} }
$root = Split-Path -Parent $PSScriptRoot
$script:outLog = $null
$script:code = 1
$MaxLink = 1900
# Get-FreeMb, Get-DriveKind: Setup's own. Without them the report still comes out.
try { . (Join-Path $PSScriptRoot "setup_errors.ps1") } catch {}
try { . (Join-Path $PSScriptRoot "setup_common.ps1") } catch {}
$ErrorActionPreference = "Stop"

function Say([string]$Line) {
    Write-Output $Line
    if ($script:outLog) { try { $script:outLog.WriteLine($Line) } catch {} }
}

# the lines of a file that may still be written to; none when it is not there
function Read-Lines([string]$Path) {
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { return }
    try {
        $fs = New-Object IO.FileStream($Path, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]'ReadWrite, Delete')
        try {
            if ($fs.Length -gt 4MB) { [void]$fs.Seek(-4MB, [IO.SeekOrigin]::End) }
            (New-Object IO.StreamReader($fs, [Text.Encoding]::UTF8)).ReadToEnd() -split "`r`n|`n|`r" | Where-Object { $_.Trim() }
        } finally { $fs.Dispose() }
    } catch {}
}

# ---------------------------------------------------------------- the cleaning

$script:swaps = New-Object System.Collections.Generic.List[object]   # path -> what stands for it
function Add-Swap([string]$Path, [string]$As) {
    $p = "$Path".Trim().Trim('"').TrimEnd('\', '/')
    if ($p.Length -lt 4 -or $p -notmatch '^([A-Za-z]:|\\\\)') { return }
    $parts = @($p -split '[\\/]+' | ForEach-Object { [regex]::Escape($_) })
    # either slash, one or two of them (JSON)
    $rx = $parts -join '[\\/]+'
    if ($p.StartsWith('\\')) { $rx = '[\\/]+' + (@($parts | Where-Object { $_ }) -join '[\\/]+') }
    $script:swaps.Add((New-Object psobject -Property @{ Len = $p.Length; Rx = "(?i)$rx(?![\w-])"; As = $As }))
}

function Initialize-Cleaning([string[]]$Log) {
    Add-Swap $root "<port>"
    Add-Swap $env:PORT_REAL_ROOT "<port>"
    foreach ($l in $Log) {
        if ($l -match '^\s*your port folder:\s*(.+)$') { Add-Swap $Matches[1] "<port>" }
        elseif ($l -match '^\s*built through\s+(.+?)\s+\(a link') { Add-Swap $Matches[1] "<port>" }
        elseif ($l -match '^\s*(?:your )?game:\s+((?:[A-Za-z]:|\\\\).+?)(?:\s+\(.*)?$') { Add-Swap $Matches[1] "<game>" }
        elseif ($l -match '^RPCS3:\s+(.+?)\s*$') { Add-Swap $Matches[1] "<rpcs3>" }
        elseif ($l -match '\bstays a link to ((?:[A-Za-z]:|\\\\).+?)(?: \(.*)?$') { Add-Swap $Matches[1] "<game>" }
        elseif ($l -match '\bwas a link to ((?:[A-Za-z]:|\\\\).+?)(?:;.*)?$') { Add-Swap $Matches[1] "<game>" }
    }
    # what the player chose: the game, the disc key, the license
    $chosen = @(Read-Lines (Join-Path $root "work\setup-source.txt"))
    for ($i = 0; $i -lt $chosen.Count; $i++) { Add-Swap $chosen[$i] $(if ($i -eq 0) { "<game>" } else { "<key file>" }) }
    try {
        $j = Get-Item -LiteralPath (Join-Path $root "game\disc") -Force -ErrorAction Stop
        if ($j.LinkType) { Add-Swap ([string]@($j.Target)[0]) "<game>" }
    } catch {}
    try { Add-Swap ([string]([IO.File]::ReadAllText((Join-Path $root "config.local.json")) | ConvertFrom-Json).rpcs3) "<rpcs3>" } catch {}
    Add-Swap $env:USERPROFILE "<home>"
    $script:swaps = @($script:swaps | Sort-Object Len -Descending)

    # names, as whole words. Names that say nothing about a person stay (they are ordinary words of a log)
    $plain = "user", "users", "admin", "administrator", "pc", "desktop", "home", "owner", "windows", "system", "public", "default", "game", "port", "setup"
    $names = New-Object System.Collections.Generic.List[object]
    $add = { param($n, $as) if ($n -and $n.Length -ge 2 -and $plain -notcontains $n) { $names.Add((New-Object psobject -Property @{ N = $n; As = $as })) } }
    & $add $env:USERNAME "<user>"
    & $add ([Environment]::UserName) "<user>"
    if ($env:USERPROFILE) { & $add (Split-Path -Leaf $env:USERPROFILE) "<user>" }
    & $add $env:COMPUTERNAME "<pc>"
    & $add ([Environment]::MachineName) "<pc>"
    if ($env:USERDOMAIN -ne "WORKGROUP") { & $add $env:USERDOMAIN "<pc>" }
    $script:names = @($names | Sort-Object { $_.N.Length } -Descending)
}

# one line without private things. -System: a line of our own about the PC (a driver version looks like an IP address)
function Clear-Line([string]$s, [switch]$System) {
    # tokens in addresses
    $s = $s -replace '(?i)\b(https?|ftp)://[^/\s"''<>]*@', '$1://'
    $s = $s -replace '(?i)\b((?:https?|ftp)://[^\s?#"''<>]+)[?#][^\s"''<>]*', '$1?<removed>'
    $s = $s -replace '\b(gh[pousr]_[A-Za-z0-9]{20,}|github_pat_\w{20,})', '<token>'
    foreach ($w in $script:swaps) { $s = [regex]::Replace($s, $w.Rx, $w.As) }
    # any profile folder, also one of another account
    $s = $s -replace '(?i)\b[a-z]:[\\/]+Users[\\/]+[^\\/:*?"<>|\r\n]+', '<home>'
    # any other folder: only the last name stays (Windows' own and Program Files stay whole)
    $s = $s -replace '(?i)(?<![A-Za-z])[a-z]:[\\/]+(?!(?:Windows|Program Files(?: \(x86\))?)[\\/])(?:[^\\/:*?"<>|\r\n]+[\\/]+)+', '<folder>\'
    $s = $s -replace '(?<![\\\w:>])\\\\[^\\/:*?"<>|\s]+\\(?:[^\\/:*?"<>|\r\n]+\\)*', '<network>\'
    $s = $s -replace '[\w.+-]+@[\w-]+(\.[\w-]+)+', '<e-mail>'
    $s = $s -replace '\bS-1-\d+(-\d+)+', '<sid>'
    $s = $s -replace '\b[A-Z]{2}\d{4}-[A-Z]{4}\d{5}_\d{2}-[A-Z0-9_]{16}', '<content id>'
    $s = $s -replace '(?<![0-9A-Fa-f])(0x)?[0-9A-Fa-f]{32}(?![0-9A-Fa-f])', '<key>'
    $s = $s -replace '(?<![0-9A-Fa-f])([0-9A-Fa-f]{2}[ :-]){15}[0-9A-Fa-f]{2}(?![0-9A-Fa-f])', '<key>'
    if (-not $System) {
        $s = $s -replace '(?<![\w.])((25[0-5]|2[0-4]\d|1?\d?\d)\.){3}(25[0-5]|2[0-4]\d|1?\d?\d)(?![\w.]*\d)', '<ip>'
        $s = $s -replace '(?<![\w:])(([0-9A-Fa-f]{1,4}:){7}[0-9A-Fa-f]{1,4}|([0-9A-Fa-f]{1,4}:)+:([0-9A-Fa-f]{1,4}(:[0-9A-Fa-f]{1,4})*)?)(%\w+)?(?![\w:])', '<ip>'
    }
    foreach ($n in $script:names) { $s = [regex]::Replace($s, "(?i)(?<![^\W_])$([regex]::Escape($n.N))(?![^\W_])", $n.As) }
    if ($s.Length -gt 400) { $s = $s.Substring(0, 400) + " ..." }
    $s
}

# ---------------------------------------------------------------- this PC

function Get-SystemLines {
    $v = @(Read-Lines (Join-Path $root "port-version.txt"))
    "port version: $(if ($v.Count) { $v -join ' | ' } else { 'unknown (no port-version.txt)' })"
    $t = "unknown"
    try { $os = Get-CimInstance Win32_OperatingSystem; $t = "$($os.Caption) (version $($os.Version)), $($os.OSArchitecture)" }
    catch { $t = [Environment]::OSVersion.VersionString }
    "Windows: $t"
    $t = "unknown"
    try { $t = @(Get-CimInstance Win32_Processor | ForEach-Object { "$("$($_.Name)".Trim()) ($($_.NumberOfCores) cores, $($_.NumberOfLogicalProcessors) threads)" }) -join "; " } catch {}
    "processor: $t"
    $t = "unknown"
    try { $t = "$([math]::Round((Get-CimInstance Win32_ComputerSystem).TotalPhysicalMemory / 1GB)) GB" } catch {}
    "memory: $t"
    $t = "unknown"
    try { $t = @(Get-CimInstance Win32_VideoController | ForEach-Object { "$($_.Name), driver $($_.DriverVersion)" }) -join "; " } catch {}
    "graphics: $t"
    $free = "unknown"; $kind = ""
    try { $mb = Get-FreeMb $root; if ($mb -ge 0) { $free = "$([math]::Round($mb / 1024)) GB free" } } catch {}
    try { $kind = Get-DriveKind $root } catch {}
    "port drive: $free, $(if ($kind) { $kind } else { 'SSD or hard disk: Windows does not say' })"
    $yn = { param($b) if ($b) { "yes" } else { "no" } }
    "port folder: $($root.Length) characters long; spaces: $(& $yn ($root -match ' ')); non-English letters: $(& $yn ($root -match '[^\x00-\x7F]')); " +
        "in OneDrive: $(& $yn ($root -match '\\OneDrive')); in Program Files: $(& $yn ($root -match '\\Program Files'))"
    $t = "Windows does not say"
    try {
        $av = @(Get-CimInstance -Namespace root/SecurityCenter2 -ClassName AntiVirusProduct | ForEach-Object { $_.displayName } | Sort-Object -Unique)
        if ($av.Count) { $t = $av -join ", " }
    } catch {}
    "antivirus: $t"
}

# ---------------------------------------------------------------- the report

function New-Report {
    # the newest of the setup logs (the window's and Setup.cmd's; the launchers' and inf2's)
    $logs = @("work\setup.log", "play\setup.log" | Where-Object { Test-Path -LiteralPath (Join-Path $root $_) } |
        Sort-Object { (Get-Item -LiteralPath (Join-Path $root $_)).LastWriteTimeUtc } -Descending)
    $logName = if ($logs.Count) { $logs[0] } else { "work\setup.log" }
    $log = @(Read-Lines (Join-Path $root $logName) | Where-Object { $_ -notmatch '^== exit ' })
    Initialize-Cleaning $log

    $step = @($log | Where-Object { $_ -match '^== \[\d+/\d+\]' }) | Select-Object -Last 1
    $failed = @($log | Where-Object { $_ -like "== FAILED: *" }) | Select-Object -Last 1

    # the failing step's own log: named by the reason, or by "compile log:" in that step
    $extraName = $null
    $from = 0
    for ($i = 0; $i -lt $log.Count; $i++) { if ($log[$i] -match '^== \[\d+/\d+\]') { $from = $i } }
    if ($failed -match 'work\\logs\\([\w.-]+\.log)') { $extraName = $Matches[1] }
    if (-not $extraName -and $log.Count) {
        foreach ($l in $log[$from..($log.Count - 1)]) { if ($l -match 'compile log:\s*work\\logs\\([\w.-]+\.log)') { $extraName = $Matches[1] } }
    }
    if (-not $extraName -and $failed -match 'newest file in work\\logs') {
        $f = Get-ChildItem -LiteralPath (Join-Path $root "work\logs") -File -ErrorAction SilentlyContinue | Sort-Object LastWriteTimeUtc | Select-Object -Last 1
        if ($f) { $extraName = $f.Name }
    }

    $head = New-Object System.Collections.Generic.List[string]
    foreach ($l in Get-SystemLines) { $head.Add((Clear-Line $l -System)) }
    $head.Add("last step: $(if ($step) { Clear-Line $step } else { 'none' })")
    $head.Add("$(if ($failed) { Clear-Line $failed } else { 'no FAILED line in the log' })")

    $main = @($log | Select-Object -Last 60 | ForEach-Object { Clear-Line $_ })
    $extra = @()
    if ($extraName) { $extra = @(Read-Lines (Join-Path $root "work\logs\$extraName") | Select-Object -Last 60 | ForEach-Object { Clear-Line $_ }) }

    $reason = if ($failed) { Clear-Line ($failed -replace '^== FAILED: ', '') } else { "" }
    $in = if ($step -and $step -match '^== \[(\d+)/\d+\]') { " in step $($Matches[1])" } else { "" }
    $first = Limit-Text $reason 60
    $title = if ($reason) { "Install stopped$($in): $first" } elseif ($in) { "Install stopped$in" } else { "Install problem" }

    New-Object psobject -Property @{ Title = $title; Reason = $reason; Head = @($head); Main = $main; Extra = $extra; LogName = $logName; ExtraName = $extraName }
}

function Join-Report($r, $head, $main, $extra) {
    $head
    ""
    "--- last lines of $($r.LogName) ---"
    if ($r.Main.Count) { $main } else { "(there is no setup log)" }
    if ($r.ExtraName -and $r.Extra.Count) {
        ""
        "--- last lines of work\logs\$($r.ExtraName) ---"
        $extra
    }
}

# ---------------------------------------------------------------- the address

# cut at a word, with "..." when something is left out
function Limit-Text([string]$s, [int]$n) {
    if ($s.Length -le $n) { return $s }
    if ($n -lt 4) { return "" }
    $t = $s.Substring(0, $n - 3)
    if ([char]::IsHighSurrogate($t[$t.Length - 1])) { $t = $t.Substring(0, $t.Length - 1) }
    if ($t.LastIndexOf(' ') -gt $n / 2) { $t = $t.Substring(0, $t.LastIndexOf(' ')) }
    "$t..."
}

# The "new issue" page: the most useful facts, under $MaxLink characters once escaped (Windows does not open long
# addresses reliably). The whole report is pasted in by the player.
function Get-Link($r, [string]$Paste) {
    $facts = @($r.Head | Where-Object { $_ -match '^(port version|Windows|processor|memory|graphics|port drive|antivirus|last step):' } |
        ForEach-Object { ($_ -replace '```', "'''") -replace '\b([0-9a-f]{8})[0-9a-f]{32}\b', '$1' -replace '\s+\(\d+ min so far\)', '' })
    $reason = $r.Reason -replace '```', "'''"
    $limit = @{ fact = 130; reason = 700 }
    while ($true) {
        $body = @("**What happened** (a line in your own words):", "", "", '```') +
            @($facts | ForEach-Object { Limit-Text $_ $limit.fact }) +
            @($(if ($reason) { "stopped with: $(Limit-Text $reason $limit.reason)" } else { "no FAILED line in the log" }), '```', "", $Paste)
        $link = "https://github.com/SamiEnazi/infamous2-port/issues/new?title=$([Uri]::EscapeDataString($r.Title))&body=" +
            (@($body | ForEach-Object { [Uri]::EscapeDataString($_) }) -join "%0A")
        if ($link.Length -lt $MaxLink) { return $link }
        # the reason gives way first, then the long lines, then whole lines from the middle of the list
        if ($limit.reason -gt 200) { $limit.reason -= 50 }
        elseif ($limit.fact -gt 60) { $limit.fact -= 10 }
        elseif ($limit.reason -gt 0) { $limit.reason = [math]::Max(0, $limit.reason - 20); if (-not $limit.reason) { $reason = "" } }
        elseif ($facts.Count -gt 1) { $facts = @($facts | Select-Object -First ($facts.Count - 1)) }
        else { return "https://github.com/SamiEnazi/infamous2-port/issues/new" }
    }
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
    $r = New-Report
    $text = (@("inFAMOUS 2 PC port: setup report", "") + @(Join-Report $r $r.Head $r.Main $r.Extra)) -join "`r`n"
    New-Item -ItemType Directory -Force -Path (Join-Path $root "work") | Out-Null
    $file = Join-Path $root "work\report.txt"
    [IO.File]::WriteAllText($file, $text + "`r`n", (New-Object Text.UTF8Encoding $true))
    Say "report: $file"

    # the whole report on the clipboard, as a code block (GitHub would else hide "<port>" and the like)
    $paste = "**Drag the file work\report.txt from the port's folder here.**"
    try {
        $clip = '```' + "`r`n" + ($text -replace '```', "'''") + "`r`n" + '```'
        if ($env:PORT_REPORT_CLIPBOARD) { [IO.File]::WriteAllText($env:PORT_REPORT_CLIPBOARD, $clip) }   # (tests\installer)
        else { Set-Clipboard -Value $clip }
        $paste = "**Click here and press Ctrl+V to add the full report.**"
    } catch {}
    $link = Get-Link $r $paste
    Say "link: $link"
    if ($Open) {
        try { Start-Process $link }
        catch { Say "The browser did not open. Open https://github.com/SamiEnazi/infamous2-port/issues/new and paste the report there." }
    }
    $script:code = 0
} catch {
    Say "== FAILED: The report could not be made: $($_.Exception.Message) Send the file work\setup.log with your question instead, after removing your name from it."
} finally {
    if ($script:outLog) {
        try { $script:outLog.WriteLine("== exit $($script:code)"); $script:outLog.Dispose() } catch {}
    }
}
exit $script:code
