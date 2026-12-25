# inf2: the port's command line for launchers and assistants, on Windows (powershell -NoProfile -ExecutionPolicy Bypass -File tools\inf2.ps1;
# Linux: inf2.sh and tools/inf2.py, the same commands, JSON and exit codes). docs\CLI.md describes all of it.
#   inf2 <command> [options] [--json]
# tools\inf2_cli.json is the list of commands, options, errors and exit codes; this script has no list of its own.
# With --json: one JSON object per line on stdout (plain ASCII, other letters as \uXXXX), "event" lines while something
# runs and one "result" line at the end. Everything else goes to stderr. Without it: short text for people.
# It asks nothing, opens no window but the game's, and never deletes or overwrites a save. install and play are
# tools\recomplauncher.ps1's work (RecompLauncher's own script), update is tools\update_check.ps1 and tools\update_port.ps1.
$ErrorActionPreference = "Stop"
$root = [IO.Path]::GetFullPath((Split-Path -Parent $PSScriptRoot)).TrimEnd('\')
$utf8 = New-Object Text.UTF8Encoding $false
$bytesAsText = [Text.Encoding]::GetEncoding(28591)     # one letter per byte: a file's other bytes stay as they are
$inv = [Globalization.CultureInfo]::InvariantCulture

# ---------------------------------------------------------------- output

$out = if ([Console]::IsOutputRedirected) { New-Object IO.StreamWriter ([Console]::OpenStandardOutput(), $utf8) } else { [Console]::Out }
$err = if ([Console]::IsErrorRedirected) { New-Object IO.StreamWriter ([Console]::OpenStandardError(), $utf8) } else { [Console]::Error }
foreach ($w in $out, $err) { if ($w -is [IO.StreamWriter]) { $w.AutoFlush = $true } }
$json = $false
$command = ""
function Write-Out([string]$Line) { try { $out.WriteLine($Line) } catch {} }
function Write-Err([string]$Line) { try { $err.WriteLine($Line) } catch {} }

# (ConvertTo-Json of Windows PowerShell 5.1 writes a string that came from a file as an object, and a list of one as its item)
function ConvertTo-JsonText($V) {
    if ($null -eq $V) { return "null" }
    if ($V -is [bool]) { return $(if ($V) { "true" } else { "false" }) }
    if ($V -is [string] -or $V -is [char]) {
        return '"' + [regex]::Replace([string]$V, '[\x00-\x1f"\\\x7f-\uffff]', { param($m) $c = $m.Value; if ($c -eq '"' -or $c -eq '\') { "\$c" } else { "\u{0:x4}" -f [int][char]$c } }) + '"'
    }
    if ($V -is [Collections.IDictionary]) { return "{" + (@(foreach ($e in $V.GetEnumerator()) { "$(ConvertTo-JsonText ([string]$e.Key)):$(ConvertTo-JsonText $e.Value)" }) -join ",") + "}" }
    if ($V -is [Management.Automation.PSCustomObject]) { return "{" + (@(foreach ($p in $V.PSObject.Properties) { "$(ConvertTo-JsonText $p.Name):$(ConvertTo-JsonText $p.Value)" }) -join ",") + "}" }
    if ($V -is [Collections.IEnumerable]) { return "[" + (@(foreach ($x in $V) { ConvertTo-JsonText $x }) -join ",") + "]" }
    ([IFormattable]$V).ToString($null, $inv)
}
$script:saidPercent = -1
function Write-Event([string]$Name, $Fields) {
    if ($json) {
        $o = [ordered]@{ schema = $cli.schema; type = "event"; command = $command; event = $Name }
        foreach ($k in $Fields.Keys) { $o[$k] = $Fields[$k] }
        Write-Out (ConvertTo-JsonText $o)
    } elseif ($Name -eq "progress") {
        $p = [int][Math]::Floor(100 * $Fields.fraction)
        if ($p -ne $script:saidPercent) { $script:saidPercent = $p; Write-Out ("{0,3}% {1}" -f $p, $Fields.text) }
    }
}
$script:lastFraction = 0.0
function Write-ProgressEvent([double]$Fraction, [string]$Text) {
    $script:lastFraction = [Math]::Max($script:lastFraction, [Math]::Min(1.0, $Fraction))   # never backwards
    Write-Event "progress" ([ordered]@{ fraction = [Math]::Round($script:lastFraction, 3); text = $Text })
}
function Write-Result([bool]$Ok, [int]$Code, $Problem, [string]$Message, [string]$Help, $Data) {
    if ($null -eq $Data) { $Data = [ordered]@{} }
    Write-Out (ConvertTo-JsonText ([ordered]@{ schema = $(if ($cli) { $cli.schema } else { 1 }); type = "result"; command = $command; ok = $Ok; exit_code = $Code
        error = $Problem; message = $Message; help = $Help; data = $Data }))
}
# Ends the command: it worked. $Lines: what a person sees instead of the JSON (the message when there are none).
function Complete-Cli([string]$Message, $Data, [string[]]$Lines = @()) {
    if ($json) { Write-Result $true 0 $null $Message "" $Data }
    else { if (-not $Lines.Count) { $Lines = @($Message) }; foreach ($l in $Lines) { Write-Out $l } }
    exit 0
}
# Ends the command: $Problem is one of tools\inf2_cli.json's errors, which has its exit code and what to do.
function Stop-Cli([string]$Problem, [string]$Message, $Data = $null) {
    $row = @($cli.exit_codes | Where-Object { $_.errors -contains $Problem })[0]
    if ($json) { Write-Result $false ([int]$row.code) $Problem $Message $row.help $Data }
    else { Write-Err $Message; if ($row.help) { Write-Err $row.help } }
    exit ([int]$row.code)
}
# the error that stands for an exit code of tools\recomplauncher.ps1
function Get-ErrorOfCode([int]$Code) {
    $row = @($cli.exit_codes | Where-Object { $_.code -eq $Code -and $_.errors.Count })[0]
    if ($row) { $row.errors[0] } else { "internal-error" }
}

# ---------------------------------------------------------------- the command line

# (Windows PowerShell's -File splits "--game=C:\Games" at the colon: the words are read from the command line itself)
$words = [Environment]::GetCommandLineArgs()
$at = -1
for ($i = 1; $i -lt $words.Count; $i++) { if ($words[$i] -eq "-File") { $at = $i + 2; break } }
$words = @(if ($at -gt 0 -and $at -lt $words.Count) { $words[$at..($words.Count - 1)] })
$json = $words -contains "--json"

$cli = $null
foreach ($f in "inf2_cli.json", "safe_paths.ps1", "port_paths.ps1", "setup_common.ps1", "saves_backup.ps1", "recomplauncher.ps1", "play.ps1") {
    if (-not (Test-Path -LiteralPath (Join-Path $PSScriptRoot $f) -PathType Leaf)) {
        $m = "tools\$f is missing from $root."; $h = "Unpack the port's release zip into this folder again."
        if ($json) { Write-Result $false 70 "port-files-missing" $m $h $null } else { Write-Err $m; Write-Err $h }
        exit 70
    }
}
$cli = [IO.File]::ReadAllText((Join-Path $PSScriptRoot "inf2_cli.json")) | ConvertFrom-Json
function Write-Log([string]$Line) { Write-Err $Line }
. (Join-Path $PSScriptRoot "recomplauncher.ps1")   # its shared part: the exit codes, the paths, the processes, the pick, the progress

# $opt: the options given; $rest: the other words after the command's name
$opt = @{}; $rest = @(); $spec = $null
function Read-CommandLine {
    $plain = @(); $given = @()
    for ($i = 0; $i -lt $words.Count; $i++) {
        $w = $words[$i]
        if ($w -eq "--json") { continue }
        if ($w -eq "-h") { $w = "--help" }
        if (-not $w.StartsWith("--")) { $plain += $w; continue }
        $value = $null
        if ($w -match '(?s)^(--[^=]+)=(.*)$') { $w = $Matches[1]; $value = $Matches[2] }
        # whether it takes the next word: the same for an option's name in every command
        $takes = @($cli.commands | ForEach-Object { $_.options } | Where-Object { $_ -and $_.name -eq $w -and $_.value }).Count -gt 0
        if ($takes -and $null -eq $value) {
            if ($i + 1 -ge $words.Count -or $words[$i + 1].StartsWith("--")) { Stop-Cli "usage" "$w needs a value after it." }
            $i++; $value = $words[$i]
        }
        $given += , @($w, $value, $takes)
    }
    if (-not $plain.Count) { $plain = @("help") }
    $n = 1; $name = $plain[0].ToLowerInvariant()
    if (@($cli.commands | Where-Object { $_.name.StartsWith("$name ") }).Count) {
        if ($plain.Count -gt 1) { $name += " " + $plain[1].ToLowerInvariant(); $n = 2 }
        elseif (-not @($given | Where-Object { $_[0] -eq "--help" }).Count) { Stop-Cli "usage" "'$name' needs one more word: $(@($cli.commands | Where-Object { $_.name.StartsWith("$name ") } | ForEach-Object { $_.name }) -join ', ')." }
        else { $script:command = "help"; $script:rest = @($name); return }
    }
    $script:spec = @($cli.commands | Where-Object { $_.name -eq $name })[0]
    if (-not $script:spec) { Stop-Cli "usage" "There is no command '$name'." }
    $script:command = $name
    $script:rest = @($plain | Select-Object -Skip $n)
    foreach ($g in $given) {
        if ($g[0] -eq "--help") { $script:rest = @($name); $script:command = "help"; return }
        $o = @($script:spec.options | Where-Object { $_ -and $_.name -eq $g[0] })[0]
        if (-not $o) { Stop-Cli "usage" "'$name' has no option $($g[0])." }
        if (-not $g[2]) { if ($null -ne $g[1]) { Stop-Cli "usage" "$($g[0]) takes no value." }; $script:opt[$g[0]] = $true }
        elseif ($g[1] -ne "") { $script:opt[$g[0]] = $g[1] }    # (an empty value counts as not given)
    }
    $max = @([regex]::Matches($script:spec.args, '[<\[]')).Count; $min = @([regex]::Matches($script:spec.args, '<')).Count
    if ($name -ne "help" -and $script:rest.Count -gt $max) { Stop-Cli "usage" "'$name' does not take '$($script:rest[$max])'. Put a path or a value with spaces in quotes." }
    if ($name -ne "help" -and $script:rest.Count -lt $min) { Stop-Cli "usage" "Use it as: inf2 $(("$name $($script:spec.args)").Trim())" }
}
# a path given on the command line, from the folder the command was started in
function Get-FullPath([string]$Path) {
    if (-not $Path) { return "" }
    if ($Path -match '^[A-Za-z]:$') { $Path += "\" }
    try { [IO.Path]::GetFullPath($Path) } catch { $Path }
}

# ---------------------------------------------------------------- help, version

function Get-CommandLine($C) { ("inf2 $($C.name) $($C.args)").Trim() }
function Invoke-Help {
    $of = ($rest -join " ").ToLowerInvariant()
    $show = @($cli.commands | Where-Object { -not $of -or $_.name -eq $of -or $_.name.StartsWith("$of ") })
    if (-not $show.Count) { Stop-Cli "usage" "There is no command '$of'." }
    $lines = @()
    if (-not $of) { $lines += "inf2: the inFAMOUS 2 port's command line. docs\CLI.md has every field and exit code.", "" }
    foreach ($c in $show) {
        $lines += "$(Get-CommandLine $c)", "    $($c.text)"
        foreach ($o in $c.options) { if ($o) { $lines += "    {0,-22} {1}" -f "$($o.name)$(if ($o.value) { " $($o.value)" })", $o.text } }
    }
    $lines += "", "With every command:"
    foreach ($o in $cli.options) { $lines += "    {0,-22} {1}" -f $o.name, $o.text }
    $cmds = @(foreach ($c in $show) { [ordered]@{ name = $c.name; usage = (Get-CommandLine $c); text = $c.text
        options = @(foreach ($o in $c.options) { if ($o) { [ordered]@{ name = $o.name; value = $o.value; text = $o.text } } }) } })
    Complete-Cli "$($show.Count) command(s)" ([ordered]@{ commands = $cmds; options = @($cli.options); exit_codes = @($cli.exit_codes) }) $lines
}

# port-version.txt: "Release v0.6.4 (<zip>)", then "SamiEnazi/infamous2-port <commit>"
function Read-PortVersion([string]$Path) {
    $v = [ordered]@{ version = $null; commit = $null; source = $null }
    if (Test-Path -LiteralPath $Path -PathType Leaf) {
        $l = @([IO.File]::ReadAllLines($Path))
        if ($l.Count) { $v.source = $l[0].Trim(); if ($l[0] -match '\bv(\d+(\.\d+)+)') { $v.version = $Matches[1] } }
        foreach ($x in $l) { if ($x -match '^\S+/\S+ ([0-9a-f]{40})\s*$') { $v.commit = $Matches[1] } }
    } elseif (Test-Path -LiteralPath (Join-Path $root ".git")) { $v.source = "git" }
    $v
}
function Invoke-Version {
    $v = Read-PortVersion $versionFile
    Complete-Cli "inFAMOUS 2 port $(if ($v.version) { $v.version } else { '(unknown version)' })" ([ordered]@{ version = $v.version; commit = $v.commit; source = $v.source; cli_schema = [int]$cli.schema; platform = "windows" })
}

# ---------------------------------------------------------------- what runs in this folder

function Test-GameRunning {
    $dirs = @("$root\")
    try { $b = Get-BuildRoot $root; if ($b -and $b -ne $root) { $dirs += "$b\" } } catch {}    # (started through a link with a plain name)
    foreach ($p in @(Get-Process Infamous2Recomp -ErrorAction SilentlyContinue)) {
        foreach ($d in $dirs) { if ($p.Path -and $p.Path.StartsWith($d, [StringComparison]::OrdinalIgnoreCase)) { return $true } }
    }
    $false
}
function Test-SetupRunning {
    $m = $null
    if (-not [Threading.Mutex]::TryOpenExisting((Get-SetupLockName), [ref]$m)) { return $false }
    $m.Dispose(); $true
}
function Assert-NotRunning([string]$Why) { if (Test-GameRunning) { Stop-Cli "game-running" "The game is running from this folder$Why." } }
function Assert-NoSetup { if (Test-SetupRunning) { Stop-Cli "setup-running" "Setup or an update is already running in $root." } }

# ---------------------------------------------------------------- status

# the game copy in game\disc, or $null
function Get-GameHere {
    $d = Join-Path $root "game\disc"; $g = Get-GameRoot $d
    if (-not $g) { return $null }
    $s = try { Read-Sfo (Join-Path $g "PARAM.SFO") } catch { @{} }
    $id = [string]$s["TITLE_ID"]
    $item = Get-Item -LiteralPath $d -Force
    [ordered]@{ title_id = $id; title = [string]$s["TITLE"]; kind = $(if ($id -like "NP*") { "psn" } else { "disc" }); folder = $d
                linked = [bool]($item.Attributes -band [IO.FileAttributes]::ReparsePoint) }
}
# tools\update_check.ps1's answer as it keeps it (key=value lines)
function Get-UpdateAnswer {
    $a = [ordered]@{ state = "unknown"; installed = $null; latest = $null; title = $null; published = $null; url = $null; checked = $null; message = $null }
    $p = @{ Root = $root; Force = $true }
    if ($env:PORT_SETUP_API) { $p.ApiBase = $env:PORT_SETUP_API.TrimEnd('/'); $p.SupportersUrl = "file:///none" }   # (tests: not GitHub)
    try { $text = [string](& (Join-Path $PSScriptRoot "update_check.ps1") @p) }
    catch { $a.message = "The update check failed: $($_.Exception.Message)"; return $a }
    foreach ($l in ($text -split "`n")) { if ($l -match '^(\w+)=(.*)$' -and $a.Contains($Matches[1]) -and $Matches[2].Trim()) { $a[$Matches[1]] = $Matches[2].Trim() } }
    $a
}
function Get-Status {
    . (Join-Path $PSScriptRoot "setup_common.ps1")
    $v = Read-PortVersion $versionFile
    $gone = @(Get-MissingGameFiles (Split-Path $builtExe))
    $was = (Test-Path -LiteralPath $builtStamp) -or (Test-Path -LiteralPath (Join-Path $root "work\setup.log")) -or (Test-Path -LiteralPath (Join-Path $root "work\port\.lift"))
    $game = Get-GameHere
    $builtFrom = $null; $current = $null
    if (Test-Path -LiteralPath $builtStamp) {
        $builtFrom = (Read-PortVersion $builtStamp).version
        if (Test-Path -LiteralPath $versionFile) { $current = (Get-VersionLines $versionFile) -eq (Get-VersionLines $builtStamp) }
    }
    $half = (Get-OwnCopy $root) -eq "part"
    $state = if (-not $gone.Count -and $game -and -not $half) { "installed" } elseif ($was -or -not $gone.Count) { "damaged" } else { "not-installed" }
    if (Test-SetupRunning) { $state = "installing" }
    [ordered]@{
        folder = $root; state = $state; installed = $state -eq "installed"
        version = $v.version; commit = $v.commit
        build = [ordered]@{ exists = -not $gone.Count; from_version = $builtFrom; current = $current; missing = @($gone | ForEach-Object { ($_ -split ' ')[0] }) }
        game = $game; running = (Test-GameRunning); setup_running = ($state -eq "installing")
        folders = [ordered]@{ game = (Join-Path $root "game\disc"); saves = (Join-Path $root "game\gamedata\dev_hdd0\home\00000001\savedata")
                              backups = (Join-Path $root "saves-backup"); mods = (Join-Path $root "mods"); logs = $playDir; settings = (Join-Path $root "settings.ini") }
        update = $null
    }
}
function Get-StatusText($S) {
    switch ($S.state) {
        "installed" { "inFAMOUS 2 is installed and ready to play$(if ($S.build.current -eq $false) { ', built from another version of the port than the one in this folder: run install' })." }
        "installing" { "Setup or an update is running in this folder." }
        "damaged" { if ($S.build.missing.Count) { "The game was built here, but $($S.build.missing -join ' and ') is gone (an antivirus program?). Run install to build it again." } elseif ($S.game) { "Setup was stopped before the game's files were all copied (game\disc). Run install: it goes on from there." } else { "The game is built, but its game files (game\disc) are not here. Run install with --game." } }
        default { "The game is not installed here yet. Run install with --game." }
    }
}
function Invoke-Status {
    $s = Get-Status
    $m = Get-StatusText $s
    $lines = @($m, "Port version: $(if ($s.version) { $s.version } else { 'unknown' })")
    if ($s.game) { $lines += "Game: $($s.game.title) [$($s.game.title_id)]" }
    $lines += "Folder: $root"
    if ($s.running) { $lines += "The game is running." }
    if ($opt["--online"]) {
        $s.update = Get-UpdateAnswer
        $lines += switch ($s.update.state) { "available" { "Update: $($s.update.latest) is out" } "current" { "Update: this is the newest version" } default { "Update: unknown. $($s.update.message)" } }
    }
    Complete-Cli $m $s $lines
}

# ---------------------------------------------------------------- check, install

function Invoke-Check {
    foreach ($f in "engine\CMakeLists.txt", "base\infamous2-lle\CMakeLists.txt", "tools\setup_build.ps1") {
        if (-not (Test-Path -LiteralPath (Join-Path $root $f) -PathType Leaf)) { Stop-Cli "port-files-missing" "$f is missing from $root." }
    }
    . (Join-Path $PSScriptRoot "setup_common.ps1")
    $pick = Get-PickedGame (Get-FullPath $opt["--game"])
    $asked = $opt["--game"] -or $pick.FromOwn
    if ($opt["--game"] -and $pick.Why) { Stop-Cli "not-a-game" "The game: $($pick.Why)" ([ordered]@{ game = $pick.Game; input = "game"; checks = @() }) }
    $game = if ($asked) { $pick.Game } else { "" }
    $rp = Select-Rpcs3 (Get-FullPath $opt["--rpcs3"]) ([bool]$opt["--no-rpcs3"] -or $env:PORT_SETUP_NO_RPCS3 -eq "1") $game
    $rows = @(Get-SetupChecks -Disc $game -Rpcs3 $rp -DiscKey (Get-FullPath $opt["--disc-key"]) -Rap (Get-FullPath $opt["--rap"]) | ForEach-Object { $_ })
    if (-not $asked) { $rows = @($rows | Where-Object { $_.Name -ne "Game disc folder" }) }
    $checks = @(foreach ($r in $rows) { [ordered]@{ name = $r.Name; result = $(if ($r.Ok -eq $true) { "ok" } elseif ($r.Ok -eq $false) { "fail" } else { "note" }); detail = [string]$r.Detail } })
    $data = [ordered]@{ game = $(if ($game) { $game } else { $null }); input = $null; checks = $checks }
    if (-not $json) { foreach ($c in $checks) { Write-Out ("{0,-5} {1}: {2}" -f $c.result, $c.name, $c.detail) } }
    $bad = @($checks | Where-Object { $_.result -eq "fail" })[0]
    if ($bad) {
        $code = if ($bad.name -eq "Disc key") { $NeedsDiscKey } elseif ($bad.name -eq "License (.rap)") { $NeedsLicense } else { Get-CheckCode $bad.name }
        $data.input = switch ($code) { $NeedsDiscKey { "disckey" } $NeedsLicense { "rap" } $NotGameFolder { "game" } $NotThisGame { "game" } default { $null } }
        Stop-Cli $(if ($code -eq $BuildFailed) { "check-failed" } else { Get-ErrorOfCode $code }) "$($bad.name): $($bad.detail)" $data
    }
    Complete-Cli $(if ($asked) { "This PC can run the port, and this game copy can be used." } else { "This PC can run the port. No game copy was checked (give one with --game)." }) $data
}

# tools\recomplauncher.ps1 with these words, as its own process. Each line goes to $OnLine; returns the exit code.
function Invoke-LauncherScript([string[]]$Words, [scriptblock]$OnLine) {
    $env:INF2_CLI_PID = [string]$PID        # (it stops when this script is ended)
    $env:PORT_SETUP_NO_BOX = "1"            # no message box: the result says it
    Find-Starter
    $line = "-NoProfile -NonInteractive -ExecutionPolicy Bypass -File " + ((@(Join-Path $PSScriptRoot "recomplauncher.ps1") + $Words | ForEach-Object { ConvertTo-Arg $_ }) -join " ")
    $script:child = Start-PortScript $line
    while ($true) {
        $ended = Test-Ended $script:child
        foreach ($l in @(Read-Lines $script:child)) { & $OnLine $l }
        if ($ended) { return $script:child.Process.ExitCode }
        Test-Stopped
        Start-Sleep -Milliseconds 100
    }
}

function Invoke-Install {
    Assert-NotRunning
    $w = @("--prepare")
    foreach ($o in "--game", "--rap", "--disc-key", "--rpcs3") { if ($opt[$o]) { $w += "$o=$(Get-FullPath $opt[$o])" } }
    foreach ($o in "--no-rpcs3", "--dry-run") { if ($opt[$o]) { $w += $o } }
    $seen = @{ Built = $false; Input = $null; Why = ""; Last = "" }
    $code = Invoke-LauncherScript $w {
        param($l)
        if ($l -match '^progress ([0-9.]+) (.*)$') {
            $f = [double]::Parse($Matches[1], $inv); $t = $Matches[2]
            if ($t -eq "Already built") { $seen.Built = $true }
            if ($t -match '^Stopped: (.*)$') { $seen.Why = $Matches[1] } else { Write-ProgressEvent $f $t }
        }
        elseif ($l -match '^wrong-input (\S+) (.*)$') { $seen.Input = $Matches[1]; $seen.Why = $Matches[2] }
        elseif ($l.Trim()) { if ($l -ne $seen.Why) { Write-Err $l }; $seen.Last = $l }
    }
    $data = [ordered]@{ already_built = $seen.Built; dry_run = [bool]$opt["--dry-run"]; input = $seen.Input; log = $(if ($code -eq $Busy) { $null } else { Join-Path $playDir "setup.log" }) }
    if ($code) { Stop-Cli $(if ($code -eq 1) { "internal-error" } else { Get-ErrorOfCode $code }) $(if ($seen.Why) { $seen.Why } elseif ($seen.Last) { $seen.Last } else { "Setup ended with exit code $code." }) $data }
    Complete-Cli $(if ($seen.Built) { "The game is already built from this version and this copy." } elseif ($data.dry_run) { "The checks passed. Nothing was built." } else { "The game is built and ready to play." }) $data
}

# ---------------------------------------------------------------- update

function Invoke-Update {
    if ($env:RECOMPLAUNCHER -eq "1") { Stop-Cli "update-failed" "RecompLauncher installs the updates of this copy itself." }
    if ((Test-Path -LiteralPath (Join-Path $root ".git")) -or (Test-Path -LiteralPath (Join-Path $root "PLAN.md"))) { Stop-Cli "update-failed" "This folder is a git clone: update it with git, then run install." }
    if (-not $opt["--dry-run"]) { Assert-NotRunning }
    $first = $false
    $script:lock = New-Object Threading.Mutex ($true, (Get-SetupLockName), [ref]$first)
    if (-not $first) { Stop-Cli "setup-running" "Setup or an update is already running in $root." }
    Write-ProgressEvent 0 "Asking GitHub for the newest version"
    $a = Get-UpdateAnswer
    $data = [ordered]@{ updated = $false; dry_run = [bool]$opt["--dry-run"]; update = $a; log = $null }
    if ($a.state -eq "current") { Complete-Cli "This is the newest version ($($a.installed))." $data }
    if ($a.state -ne "available") { Stop-Cli "update-failed" $(if ($a.message) { $a.message } else { "GitHub gave no answer." }) $data }
    if ($opt["--dry-run"]) { Complete-Cli "$($a.latest) is out (this copy: $($a.installed)). Nothing was changed." $data }

    [void][IO.Directory]::CreateDirectory($playDir)
    $data.log = Join-Path $playDir "setup.log"
    $log = New-Object IO.StreamWriter ((New-Object IO.FileStream ($data.log, [IO.FileMode]::Create, [IO.FileAccess]::Write, [IO.FileShare]::ReadWrite)), $utf8)
    $log.AutoFlush = $true
    $log.WriteLine(("inf2 update {0:yyyy-MM-dd HH:mm}, Windows {1}, to {2}" -f (Get-Date), [Environment]::OSVersion.Version, $a.latest))
    Find-Starter; Set-Awake
    $env:PORT_SETUP_NO_BOX = "1"
    $env:PORT_SETUP_LOG = "play\setup.log"
    $script:child = $child = Start-PortScript "-NoProfile -NonInteractive -ExecutionPolicy Bypass -File $(ConvertTo-Arg (Join-Path $PSScriptRoot 'update_port.ps1')) -NoShortcut"
    # its own part (the download, the new files) is the first 15%, then the build
    $own = [ordered]@{ "== looking" = 0.01; "== unpacking" = 0.10; "== keeping" = 0.12; "== putting" = 0.13 }
    $base = 0.0; $text = "Asking GitHub for the newest version"; $last = ""; $lastAt = [DateTime]::MinValue
    while ($true) {
        $ended = Test-Ended $child
        foreach ($l in @(Read-Lines $child)) {
            $log.WriteLine($l); Read-BuildLine $l
            foreach ($k in $own.Keys) { if ($l.StartsWith($k)) { $base = $own[$k]; $text = $l.Substring(3); $text = $text.Substring(0, 1).ToUpperInvariant() + $text.Substring(1) } }
            if (-not $build.Step -and $l -match '^\s*progress:\s*((\d+)%.*)$') { $base = 0.01 + 0.09 * [int]$Matches[2] / 100; $text = "Downloading the new version: $($Matches[1])" }
        }
        Read-CompileLog
        $f = $base; $t = $text
        if ($build.Step) { $f = 0.15 + 0.85 * (Get-BuildFraction); $t = Get-BuildText }
        if ("$f$t" -ne $last -and ([DateTime]::Now - $lastAt).TotalSeconds -ge 1) { Write-ProgressEvent $f $t; $last = "$f$t"; $lastAt = [DateTime]::Now }
        if ($ended) { break }
        Test-Stopped
        Start-Sleep -Milliseconds 250
    }
    $code = $child.Process.ExitCode
    $log.WriteLine("[exit code $code]")
    if ($code -or -not $build.Done) {
        $why = if ($build.FailReason) { $build.FailReason } else { "exit code $code" }
        if ($build.Step) { Stop-Cli "build-failed" "The new version is in the folder, but its build stopped: $why" $data }
        Stop-Cli "update-failed" $why $data
    }
    . (Join-Path $PSScriptRoot "port_paths.ps1")
    $gone = @(Get-MissingGameFiles (Split-Path $builtExe))
    if ($gone.Count) { Stop-Cli "build-failed" (Get-GoneHelp $gone) $data }
    [IO.File]::Copy($versionFile, $builtStamp, $true)     # built from this version (tools\recomplauncher.ps1's own stamp)
    $data.updated = $true
    Write-ProgressEvent 1 "Ready to play"
    Complete-Cli "Updated to $($a.latest). The game is built and ready to play." $data
}

# ---------------------------------------------------------------- play

function Invoke-Play {
    $w = @("--play")
    foreach ($o in $spec.options) {
        $v = $opt[$o.name]
        if ($null -eq $v -or -not $o.windows) { continue }
        $w += $o.windows
        if ($o.value) {
            $max = if ($o.name -eq "--volume") { 100 } else { 1000 }
            if ($v -notmatch '^\d{1,4}$' -or [int]$v -gt $max) { Stop-Cli "bad-value" "$($o.name) takes a whole number from 0 to $max, not '$v'." }
            $w += $v
        }
    }
    if ($opt["--dry-run"]) { $w += "--dry-run" }
    Assert-NoSetup
    if (-not $opt["--dry-run"]) { Assert-NotRunning " already" }
    $seen = @{ Session = $null; Code = $null; Minutes = $null; Why = ""; Tail = New-Object Collections.Generic.List[string] }
    $code = Invoke-LauncherScript $w {
        param($l)
        if ($l -match '^progress [0-9.]+ Stopped: (.*)$') { $seen.Why = $Matches[1]; return }
        if (-not $l.Trim() -or $l -eq $seen.Why) { return }
        if ($json) { Write-Err $l } else { Write-Out $l }
        if ($null -eq $seen.Code) { $seen.Tail.Add($l); if ($seen.Tail.Count -gt 8) { $seen.Tail.RemoveAt(0) } }
        if ($l -match 'Session folder: (.+)$') { $seen.Session = $Matches[1].Trim(); Write-Event "started" ([ordered]@{ session = $seen.Session }) }
        if ($l -match 'Exited \(code 0x([0-9A-Fa-f]{1,8})\) after (\d+) min\. Logs: (.+)$') { $seen.Code = [Convert]::ToUInt32($Matches[1], 16); $seen.Minutes = [int]$Matches[2]; $seen.Session = $Matches[3].Trim() }
    }
    $data = [ordered]@{ dry_run = [bool]$opt["--dry-run"]; session = $seen.Session; minutes = $seen.Minutes; game_exit_code = $seen.Code; log = (Join-Path $playDir "launcher.log") }
    if ($null -eq $seen.Code) {
        if ($data.dry_run -and -not $code) { Complete-Cli "The game is built. It was not started." $data @("The game is built. It was not started.") }
        if ($code -eq $NotBuilt) { Stop-Cli "not-built" $seen.Why $data }
        # play.ps1 said why before it stopped
        Stop-Cli $(if ($code -eq $NoPort) { "port-files-missing" } else { "play-failed" }) $(if ($seen.Tail.Count) { $seen.Tail -join " " } elseif ($seen.Why) { $seen.Why } else { "The game did not start (exit code $code)." }) $data
    }
    if ($seen.Code -eq 4) { Stop-Cli "cpu-too-old" "The game stopped: this processor can't run it." $data }
    if ($seen.Code -eq 5) { Stop-Cli "vulkan-failed" "The game stopped: it couldn't start Vulkan on this PC's graphics card." $data }
    if ($seen.Code) { Stop-Cli "game-ended-badly" ("The game ended with code 0x{0:X} after {1} min." -f $seen.Code, $seen.Minutes) $data }
    Complete-Cli "The game ended normally after $($seen.Minutes) min." $data
}

# ---------------------------------------------------------------- settings.ini and mods.ini: lines

# A file's lines, each with its own line end; every byte one letter
function Read-FileLines([string]$Path) {
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { return , @() }
    , @([regex]::Matches($bytesAsText.GetString([IO.File]::ReadAllBytes($Path)), '[^\n]*\n|[^\n]+') | ForEach-Object { $_.Value })
}
# Written beside it, then put in its place: never half a file. Another program may hold the file for a moment (an
# antivirus, a backup): it tries again for 2 s.
function Write-FileLines([string]$Path, [string[]]$Lines) {
    $tmp = "$Path.new"
    [IO.File]::WriteAllBytes($tmp, $bytesAsText.GetBytes(($Lines -join "")))
    for ($n = 0; ; $n++) {
        try {
            if (Test-Path -LiteralPath $Path -PathType Leaf) { [IO.File]::Replace($tmp, $Path, [NullString]::Value) } else { [IO.File]::Move($tmp, $Path) }
            return
        } catch { if ($n -ge 40) { throw }; Start-Sleep -Milliseconds 50 }
    }
}
function Get-LineEnd([string[]]$Lines, [string]$Default) { if ($Lines.Count -and $Lines[0].EndsWith("`n")) { if ($Lines[0].EndsWith("`r`n")) { "`r`n" } else { "`n" } } else { $Default } }

# ---------------------------------------------------------------- settings

$settingsIni = Join-Path $root "settings.ini"
$script:list = $null
# recomplauncher.json's settings: the F2 menu's own table (tools\make_rl_settings.py). The full zip has the file in tools\.
function Get-SettingList {
    if ($script:list) { return }
    # (a full zip's folder that an old Setup.exe updated has both: the newer one is right)
    $f = @((Join-Path $PSScriptRoot "recomplauncher.json"), (Join-Path $root "recomplauncher.json") | Where-Object { Test-Path -LiteralPath $_ } |
           Sort-Object { [IO.File]::GetLastWriteTimeUtc($_) } -Descending)[0]
    if (-not $f) { Stop-Cli "port-files-missing" "recomplauncher.json (the list of settings) is missing from $root." }
    $script:list = @(([IO.File]::ReadAllText($f) | ConvertFrom-Json).settings)
}
function Get-IniKey([string]$Line) { if ($Line -match '^[ \t]*([^=\s#;\[][^=]*?)[ \t]*=') { $Matches[1] } else { "" } }
function Read-Ini {
    $ini = New-Object Collections.Hashtable ([StringComparer]::Ordinal)
    foreach ($l in (Read-FileLines $settingsIni)) { $k = Get-IniKey $l; if ($k -and -not $ini.ContainsKey($k)) { $ini[$k] = $l.Substring($l.IndexOf('=') + 1).Trim() } }
    $ini
}
function Test-SameValue([string]$A, [string]$B) {
    if ($A -ieq $B) { return $true }
    $x = 0.0; $y = 0.0
    [double]::TryParse($A, [Globalization.NumberStyles]::Float, $inv, [ref]$x) -and [double]::TryParse($B, [Globalization.NumberStyles]::Float, $inv, [ref]$y) -and $x -eq $y
}
# every settings.ini key a setting writes
function Get-SettingKeys($S) {
    if ($S.slider) { return @($S.slider.key) }
    @($S.choices | ForEach-Object { $_.set.PSObject.Properties.Name } | Select-Object -Unique)
}
# a row the Quality preset also sets: changed by hand, the preset says Custom (as F2 writes it)
function Test-PresetRow($S) {
    $p = @($script:list | Where-Object { $_.id -eq "preset" })[0]
    if (-not $p -or $S.id -eq "preset") { return $false }
    $all = @($p.defaults.PSObject.Properties.Name)
    @(Get-SettingKeys $S | Where-Object { $all -notcontains $_ }).Count -eq 0
}
function Get-ChoiceLabel($S, $Values) {
    foreach ($c in $S.choices) {
        $same = $true
        foreach ($p in $c.set.PSObject.Properties) { if (-not (Test-SameValue ([string]$Values[$p.Name]) ([string]$p.Value))) { $same = $false; break } }
        if ($same) { return $c.label }
    }
    $null
}
# One setting as the JSON shows it
function Get-SettingView($S, $Ini) {
    $now = @{}; $def = @{}; $keys = [ordered]@{}
    $mine = Get-SettingKeys $S
    foreach ($k in $mine) {
        $def[$k] = [string]$S.defaults.$k
        $now[$k] = if ($Ini.ContainsKey($k) -and $Ini[$k] -ne "") { $Ini[$k] } else { $def[$k] }
        $keys[$k] = $now[$k]
    }
    $v = [ordered]@{ name = $S.id; label = $S.label; group = $S.group; advanced = [bool]$S.advanced; kind = $(if ($S.slider) { "range" } else { "choice" }); value = $null; default = $null }
    if ($S.slider) {
        foreach ($x in @(@("value", $now), @("default", $def))) { $n = 0.0; if ([double]::TryParse($x[1][$S.slider.key], [Globalization.NumberStyles]::Float, $inv, [ref]$n)) { $v[$x[0]] = [Math]::Round($n, 4) } }
        $v.min = $S.slider.min; $v.max = $S.slider.max; $v.step = $S.slider.step
    } else {
        $v.value = Get-ChoiceLabel $S $now; $v.default = Get-ChoiceLabel $S $def
        if ($null -eq $v.value -and $S.id -eq "preset") { $v.value = "Custom" }
        $v.choices = @($S.choices | ForEach-Object { $_.label })
    }
    $v.keys = $keys; $v.help = [string]$S.help
    $v
}
function Find-Setting([string]$Name) {
    Get-SettingList
    $s = @($script:list | Where-Object { $_.id -ieq $Name })[0]
    if (-not $s) { $s = @($script:list | Where-Object { $_.label -ieq $Name })[0] }
    if (-not $s) { Stop-Cli "unknown-setting" "There is no setting '$Name'." ([ordered]@{ names = @($script:list | ForEach-Object { $_.id }) }) }
    $s
}
function Format-Setting($V) {
    $x = if ($null -eq $V.value) { "(custom: $(@($V.keys.Keys | ForEach-Object { "$_=$($V.keys[$_])" }) -join ' '))" } else { ([string]::Format($inv, "{0}", $V.value)) }
    $of = if ($V.kind -eq "range") { [string]::Format($inv, "{0} to {1}, step {2}", $V.min, $V.max, $V.step) } else { $V.choices -join " | " }
    "{0,-17} {1,-26} {2}  [{3}]" -f $V.name, $V.label, $x, $of
}
# Puts $Set (key -> value) into settings.ini and takes the lines of $Drop out; the other lines stay as they are. $true = changed.
function Save-Ini($Set, [string[]]$Drop = @()) {
    $lines = Read-FileLines $settingsIni
    $nl = Get-LineEnd $lines "`r`n"
    $new = New-Object Collections.Generic.List[string]; $done = @{}
    foreach ($l in $lines) {
        $k = Get-IniKey $l
        if ($k -and $Set.Contains($k)) {
            $end = if ($l.EndsWith("`r`n")) { "`r`n" } elseif ($l.EndsWith("`n")) { "`n" } else { "" }
            $new.Add("$k=$($Set[$k])$end"); $done[$k] = $true
        } elseif ($k -and $Drop -ccontains $k) { continue }
        else { $new.Add($l) }
    }
    if (-not $lines.Count -and $Set.Count) {     # the game's own first lines
        foreach ($l in "# inFAMOUS 2 port -- settings of the in-game menu (F2, or hold L3+R3).", "# Same names and values as the environment variables; a variable that is", "# set when the game starts wins over its line here.") { $new.Add("$l$nl") }
    }
    foreach ($k in $Set.Keys) {
        if ($done[$k]) { continue }
        if ($new.Count -and -not $new[$new.Count - 1].EndsWith("`n")) { $new[$new.Count - 1] += $nl }
        $new.Add("$k=$($Set[$k])$nl")
    }
    if (($new -join "") -ceq ($lines -join "")) { return $false }
    Write-FileLines $settingsIni $new.ToArray()
    $true
}
function Invoke-SettingsList {
    Get-SettingList; $ini = Read-Ini
    $v = @(foreach ($s in $script:list) { Get-SettingView $s $ini })
    $lines = @(); $g = ""
    foreach ($x in $v) { if ($x.group -ne $g) { $g = $x.group; $lines += "", $g }; $lines += Format-Setting $x }
    Complete-Cli "$($v.Count) settings" ([ordered]@{ file = $settingsIni; settings = $v }) @($lines | Select-Object -Skip 1)
}
function Invoke-SettingsGet {
    $v = Get-SettingView (Find-Setting $rest[0]) (Read-Ini)
    Complete-Cli (Format-Setting $v).Trim() ([ordered]@{ file = $settingsIni; setting = $v })
}
function Invoke-SettingsSet {
    $s = Find-Setting $rest[0]; $want = $rest[1].Trim()
    $set = [ordered]@{}
    if ($s.slider) {
        $r = $s.slider; $n = 0.0
        $steps = $null
        if ($want -match '^-?\d+(\.\d+)?$') { $n = [double]::Parse($want, $inv); $steps = ($n - [double]$r.min) / [double]$r.step }
        if ($null -eq $steps -or $n -lt $r.min -or $n -gt $r.max -or [Math]::Abs($steps - [Math]::Round($steps)) -gt 0.0001) {
            Stop-Cli "bad-value" ([string]::Format($inv, "'{0}' ({1}) takes a number from {2} to {3} in steps of {4}, not '{5}'.", $s.id, $s.label, $r.min, $r.max, $r.step, $want)) ([ordered]@{ setting = (Get-SettingView $s (Read-Ini)) })
        }
        $set[$r.key] = if ($r.format -eq "%d") { ([long][Math]::Round($n)).ToString($inv) } else { $n.ToString("0.00", $inv) }
    } else {
        $c = @($s.choices | Where-Object { $_.label -ieq $want })[0]
        # the value as the file has it, when the setting is one line
        if (-not $c) { $c = @($s.choices | Where-Object { $p = @($_.set.PSObject.Properties); $p.Count -eq 1 -and (Test-SameValue ([string]$p[0].Value) $want) })[0] }
        if (-not $c) { Stop-Cli "bad-value" "'$($s.id)' ($($s.label)) takes one of: $(@($s.choices | ForEach-Object { $_.label }) -join ', '); not '$want'." ([ordered]@{ setting = (Get-SettingView $s (Read-Ini)) }) }
        foreach ($p in $c.set.PSObject.Properties) { $set[$p.Name] = [string]$p.Value }
    }
    if (Test-PresetRow $s) { $set["PS3_QUALITY_PRESET"] = "custom" }
    Assert-NotRunning ": it would write its own settings over this one (change it in the game: F2)"
    $was = Get-SettingView $s (Read-Ini)
    $changed = Save-Ini $set
    $v = Get-SettingView $s (Read-Ini)
    Complete-Cli ([string]::Format($inv, "{0} ({1}) is {2} from the next start.", $v.name, $v.label, $v.value)) ([ordered]@{ file = $settingsIni; changed = [bool]$changed; before = $was.value; setting = $v })
}
function Invoke-SettingsReset {
    if ([bool]$rest.Count -eq [bool]$opt["--all"]) { Stop-Cli "usage" "Give one setting's name, or --all." }
    Get-SettingList
    $which = if ($opt["--all"]) { $script:list } else { @(Find-Setting $rest[0]) }
    Assert-NotRunning ": it would write its own settings back (change them in the game: F2)"
    $drop = @($which | ForEach-Object { Get-SettingKeys $_; if (Test-PresetRow $_) { "PS3_QUALITY_PRESET" } } | Select-Object -Unique)
    $changed = Save-Ini ([ordered]@{}) $drop
    $ini = Read-Ini
    Complete-Cli $(if ($opt["--all"]) { "All $($which.Count) settings are at their defaults." } else { "$($which[0].id) ($($which[0].label)) is at its default." }) ([ordered]@{ file = $settingsIni; changed = [bool]$changed; settings = @(foreach ($s in $which) { Get-SettingView $s $ini }) })
}

# ---------------------------------------------------------------- mods (the same files as F2 > Mods: engine\docs\MODS.md)

$modsDir = Join-Path $root "mods"; $modsIni = Join-Path $root "mods.ini"
# a folder name as mods.ini has it: the game writes the PC's "ANSI" letters
function Get-IniName([string]$Folder) { $bytesAsText.GetString([Text.Encoding]::Default.GetBytes($Folder)) }
function Get-Section([string]$Line) { $t = $Line.Trim(); if ($t.Length -gt 2 -and $t[0] -eq '[' -and $t.EndsWith("]")) { $t.Substring(1, $t.Length - 2) } else { $null } }
function Get-Mods {
    $off = @{}; $cur = $null
    foreach ($l in (Read-FileLines $modsIni)) {
        $n = Get-Section $l
        if ($null -ne $n) { $cur = $n.ToLowerInvariant() }
        elseif ($cur -and $l -match '^[ \t]*on[ \t]*=[ \t]*(.*?)\s*$') { $off[$cur] = $Matches[1] -eq "0" }
    }
    $dirs = @()
    if (Test-Path -LiteralPath $modsDir) {
        foreach ($d in @(Get-ChildItem -LiteralPath $modsDir -Directory -Force | Where-Object { $_.Name[0] -ne '.' } | Sort-Object Name)) {
            if (Test-Path -LiteralPath (Join-Path $d.FullName "mod.json") -PathType Leaf) { $dirs += , @($d.Name, $d.FullName); continue }
            foreach ($e in @(Get-ChildItem -LiteralPath $d.FullName -Directory -Force | Where-Object { $_.Name[0] -ne '.' } | Sort-Object Name)) {
                if (Test-Path -LiteralPath (Join-Path $e.FullName "mod.json") -PathType Leaf) { $dirs += , @("$($d.Name)/$($e.Name)", $e.FullName) }
            }
        }
    }
    foreach ($d in $dirs) {
        $m = [ordered]@{ folder = $d[0]; name = ($d[0] -split '/')[-1]; version = $null; author = $null; enabled = -not $off[(Get-IniName $d[0]).ToLowerInvariant()]; problem = $null }
        try {
            $j = [IO.File]::ReadAllText((Join-Path $d[1] "mod.json")) | ConvertFrom-Json
            foreach ($k in "name", "version", "author") { if ($j.$k) { $m[$k] = [string]$j.$k } }
            if (([string]$j.game) -notin "inf2", "infamous2", "i2") { $m.problem = "its mod.json doesn't say it is for inFAMOUS 2 (game: '$($j.game)'): the game doesn't use it" }
        } catch { $m.problem = "its mod.json can't be read" }
        if ([Text.Encoding]::Default.GetString([Text.Encoding]::Default.GetBytes($d[0])) -cne $d[0]) { $m.problem = "the game can't read this folder's name on this PC: rename the folder with plain letters" }
        $m
    }
}
function Invoke-ModsList {
    $m = @(Get-Mods)
    $ini = Read-Ini; $use = $ini["PS3_GAME_MODS"] -ne "0"
    $text = "$($m.Count) mod(s) in the mods folder$(if (-not $use) { ". Mods are switched off as a whole (settings set mods On)" })"
    Complete-Cli $text ([ordered]@{ folder = $modsDir; use_mods = $use; mods = $m }) (@($text) + @($m | ForEach-Object { "{0,-4} {1}  ({2} {3}){4}" -f $(if ($_.enabled) { "on" } else { "off" }), $_.folder, $_.name, $_.version, $(if ($_.problem) { " -- $($_.problem)" }) }))
}
function Set-Mod([bool]$On) {
    $all = @(Get-Mods); $want = $rest[0].Replace('\', '/').TrimEnd('/')
    $m = @($all | Where-Object { $_.folder -ieq $want })
    if (-not $m.Count) { $m = @($all | Where-Object { $_.name -ieq $want }) }
    if ($m.Count -ne 1) { Stop-Cli "unknown-mod" $(if ($m.Count) { "$($m.Count) mods are called '$want': give the folder's name." } else { "There is no mod '$want' in $modsDir." }) ([ordered]@{ folders = @($all | ForEach-Object { $_.folder }) }) }
    $m = $m[0]
    Assert-NotRunning ": it would write its own choices over this one (change it in the game: F2 > Mods)"
    $changed = $m.enabled -ne $On
    if ($changed) {
        $name = Get-IniName $m.folder
        $lines = Read-FileLines $modsIni; $nl = Get-LineEnd $lines "`n"
        $new = New-Object Collections.Generic.List[string]; $here = $false; $done = $false
        if (-not $lines.Count) { foreach ($l in "# inFAMOUS 2 port: the game mods the menu turned off, the options picked and the mods", "# put first (F2 > Mods). A mod not listed here is on, with its default options, in", "# folder order.") { $new.Add("$l$nl") } }
        foreach ($l in $lines) {
            $n = Get-Section $l
            if ($null -ne $n) { $here = $n -ieq $name }
            if ($here -and $null -eq $n -and $l -match '^[ \t]*on[ \t]*=') { continue }
            $new.Add($l)
            if ($here -and $null -ne $n -and -not $On -and -not $done) { if (-not $l.EndsWith("`n")) { $new[$new.Count - 1] += $nl }; $new.Add("on = 0$nl"); $done = $true }
        }
        if ($On) {   # a section with nothing left in it goes, as the game writes it
            for ($i = $new.Count - 1; $i -ge 0; $i--) {
                $n = Get-Section $new[$i]
                if ($null -ne $n -and $n -ieq $name -and ($i + 1 -eq $new.Count -or $null -ne (Get-Section $new[$i + 1]))) { $new.RemoveAt($i) }
            }
        } elseif (-not $done) {
            if ($new.Count -and -not $new[$new.Count - 1].EndsWith("`n")) { $new[$new.Count - 1] += $nl }
            $new.Add("[$name]$nl"); $new.Add("on = 0$nl")
        }
        Write-FileLines $modsIni $new.ToArray()
        $m = @(Get-Mods | Where-Object { $_.folder -ceq $m.folder })[0]
    }
    Complete-Cli "$($m.folder) is $(if ($On) { 'on' } else { 'off' }) from the next start." ([ordered]@{ changed = $changed; mod = $m })
}

# ---------------------------------------------------------------- saves

$savesDir = Join-Path $root "game\gamedata\dev_hdd0\home\00000001\savedata"; $backupDir = Join-Path $root "saves-backup"
function Format-Time([DateTime]$T) { $T.ToString("yyyy-MM-ddTHH:mm:ss", $inv) }
# What a save folder is, from its name: the game's own slots, the quick saves (90000 is the newest) and the mission history.
function Get-SaveKind([string]$Folder) {
    if ($Folder -match '_INF2_MISSION_(\d+)$') { return "mission", [long]$Matches[1] }
    if ($Folder -notmatch '_INFAMOUS2_(\d+)$') { return "save", [long]0 }
    $n = [long]$Matches[1]
    $(if ($n -eq 0) { "autosave" } elseif ($n -ge 90000) { "quick" } else { "save" }), $n
}
function Read-SaveNotes([string]$Dir) {   # PC.INI: what the player and the port wrote about the save
    $o = @{}; $f = Join-Path $Dir "PC.INI"
    if (Test-Path -LiteralPath $f -PathType Leaf) { foreach ($l in [IO.File]::ReadAllLines($f, [Text.Encoding]::UTF8)) { $i = $l.IndexOf("="); if ($i -gt 0) { $o[$l.Substring(0, $i)] = $l.Substring($i + 1) } } }
    $o
}
function Invoke-SavesList {
    . (Join-Path $PSScriptRoot "setup_common.ps1")
    $order = "autosave", "save", "quick", "mission"
    $slots = @(foreach ($d in @(Get-ChildItem -LiteralPath $savesDir -Directory -ErrorAction SilentlyContinue | Sort-Object { $order.IndexOf((Get-SaveKind $_.Name)[0]) }, { (Get-SaveKind $_.Name)[1] }, Name)) {
        $s = try { Read-Sfo (Join-Path $d.FullName "PARAM.SFO") } catch { @{} }
        $f = @(Get-ChildItem -LiteralPath $d.FullName -File -Recurse)
        $pc = try { Read-SaveNotes $d.FullName } catch { @{} }; $t = 0.0
        $played = $(if ([double]::TryParse([string]$pc["played"], [Globalization.NumberStyles]::Float, $inv, [ref]$t) -and $t -ge 0 -and $t -lt 1e9) { [long][math]::Floor($t) } else { $null })
        [ordered]@{ folder = $d.Name; kind = (Get-SaveKind $d.Name)[0]; name = [string]$pc["name"]; note = [string]$pc["note"]; played = $played; title = [string]$s["SUB_TITLE"]; detail = [string]$s["DETAIL"]; bytes = [long](0 + ($f | Measure-Object Length -Sum).Sum)
                    modified = $(if ($f.Count) { Format-Time ($f | Sort-Object LastWriteTime | Select-Object -Last 1).LastWriteTime } else { $null }) }
    })
    $copies = @(Get-ChildItem -LiteralPath $backupDir -Directory -ErrorAction SilentlyContinue | Sort-Object Name -Descending | ForEach-Object { $_.Name })
    Complete-Cli "$($slots.Count) save slot(s), $($copies.Count) copies in saves-backup" ([ordered]@{ folder = $savesDir; saves = $slots; backup_folder = $backupDir; backups = $copies }) (
        @("$($slots.Count) save slot(s) in $savesDir") + @($slots | ForEach-Object { "  $($_.folder)  $($_.modified)  $($_.title -replace '\s+', ' ')$(if ($_.name) { "  ($($_.name))" })" }) + @("$($copies.Count) copies in $backupDir") + @($copies | ForEach-Object { "  $_" }))
}
function Invoke-SavesBackup {
    . (Join-Path $PSScriptRoot "saves_backup.ps1")
    $b = Backup-PortSaves $root
    if (-not $b.Files) { Stop-Cli "no-saves" "There are no saves in $savesDir." }
    Complete-Cli $(if ($b.New) { "$($b.Files) files copied to $($b.Dir)" } else { "The saves have not changed since the last copy: $($b.Dir)" }) ([ordered]@{ changed = $b.New; files = $b.Files; folder = $b.Dir })
}

# ---------------------------------------------------------------- logs

function Get-Session { Get-ChildItem -LiteralPath $playDir -Directory -ErrorAction SilentlyContinue | Where-Object { $_.Name -match '^\d{8}-\d{6}$' } | Sort-Object Name | Select-Object -Last 1 }
function Get-FileRow($F) { [ordered]@{ path = $F.FullName; bytes = [long]$F.Length; modified = (Format-Time $F.LastWriteTime) } }
function Invoke-LogsLatest {
    $s = Get-Session
    $files = @(if ($s) { Get-ChildItem -LiteralPath $s.FullName -File | Sort-Object Name | ForEach-Object { Get-FileRow $_ } })
    $row = { param($n) $f = Join-Path $playDir $n; if (Test-Path -LiteralPath $f -PathType Leaf) { Get-FileRow (Get-Item -LiteralPath $f) } else { $null } }
    $setup = & $row "setup.log"; $launcher = & $row "launcher.log"
    if (-not $s -and -not $setup -and -not $launcher) { Stop-Cli "no-logs" "There are no logs in $playDir yet." }
    Complete-Cli $(if ($s) { "The newest session: $($s.FullName)" } else { "The game has not been played here yet; there is a setup or launcher log." }) (
        [ordered]@{ session = $(if ($s) { $s.FullName } else { $null }); files = $files; setup_log = $setup; launcher_log = $launcher }) (
        @(if ($s) { "The newest session: $($s.FullName)" }) + @(@($files) + @($setup, $launcher) | Where-Object { $_ } | ForEach-Object { "  $($_.path)  ($($_.bytes) bytes, $($_.modified))" }))
}
# The user's name, home folder and PC name out of a text. Folder names elsewhere on the PC stay.
function Get-PrivateRules {
    $rules = @()
    $homes = @($env:USERPROFILE, [Environment]::GetFolderPath("UserProfile"))
    try { $homes += (New-Object -ComObject Scripting.FileSystemObject).GetFolder($env:USERPROFILE).ShortPath } catch {}
    foreach ($h in @($homes | Where-Object { $_ } | Select-Object -Unique)) {
        $p = @($h.TrimEnd('\') -split '\\' | ForEach-Object { [regex]::Escape($_) })
        $rules += , @("(?i)$($p -join '[\\/]+')(?![\p{L}\p{N}])", "<home>")
        if ($p.Count -gt 1) { $rules += , @("(?i)/$($p[0].TrimEnd(':'))/$($p[1..($p.Count - 1)] -join '/')(?![\p{L}\p{N}])", "<home>") }
    }
    $rules += , @('(?i)\b[a-z]:[\\/]+Users[\\/]+[^\\/:*?"<>|\r\n]+', "<home>")
    $rules += , @('(?<![\w.-])(/var)?/home/(?!\d{8}\b)[^/\s"'':]+', "<home>")   # (not the PS3's own dev_hdd0/home/00000001)
    foreach ($n in @(@($env:USERNAME) + @($homes | Where-Object { $_ } | ForEach-Object { Split-Path -Leaf $_ }) | Where-Object { $_ } | Select-Object -Unique)) { $rules += , @("(?i)(?<![\p{L}\p{N}])$([regex]::Escape($n))(?![\p{L}\p{N}])", "<user>") }
    if ($env:COMPUTERNAME) { $rules += , @("(?i)(?<![\p{L}\p{N}])$([regex]::Escape($env:COMPUTERNAME))(?![\p{L}\p{N}])", "<pc>") }
    , $rules
}
function Invoke-LogsBundle {
    $s = Get-Session; $text = ".log", ".tsv", ".txt", ".ini"; $max = 16MB
    $take = @(); $left = @()
    if ($s) { foreach ($f in @(Get-ChildItem -LiteralPath $s.FullName -File | Sort-Object Name)) { if ($text -contains $f.Extension) { $take += , @("$($s.Name)/$($f.Name)", $f.FullName) } else { $left += "$($s.Name)/$($f.Name)" } } }
    foreach ($n in "setup.log", "launcher.log") { $f = Join-Path $playDir $n; if (Test-Path -LiteralPath $f -PathType Leaf) { $take += , @($n, $f) } }
    if (-not $take.Count) { Stop-Cli "no-logs" "There are no logs in $playDir yet." }
    foreach ($n in "settings.ini", "mods.ini", "port-version.txt") { $f = Join-Path $root $n; if (Test-Path -LiteralPath $f -PathType Leaf) { $take += , @($n, $f) } }
    $zip = if ($opt["--out"]) { Get-FullPath $opt["--out"] } else { Join-Path $playDir "bug-report-$(Get-Date -Format 'yyyyMMdd-HHmmss').zip" }
    if ([IO.Path]::GetExtension($zip) -ne ".zip") { Stop-Cli "usage" "--out needs a file name that ends with .zip." }
    if (Test-Path -LiteralPath $zip) { Stop-Cli "usage" "$zip is there already: give another name." }
    if (-not (Test-Path -LiteralPath (Split-Path -Parent $zip) -PathType Container)) { Stop-Cli "usage" "There is no folder $(Split-Path -Parent $zip)." }
    $rules = Get-PrivateRules
    $strict = New-Object Text.UTF8Encoding ($false, $true)
    Add-Type -AssemblyName System.IO.Compression
    $names = @()
    $z = New-Object IO.Compression.ZipArchive ((New-Object IO.FileStream ($zip, [IO.FileMode]::CreateNew)), [IO.Compression.ZipArchiveMode]::Create)
    try {
        foreach ($t in $take + , @("status.json", $null)) {
            if ($t[1]) {
                $fs = New-Object IO.FileStream ($t[1], [IO.FileMode]::Open, [IO.FileAccess]::Read, ([IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete))
                try {
                    $skip = [Math]::Max(0, $fs.Length - $max); [void]$fs.Seek($skip, [IO.SeekOrigin]::Begin)
                    $b = New-Object byte[] ([int]($fs.Length - $skip)); $n = 0
                    while ($n -lt $b.Length -and ($k = $fs.Read($b, $n, $b.Length - $n)) -gt 0) { $n += $k }
                } finally { $fs.Close() }
                $c = try { $strict.GetString($b, 0, $n) } catch { [Text.Encoding]::Default.GetString($b, 0, $n) }
                if ($skip) { $c = "(the last $($max / 1MB) MB of this file)`r`n$c" }
            } else { $c = ConvertTo-JsonText (Get-Status) }
            foreach ($r in $rules) { $c = [regex]::Replace($c, $r[0], $r[1]) }
            $w = $z.CreateEntry($t[0]).Open(); $o = $utf8.GetBytes($c); $w.Write($o, 0, $o.Length); $w.Close()
            $names += $t[0]
        }
    } finally { $z.Dispose() }
    Complete-Cli "$zip has $($names.Count) files. Nothing was sent anywhere: look through it, then attach it to your bug report." ([ordered]@{ zip = $zip; bytes = [long](Get-Item -LiteralPath $zip).Length; files = $names; left_out = $left })
}

# ----------------------------------------------------------------

$oldEncoding = try { [Console]::OutputEncoding } catch { $null }
try {
    Read-CommandLine
    switch ($command) {
        "help" { Invoke-Help }
        "version" { Invoke-Version }
        "status" { Invoke-Status }
        "check" { Invoke-Check }
        "install" { Invoke-Install }
        "update" { Invoke-Update }
        "play" { Invoke-Play }
        "settings list" { Invoke-SettingsList }
        "settings get" { Invoke-SettingsGet }
        "settings set" { Invoke-SettingsSet }
        "settings reset" { Invoke-SettingsReset }
        "mods list" { Invoke-ModsList }
        "mods enable" { Set-Mod $true }
        "mods disable" { Set-Mod $false }
        "saves list" { Invoke-SavesList }
        "saves backup" { Invoke-SavesBackup }
        "logs latest" { Invoke-LogsLatest }
        "logs bundle" { Invoke-LogsBundle }
    }
    throw "the command '$command' has no code"
} catch {
    Write-Err "$($_ | Out-String)$($_.ScriptStackTrace)"
    Stop-Cli "internal-error" $_.Exception.Message
} finally { if ($oldEncoding) { try { [Console]::OutputEncoding = $oldEncoding } catch {} } }
