# The player's game goes into the port's folder (about 9 GB) while the rest of Setup works. Translating and compiling
# need only the game's program file and Sony's update, so the copy runs beside them as a second program (tools\game_source.py
# import --side) and is waited for at the end. Dot-sourced by tools\setup_build.ps1:
#   Start-GameCopy <python> <arguments>   starts it
#   Invoke-Program <exe> <arguments>      a program in the foreground, line by line, the copy watched meanwhile; its exit
#                                         code is in $script:ProgramExit
#   Update-GameCopy                       the copy's news, for the places between two programs
#   Wait-GameCopy                         until it is done
#   Stop-GameCopy                         ends it (Setup failed). What it finished stays, for the next try
# The copy failed: Update-, Wait-GameCopy and Invoke-Program throw its reason at once, and the program in the
# foreground is ended. When Setup itself is closed or killed, the copy ends too: its stdin, held here, closes.
# Its lines in Setup's log: "  copy: <n>% <what>", the last one always "  copy: 100% ...". Readers that do not know
# them see "  progress:" lines as before.
# A real copy, also from a folder on the same drive. Hard links would save the 9 GB there, but then both folders hold
# the same files: a mod or patch written into the player's own folder would change the port's game without a word, and
# whatever wrote into game\disc (it is the root of the game's file system here: the port has made folders in it) could
# change the player's own copy.
# How much running beside the build saves (a 14-core PC, 9 GB from and to one hard disk): the copy 325 s, the rest 230 s
# since the translation takes 20 s: about 5.5 minutes instead of 7.5. On an SSD the build is the longer one.
$script:GameCopy = $null
$script:ProgramExit = 0

# an argument quoted the way Windows splits them again
function ConvertTo-ProgramArg([string]$s) {
    if ($s.Length -and $s.IndexOfAny([char[]]" `t`"") -lt 0) { return $s }
    '"' + (($s -replace '(\\*)"', '$1$1\"') -replace '(\\+)$', '$1$1') + '"'
}

function Start-Program([string]$File, [string[]]$Arguments, [switch]$HoldStdin, [switch]$NoWindow) {
    $i = New-Object Diagnostics.ProcessStartInfo
    $i.FileName = $File
    $i.Arguments = ($Arguments | ForEach-Object { ConvertTo-ProgramArg $_ }) -join ' '
    $i.WorkingDirectory = (Get-Location -PSProvider FileSystem).ProviderPath
    $i.CreateNoWindow = [bool]$NoWindow
    $i.UseShellExecute = $false   # (in this console: no window of its own)
    $i.RedirectStandardOutput = $true; $i.RedirectStandardError = $true; $i.RedirectStandardInput = [bool]$HoldStdin
    $i.StandardOutputEncoding = $i.StandardErrorEncoding = New-Object Text.UTF8Encoding $false
    $p = [Diagnostics.Process]::Start($i)
    @{ Proc = $p; Out = $p.StandardOutput.ReadLineAsync(); Err = $p.StandardError.ReadLineAsync(); Drain = $null }
}
# the lines a program has written since the last look
function Read-Program($P) {
    foreach ($k in "Out", "Err") {
        $r = if ($k -eq "Out") { $P.Proc.StandardOutput } else { $P.Proc.StandardError }
        while ($P[$k] -and $P[$k].IsCompleted) {
            $l = if ($P[$k].IsFaulted) { $null } else { $P[$k].Result }
            if ($null -eq $l) { $P[$k] = $null; break }
            $P[$k] = $r.ReadLineAsync()
            $l
        }
    }
}
# Is it over, with everything it wrote read? (A program it left behind may keep its output open: 3 s, no longer.)
function Test-ProgramOver($P) {
    if (-not $P.Proc.HasExited) { return $false }
    if (-not $P.Drain) { $P.Drain = [Diagnostics.Stopwatch]::StartNew() }
    (-not $P.Out -and -not $P.Err) -or $P.Drain.ElapsedMilliseconds -gt 3000
}
# until one of them has a line, or 250 ms
function Wait-Programs($List) {
    $t = @(foreach ($p in $List) { if ($p) { $p.Out; $p.Err } }) | Where-Object { $_ }
    if ($t) { [void][Threading.Tasks.Task]::WaitAny([Threading.Tasks.Task[]]@($t), 250) } else { Start-Sleep -Milliseconds 100 }
}
# a program and all it started
function Stop-Program($P) {
    if (-not $P -or $P.Proc.HasExited) { return }
    $eap = $ErrorActionPreference; $ErrorActionPreference = "Continue"
    try { & (Join-Path $env:WINDIR "System32\taskkill.exe") /T /F /PID $P.Proc.Id 2>&1 | Out-Null } catch {} finally { $ErrorActionPreference = $eap }
    if (-not $P.Proc.WaitForExit(5000)) { try { $P.Proc.Kill() } catch {} }
}

function Start-GameCopy([string]$Python, [string[]]$Arguments) {
    $c = Start-Program $Python $Arguments -HoldStdin
    $c.Pct = 0; $c.What = "your game's files"; $c.Why = $null; $c.Said = ""; $c.At = [Diagnostics.Stopwatch]::StartNew(); $c.Done = $false
    $script:GameCopy = $c
    "  copy: 0% $($c.What)"
}
function Update-GameCopy {
    $c = $script:GameCopy
    if (-not $c -or $c.Done) { return }
    $over = Test-ProgramOver $c   # (first: what it wrote at its end is then read below)
    foreach ($l in @(Read-Program $c)) {
        if ($l -match '^\s*progress:\s*(\d+)%\s*(.*)$') { $c.Pct = [Math]::Min(99, [int]$Matches[1]); $c.What = $Matches[2] }
        elseif ($l -match '^\s*error:\s*(.+)$') { $c.Why = $Matches[1].Trim() }
        elseif ($l.Trim()) { $l }
    }
    if ($over) {
        $c.Done = $true
        if ($c.Proc.ExitCode) {
            if (-not $c.Why) { $c.Why = "the copy ended unexpectedly (exit code $($c.Proc.ExitCode))" }
            if ($c.Why -match 'disc key') { "  needs: disc-key" }
            throw "your game could not be put into the port's folder: $($c.Why)"
        }
        "  copy: 100% your game is in the port's folder"
        return
    }
    $say = "  copy: $($c.Pct)% $($c.What)"
    if ($say -ne $c.Said -and $c.At.ElapsedMilliseconds -ge 2000) { $c.Said = $say; $c.At.Restart(); $say }
}
function Wait-GameCopy {
    $c = $script:GameCopy
    while ($c -and -not $c.Done) {
        Wait-Programs @($c)
        Update-GameCopy | ForEach-Object {
            $_
            if ($_ -match '^  copy: (\d+% .*)$' -and -not $c.Done) { "  progress: $($Matches[1])" }
        }
    }
}
function Stop-GameCopy {
    $c = $script:GameCopy
    if (-not $c -or $c.Done) { return }
    $c.Done = $true
    try { $c.Proc.StandardInput.Close() } catch {}
    if (-not $c.Proc.WaitForExit(3000)) { Stop-Program $c }
}

function Invoke-Program([string]$File, [string[]]$Arguments) {
    $script:ProgramExit = 1
    $p = Start-Program $File $Arguments
    try {
        for (;;) {
            $over = Test-ProgramOver $p
            Read-Program $p
            Update-GameCopy
            if ($over) { break }
            Wait-Programs @($p, $(if ($script:GameCopy -and -not $script:GameCopy.Done) { $script:GameCopy }))
        }
        $script:ProgramExit = $p.Proc.ExitCode
    } finally { Stop-Program $p }
}
