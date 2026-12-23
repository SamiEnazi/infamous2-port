# RecompLauncher's setup step and its Play button, without Setup.exe. "RecompLauncher.cmd" at the top of the
# Windows-x64 zip runs this script (recomplauncher.json, "prepare" and "start"). It is the same work as
# "Setup.exe --prepare" and "Setup.exe --play" (tools\setup_exe\SetupWizard.cs, class Headless): the same checks, lines,
# logs and exit codes, and the same lock, so the two never build in one folder at once.
#   --prepare [--game=<folder | .iso | .pkg>] [--rap=<file>] [--disc-key=<file>] [--rpcs3=<folder>] [--no-rpcs3] [--pgo] [--dry-run]
#       The checks of tools\setup_common.ps1, then tools\setup_build.ps1. "progress <0..1> <text>" lines on stdout, the
#       whole log in play\setup.log. --disc is the same as --game, and "--game <path>" the same as "--game=<path>".
#       No --game: the game this folder keeps (game\disc). Built already from this version, copy and options: "progress 1
#       Already built". A wrong pick: "wrong-input <id> <reason>" (the ids of recomplauncher.json's inputs) before it stops.
#   --play [--dry-run] [tools\play.ps1's options]
#       tools\play.ps1. Its lines go to stdout and to play\launcher.log, with the end of the session's own log; ends with
#       the game's exit code.
# --dry-run does everything up to the build or the start.
# When the launcher stops this step, everything it started stops too. recomplauncher.json's "exit_codes" says what each
# code means to the player.
$ErrorActionPreference = "Stop"

