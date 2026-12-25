# What "inFAMOUS 2.exe" (tools\installer) starts for Install and Update: it runs the port's own script in this console
# window and writes the same lines to work\setup.log, which the program reads for its progress bar.
#   tools\run_steps.ps1 -Do install [-Game <folder | .iso | .pkg>] [-Key <.dkey | .ird | .rap>]    -> tools\setup_build.ps1
#   tools\run_steps.ps1 -Do update                                                              -> tools\update_port.ps1
# The log's last line is "== exit <code>". An RPCS3 folder named in config.local.json is used as before.
#
# It also watches the script, because a step that stood still used to stay so until the player closed the window and
# tried again (GitHub #198). Every 10 seconds it looks at the script and all it started: a new line in the log, processor
# time, bytes read or written, memory pages touched. When there was none of it for 8 minutes without a break, it ends the
# script (and what it started, nothing else) and starts it again, at most twice: both scripts go on from what is done.
#   - 8 minutes: longer than any wait the scripts have themselves (5 minutes at most), so a wait that ends by itself is
#     never cut. A long quiet link or a slow disk is not quiet here: it reads, writes, or touches pages.
#   - "x:xx so far" is no new line: tools\rebuild_win.py writes one every 5 seconds, also while a tool stands still.
#   - never while an update puts the new files in place, and never after the script said how it ended.
# The console window is only for the eye: nothing waits for it. (A click into it stops all writing to it until a key is
# pressed; the script used to stand still with it.)
# Tests only (tests\installer\test_run_steps.ps1): PORT_STEPS_STILL_S, PORT_STEPS_LOOK_S (480 and 10 seconds).
param([Parameter(Mandatory = $true)][ValidateSet("install", "update")][string]$Do, [string]$Game = "", [string]$Key = "")
$root = Split-Path -Parent $PSScriptRoot

# Windows' "job": a group of processes that is counted and ended as one, with all they start.
$jobs = $false
try {
    . (Join-Path $PSScriptRoot "safe_paths.ps1")   # (a TEMP folder Add-Type can work in)
    Use-AnsiTemp
    Add-Type -Namespace PortSetup -Name Steps -MemberDefinition @'
[DllImport("kernel32.dll")] public static extern IntPtr GetStdHandle(int which);
[DllImport("kernel32.dll")] public static extern bool GetConsoleMode(IntPtr console, out uint mode);
[DllImport("kernel32.dll")] public static extern bool SetConsoleMode(IntPtr console, uint mode);
[DllImport("kernel32.dll")] public static extern IntPtr CreateJobObjectW(IntPtr security, IntPtr name);
[DllImport("kernel32.dll")] public static extern bool AssignProcessToJobObject(IntPtr job, IntPtr process);
[DllImport("kernel32.dll")] public static extern bool QueryInformationJobObject(IntPtr job, int what, long[] info, int size, IntPtr got);
[DllImport("kernel32.dll")] public static extern bool TerminateJobObject(IntPtr job, uint code);
[DllImport("kernel32.dll")] public static extern bool CloseHandle(IntPtr handle);
'@
    $jobs = $true
} catch {}

# QuickEdit off (a click into the window selects text and stops all writing to it); again at each look: a program may
# have put it back
function Set-NoSelect {
    if (-not $jobs) { return }
    $mode = [uint32]0; $in = [PortSetup.Steps]::GetStdHandle(-10)
    if ([PortSetup.Steps]::GetConsoleMode($in, [ref]$mode) -and ($mode -band 0x40)) {
        [void][PortSetup.Steps]::SetConsoleMode($in, [uint32](($mode -band 0xFFFFFFBFL) -bor 0x80))
    }
}
Set-NoSelect

$env:PORT_SETUP_LOG = "work\setup.log"   # (tools\setup_errors.ps1 names it when something goes wrong)
try { $Host.UI.RawUI.WindowTitle = "inFAMOUS 2 PC port - $Do (closing this window stops it)" } catch {}
New-Item -ItemType Directory -Force (Join-Path $root "work") | Out-Null
$fs = [IO.File]::Open((Join-Path $root "work\setup.log"), "Create", "Write", "ReadWrite")
$log = New-Object IO.StreamWriter($fs, (New-Object Text.UTF8Encoding $false))
$log.AutoFlush = $true

if ($Do -eq "install") {
    $a = @("-File", (Join-Path $PSScriptRoot "setup_build.ps1"), "-NoAsk", "-Cleanup")
    if ($Game) { $a += @("-Source", $Game) }
    if ($Key) { $a += @($(if ($Key -like "*.rap") { "-Rap" } else { "-DiscKey" }), $Key) }
} else { $a = @("-File", (Join-Path $PSScriptRoot "update_port.ps1")) }
try {
    $rp = [string]([IO.File]::ReadAllText((Join-Path $root "config.local.json")) | ConvertFrom-Json).rpcs3
    if ($rp -and (Test-Path -LiteralPath (Join-Path $rp "rpcs3.exe"))) { $a += @("-Rpcs3", $rp) }
} catch {}

