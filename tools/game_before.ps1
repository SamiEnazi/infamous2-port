# The game as it was before an update, kept until the update has ended well. An update that is cut off in the middle (the PC off, the
# window closed, a step that stood still) leaves the new engine beside the old game module: the game would not start.
# work\update\game-before.txt: the folder of the copy, then the process that is at work on it. Read by tools\update_port.ps1 (the next
# try), tools\setup_build.ps1 (a good end) and tools\play.ps1 (Play gives the old game back). Functions only.
$BeforeFiles = @("Infamous2Recomp.exe", "SDL3.dll", "Infamous2Game.dll", "Infamous2Game_v2.dll", "nvngx_dlss.dll", "amd_fidelityfx_loader_vk.dll", "amd_fidelityfx_upscaler_vk.dll")
function Get-BeforeMark([string]$Root) { Join-Path $Root "work\update\game-before.txt" }

# the folder of the whole old game, or nothing
function Get-GameBefore([string]$Root) {
    try { $l = [IO.File]::ReadAllLines((Get-BeforeMark $Root)) } catch { return $null }
    $d = [string]($l | Select-Object -First 1)
    if ($d -and (Test-Path -LiteralPath "$d\Infamous2Recomp.exe") -and ((Test-Path -LiteralPath "$d\Infamous2Game.dll") -or (Test-Path -LiteralPath "$d\Infamous2Game_v2.dll"))) { $d }
}

function Set-GameBefore([string]$Root, [string]$Dir) {
    if (-not $Dir) { return }
    $m = Get-BeforeMark $Root
    [void][IO.Directory]::CreateDirectory((Split-Path -Parent $m))
    [IO.File]::WriteAllLines($m, [string[]]@($Dir, "$PID"), (New-Object Text.UTF8Encoding $false))
}

# An update by an older version's updater, or by an old Setup.exe, does not know of any of this: it only starts the new build script,
# which keeps the old game here itself, before it touches it. The version it is of: work\after-update.txt, the last one that was whole.
function Save-GameBefore([string]$Root) {
    $b = Join-Path $Root "work\port\build"; $d = Join-Path $Root "work\update\game-before"
    if (-not (Test-Path -LiteralPath "$b\Infamous2Recomp.exe") -or -not ((Test-Path -LiteralPath "$b\Infamous2Game.dll") -or (Test-Path -LiteralPath "$b\Infamous2Game_v2.dll"))) { return }
    $now = try { ([IO.File]::ReadAllLines((Join-Path $Root "port-version.txt")) | ForEach-Object { $_.Trim() } | Where-Object { $_ }) -join " | " } catch { "" }
    $was = try { [IO.File]::ReadAllLines((Join-Path $Root "work\after-update.txt")) | Where-Object { $_ -like "port=*" } | Select-Object -First 1 } catch { "" }
    $was = ([string]$was) -replace '^port=', ''
    if ($was -eq $now) { return }   # (the same version once more: nothing it could be mixed with)
    if (Test-Path -LiteralPath $d) { [IO.Directory]::Delete($d, $true) }
    [void][IO.Directory]::CreateDirectory($d)
    foreach ($f in $BeforeFiles) { if (Test-Path -LiteralPath "$b\$f") { [IO.File]::Copy("$b\$f", "$d\$f", $true) } }
    if ($was) { [IO.File]::WriteAllLines("$d\port-version.txt", [string[]]($was -split ' \| '), (New-Object Text.UTF8Encoding $false)) }
    Set-GameBefore $Root $d
}

# is an update or an install at work in this folder now?
function Test-GameBeforeBusy([string]$Root) {
    try { $id = [int]([IO.File]::ReadAllLines((Get-BeforeMark $Root)))[1]; $p = Get-Process -Id $id -ErrorAction Stop; $id -ne $PID -and $p.ProcessName -match '^(powershell|pwsh)' } catch { $false }
}

# The old game back in its place, and its version number: the update is offered again. -> how many files
function Restore-GameBefore([string]$Root) {
    $d = Get-GameBefore $Root
    if (-not $d) { return 0 }
    $b = Join-Path $Root "work\port\build"; $k = 0
    [void][IO.Directory]::CreateDirectory($b)
    foreach ($f in $BeforeFiles) { if (Test-Path -LiteralPath "$d\$f") { [IO.File]::Copy("$d\$f", "$b\$f", $true); $k++ } }
    if (Test-Path -LiteralPath "$d\port-version.txt") {
        $v = Join-Path $Root "port-version.txt"
        if (Test-Path -LiteralPath $v) { [IO.File]::Copy($v, (Join-Path $Root "work\update\port-version.new"), $true) }
        [IO.File]::Copy("$d\port-version.txt", $v, $true)
    }
    [IO.File]::Delete((Get-BeforeMark $Root))
    $k
}

# the new game is whole: nothing to go back to
function Complete-GameBefore([string]$Root) {
    $n = Join-Path $Root "work\update\port-version.new"
    if (Test-Path -LiteralPath $n) { [IO.File]::Copy($n, (Join-Path $Root "port-version.txt"), $true); [IO.File]::Delete($n) }
    $m = Get-BeforeMark $Root
    if (Test-Path -LiteralPath $m) { [IO.File]::Delete($m) }
    $d = Join-Path $Root "work\update\game-before"
    if (Test-Path -LiteralPath $d) { try { [IO.Directory]::Delete($d, $true) } catch {} }
}
