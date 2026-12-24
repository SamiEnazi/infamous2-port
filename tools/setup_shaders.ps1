# The last thing an install does: the game's shaders are made for this PC's graphics card now, so that nobody waits for
# them in the game. Dot-sourced by tools\setup_build.ps1, after the game is built and its files are in place:
#   Invoke-ShaderStep <port folder>    its lines for the log. It throws only when the steps before went wrong: 3, no game
#                                      module, or 2, no game files, and the game's main archive is not there either. The
#                                      game plays from more kinds of copies than this step reads: its word alone (2) has
#                                      stopped a good install once (v0.7.1, a copy unpacked for mods)
# It starts "Infamous2Recomp.exe --prepare-shaders" (patches\port\0020-prepare-shaders-once.patch): every core, no window,
# the shader cache of the game itself, the variables of a game start (it asks tools\play.ps1 -Prepare for them). Its lines:
# "SHADERS <done> <total>"; when it could not, the last line says why. Its log: work\prepare-shaders.log. It can be stopped
# at any time: the next Setup, or the game's first title screen, goes on from there.
# In Setup's log: "  shaders: <n>% <done> of <total>, <time left>", at the end "  shaders: done" or "  shaders: not all ...".
# "Skip" in the windows writes the file work\skip-shaders. PORT_PREPARE_SHADERS=0 leaves the step out.
$script:ShadersLater = "the game makes the rest at its first title screen"

# Does this game program know the option? An older one is never started with it: its name is in the file as plain text, or not.
function Test-ShaderMode([string]$Exe) {
    try {
        $fs = [IO.File]::Open($Exe, "Open", "Read", "ReadWrite")
        try {
            $latin = [Text.Encoding]::GetEncoding(28591); $buf = New-Object byte[] 4194304; $had = ""
            while (($n = $fs.Read($buf, 0, $buf.Length)) -gt 0) {
                $t = $had + $latin.GetString($buf, 0, $n)
                if ($t.IndexOf("--prepare-shaders", [StringComparison]::Ordinal) -ge 0) { return $true }
                $had = $t.Substring([Math]::Max(0, $t.Length - 32))
            }
        } finally { $fs.Close() }
    } catch {}
    $false
}

# The game's main archive (no copy plays without it) is there and readable
function Test-MainArchive([string]$Root) {
    $h = New-Object byte[] 4
    try {
        $s = [IO.File]::OpenRead((Join-Path $Root "game\disc\PS3_GAME\USRDIR\cache\psarc\core.psarc"))
        try { [void]$s.Read($h, 0, 4) } finally { $s.Close() }
    } catch { return $false }
    [Text.Encoding]::ASCII.GetString($h) -eq "PSAR"
}

function Invoke-ShaderStep([string]$Root) {
    $p = $null; $broken = $null; $skip = Join-Path $Root "work\skip-shaders"; $box = $env:PS3_NO_MSGBOX
    try {
        if ($env:PORT_PREPARE_SHADERS -eq "0") { "  shaders: not now (PORT_PREPARE_SHADERS=0): $script:ShadersLater"; return }
        $exe = Join-Path $Root "work\port\build\Infamous2Recomp.exe"
        if (-not (Test-ShaderMode $exe)) { "  shaders: this version of the game program makes them at its first title screen"; return }
        Remove-Item -LiteralPath $skip -Force -ErrorAction SilentlyContinue
        "  preparing the game's shaders for this PC's graphics card, so you don't wait for them in the game (skip it, and $script:ShadersLater)"
        $env:PS3_NO_MSGBOX = "1"   # what it has to say comes as a line
        $p = Start-Program $exe @("--prepare-shaders") -NoWindow
        # no first line, or no news: it hangs (the graphics driver?). Setup does not wait for it for ever
        $firstMs = 1000 * $(if ($env:PORT_SHADER_WAIT_S) { [int]$env:PORT_SHADER_WAIT_S } else { 180 })
        $quiet = [Diagnostics.Stopwatch]::StartNew(); $said = [Diagnostics.Stopwatch]::StartNew(); $run = [Diagnostics.Stopwatch]::StartNew()
        $done = 0; $total = 0; $from = -1; $last = ""; $line = ""; $why = ""
        while ($true) {
            $over = Test-ProgramOver $p
            foreach ($l in @(Read-Program $p)) {
                $quiet.Restart()
                if ($l -match '^SHADERS (\d+) (\d+)\s*$') {
                    $done = [long]$Matches[1]; $total = [long]$Matches[2]
                    if ($from -lt 0) { $from = $done; $run.Restart() }
                } elseif ("$l".Trim()) { $last = "$l".Trim() }
            }
            $pct = if ($total -gt 0) { [int][Math]::Min(99, [Math]::Floor(100 * $done / $total)) } else { 0 }
            $now = "{0}% {1:N0} of {2:N0}" -f $pct, $done, $total
            if ($now -ne $line -and ($line -eq "" -or $said.ElapsedMilliseconds -ge 500)) {
                $line = $now; $said.Restart(); $left = ""
                if ($run.ElapsedMilliseconds -gt 5000 -and $done - $from -gt $total / 50) {
                    $min = $run.Elapsed.TotalMinutes * ($total - $done) / ($done - $from)
                    $left = if ($min -lt 1) { ", less than a minute left" } else { ", about $([int][Math]::Ceiling($min)) min left" }
                }
                "  shaders: $now$left"; "  progress: $pct% preparing the game's shaders$left"
            }
            if ($over) { break }
            if (Test-Path -LiteralPath $skip) { $why = "skipped"; break }
            if ($quiet.ElapsedMilliseconds -gt $(if ($total) { [Math]::Max(300000, $firstMs) } else { $firstMs })) { $why = "the game program gave no answer"; break }
            Wait-Programs @($p)
        }
        if (-not $why) {
            $rc = $p.Proc.ExitCode
            if ($rc -eq 0) { "  progress: 100% the game's shaders are ready"; "  shaders: done"; return }
            $why = if ($last) { $last.TrimEnd('.') } else { "the game program ended with code $rc" }
            if ($rc -eq 3 -or ($rc -eq 2 -and -not (Test-MainArchive $Root))) { $broken = $why }
        }
        "  shaders: not all of them ($why): $script:ShadersLater. $(if (-not $broken) { 'The install is complete' })".TrimEnd()
    } catch { "  shaders: not all of them ($($_.Exception.Message)): $script:ShadersLater. The install is complete" }
    finally {
        $env:PS3_NO_MSGBOX = $box
        try { Stop-Program $p; Remove-Item -LiteralPath $skip -Force -ErrorAction SilentlyContinue } catch {}
    }
    if ($broken) { throw "the game was built, but it can't start: $broken. $($script:SetupHelp), or ask on the port's GitHub page and add $(Get-SetupLogName) and work\prepare-shaders.log" }
}