[Console]::OutputEncoding = [Text.Encoding]::UTF8   # the script writes UTF-8 into the pipe

# The console: one write at a time, never waited for; what comes meanwhile goes out with the next one.
$con = [Console]::OpenStandardOutput(); $conText = New-Object Text.StringBuilder; $script:conWrite = $null
function Send-Console {
    if (-not $conText.Length -or ($script:conWrite -and -not $script:conWrite.IsCompleted)) { return }
    $b = [Text.Encoding]::UTF8.GetBytes($conText.ToString()); [void]$conText.Clear()
    try { $script:conWrite = $con.WriteAsync($b, 0, $b.Length) } catch {}
}

$script:said = $false; $script:last = ""; $script:step = ""; $script:hold = $false; $script:moved = $true
$lines = New-Object 'System.Collections.Generic.HashSet[string]'
function Out-Line([string]$Line) {
    try { $log.WriteLine($Line) } catch {}   # (a full drive: the script says so itself)
    [void]$conText.Append($Line).Append("`r`n"); Send-Console
    if ($Line -like "== FAILED:*") { $script:said = $true } elseif ($Line.Trim()) { $script:last = $Line.Trim() }
}
# a line of the script
function Read-Line([string]$Line) {
    Out-Line $Line
    if ($Line.StartsWith("== ")) {
        # not to be ended: the update's files are being put in place, or the script is over but for its last steps
        $script:hold = $Line -cmatch '^== (putting the new version in place|done|FAILED:)'
        if ($Line -match '^== (?:\[\d+/\d+\] )?(.+?)(?:\s+\(.*)?$' -and -not $script:hold) { $script:step = $Matches[1] }
    }
    if ($lines.Add(($Line -replace '^\s*(?:progress: \d+% )?(.*), \d+:\d\d so far$', '$1'))) { $script:moved = $true }
}

# one argument of a command line, as Windows programs read them (a folder like D:\ ends with a backslash)
function ConvertTo-StepArg([string]$Text) { '"' + ($Text -replace '(\\+)$', '$1$1') + '"' }

# What the script and all it started have done in all: processor time (s), bytes read, written, other (the network), pages
# touched, how many still run. $null: Windows does not say.
function Get-JobWork($Job) {
    $b = New-Object 'long[]' 12
    if (-not [PortSetup.Steps]::QueryInformationJobObject($Job, 8, $b, 96, [IntPtr]::Zero)) { return $null }
    @{ Cpu = ($b[0] + $b[1]) / 1e7; Read = $b[9]; Write = $b[10]; Other = $b[11]; Pages = $b[4] -band 0xFFFFFFFFL; Running = $b[5] -band 0xFFFFFFFFL }
}
function Get-JobNames($Job) {
    $b = New-Object 'long[]' 512
    if (-not [PortSetup.Steps]::QueryInformationJobObject($Job, 3, $b, 4096, [IntPtr]::Zero)) { return "" }
    $n = [Math]::Min(511, ($b[0] -shr 32) -band 0xFFFFFFFFL)
    $p = @(for ($i = 1; $i -le $n; $i++) { Get-Process -Id $b[$i] -ErrorAction SilentlyContinue })
    @($p | Group-Object ProcessName | ForEach-Object { "$($_.Count) x $($_.Name) ($([int]($_.Group | Measure-Object CPU -Sum).Sum) s of processor time)" }) -join ", "
}

$stillS = 480; $lookS = 10
if ($env:PORT_STEPS_STILL_S) { $stillS = [int]$env:PORT_STEPS_STILL_S }
if ($env:PORT_STEPS_LOOK_S) { $lookS = [int]$env:PORT_STEPS_LOOK_S }

