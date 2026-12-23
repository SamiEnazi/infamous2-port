# The update without Setup.exe: for an install made with the full zip ("Install inFAMOUS 2.cmd"), or one whose Setup.exe
# is gone. tools\setup.ps1 -Update shows it in the install window (F2 > Update starts that: tools\update_check.ps1).
#   tools\update_port.ps1 [-Root <port folder>] [-Rpcs3 <RPCS3 folder>] [-NoShortcut]
# 1. asks GitHub for the newest release and its full zip (inFAMOUS2-port-<version>-Windows-full.zip); downloads it into
#    work\update\download; checks its size and the SHA-256 GitHub lists for it
# 2. copies the saves, the settings, the controls and the present game to saves-backup\setup-<time> (the newest 3 stay)
# 3. puts the new files over this folder: engine\, base\ and setup-files\ become exactly the new version's (files the
#    new one has not go), everything else is only added or replaced; the player's own folders and files are never
#    touched ($Keep), nor anything behind a link
# 4. runs the NEW version's tools\setup_build.ps1, the same build every install uses: its step 2 runs
#    tools\after_update.py, which cleans what an older version left in natives\, patches\ and port_src\
# 5. the game was not built: the one from before goes back. The saves are checked against the copy from step 2.
# An update that was stopped half-way starts again from the beginning: port-version.txt is written last.
# "inFAMOUS 2.exe" and its SDL3.dll may be running (they show this update): Windows lets such a file be moved, not
# overwritten, so the old one goes to work\update\before and the new one takes its place for the next start.
# Tests: PORT_SETUP_API=<http://127.0.0.1:port> stands in for https://api.github.com (as for Setup.exe); only then may
# the zip's address be another one than this project's releases on GitHub.
param([string]$Root = "", [string]$Rpcs3 = "", [switch]$NoShortcut)
$ErrorActionPreference = "Stop"
if ([Console]::IsOutputRedirected) { [Console]::OutputEncoding = [Text.Encoding]::UTF8 }
trap {
    if (Get-Command Get-StopLines -ErrorAction SilentlyContinue) { Get-StopLines $_ $script:stepNow $Root } else { "== FAILED: $_" }
    exit 1
}
if (-not $Root) { $Root = Split-Path -Parent $PSScriptRoot }
$Root = (Resolve-Path -LiteralPath $Root).Path.TrimEnd('\')
$Repo = "SamiEnazi/infamous2-port"
. (Join-Path $PSScriptRoot "setup_common.ps1")   # Save-Url, Remove-Tree
. (Join-Path $PSScriptRoot "setup_errors.ps1")
function Part([string]$text) { $script:stepNow = "while $text"; "== $text" }
$stepNow = "before it started"
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem

if ((Test-Path -LiteralPath (Join-Path $Root "PLAN.md")) -or (Test-Path -LiteralPath (Join-Path $Root ".git"))) { throw "this is a git folder: update it with git" }
$running = @(Get-Process Infamous2Recomp -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path.StartsWith("$Root\", [StringComparison]::OrdinalIgnoreCase) })
if ($running.Count) { throw "the game is still open from this folder: close it, then press Try again" }

$Whole = @("engine", "base", "setup-files")      # exactly the new version's
$KeepTop = @("game", "work", "play", "saves-backup", "tools-cache", "deps", "build", "eboot", "toolkit", "community")
$KeepFile = @("input.toml", "config.local.json", "settings.ini", "mods.ini", "spots.ini", "Setup.exe", "port-version.txt", ".zip-source")
$Mine = @("input.toml", "config.local.json", "settings.ini", "mods.ini", "spots.ini")
$GameFiles = @("Infamous2Recomp.exe", "SDL3.dll", "Infamous2Game.dll", "Infamous2Game_v2.dll", "nvngx_dlss.dll", "amd_fidelityfx_loader_vk.dll", "amd_fidelityfx_upscaler_vk.dll")

$Launcher = @("inFAMOUS 2.exe", "SDL3.dll")
function Move-Launcher([string]$Name) {
    $old = Join-Path $Root "work\update\before"
    New-Item -ItemType Directory -Force $old | Out-Null
    Get-ChildItem -LiteralPath $old -File | ForEach-Object { try { [IO.File]::Delete($_.FullName) } catch {} }   # (one that still runs stays)
    [IO.File]::Move((Join-Path $Root $Name), (Join-Path $old ("{0:yyyyMMdd-HHmmss}-{1}" -f (Get-Date), $Name)))
}

$sha = [Security.Cryptography.SHA256]::Create()
function Get-Sum([string]$Path) { $s = [IO.File]::OpenRead($Path); try { [BitConverter]::ToString($sha.ComputeHash($s)).Replace("-", "") } finally { $s.Close() } }
function Test-Same([string]$A, [string]$B) {
    $x = New-Object IO.FileInfo $A; $y = New-Object IO.FileInfo $B
    $x.Exists -and $y.Exists -and $x.Length -eq $y.Length -and (Get-Sum $A) -eq (Get-Sum $B)
}
function Test-Link([string]$Path) { $i = Get-Item -LiteralPath $Path -Force -ErrorAction SilentlyContinue; [bool]($i -and ($i.Attributes -band [IO.FileAttributes]::ReparsePoint)) }
# every file under $Dir as a path relative to it; a link is never followed
function Get-Files([string]$Dir) {
    $stack = New-Object System.Collections.Stack; $stack.Push((New-Object IO.DirectoryInfo $Dir))
    while ($stack.Count) {
        foreach ($e in $stack.Pop().GetFileSystemInfos()) {
            if ($e.Attributes -band [IO.FileAttributes]::ReparsePoint) { continue }
            if ($e -is [IO.DirectoryInfo]) { $stack.Push($e) } else { $e.FullName.Substring($Dir.Length + 1) }
        }
    }
}
function Read-Version([string]$Dir) {
    $p = Join-Path $Dir "port-version.txt"
    if (Test-Path -LiteralPath $p) { foreach ($l in [IO.File]::ReadAllLines($p)) { if ($l -match "^$([regex]::Escape($Repo)) ([0-9a-f]{40})\s*$") { return $Matches[1] } } }
    ""
}

Part "looking for the newest version on GitHub"
$api = if ($env:PORT_SETUP_API) { $env:PORT_SETUP_API.TrimEnd('/') } else { "https://api.github.com" }
[Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
try {
    $r = [Net.HttpWebRequest]::Create("$api/repos/$Repo/releases/latest")
    $r.UserAgent = "inFAMOUS2-port-updater"; $r.Accept = "application/vnd.github+json"; $r.Timeout = 30000
    $resp = $r.GetResponse()
    $sr = New-Object IO.StreamReader($resp.GetResponseStream(), [Text.Encoding]::UTF8)
    try { $rel = $sr.ReadToEnd() | ConvertFrom-Json } finally { $sr.Close(); $resp.Close() }
} catch { throw "GitHub could not be reached ($($_.Exception.GetBaseException().Message.TrimEnd('.'))). Check the internet connection, then press Try again" }
$page = "https://github.com/$Repo/releases"
$asset = @($rel.assets | Where-Object { $_.name -match '^inFAMOUS2-port-v[\d.]+-Windows-full\.zip$' }) | Select-Object -First 1
if (-not $asset) { throw "the newest version ($($rel.tag_name)) has no 'Windows-full' zip. See $page" }
if ([string]$asset.digest -notmatch '^sha256:([0-9a-fA-F]{64})$') { throw "GitHub lists no SHA-256 for $($asset.name), so it can't be checked: not used. See $page" }
$want = $Matches[1].ToUpperInvariant()
$url = [string]$asset.browser_download_url
if (-not $env:PORT_SETUP_API -and -not $url.StartsWith("https://github.com/$Repo/releases/download/", [StringComparison]::Ordinal)) { throw "the download's address is not this project's on GitHub ($url): not used" }
"  newest version: $($rel.tag_name), $($asset.name), $([math]::Round($asset.size / 1MB)) MB"
$free = (New-Object IO.DriveInfo ([IO.Path]::GetPathRoot($Root))).AvailableFreeSpace
if ($free -lt 3GB) { throw "only $([math]::Round($free / 1GB, 1)) GB free on this drive: the update needs about 3 GB" }

$up = Join-Path $Root "work\update"; $dl = Join-Path $up "download"; $new = Join-Path $up "new"
New-Item -ItemType Directory -Force $dl | Out-Null
$zip = Join-Path $dl $asset.name
if (-not ((Test-Path -LiteralPath $zip) -and (Get-Sum $zip) -eq $want)) { Save-Url $url $zip "the new version" $want ([long]$asset.size) }
if ((Get-Item -LiteralPath $zip).Length -ne [long]$asset.size) { throw "$($asset.name) has the wrong size" }
"  $($asset.name): size and SHA-256 checked"

Part "unpacking the new version"
if (Test-Path -LiteralPath $new) { Remove-Tree $new }
New-Item -ItemType Directory -Force $new | Out-Null
$za = [IO.Compression.ZipFile]::OpenRead($zip)
try {
    foreach ($e in $za.Entries) {
        if (-not $e.Name) { continue }
        $to = [IO.Path]::GetFullPath((Join-Path $new $e.FullName))
        if (-not $to.StartsWith("$new\", [StringComparison]::OrdinalIgnoreCase)) { throw "a bad path in the zip: $($e.FullName)" }
        [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($to))
        [IO.Compression.ZipFileExtensions]::ExtractToFile($e, $to, $true)
    }
} finally { $za.Dispose() }
foreach ($f in "port-version.txt", ".port-files", "tools\setup_build.ps1", "tools\after_update.py", "tools\slim_assets.json", "engine\CMakeLists.txt", "base\infamous2-lle\CMakeLists.txt") {
    if (-not (Test-Path -LiteralPath (Join-Path $new $f))) { throw "$($asset.name) is not complete ($f is missing): not used" }
}
$newSha = Read-Version $new
if (-not $newSha) { throw "$($asset.name) does not say which version it is: not used" }

Part "keeping a copy of your saves and settings"
$saves = Join-Path $Root "game\gamedata\dev_hdd0\home\00000001\savedata"
$bld = Join-Path $Root "work\port\build"
$bak = Join-Path $Root ("saves-backup\setup-" + (Get-Date -Format "yyyyMMdd-HHmmss"))
New-Item -ItemType Directory -Force (Join-Path $bak "game") | Out-Null
$nb = 0
if (Test-Path -LiteralPath $saves) {
    foreach ($f in @(Get-Files $saves)) {
        $to = Join-Path $bak "savedata\$f"
        [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($to))
        [IO.File]::Copy((Join-Path $saves $f), $to, $true); $nb++
    }
}
foreach ($f in $Mine) { if (Test-Path -LiteralPath (Join-Path $Root $f)) { [IO.File]::Copy((Join-Path $Root $f), (Join-Path $bak $f), $true); $nb++ } }
foreach ($f in $GameFiles) { if (Test-Path -LiteralPath (Join-Path $bld $f)) { [IO.File]::Copy((Join-Path $bld $f), (Join-Path $bak "game\$f"), $true) } }
"  $nb files in $bak"
@(Get-ChildItem -LiteralPath (Join-Path $Root "saves-backup") -Directory -Filter "setup-*" | Sort-Object Name -Descending | Select-Object -Skip 3) | ForEach-Object { Remove-Tree $_.FullName }

Part "putting the new version in place"
if ((Read-Version $Root) -eq $newSha) { "  this folder has these files already ($($newSha.Substring(0, 7))): checking them" }
foreach ($w in $Whole) {
    $d = Join-Path $Root $w
    if (Test-Link $d) { throw "$d is a link: the update does not write there" }
}
$n = @{ new = 0; same = 0; kept = 0; gone = 0 }
$now = [DateTime]::UtcNow
$links = @{}
$list = @(Get-Files $new)
foreach ($f in $list) {
    $top = $f.Split('\')[0]
    if ($KeepTop -contains $top -or $KeepFile -contains $f) { $n.kept++; continue }
    $to = Join-Path $Root $f
    # never through a link on the way
    $dir = Split-Path -Parent $f; $through = $false
    while ($dir) {
        if (-not $links.ContainsKey($dir)) { $links[$dir] = Test-Link (Join-Path $Root $dir) }
        if ($links[$dir]) { $through = $true; break }
        $dir = Split-Path -Parent $dir
    }
    if ($through -or (Test-Link $to)) { "  kept as it is (a link): $f"; $n.kept++; continue }
    $from = Join-Path $new $f
    if (Test-Same $from $to) { $n.same++; continue }         # unchanged: keeps its time, so the build skips it
    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($to))
    if (Test-Path -LiteralPath $to) {
        [IO.File]::SetAttributes($to, [IO.FileAttributes]::Normal)
        if ($Launcher -contains $f) { Move-Launcher $f }
    }
    [IO.File]::Copy($from, $to, $true)
    [IO.File]::SetLastWriteTimeUtc($to, $now)
    $n.new++
}
$have = New-Object 'System.Collections.Generic.HashSet[string]' ([string[]]$list, [StringComparer]::OrdinalIgnoreCase)
foreach ($w in $Whole) {
    $d = Join-Path $Root $w
    if (-not (Test-Path -LiteralPath (Join-Path $new $w)) -or -not (Test-Path -LiteralPath $d)) { continue }
    foreach ($f in @(Get-Files $d)) {
        if ($have.Contains("$w\$f")) { continue }
        [IO.File]::SetAttributes((Join-Path $d $f), [IO.FileAttributes]::Normal)
        [IO.File]::Delete((Join-Path $d $f)); $n.gone++
        "  removed (not in the new version): $w\$f"
    }
}
# tools\ps3tool.py is in no release zip: the old one steps aside, and the build gets the current one from GitHub (no
# GitHub: the old one comes back below)
$pt = Join-Path $Root "tools\ps3tool.py"; $ptOld = Join-Path $up "ps3tool.py.before"
if ((Test-Path -LiteralPath $pt) -and -not $have.Contains("tools\ps3tool.py")) { [IO.File]::Copy($pt, $ptOld, $true); [IO.File]::Delete($pt) }
[IO.File]::Copy((Join-Path $new "port-version.txt"), (Join-Path $Root "port-version.txt"), $true)
"  $($n.new) files new or changed, $($n.same) unchanged, $($n.gone) old ones removed, $($n.kept) left alone"
Remove-Tree $new

# the new version's own build (its after_update.py included), from the game that is already in this folder
$a = @("-NoProfile", "-ExecutionPolicy", "Bypass", "-File", (Join-Path $Root "tools\setup_build.ps1"), "-NoAsk", "-Cleanup")
if ($Rpcs3) { $a += @("-Rpcs3", $Rpcs3) }
if ($NoShortcut) { $a += "-NoShortcut" }
$eap = $ErrorActionPreference; $ErrorActionPreference = "Continue"
try { & (Join-Path $PSHOME "powershell.exe") @a 2>&1 | ForEach-Object { "$_" } } finally { $ErrorActionPreference = $eap }
$rc = $LASTEXITCODE
if (-not (Test-Path -LiteralPath $pt) -and (Test-Path -LiteralPath $ptOld)) { [IO.File]::Copy($ptOld, $pt); "  ps3tool.py: GitHub did not answer, the one from before stays" }

if ($rc) {
    $k = 0
    foreach ($f in $GameFiles) {
        $b = Join-Path $bak "game\$f"; $live = Join-Path $bld $f
        if ((Test-Path -LiteralPath $b) -and -not (Test-Same $b $live)) { [void][IO.Directory]::CreateDirectory($bld); [IO.File]::Copy($b, $live, $true); $k++ }
    }
    "  the game from before the update is $(if ($k) { "back ($k files)" } else { 'still there' }): you can play it, or press Try again"
} else { Remove-Tree (Join-Path $bak "game"); Remove-Tree $dl }
# nothing above writes to the saves or the settings; a missing one comes back from the copy
$back = 0
if (Test-Path -LiteralPath (Join-Path $bak "savedata")) {
    foreach ($f in @(Get-Files (Join-Path $bak "savedata"))) {
        $to = Join-Path $saves $f
        if (-not (Test-Path -LiteralPath $to)) { [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($to)); [IO.File]::Copy((Join-Path $bak "savedata\$f"), $to); $back++ }
    }
}
foreach ($f in $Mine) { if ((Test-Path -LiteralPath (Join-Path $bak $f)) -and $f -ne "config.local.json" -and -not (Test-Path -LiteralPath (Join-Path $Root $f))) { [IO.File]::Copy((Join-Path $bak $f), (Join-Path $Root $f)); $back++ } }
"  your saves and settings: $(if ($back) { "$back missing file(s) put back from $bak" } else { 'all there' }); a copy is in $bak"
exit $rc