$root = [IO.Path]::GetFullPath((Split-Path -Parent $PSScriptRoot)).TrimEnd('\')

# ---------------------------------------------------------------- shared with tools\inf2.ps1
# The exit codes, the paths, the processes they start, the player's pick, and how far a build is. inf2.ps1 (the command
# line for launchers and assistants) dot-sources this script for them and has its own Write-Log.

$Busy = 69; $NoPort = 70; $NotGameFolder = 71; $NotThisGame = 72; $NoUpdate = 75; $PcCannot = 77; $BadDrive = 78
$BuildFailed = 79; $NotBuilt = 80; $PlayFailed = 82; $NeedsDiscKey = 84; $NeedsLicense = 85

$ps = Join-Path $PSHOME "powershell.exe"
$playDir = Join-Path $root "play"
$builtExe = Join-Path $root "work\port\build\Infamous2Recomp.exe"
$versionFile = Join-Path $root "port-version.txt"
$builtStamp = Join-Path $root "work\launcher-built.txt"           # the port version the game was built from
$builtWith = Join-Path $root "work\launcher-built-with.txt"       # the copy and the options (recomplauncher.json: "done")
$utf8 = New-Object Text.UTF8Encoding $false

# ---------------------------------------------------------------- the processes they start

# One command-line argument, quoted the way Windows splits them again
function ConvertTo-Arg([string]$Text) {
    if ($Text -match '^[A-Za-z0-9\\/:._-]+$') { return $Text }
    '"' + (($Text -replace '(\\*)"', '$1$1\"') -replace '(\\+)$', '$1$1') + '"'
}

# A launcher ends the whole step itself (the script and all it started). When only the RecompLauncher.cmd or the program that
# started the script was ended, the script ends what it started, and itself (inf2.ps1 starts recomplauncher.ps1 and says so
# in INF2_CLI_PID).
$script:starter = $null
$script:child = $null
function Find-Starter {
    try {
        $id = (Get-CimInstance Win32_Process -Filter "ProcessId=$PID" -Property ParentProcessId).ParentProcessId
        $p = Get-Process -Id $id
        if ($p.ProcessName -eq "cmd" -or $env:INF2_CLI_PID -eq [string]$id) { [void]$p.Handle; $script:starter = $p }
    } catch {}
}
function Test-Stopped {
    if (-not $script:starter -or -not $script:starter.HasExited) { return }
    if ($build -and $build.Shaders -ge 0) {   # the install is complete, only the shaders are being made: the game makes the rest
        try { [IO.File]::WriteAllText((Join-Path $root "work\skip-shaders"), "") } catch {}
        return
    }
    Write-Log "== stopped by the launcher"
    try { & "$env:SystemRoot\System32\taskkill.exe" /F /T /PID $script:child.Process.Id | Out-Null } catch {}
    exit 1
}
# The PC doesn't go to sleep during the build (ES_CONTINUOUS | ES_SYSTEM_REQUIRED, until this script ends)
function Set-Awake {
    try {
        Add-Type -Namespace PortSetup -Name Power -MemberDefinition '[DllImport("kernel32.dll")] public static extern uint SetThreadExecutionState(uint flags);'
        [void][PortSetup.Power]::SetThreadExecutionState([uint32]2147483649)
    } catch { Write-Log "note: the PC may go to sleep during the build ($($_.Exception.Message))" }
}

# One of the port's scripts in its own PowerShell; its lines come from Read-Lines. It shares this script's console (the
# launcher's hidden one), set to UTF-8, so a folder name in any alphabet arrives as it is.
function Start-PortScript([string]$Arguments) {
    $si = New-Object Diagnostics.ProcessStartInfo ($ps, $Arguments)
    $si.UseShellExecute = $false; $si.WorkingDirectory = $root
    $si.RedirectStandardOutput = $true; $si.RedirectStandardError = $true; $si.RedirectStandardInput = $true
    $si.StandardOutputEncoding = $utf8; $si.StandardErrorEncoding = $utf8
    try { [Console]::OutputEncoding = $utf8 } catch { $si.CreateNoWindow = $true }   # (no console here: it gets a hidden one)
    $p = [Diagnostics.Process]::Start($si)
    $p.StandardInput.Close()   # nothing may wait for typed input
    @{ Process = $p; Pipes = @(foreach ($r in $p.StandardOutput, $p.StandardError) { @{ Reader = $r; Next = $r.ReadLineAsync() } }) }
}
# The lines that have arrived (both pipes), without waiting for more
function Read-Lines($Child) {
    foreach ($pipe in $Child.Pipes) {
        while ($pipe.Next -and $pipe.Next.IsCompleted) {
            $line = try { $pipe.Next.Result } catch { $null }
            if ($null -eq $line) { $pipe.Next = $null } else { $line; $pipe.Next = $pipe.Reader.ReadLineAsync() }
        }
    }
}
function Test-Ended($Child) { $Child.Process.HasExited -and -not @($Child.Pipes | Where-Object { $_.Next }).Count }

# One setup per folder: the lock Setup.exe uses too (its name ends with an FNV-1a hash of the folder's path)
function Get-SetupLockName {
    $hash = [uint64]2166136261
    foreach ($c in $root.ToLowerInvariant().ToCharArray()) { $hash = (($hash -bxor [uint64][int]$c) * [uint64]16777619) -band [uint64]4294967295 }
    "inFAMOUS2-port-setup-" + $hash.ToString("x8")
}

# ---------------------------------------------------------------- the game the player picked

function Test-Game([string]$Dir) { [bool](Get-GameRoot $Dir) }

# Why a folder is not a game, for the player
function Get-NotGameWhy([string]$Dir) {
    if ($Dir -and (Test-Path -LiteralPath (Join-Path $Dir "USRDIR\EBOOT.BIN") -PathType Leaf)) {
        $id = try { [string](Read-Sfo (Join-Path $Dir "PARAM.SFO"))["TITLE_ID"] } catch { "" }
        if (-not $id) { return "it looks like a PSN game folder (it has USRDIR\EBOOT.BIN) but its PARAM.SFO is missing or not readable: copy the whole folder from RPCS3's dev_hdd0\game again" }
        return "its PARAM.SFO is for $id, not for the PSN version of inFAMOUS 2 (NPUA80638 / NPEA00318)"
    }
    "no PS3_GAME folder in it, and not a PSN game folder (PARAM.SFO + USRDIR\EBOOT.BIN)"
}

# What was given as the game (nothing: the copy this folder keeps, game\disc), made into a game folder or file.
# Why: what is wrong with it, or "".
function Get-PickedGame([string]$Given) {
    $own = Join-Path $root "game\disc"
    $fromOwn = -not $Given -and (Test-Game $own) -and (Get-OwnCopy $root) -ne "part"
    if ($fromOwn) { $Given = $own }
    elseif (-not $Given) { $before = Read-SetupPick $root; if ($before) { $Given = $before.Source } }   # (Setup was stopped: it goes on)
    $game = $Given
    if ($Given) {
        try { $game = [IO.Path]::GetFullPath($Given) } catch {}
        if (-not (Test-Path -LiteralPath $game -PathType Leaf)) { $game = Resolve-GameFolder $game }
        if ($game -match '^[A-Za-z]:$') { $game += "\" }   # (the top of a drive: a disc image opened in Windows)
    }
    $isFile = $game -and (Test-Path -LiteralPath $game -PathType Leaf) -and ([IO.Path]::GetExtension($game) -in ".iso", ".pkg")
    $why = if ($isFile -or (Test-Game $game)) { "" }
           else { "no game in $(if ($Given) { $Given } else { '(no --game given)' }): $(Get-NotGameWhy $game) (or give an .iso or a .pkg file)" }
    @{ Game = $game; FromOwn = [bool]$fromOwn; Why = $why }
}

# RPCS3 is optional (its update, firmware and license files are used when it has them) and portable: the saved choice, a
# running one, then the usual folders and the top of each drive. A few seconds at most.
function Find-Rpcs3 {
    $isIt = { param($d) $d -and (Test-Path -LiteralPath (Join-Path $d "rpcs3.exe") -PathType Leaf) }
    try { $d = [string]([IO.File]::ReadAllText((Join-Path $root "config.local.json")) | ConvertFrom-Json).rpcs3; if (& $isIt $d) { return $d } } catch {}
    foreach ($p in @(Get-Process rpcs3 -ErrorAction SilentlyContinue)) { try { $d = Split-Path -Parent $p.Path; if (& $isIt $d) { return $d } } catch {} }
    $clock = [Diagnostics.Stopwatch]::StartNew()
    $look = {
        param($d, $depth)
        if ($clock.ElapsedMilliseconds -gt 6000 -or -not $d -or -not (Test-Path -LiteralPath $d -PathType Container)) { return }
        if (& $isIt $d) { return $d }
        if ($depth -eq 0) { return }
        $subs = try { [IO.Directory]::GetDirectories($d) } catch { @() }
        foreach ($s in $subs) {
            $n = Split-Path -Leaf $s
            if ($n.StartsWith('$') -or $n -in "Windows", "System Volume Information", "ProgramData", "Users") { continue }
            $r = & $look $s ($depth - 1)
            if ($r) { return $r }
        }
    }
    $user = [Environment]::GetFolderPath("UserProfile")
    foreach ($d in $root, (Split-Path -Parent $root), "$user\Desktop", "$user\Downloads", "$user\Documents", $user, $env:ProgramFiles, ${env:ProgramFiles(x86)}) {
        $r = & $look $d 1; if ($r) { return $r }
    }
    foreach ($di in [IO.DriveInfo]::GetDrives()) {
        if ($di.DriveType -eq "Fixed" -and $di.IsReady) { $r = & $look $di.RootDirectory.FullName 2; if ($r) { return $r } }
    }
    ""
}

# The RPCS3 to use: the one given, else the one the PSN copy is in (it has its license), else one found; "" = none
function Select-Rpcs3([string]$Given, [bool]$None, [string]$Game) {
    if ($None) { return "" }
    $r = if ($Given) { $Given } else { Get-Rpcs3OfGame $Game }
    if (-not $r) { $r = Find-Rpcs3 }
    if ($r -and (Test-Path -LiteralPath (Join-Path $r "rpcs3.exe"))) { $r } else { "" }
}

# A check that failed (the names of Get-SetupChecks) -> its exit code
function Get-CheckCode([string]$Name) {
    if ($Name -in "64-bit Windows", "Processor", "Vulkan graphics driver") { return $PcCannot }
    if ($Name -in "Game disc folder", "Game (digital)", "Game folder", "Game disc image", "Game package (PSN)", "Game files") { return $NotGameFolder }
    if ($Name -like "Game disc*") { return $NotThisGame }
    if ($Name -in "Port folder's drive", "Game folder's drive") { return $BadDrive }
    if ($Name -like "Game update*" -or $Name -like "Digital game*") { return $NoUpdate }
    $BuildFailed
}

# port-version.txt without its first line (which says how this copy got here)
function Get-VersionLines([string]$Path) { (@([IO.File]::ReadAllLines($Path)) | Select-Object -Skip 1) -join "`n" }

# ---------------------------------------------------------------- how far the build is

# setup_build.ps1's lines -> a fraction and one line for the player. Its 10 steps with their weights in percent; step 8
# (the translation and the compile) says where it is with "[inputs]" ... "[compile]" lines, and the compile itself with
# "[k/N]" lines in its log file. With another number of steps (a training run: --pgo with PORT_TRAIN_PGO=1) every step
# counts the same. The game's files are copied beside the steps ("  copy: <n>% <what>"): a share of its own.
$stepWeight = 0, 1, 8, 17, 1, 0, 0, 0, 69, 2, 2
$copyShare = 0.25
# The shaders are made at the very end ("  shaders: <n>% <done> of <total>"): the last twentieth.
$shaderShare = 0.05
$stepText = "", "Checking your PC and your game", "Getting the port's tools ready", "Getting the game's update and the firmware files",
            "Unlocking your game", "Getting ready", "Getting ready", "Getting ready",
            "Translating and compiling the game", "Putting the last of your game's files in", "Cleaning up"
$partNames = "inputs", "port", "firmware", "ppu", "spu", "jobs", "compile"
$partWeight = 1, 1, 5, 13, 2, 14, 64
$partText = "reading your game", "the port's code", "the firmware modules", "translating the game's code", "the SPU programs", "the SPU jobs", "compiling"
$compilePart = 6
$build = @{ Step = 0; Steps = 10; Part = -1; Frac = 0.0; Copy = -1; Shaders = -1; Title = ""; Detail = ""; FailReason = ""; Done = $false
            CompileLog = (Join-Path $root "work\logs\compile.log"); LogPos = -1L; FilesDone = 0; FilesAll = 0 }

function Read-BuildLine([string]$Line) {
    $t = $Line.Trim()
    if ($t -match '^== \[(\d+)/(\d+)\]\s*(.*?)(\s{3}\(.*)?$') {
        $build.Step = [int]$Matches[1]; $build.Steps = [int]$Matches[2]; $build.Title = $Matches[3]
        $build.Frac = 0.0; $build.Part = -1; $build.FilesAll = 0; $build.Detail = ""
    }
    elseif ($t -match '^== FAILED:\s*(.*)$') { $build.FailReason = $Matches[1] }
    elseif ($t -like "== done*") { $build.Done = $true }
    elseif ($t -match '^progress:\s*(.*)$') { $build.Detail = $Matches[1]; if ($build.Detail -match '(\d+)%') { $build.Frac = [int]$Matches[1] / 100.0 } }
    elseif ($t -match '^copy:\s*(\d+)%') { $build.Copy = [int]$Matches[1] }
    elseif ($t -match '^shaders:\s*(\d+)%\s*(.*)$') { $build.Shaders = [int]$Matches[1]; $build.ShaderText = $Matches[2] }
    elseif ($t -match '^shaders:') { $build.Shaders = -1 }
    elseif ($t -match '^compile log:\s*(.+)$') { $build.CompileLog = Join-Path $root $Matches[1]; $build.LogPos = -1L }
    elseif ($build.Step -ge 8 -and $t -match '^\[([a-z]+)\]$' -and $partNames -ccontains $Matches[1]) {
        $build.Part = [Array]::IndexOf($partNames, $Matches[1])
        if ($build.Part -eq $compilePart) {
            $build.FilesAll = 0; $build.LogPos = 0L
            if (Test-Path -LiteralPath $build.CompileLog) { $build.LogPos = (Get-Item -LiteralPath $build.CompileLog).Length }
        }
    }
}
# the new "[k/N] <file>" lines of the compile's own log
function Read-CompileLog {
    if ($build.Part -ne $compilePart -or $build.LogPos -lt 0) { return }
    try {
        $fs = New-Object IO.FileStream ($build.CompileLog, [IO.FileMode]::Open, [IO.FileAccess]::Read, ([IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete))
        try {
            if ($fs.Length -lt $build.LogPos) { $build.LogPos = 0L }
            $n = [int][Math]::Min($fs.Length - $build.LogPos, 8MB)
            if ($n -le 0) { return }
            [void]$fs.Seek($build.LogPos, [IO.SeekOrigin]::Begin)
            $buf = New-Object byte[] $n; $n = $fs.Read($buf, 0, $n)
        } finally { $fs.Close() }
        $text = [Text.Encoding]::ASCII.GetString($buf, 0, $n)
        $end = $text.LastIndexOf("`n") + 1
        if (-not $end) { return }
        $build.LogPos += $end
        foreach ($m in [regex]::Matches($text.Substring(0, $end), '(?m)^ *\[(\d+)/(\d+)\]')) {
            $k = [int]$m.Groups[1].Value; $all = [int]$m.Groups[2].Value
            if ($all -gt 10 -and $k -le $all) { $build.FilesDone = $k; $build.FilesAll = $all }
        }
    } catch {}
}
function Get-BuildFraction {
    if ($build.Step -lt 1) { return 0 }
    if ($build.Shaders -ge 0) { return 1 - $shaderShare * (1 - $build.Shaders / 100) }
    $f = Get-StepsFraction
    (1 - $shaderShare) * $(if ($build.Copy -lt 0) { $f } else { (1 - $copyShare) * $f + $copyShare * $build.Copy / 100 })
}
function Get-StepsFraction {
    if ($build.Steps -ne 10) { return [Math]::Min(1.0, ($build.Step - 1 + [Math]::Min(1.0, $build.Frac)) / [Math]::Max(1, $build.Steps)) }
    $step = [Math]::Min($build.Step, 10); $done = 0.0; $f = $build.Frac
    for ($i = 1; $i -lt $step; $i++) { $done += $stepWeight[$i] }
    if ($step -eq 8) {
        $f = 0.0
        for ($i = 0; $i -lt $build.Part; $i++) { $f += $partWeight[$i] }
        if ($build.Part -eq $compilePart -and $build.FilesAll) { $f += $partWeight[$compilePart] * $build.FilesDone / $build.FilesAll }
        $f /= 100
    }
    ($done + $stepWeight[$step] * [Math]::Min(1.0, $f)) / 100
}
function Get-BuildText {
    if ($build.Step -lt 1) { return "Getting ready" }
    if ($build.Shaders -ge 0) { return "Preparing the game's shaders: $($build.ShaderText)" }
    $head = if ($build.Steps -eq 10 -and $build.Step -le 10) { $stepText[$build.Step] } else { $build.Title }
    if ($build.Part -ge 0) { return "${head}: $($partText[$build.Part])$(if ($build.Part -eq $compilePart -and $build.FilesAll) { " $($build.FilesDone) of $($build.FilesAll)" })" }
    if ($build.Detail) { "${head}: $($build.Detail)" } else { $head }
}

# ----------------------------------------------------------------

function Get-GoneHelp([string[]]$Gone) {
    "The game was built, but $($Gone -join ' and ') $(if ($Gone.Count -gt 1) { 'are' } else { 'is' }) gone from work\port\build: most likely your antivirus removed it. " +
    "Add the port's folder ($root) as an exclusion in Windows Security, restore the file from Protection history if it is there, then set the game up again"
}

if ($MyInvocation.InvocationName -eq ".") { return }   # (dot-sourced by inf2.ps1: only the shared part)

# ---------------------------------------------------------------- what it was given

# Windows PowerShell's -File splits "--game=C:\Games" at the colon, so the words are read from the command line itself
$words = [Environment]::GetCommandLineArgs()
$at = -1
for ($i = 1; $i -lt $words.Count; $i++) { if ($words[$i] -eq "-File") { $at = $i + 2; break } }
$words = @(if ($at -gt 0 -and $at -lt $words.Count) { $words[$at..($words.Count - 1)] })

$opt = @{ prepare = $false; play = $false; "dry-run" = $false; pgo = $false; "no-rpcs3" = ($env:PORT_SETUP_NO_RPCS3 -eq "1")
          game = ""; rpcs3 = ""; "disc-key" = ""; rap = "" }
$playArgs = @()
for ($i = 0; $i -lt $words.Count; $i++) {
    $name = $words[$i]; $value = $null
    if ($opt.play) { if ($name -eq "--dry-run") { $opt["dry-run"] = $true } else { $playArgs += $name }; continue }
    if ($name -match '^(--[^=]+)=(?s)(.*)$') { $name = $Matches[1]; $value = $Matches[2] }
    if ($name -notlike "--*") { continue }
    $name = $name.Substring(2).ToLowerInvariant()
    if ($name -eq "disc") { $name = "game" }
    if ($name -in "game", "rpcs3", "disc-key", "rap") {
        if ($null -eq $value) { $i++; $value = if ($i -lt $words.Count) { $words[$i] } else { "" } }
        $opt[$name] = $value
    } elseif ($opt.ContainsKey($name) -and $null -eq $value) { $opt[$name] = $true }
}

# ---------------------------------------------------------------- lines for the launcher, and the log

$stdout = New-Object IO.StreamWriter ([Console]::OpenStandardOutput(), $utf8); $stdout.AutoFlush = $true
$stderr = New-Object IO.StreamWriter ([Console]::OpenStandardError(), $utf8); $stderr.AutoFlush = $true
$script:log = $null
$script:shown = 0.0

function Say([string]$Line) { try { $stdout.WriteLine($Line) } catch {} }
function Write-Log([string]$Line) { if ($script:log) { try { $script:log.WriteLine($Line) } catch {} } }
function Open-Log([string]$Name) {
    try {
        [void][IO.Directory]::CreateDirectory($playDir)
        $fs = New-Object IO.FileStream ((Join-Path $playDir $Name), [IO.FileMode]::Create, [IO.FileAccess]::Write, [IO.FileShare]::ReadWrite)
        $script:log = New-Object IO.StreamWriter ($fs, $utf8); $script:log.AutoFlush = $true
    } catch { $script:log = $null }
}
function Show-Progress([double]$Fraction, [string]$Text) {
    # (1.0, not 1: with a whole number first, PowerShell rounds the other one)
    $script:shown = [Math]::Max(0.0, [Math]::Min(1.0, $Fraction))
    Say ("progress " + $script:shown.ToString("0.000", [Globalization.CultureInfo]::InvariantCulture) + " " + $Text)
}
# Ends the script: the reason in the log, as the step's last progress line and on stderr, and the code for the launcher.
function Stop-Step([int]$Code, [string]$Reason) {
    Write-Log "== stopped (exit code $Code): $Reason"
    Show-Progress $script:shown "Stopped: $Reason"
    try { $stderr.WriteLine($Reason) } catch {}
    exit $Code
}
# A file the player picked is wrong: RecompLauncher goes back to that row of its setup screen.
function Stop-WrongInput([string]$Id, [int]$Code, [string]$Reason) {
    Say "wrong-input $Id $Reason"
    Stop-Step $Code $Reason
}

# ---------------------------------------------------------------- --prepare: built already?

# The game is there, built from the port version now in the folder, from this copy (or the one the folder keeps) and with
# the same options. Both stamps are written after a build that worked and removed before one starts.
function Test-AlreadyBuilt([string]$With) {
    try {
        foreach ($f in $builtExe, $versionFile, $builtStamp, $builtWith) { if (-not (Test-Path -LiteralPath $f -PathType Leaf)) { return $false } }
        if ((Get-VersionLines $versionFile) -ne (Get-VersionLines $builtStamp)) { return $false }
        $had = @([IO.File]::ReadAllText($builtWith).Trim() -split "\r?\n"); $now = @($With -split "\n")
        return $had.Count -eq 2 -and $had[1] -ceq $now[1] -and ($now[0] -ceq "source=" -or $had[0] -ceq $now[0])
    } catch { return $false }
}

# ---------------------------------------------------------------- --prepare: the saves and the game from before

$saveDir = Join-Path $root "game\gamedata\dev_hdd0\home\00000001\savedata"
$playerFiles = "input.toml", "config.local.json", "settings.ini", "mods.ini", "spots.ini"
$gameFiles = "Infamous2Recomp.exe", "SDL3.dll", "SDL2.dll", "Infamous2Game.dll", "Infamous2Game_v2.dll", "nvngx_dlss.dll",
             "amd_fidelityfx_loader_vk.dll", "amd_fidelityfx_upscaler_vk.dll"

# Every file under a folder, as a path relative to it (a link is never followed)
function Get-TreeFiles([string]$Dir) {
    if (-not (Test-Path -LiteralPath $Dir -PathType Container)) { return }
    $todo = New-Object Collections.Stack; $todo.Push((New-Object IO.DirectoryInfo $Dir))
    while ($todo.Count) {
        foreach ($e in $todo.Pop().GetFileSystemInfos()) {
            if ($e.Attributes -band [IO.FileAttributes]::ReparsePoint) { continue }
            if ($e -is [IO.DirectoryInfo]) { $todo.Push($e) } else { $e.FullName.Substring($Dir.Length + 1) }
        }
    }
}
function Copy-To([string]$From, [string]$To) {
    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($To))
    if (Test-Path -LiteralPath $To -PathType Leaf) { [IO.File]::SetAttributes($To, [IO.FileAttributes]::Normal) }
    [IO.File]::Copy($From, $To, $true)
}
# saves-backup\setup-<time>: the saves, the player's settings and the game as it is; the newest 3 stay
function New-Backup {
    $all = Join-Path $root "saves-backup"; $name = "setup-" + (Get-Date -Format "yyyyMMdd-HHmmss")
    $dir = Join-Path $all $name
    for ($i = 2; Test-Path -LiteralPath $dir; $i++) { $dir = Join-Path $all "$name-$i" }
    [void][IO.Directory]::CreateDirectory($dir)
    $taken = [DateTime]::UtcNow; $n = 0
    foreach ($f in @(Get-TreeFiles $saveDir)) { Copy-To (Join-Path $saveDir $f) (Join-Path $dir "savedata\$f"); $n++ }
    foreach ($f in $playerFiles) { $p = Join-Path $root $f; if (Test-Path -LiteralPath $p -PathType Leaf) { Copy-To $p (Join-Path $dir $f); $n++ } }
    foreach ($f in $gameFiles) { $p = Join-Path (Split-Path $builtExe) $f; if (Test-Path -LiteralPath $p -PathType Leaf) { Copy-To $p (Join-Path $dir "game\$f") } }
    foreach ($d in @([IO.Directory]::GetDirectories($all, "setup-*") | Sort-Object -Descending | Select-Object -Skip 3)) { try { Remove-Tree $d } catch {} }
    Write-Log "saves backed up to $dir ($n files, and the game as it is)"
    @{ Dir = $dir; Taken = $taken }
}
# The new game was not built: the one from before goes back, when it changed or went missing
function Restore-Game($Backup) {
    $n = 0
    foreach ($f in $gameFiles) {
        $was = New-Object IO.FileInfo (Join-Path $Backup.Dir "game\$f"); $live = New-Object IO.FileInfo (Join-Path (Split-Path $builtExe) $f)
        if (-not $was.Exists -or ($live.Exists -and $live.Length -eq $was.Length -and $live.LastWriteTimeUtc -eq $was.LastWriteTimeUtc)) { continue }
        Copy-To $was.FullName $live.FullName; $n++
    }
    Write-Log $(if ($n) { "the previous game is back ($n file(s) from $(Join-Path $Backup.Dir 'game'))" } else { "the previous game was not touched" })
}
# The saves back over the folder's; one written after the backup (the game was played meanwhile) is newer and stays
function Restore-Saves($Backup) {
    $added = 0; $over = 0; $newer = 0; $from = Join-Path $Backup.Dir "savedata"
    foreach ($f in @(Get-TreeFiles $from)) {
        $live = New-Object IO.FileInfo (Join-Path $saveDir $f)
        if ($live.Exists -and $live.LastWriteTimeUtc -gt $Backup.Taken) { $newer++; continue }
        if ($live.Exists) { $over++ } else { $added++ }
        Copy-To (Join-Path $from $f) $live.FullName
    }
    foreach ($f in $playerFiles) {
        $was = Join-Path $Backup.Dir $f; $live = Join-Path $root $f
        if ((Test-Path -LiteralPath $was) -and -not (Test-Path -LiteralPath $live)) { Copy-To $was $live; $added++ }
    }
    Write-Log "saves reapplied from $($Backup.Dir): $added added, $over overwritten$(if ($newer) { ", $newer newer kept" })"
}

# ---------------------------------------------------------------- --prepare

function Invoke-Prepare {
    Show-Progress 0 "Checking your PC and your game"
    $first = $false
    $script:lock = New-Object Threading.Mutex ($true, (Get-SetupLockName), [ref]$first)
    if (-not $first) { Stop-Step $Busy "Setup is already running in $root" }   # (before the log is opened: it is the other one's)
    Open-Log "setup.log"
    Write-Log ("RecompLauncher.cmd --prepare{0} {1:yyyy-MM-dd HH:mm}, Windows {2}" -f $(if ($opt["dry-run"]) { " --dry-run" }), (Get-Date), [Environment]::OSVersion.Version)
    foreach ($f in "tools\setup_common.ps1", "tools\setup_build.ps1", "engine\CMakeLists.txt", "base\infamous2-lle\CMakeLists.txt") {
        if (-not (Test-Path -LiteralPath (Join-Path $root $f) -PathType Leaf)) { Stop-Step $NoPort "the port's files are not next to RecompLauncher.cmd in $root ($f is missing)" }
    }
    . (Join-Path $PSScriptRoot "setup_common.ps1")
    Find-Starter
    $env:PORT_BUILD_CACHE = "0"   # each release comes as a new zip: no build files are kept for updates (setup_build.ps1)

    # no copy given: the one this folder keeps (keeps_copy: the player's own copy may be gone)
    $pick = Get-PickedGame $opt.game
    $game = $pick.Game; $fromOwn = $pick.FromOwn
    if ($fromOwn) { Write-Log "no --game: the game this folder keeps ($game)" }
    if ($pick.Why) { Stop-WrongInput "game" $NotGameFolder $pick.Why }
    $with = "source=$(if (-not $fromOwn) { $game.TrimEnd('\').ToLowerInvariant() })`npgo=$([int]$opt.pgo)"
    if (-not $opt["dry-run"] -and (Test-AlreadyBuilt $with)) {
        Write-Log "== already built from this version, this copy and these options ($builtStamp): nothing to do"
        Say "progress 1 Already built"
        exit 0
    }

    $rpcs3 = Select-Rpcs3 $opt.rpcs3 $opt["no-rpcs3"] $game
    Write-Log "RPCS3: $(if ($rpcs3) { $rpcs3 } else { "not used (the game's update and the firmware files come from Sony's servers)" })"
    Write-Log "game: $game"
    try { $rows = @(Get-SetupChecks -Disc $game -Rpcs3 $rpcs3 -DiscKey $opt["disc-key"] -Rap $opt.rap | ForEach-Object { $_ }) }
    catch { Stop-Step $BuildFailed "the checks could not run: $($_.Exception.Message)" }
    foreach ($r in $rows) { Write-Log ("  {0,-5} {1}: {2}" -f $(if ($r.Ok -eq $true) { "ok" } elseif ($r.Ok -eq $false) { "MISS" } else { "note" }), $r.Name, $r.Detail) }
    $miss = $rows | Where-Object { $_.Ok -eq $false } | Select-Object -First 1
    if ($miss) {
        $byLauncher = $env:RECOMPLAUNCHER -eq "1"
        if ($miss.Name -eq "Disc key") {
            Stop-WrongInput "disckey" $NeedsDiscKey "$($miss.Detail)$(if ($byLauncher) { ". Choose the disc's .dkey or .ird file in the disc key row, then set up again" } else { ': give it with --disc-key <file>' })"
        }
        if ($miss.Name -eq "License (.rap)") {
            Stop-WrongInput "rap" $NeedsLicense "$($miss.Detail)$(if ($byLauncher) { '. Choose your .rap license file in the license row, then set up again' } else { ': give it with --rap <file>' })"
        }
        $code = Get-CheckCode $miss.Name
        if ($code -in $NotGameFolder, $NotThisGame) { Stop-WrongInput "game" $code "$($miss.Name): $($miss.Detail)" }
        Stop-Step $code "$($miss.Name): $($miss.Detail)"
    }

    $a = "-NoProfile -NonInteractive -ExecutionPolicy Bypass -File $(ConvertTo-Arg (Join-Path $PSScriptRoot 'setup_build.ps1')) -Source $(ConvertTo-Arg $game)"
    if ($rpcs3) { $a += " -Rpcs3 $(ConvertTo-Arg $rpcs3)" }
    if ($opt["disc-key"]) { $a += " -DiscKey $(ConvertTo-Arg $opt['disc-key'])" }
    if ($opt.rap) { $a += " -Rap $(ConvertTo-Arg $opt.rap)" }
    $a += " -NoShortcut -NoAsk -Cleanup$(if ($opt.pgo) { ' -Pgo' })"
    if ($opt["dry-run"]) {
        Write-Log "dry run, nothing built. The build would be: powershell $a"
        Show-Progress 1 "Dry run: the checks passed, nothing was built"
        exit 0
    }

    # the stamps go first: a build cut short never looks finished
    foreach ($f in $builtStamp, $builtWith) { if (Test-Path -LiteralPath $f) { Remove-Item -LiteralPath $f -Force } }
    $backup = $null
    if (Test-Path -LiteralPath $builtExe) {
        try { $backup = New-Backup } catch { Stop-Step $BuildFailed "Setup could not back up your saves ($($_.Exception.Message)), so it changed nothing" }
    }
    Set-Awake
    $env:PORT_SETUP_LOG = "play\setup.log"
    Write-Log "> setup_build.ps1"
    $script:child = $child = Start-PortScript $a
    $last = ""; $lastAt = [DateTime]::MinValue; $far = 0.0
    while ($true) {
        $ended = Test-Ended $child
        foreach ($l in @(Read-Lines $child)) { Write-Log $l; Read-BuildLine $l }
        Read-CompileLog
        $now = "$($build.Step)/$($build.Part)/$($build.Detail)"
        if ($now -ne $last -or ([DateTime]::Now - $lastAt).TotalSeconds -ge 1) {
            $far = [Math]::Max($far, (Get-BuildFraction))   # never backwards
            Show-Progress $far (Get-BuildText)
            $last = $now; $lastAt = [DateTime]::Now
        }
        if ($ended) { break }
        Test-Stopped
        Start-Sleep -Milliseconds 250
    }
    $code = $child.Process.ExitCode
    Write-Log "[exit code $code]"
    $gone = @(Get-MissingGameFiles (Split-Path $builtExe))
    $ok = $code -eq 0 -and $build.Done
    if ($gone.Count -and ($ok -or $build.FailReason -like "antivirus:*")) { $build.FailReason = Get-GoneHelp $gone; $ok = $false }
    if ($backup) {
        try { if ($ok) { Remove-Tree (Join-Path $backup.Dir "game") } else { Restore-Game $backup } }
        catch { Write-Log "the previous game's copy in $($backup.Dir): $($_.Exception.Message)" }
        try { Restore-Saves $backup } catch { Write-Log "could not reapply the saves from $($backup.Dir): $($_.Exception.Message)" }
    }
    if (-not $ok) { Stop-Step $BuildFailed "the build stopped: $(if ($build.FailReason) { $build.FailReason } else { "exit code $code" })" }
    if (Test-Path -LiteralPath $versionFile) { [IO.File]::Copy($versionFile, $builtStamp, $true) }
    [IO.File]::WriteAllText($builtWith, "$with`n", $utf8)
    Write-Log "== ready to play"
    Show-Progress 1 "Ready to play"
    exit 0
}

# ---------------------------------------------------------------- --play

function Invoke-Play {
    Open-Log "launcher.log"
    Write-Log ("RecompLauncher.cmd --play {0:yyyy-MM-dd HH:mm}, Windows {1}, launcher {2} ({3})" -f (Get-Date), [Environment]::OSVersion.Version,
               $(if ($env:RECOMPLAUNCHER_VERSION) { $env:RECOMPLAUNCHER_VERSION } else { "-" }), $(if ($env:RECOMPLAUNCHER_MODE) { $env:RECOMPLAUNCHER_MODE } else { "-" }))
    foreach ($f in "tools\play.ps1", "tools\port_paths.ps1") {
        if (-not (Test-Path -LiteralPath (Join-Path $root $f) -PathType Leaf)) { Stop-Step $NoPort "$f is missing in $root" }
    }
    . (Join-Path $PSScriptRoot "port_paths.ps1")
    Find-Starter
    $env:PS3_PORT_LAUNCHER = "recomplauncher"   # it updates this copy from the releases itself: play.ps1 then asks GitHub nothing
    $gone = @(Get-MissingGameFiles (Split-Path $builtExe))
    if ($gone.Count) { Stop-Step $NotBuilt $(if (Test-Path -LiteralPath $builtStamp) { Get-GoneHelp $gone } else { "the game is not built yet ($builtExe)" }) }
    try {
        if ((Test-Path -LiteralPath $versionFile) -and (Test-Path -LiteralPath $builtStamp) -and (Get-VersionLines $versionFile) -ne (Get-VersionLines $builtStamp)) {
            Write-Log "note: this game was built from an older version of the port than the one installed now ($builtStamp vs $versionFile): setting it up again builds the new one"
        }
    } catch {}
    $a = "-NoProfile -ExecutionPolicy Bypass -File $(ConvertTo-Arg (Join-Path $PSScriptRoot 'play.ps1'))"
    if ($env:RECOMPLAUNCHER_MODE -eq "bigpicture" -and $playArgs -notcontains "-Fullscreen") { $a += " -Fullscreen" }
    foreach ($x in $playArgs) { $a += " $(ConvertTo-Arg $x)" }
    Write-Log "> powershell $a"
    if ($opt["dry-run"]) { Write-Log "dry run: the game was not started"; Say "dry run: powershell $a"; exit 0 }

    $script:child = $child = Start-PortScript $a
    $code = $null; $session = ""
    while ($true) {
        $ended = Test-Ended $child
        foreach ($l in @(Read-Lines $child)) {
            Write-Log $l; Say $l
            # play.ps1's last line: "Exited (code 0x<hex>) after <n> min. Logs: <session folder>"
            if ($l -match 'Exited \(code 0x([0-9A-Fa-f]{1,8})\)') {
                $code = [Convert]::ToInt32($Matches[1], 16)
                if ($l -match 'Logs: (.+)$') { $session = $Matches[1].Trim() }
            }
        }
        if ($ended) { break }
        Test-Stopped
        Start-Sleep -Milliseconds 200
    }
    Write-Log "[play.ps1 exit code $($child.Process.ExitCode)]"
    # the end of the session's own log, for the crash report the launcher sends with launcher.log
    $own = if ($session) { Join-Path $session "stderr.log" } else { "" }
    if ($own -and (Test-Path -LiteralPath $own)) {
        Write-Log "---- the end of $own"
        foreach ($l in @(Get-Content -LiteralPath $own -Tail 150 -Encoding UTF8)) { Write-Log $l }
    }
    if ($null -ne $code) { Write-Log "the game's exit code: $code"; exit $code }
    if ($child.Process.ExitCode) { Stop-Step $PlayFailed "play.ps1 ended with exit code $($child.Process.ExitCode) (see play\launcher.log)" }
    exit 0
}

# ----------------------------------------------------------------

if (-not $opt.prepare -and -not $opt.play) { Say "Start it with --prepare --game=<your game>, or with --play (tools\recomplauncher.ps1 says more)."; exit 2 }
$oldEncoding = try { [Console]::OutputEncoding } catch { $null }
try { if ($opt.prepare) { Invoke-Prepare } else { Invoke-Play } }
catch {
    Write-Log "== stopped: $($_ | Out-String)$($_.ScriptStackTrace)"
    Stop-Step $(if ($opt.prepare) { $BuildFailed } else { $PlayFailed }) "Setup ran into a problem: $($_.Exception.Message)"
}
finally { if ($oldEncoding) { try { [Console]::OutputEncoding = $oldEncoding } catch {} } }