# Runs the script once. Its exit code; "still" when it stood still and was ended; "stuck" when it could not even be ended.
function Invoke-Script {
    $i = New-Object Diagnostics.ProcessStartInfo (Join-Path $PSHOME "powershell.exe")
    $i.Arguments = "-NoProfile -ExecutionPolicy Bypass " + (@($a | ForEach-Object { if ($_ -match '^-\w+$') { $_ } else { ConvertTo-StepArg $_ } }) -join " ")
    $i.UseShellExecute = $false
    $i.RedirectStandardOutput = $true; $i.RedirectStandardError = $true; $i.RedirectStandardInput = $true
    $i.StandardOutputEncoding = [Text.Encoding]::UTF8; $i.StandardErrorEncoding = [Text.Encoding]::UTF8
    $p = [Diagnostics.Process]::Start($i)
    $job = [IntPtr]::Zero
    if ($jobs) {
        $job = [PortSetup.Steps]::CreateJobObjectW([IntPtr]::Zero, [IntPtr]::Zero)
        if ($job -ne [IntPtr]::Zero -and -not [PortSetup.Steps]::AssignProcessToJobObject($job, $p.Handle)) { [void][PortSetup.Steps]::CloseHandle($job); $job = [IntPtr]::Zero }
    }
    $p.StandardInput.Close()   # nothing it starts can wait for a key
    $from = @($p.StandardOutput, $p.StandardError)
    $next = @($from[0].ReadLineAsync(), $from[1].ReadLineAsync())
    $was = $null; $still = 0; $look = [Diagnostics.Stopwatch]::StartNew(); $over = $null
    $lines.Clear(); $script:moved = $true; $script:hold = $false
    while ($true) {
        $open = @($next | Where-Object { $_ })
        if ($open.Count) { [void][Threading.Tasks.Task]::WaitAny([Threading.Tasks.Task[]]$open, 250) } else { Start-Sleep -Milliseconds 100 }
        $got = $false
        foreach ($s in 0, 1) {
            while ($next[$s] -and $next[$s].IsCompleted) {
                $l = if ($next[$s].IsFaulted) { $null } else { $next[$s].Result }
                if ($null -eq $l) { $next[$s] = $null; break }
                $got = $true; Read-Line $l
                $next[$s] = $from[$s].ReadLineAsync()
            }
        }
        Send-Console
        if ($p.HasExited) {
            # its last lines; a program it left behind may hold the pipe open: 3 seconds, then it is over
            if (-not $over) { $over = [Diagnostics.Stopwatch]::StartNew() }
            if (-not $got -and (-not ($next[0] -or $next[1]) -or $over.Elapsed.TotalSeconds -ge 3)) { break }
            continue
        }
        if ($job -eq [IntPtr]::Zero -or $look.Elapsed.TotalSeconds -lt $lookS) { continue }

        $long = $look.Elapsed.TotalSeconds -gt 3 * $lookS + 10   # (the PC slept: that says nothing about the script)
        $look.Restart(); Set-NoSelect
        $w = Get-JobWork $job
        # What a script that only waits for a tool that stands still uses in 10 seconds: 0.08 s of processor time, 0.5 MB
        # read (the end of the tool's log, for the line every 5 seconds), nothing written, 180 pages.
        $quiet = $w -and $was -and -not $script:moved -and -not $script:hold -and
                 $w.Cpu - $was.Cpu -lt 0.05 * $lookS -and $w.Read - $was.Read -lt 150KB * $lookS -and
                 $w.Write - $was.Write -lt 16KB -and $w.Other - $was.Other -lt 16KB -and $w.Pages - $was.Pages -lt 50 * $lookS
        $was = $w; $script:moved = $false
        if (-not $quiet) { $still = 0; continue }
        if (-not $long) { $still++ }
        if ($still * $lookS -lt $stillS) { continue }

        Out-Line "  details: nothing moved for $([int]($stillS / 60)) minutes at: $($script:last). Still running: $(Get-JobNames $job)"
        [void][PortSetup.Steps]::TerminateJobObject($job, 1)
        $t = [Diagnostics.Stopwatch]::StartNew()
        while (($w = Get-JobWork $job) -and $w.Running -and $t.Elapsed.TotalSeconds -lt 20) { Start-Sleep -Milliseconds 200 }
        [void][PortSetup.Steps]::CloseHandle($job)
        if ($w -and $w.Running) { return "stuck" }
        return "still"
    }
    $c = $p.ExitCode
    if ($job -ne [IntPtr]::Zero) { [void][PortSetup.Steps]::CloseHandle($job) }
    $c
}

$code = 1
try {
    for ($n = 1; ; $n++) {
        $code = Invoke-Script
        if ($code -is [int]) { break }
        $where = if ($script:step) { "at ""$($script:step)""" } else { "at its start" }
        if ($code -eq "stuck" -or $n -gt 2) {
            $l = if ($code -eq "stuck") { "Setup stood still $where, and Windows could not end it" } else { "Setup stood still $n times, the last time $where" }
            Out-Line "== FAILED: $l. Restart the PC, then start this again: what is done so far is kept. If it stops again, ask on the port's GitHub page and add the log, work\setup.log"
            $code = 1
            break
        }
        Out-Line "  again: Setup stood still for $([int]($stillS / 60)) minutes $where, so it was started again by itself. What is done so far is kept"
        $env:PORT_SETUP_AGAIN = "$n"   # (for the scripts: not started by the player, but by this one, after it ended them)
    }
} catch { $script:last = "$_"; $code = 1 }
finally {
    # the script itself did not run or was ended: it had no chance to say why
    if ($code -and -not $script:said) {
        Out-Line "== FAILED: Setup's script ended before it could say why$(if ($script:last) { " (its last line: $($script:last))" }). Press Try again: what is done so far is kept. If it stops again, ask on the port's GitHub page and add the log, work\setup.log"
    }
    try { $log.WriteLine("== exit $code"); $log.Close() } catch {}
    # the window's last lines, if it takes them
    $t = [Diagnostics.Stopwatch]::StartNew()
    while (($conText.Length -or ($script:conWrite -and -not $script:conWrite.IsCompleted)) -and $t.Elapsed.TotalSeconds -lt 2) { Send-Console; Start-Sleep -Milliseconds 20 }
}
exit $code
