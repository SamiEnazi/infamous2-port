# What Setup says when something stops it, in words a player can act on. Dot-sourced by tools\setup_build.ps1 and
# tools\update_port.ps1, whose traps print it after "== FAILED: ".
#   Get-StopLines <error> <step> <port folder>   the lines for the log: the technical details, then "== FAILED: <text>"
#   Get-PlainWhy <lines of a tool's output>       what a known message of Python, Windows or the compiler means, or ""
# A reason one of the scripts throws itself (throw "...") is written for the player already and stays as it is. Any other
# error gets: what happened, in which step, what to do, where the log is.
# Matched are codes and names (WinError 112, [Errno 28], HRESULTs), not Windows' sentences: those are in the PC's language.

$script:SetupHelp = "Press Try again: what is done so far is kept, and it goes on from there. If it stops here again, restart the PC and try once more"

# the name of the log the player has: the program that started this script says it
function Get-SetupLogName { if ($env:PORT_SETUP_LOG) { $env:PORT_SETUP_LOG } else { "work\setup.log" } }

function Get-FreeMb([string]$Path) {
    try { [long]((New-Object IO.DriveInfo ([IO.Path]::GetPathRoot([IO.Path]::GetFullPath($Path)))).AvailableFreeSpace / 1MB) } catch { -1 }
}
$script:DriveFull = "the drive with the port's folder is full. Free some space on it (about 16 GB are needed in all), or move the port's folder to another drive"

function Get-PlainWhy([string[]]$Lines) {
    $t = $Lines -join "`n"
    if ($t -match 'WinError 112\b|WinError 39\b|\[Errno 28\]|No space left on device|error: no space') { return $script:DriveFull }
    if ($t -match 'MemoryError|bad_alloc|LLVM ERROR: out of memory|WinError 1455\b|\(0x5AF\)|WinError 8\b|0xC0000017|-1073741801|0xC000012D|-1073741523') {
        return "Windows ran out of memory. Close other programs (a browser, games)"
    }
    if ($t -match '(?s)(?:WinError 2\b|WinError 3\b|FileNotFoundError|cannot find).{0,300}?(clang|lld|llvm|python)[\w.-]*\.exe') {
        return "a part of the port's tools is missing (tools-cache\slim). If an antivirus program is on this PC, look in its history for what it took and why"
    }
    if ($t -match 'WinError 32\b|WinError 33\b') { return "another program holds a file of the port open. Close the game and any program that looks into the port's folder" }
    if ($t -match 'WinError 5\b|\[Errno 13\]|PermissionError') { return "Windows did not let Setup write a file of the port. Is the folder one of your own (not Program Files), and is the game closed?" }
    if ($t -match 'WinError 1117\b|WinError 23\b|\[Errno 5\]') { return "Windows reports a fault of the drive: a file could not be read or written" }
    if ($t -match '0xC0000005|-1073741819|0xC000001D|-1073741795|0xC0000409|-1073740791|PLEASE submit a bug report') {
        return "the compiler crashed. If it crashes again at another place, the PC may not be stable (an overclocked processor or memory)"
    }
    ""
}

function Get-StopLines($Err, [string]$Step, [string]$Root) {
    $x = $Err.Exception
    $free = Get-FreeMb $Root
    if ($x -is [Management.Automation.RuntimeException] -and $x.WasThrownFromThrowStatement) {
        $t = "$Err"
        if ($free -ge 0 -and $free -lt 200 -and $t -notmatch 'full|space') { $t = "$($script:DriveFull). ($t)" }
        "== FAILED: $t"
        return
    }
    # the details, for whoever reads the log
    "  details: $($x.GetType().FullName): $($x.Message)"
    foreach ($l in @("$($Err.ScriptStackTrace)" -split "`r?`n" | Where-Object { $_ } | Select-Object -First 6)) { "  details: $l" }
    $in = $x; while ($in.InnerException) { $in = $in.InnerException }
    $code = "0x{0:X8}" -f $in.HResult
    $why = if ($code -in "0x80070070", "0x80070027" -or ($free -ge 0 -and $free -lt 200)) { $script:DriveFull }
           elseif ($code -in "0x80070020", "0x80070021") { "another program holds a file of the port open ($($in.Message)). Close the game and any program that looks into the port's folder" }
           elseif ($in -is [UnauthorizedAccessException] -or $code -eq "0x80070005") { "Windows did not let Setup write in the port's folder ($($in.Message)). Is the folder one of your own (not Program Files), and is the game closed?" }
           elseif ($in -is [OutOfMemoryException]) { "Windows ran out of memory. Close other programs (a browser, games)" }
           elseif ($in -is [Net.WebException]) { "a download did not work ($($in.Message)). Check your internet connection" }
           else { "an unexpected error: $($x.Message)" }
    "== FAILED: $($why.TrimEnd('.')). It stopped $Step. $($script:SetupHelp), or ask on the port's GitHub page and add the log, $(Get-SetupLogName)"
}
