# "inFAMOUS 2.exe", the port's installer and launcher (tools\installer), in every install. The full zip has it, but an
# install made by Setup.exe (v0.1.0 to v0.6.4), "Install inFAMOUS 2.cmd" or the scripts has not, and none of their
# updaters can bring it. So it is in the prebuilt engine's zip too (launcher\inFAMOUS 2.exe, tools\make_slim_assets.py),
# whose size and SHA-256 are checked, and tools\setup_build.ps1, which ends every install and every update of any age,
# puts it into the port's folder: from then on the desktop shortcut and F2 > Update open it.
# Setup.exe stays where it is: shortcuts of Steam, Playnite and others may start it, and it goes on working.
# Not for RecompLauncher (it has its own window), and never in a git folder. Dot-sourced by tools\setup_build.ps1.

# A running program can't be overwritten, but it can be moved: the old one goes to work\update\before.
function Move-OldLauncher([string]$Root, [string]$Name) {
    $old = Join-Path $Root "work\update\before"
    New-Item -ItemType Directory -Force $old | Out-Null
    Get-ChildItem -LiteralPath $old -File | ForEach-Object { try { [IO.File]::Delete($_.FullName) } catch {} }   # (one that still runs stays)
    [IO.File]::Move((Join-Path $Root $Name), (Join-Path $old ("{0:yyyyMMdd-HHmmss}-{1}" -f (Get-Date), $Name)))
}

function Get-LauncherVersion([string]$Path) {
    try { $v = [Diagnostics.FileVersionInfo]::GetVersionInfo($Path); New-Object Version $v.FileMajorPart, $v.FileMinorPart, $v.FileBuildPart, $v.FilePrivatePart }
    catch { New-Object Version 0, 0 }
}

# $From: the unpacked engine (tools-cache\slim\engine). Never makes the install fail: the game plays without it.
function Update-PortLauncher([string]$Root, [string]$From) {
    $new = Join-Path $From "launcher\inFAMOUS 2.exe"; $dll = Join-Path $From "SDL3.dll"
    $have = Join-Path $Root "inFAMOUS 2.exe"; $haveDll = Join-Path $Root "SDL3.dll"
    if ($env:RECOMPLAUNCHER -or $env:PORT_NO_LAUNCHER -eq "1") { return }
    if ((Test-Path -LiteralPath (Join-Path $Root "PLAN.md")) -or (Test-Path -LiteralPath (Join-Path $Root ".git"))) { return }
    if (-not (Test-Path -LiteralPath $new) -or -not (Test-Path -LiteralPath $dll)) { return }
    $is = Test-Path -LiteralPath $have
    # the one of a newer version stays (the full zip's own is put in place before this)
    if ($is -and (Test-Path -LiteralPath $haveDll) -and (Get-LauncherVersion $new) -le (Get-LauncherVersion $have)) { return }
    try {
        # SDL3.dll first: the program is only ever there with it
        foreach ($f in @(@($dll, "SDL3.dll"), @($new, "inFAMOUS 2.exe"))) {
            $to = Join-Path $Root $f[1]
            [IO.File]::Copy($f[0], "$to.new", $true)
            if (Test-Path -LiteralPath $to) { Move-OldLauncher $Root $f[1] }
            [IO.File]::Move("$to.new", $to)
        }
        if ($is) { "  launcher: ""inFAMOUS 2.exe"" is the new version's now" }
        else { "  launcher: ""inFAMOUS 2.exe"" is new in this folder. It starts the game, changes its settings and gets updates" }
    } catch {
        "  note: ""inFAMOUS 2.exe"" could not be put into the folder ($($_.Exception.GetBaseException().Message)): the game plays without it"
    }
}
