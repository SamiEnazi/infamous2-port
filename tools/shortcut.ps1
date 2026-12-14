# The desktop shortcut "inFAMOUS 2 (PC port)". Setup makes it (tools\setup_build.ps1); tools\play.ps1 makes it again
# at a start only when the port's folder was moved (another drive) and the shortcut points to a folder that is not
# there any more. Only for an install whose Setup made one (work\shortcut.txt: the shortcut's file name, no path), and
# never over a shortcut that points to another install that is there.
# (GitHub #75, #110) A shortcut that is gone is never made again: the player deleted or moved it (or this is another
# PC); play.ps1 forgets it (work\shortcut.txt is removed), and likewise when Windows does not let it be written, so a
# start does not try again each time.
# The shortcut opens the game launcher (Setup.exe --launcher: comic art, the main settings, PLAY) when Setup.exe is in
# the port's folder, else it starts tools\play.ps1 as before. Both kinds count as this install's.
# With "inFAMOUS 2.exe" in the folder (the full zip's own installer and launcher, tools\installer) it opens that one.
# PORT_DESKTOP=<folder>: the desktop folder (tests).

function Get-PortDesktop {
    if ($env:PORT_DESKTOP) { return $env:PORT_DESKTOP }
    [Environment]::GetFolderPath("Desktop")
}

# The full zip's launcher: "inFAMOUS 2.exe" with its SDL3.dll beside it, or nothing.
function Get-PortLauncher([string]$Root) {
    $exe = Join-Path $Root "inFAMOUS 2.exe"
    if ((Test-Path -LiteralPath $exe) -and (Test-Path -LiteralPath (Join-Path $Root "SDL3.dll"))) { $exe }
}

function New-PortShortcut([string]$Root) {
    $name = "inFAMOUS 2 (PC port).lnk"
    $desk = Get-PortDesktop
    New-Item -ItemType Directory -Force $desk | Out-Null
    $lnkPath = Join-Path $desk $name
    $ws = New-Object -ComObject WScript.Shell
    $lnk = $ws.CreateShortcut($lnkPath)
    $setup = Join-Path $Root "Setup.exe"
    $own = Get-PortLauncher $Root
    if ($own) {
        $lnk.TargetPath = $own
        $lnk.Arguments = ""      # (an older shortcut of the same name is changed, and keeps what is not set)
        $lnk.WindowStyle = 1
    } elseif (Test-Path -LiteralPath $setup) {
        # the launcher: its PLAY starts play.ps1 the way this shortcut did
        $lnk.TargetPath = $setup
        $lnk.Arguments = "--launcher"
        $lnk.WindowStyle = 1
    } else {
        $lnk.TargetPath = Join-Path $env:WINDIR "System32\WindowsPowerShell\v1.0\powershell.exe"
        # the port's own folder, not a plain-named link the build may go through (play.ps1 finds that itself)
        $lnk.Arguments = "-NoProfile -ExecutionPolicy Bypass -File `"$(Join-Path $Root 'tools\play.ps1')`""
        $lnk.WindowStyle = 7
    }
    $lnk.WorkingDirectory = $Root
    $ico = Join-Path $Root "work\icon\app.ico"
    $lnk.IconLocation = if (Test-Path -LiteralPath $ico) { "$ico,0" } else { "$(Join-Path $Root 'work\port\build\Infamous2Recomp.exe'),0" }
    $lnk.Description = "inFAMOUS 2, natively on Windows (your own copy, recompiled)"
    $lnk.Save()
    New-Item -ItemType Directory -Force (Join-Path $Root "work") | Out-Null
    Set-Content -LiteralPath (Join-Path $Root "work\shortcut.txt") -Value $name -Encoding ascii
    $lnkPath
}

# At a start: the shortcut again when it points nowhere (the folder was moved). A shortcut that is gone stays gone.
function Update-PortShortcut([string]$Root) {
    $mark = Join-Path $Root "work\shortcut.txt"
    if (-not (Test-Path -LiteralPath $mark)) { return }
    try {
        $name = ([string](Get-Content -LiteralPath $mark -TotalCount 1)).Trim()
        if (-not $name) { return }
        $lnkPath = Join-Path (Get-PortDesktop) $name
        if (-not (Test-Path -LiteralPath $lnkPath)) {   # deleted or moved by the player, or another PC: not made again
            Remove-Item -LiteralPath $mark -Force -ErrorAction SilentlyContinue
            return
        }
        $lnk = (New-Object -ComObject WScript.Shell).CreateShortcut($lnkPath)
        if ($lnk.Arguments -match '-File\s+"([^"]+)"') {
            $t = $Matches[1]
            if ($t -ieq (Join-Path $Root "tools\play.ps1")) { return }   # ours
            if (Test-Path -LiteralPath $t) { return }                     # another install's, which is there: left alone
        } elseif ($lnk.Arguments -match '^\s*--launcher' -and $lnk.TargetPath -match '\\Setup\.exe$') {
            $t = $lnk.TargetPath                                          # the launcher's shortcut
            if ($t -ieq (Join-Path $Root "Setup.exe") -and (Test-Path -LiteralPath $t)) { return }   # ours (Setup.exe gone: made again, to play.ps1)
            if (Test-Path -LiteralPath $t) { return }                     # another install's, which is there: left alone
        } elseif ($lnk.TargetPath -match '\\inFAMOUS 2\.exe$') {
            if (Test-Path -LiteralPath $lnk.TargetPath) { return }        # ours, or another install's: it works
        } else { return }                                               # not a port shortcut: left alone
        $p = New-PortShortcut $Root
        "The desktop shortcut starts the game from here now ($p)."
    } catch {
        Remove-Item -LiteralPath $mark -Force -ErrorAction SilentlyContinue   # not tried again at every start
        "The desktop shortcut could not be made again ($($_.Exception.Message)); the game starts the same."
    }
}
