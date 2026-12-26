# The RecompLauncher zip of a release, inFAMOUS2-port-v<version>-Windows-x64.zip: this repository at one commit (with
# the engine in engine\ and the port base in base\ since v0.5.0), with RecompLauncher.cmd (tools\rl_zip\),
# port-version.txt and recomplauncher.json at the top. RecompLauncher installs the zip, runs "RecompLauncher.cmd
# --prepare" (the build, from the player's own copy) and then "RecompLauncher.cmd --play": both are the script
# tools\recomplauncher.ps1. There is no program in this zip, Setup.exe included (refused if one is found).
# Only committed files go in (git archive, LF line ends as in GitHub's own ZIP files). It never holds a game
# file or firmware (refused if one is found), nor the development repository's own files (PLAN.md,
# research\, patches\toolkit\: make the zip from the public repository's commit). Attach it to the GitHub release.
#   tools\make_release_zip.ps1 -Version 0.6.4 [-Repo <a clone of SamiEnazi/infamous2-port>] [-Commit HEAD] [-Out <folder>]
#       [-SetupExe <Setup.exe built from the same commit> [-RequireSigned]]   puts Setup.exe in as well: not by default, many
#       antivirus programs flag it, and nothing in this zip needs it
# -Full makes the other Windows zip instead, inFAMOUS2-port-v<version>-Windows-full.zip, for players who install by hand:
#   tools\make_release_zip.ps1 -Full -Version 0.6.4 -ToolsFrom <folder>[,<folder>] -Repo <clone> [-WithPs3Tool]
# -Launcher <folder with inFAMOUS 2.exe and SDL3.dll, from tools\installer\build.cmd of the same commit> puts the port's
# own installer and launcher in, as the first thing to click. With it goes one of these, or both:
#   -RequireSigned              the signed exe of .github\workflows\programs.yml (its artifact launcher-signed, unpacked)
#   -LauncherSha256 <SHA-256>   exactly this exe, the scanned one: another one is refused
#   -SameLauncher               it is the last release's program, unchanged. Else its version has to be this release's:
#                               an update keeps the program with the higher version (tools\launcher.ps1)
# Without -Launcher the zip has only the script way.
# no Setup.exe ("Install inFAMOUS 2.cmd" opens tools\setup.ps1, a script), and the four tool files of
# tools\slim_assets.json are inside, in setup-files\, as published (size and SHA-256 checked here and again on the
# player's PC). tools\ps3tool.py is left out like in every release zip: Setup gets that one file from the port's GitHub
# (-WithPs3Tool puts it in: a local test without any download, not for a release). Plus the
# license texts (licenses\), the links to Sony's files (made from tools\sony_files.py) and "How to install.txt".
# Nothing of Sony's, no game file. The RecompLauncher zip stays the one above.
# Signatures (tools\signature.ps1), the launcher's and Setup.exe's alike: -RequireSigned refuses an unsigned one. A
# signature that Windows does not accept, that is not -Publisher's (SignPath Foundation, who signs for this project) or
# that has no timestamp is refused with or without it.
param(
    [Parameter(Mandatory = $true)][string]$Version,
    [string]$SetupExe = "",
    [switch]$RequireSigned,
    [string]$Publisher = "SignPath Foundation",
    [switch]$Full,
    [string[]]$ToolsFrom = @(),
    [switch]$WithPs3Tool,
    [string]$Launcher = "",
    [string]$LauncherSha256 = "",
    [switch]$SameLauncher,
    [string]$Repo = (Split-Path -Parent $PSScriptRoot),
    [string]$Commit = "HEAD",
    [string]$Out = ""
)
$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
. (Join-Path $PSScriptRoot "signature.ps1")
$Version = $Version.TrimStart('v')
$Repo = (Resolve-Path $Repo).Path
if (-not $Out) { $Out = Join-Path $Repo "work\release" }
$name = "inFAMOUS2-port-v$Version-Windows-$(if ($Full) { 'full' } else { 'x64' })"
# the signature and the version of a program that goes into the zip: stops on a bad signature, returns the signature
function Test-Program([string]$Path) {
    $s = Get-ReleaseSignature $Path $Publisher
    if ($s.State -eq "refused") { throw "$($s.Text): not for a release" }
    if ($s.State -eq "unsigned" -and $RequireSigned) { throw "$($s.Text) (-RequireSigned)" }
    # its version information (Explorer > Properties > Details) should name this release
    # (a refresh of a release counts up the fourth number: 0.6.4.7 = v0.6.4's refresh 7)
    $fv = (Get-Item -LiteralPath $Path).VersionInfo.FileVersion
    if ($fv -ne $Version -and $fv -notmatch ('^' + [regex]::Escape($Version) + '\.\d+$')) { Write-Warning "$(Split-Path -Leaf $Path) says version $fv, not $($Version): set it in tools\installer\version.h and at the top of tools\setup_exe\SetupWizard.cs (and setup.manifest), and build again" }
    $s
}
$launcherSig = $null
if ($Launcher) {
    if (-not $Full) { throw "-Launcher goes with -Full" }
    if (-not $RequireSigned -and -not $LauncherSha256) { throw "-Launcher needs -RequireSigned (the signed inFAMOUS 2.exe) or -LauncherSha256 <the SHA-256 of the one that was scanned>" }
    if ($LauncherSha256 -and $LauncherSha256 -notmatch '^[0-9a-fA-F]{64}$') { throw "-LauncherSha256 $LauncherSha256 is not a SHA-256" }
    $lexe = Join-Path (Resolve-Path -LiteralPath $Launcher).Path "inFAMOUS 2.exe"
    $h = (Get-FileHash -LiteralPath $lexe -Algorithm SHA256).Hash
    if ($LauncherSha256 -and $h -ne $LauncherSha256) { throw "inFAMOUS 2.exe in $Launcher is not the scanned one: it has SHA-256 $($h.ToLower()), not $($LauncherSha256.ToLower())" }
    $launcherSig = Test-Program $lexe
    $lv = (Get-Item -LiteralPath $lexe).VersionInfo.FileVersion
    if (-not $SameLauncher -and $lv -ne $Version -and $lv -notmatch ('^' + [regex]::Escape($Version) + '\.\d+$')) { throw "inFAMOUS 2.exe says version $lv, not $($Version): installs that have an older one would keep it. Set tools\installer\version.h and build again (-SameLauncher: it is the last release's program, unchanged)" }
}
if ($Full -and $SetupExe) { throw "-Full makes a zip without Setup.exe: no -SetupExe" }

function GitOut([string]$Dir, [string[]]$GitArgs) {
    $r = & git -C $Dir @GitArgs
    if ($LASTEXITCODE) { throw "git -C $Dir $($GitArgs -join ' ') failed" }
    $r
}
# git archive of one commit, unpacked into $Dst
function Unpack([string]$Dir, [string]$Rev, [string]$Dst, [string]$What) {
    $tmp = Join-Path $Out "$name.part.zip"
    Remove-Item -LiteralPath $tmp -ErrorAction SilentlyContinue
    & git -c core.autocrlf=false -c core.eol=lf -C $Dir archive --format=zip -o $tmp $Rev
    if ($LASTEXITCODE -or -not (Test-Path $tmp)) { throw "git archive of $What ($Rev in $Dir) failed: is that commit in this repository?" }
    New-Item -ItemType Directory -Force $Dst | Out-Null
    [System.IO.Compression.ZipFile]::ExtractToDirectory($tmp, $Dst)
    Remove-Item -LiteralPath $tmp
    "  $What`: $Rev"
}

$script:sha = (GitOut $Repo @("rev-parse", "$Commit^{commit}")).Trim()
# the numbers of Cole's guns: the game reads them from assets\guns above the program (engine\libs\game\pc_guns.c)
$guns = @("amp", "short_fuse", "m16hz", "coleray", "boltaction", "zap", "pinball", "tripwire" | ForEach-Object { "assets/guns/$_.txt" }) + ("short_fuse", "m16hz", "coleray", "boltaction" | ForEach-Object { "assets/guns/$_.gunpack" })
foreach ($f in "recomplauncher.json", "tools/recomplauncher.ps1", "tools/launcher.ps1", "tools/update_port.ps1", "tools/run_steps.ps1", "tools/check_game.ps1", "tools/add_hdtex.ps1", "tools/report.ps1", "tools/rl_zip/RecompLauncher.cmd", "tools/saves_backup.ps1",
               "tools/inf2.ps1", "tools/inf2_cli.json", "AGENTS.md", "docs/CLI.md", "docs/cli-output.schema.json", "supporters.json", "tools/setup_common.ps1", "tools/setup_checks.ps1", "tools/setup_build.ps1", "tools/setup_copy.ps1", "tools/setup_errors.ps1", "tools/setup_shaders.ps1", "tools/play.ps1",
               "engine/CMakeLists.txt", "engine/LICENSE", "base/LICENSE", "base/infamous2-lle/CMakeLists.txt" + $guns) {
    # Windows PowerShell turns a native program's stderr into an error under "Stop"
    $eap = $ErrorActionPreference; $ErrorActionPreference = "Continue"
    try { & git -C $Repo cat-file -e "$($script:sha):$f" 2>$null } finally { $ErrorActionPreference = $eap }
    if ($LASTEXITCODE) { throw "$f is not in $($script:sha)" }
}
$signedBy = "  no Setup.exe in this one"
if ($SetupExe) {
$exeBytes = [System.IO.File]::ReadAllBytes((Resolve-Path $SetupExe).Path)
# (a UTF-16 string of the exe: at an even or an odd byte offset, as the compiler laid it out)
if ([System.Text.Encoding]::Unicode.GetString($exeBytes).IndexOf("--prepare") -lt 0 -and
    [System.Text.Encoding]::Unicode.GetString($exeBytes, 1, $exeBytes.Length - 1).IndexOf("--prepare") -lt 0) { throw "$SetupExe has no --prepare: build it from this commit (tools\setup_exe\build.cmd)" }
# the zip carries the same Setup.exe as the release
$signedBy = "  $((Test-Program (Resolve-Path $SetupExe).Path).Text)"
}
if ($launcherSig) { $signedBy = "  $($launcherSig.Text)" }

New-Item -ItemType Directory -Force $Out | Out-Null
$stage = Join-Path $Out $name
if (Test-Path $stage) { Remove-Item -LiteralPath $stage -Recurse -Force }
"$name.zip"
$signedBy
Unpack $Repo $script:sha $stage "the port (with engine\ and base\)"
# the development repository's own files never go out (tools\publish_export.ps1 leaves them out of the public one)
foreach ($p in "PLAN.md", "research", "patches\toolkit", "tools\publish_export.ps1") {
    if (Test-Path -LiteralPath (Join-Path $stage $p)) { throw "$p is in $($script:sha): make the zip from the public repository's commit (-Repo <its clone>)" }
}
# upstream ps3recomp's fw_spu\ (decrypted PS3 firmware modules and code lifted from them) left the engine
# before v0.4.1 (nothing in this port's build read it); a release never carries firmware
if (Test-Path -LiteralPath (Join-Path $stage "engine\fw_spu")) { throw "engine\fw_spu (PS3 firmware modules) is in $($script:sha): not for a release" }
# The decryptor (committed to the public repository on its own): left out of the zip; setup fetches it
foreach ($own in @(Get-ChildItem -LiteralPath (Join-Path $stage "tools") -File -Filter "ps3tool*" -ErrorAction SilentlyContinue) +
                 @(Get-Item -LiteralPath (Join-Path $stage "tools\keys\disc_keys.example.json") -ErrorAction SilentlyContinue)) {
    if (-not $own) { continue }
    if ($Full -and $WithPs3Tool -and $own.Name -eq "ps3tool.py") { "  kept in the full zip: tools\ps3tool.py"; continue }
    "  left out (setup fetches it): $($own.FullName.Substring($stage.Length + 1))"
    Remove-Item -LiteralPath $own.FullName -Force
}
if (-not $Full) {
    if ($SetupExe) { Copy-Item -LiteralPath (Resolve-Path $SetupExe).Path (Join-Path $stage "Setup.exe") }
    Copy-Item -LiteralPath (Join-Path $stage "tools\rl_zip\RecompLauncher.cmd") -Destination $stage
    # (git archive writes LF; cmd.exe finds a label reliably only in a file with CRLF line ends)
    foreach ($c in Get-ChildItem -LiteralPath $stage -Filter "*.cmd" -File) {
        [System.IO.File]::WriteAllText($c.FullName, [System.IO.File]::ReadAllText($c.FullName).Replace("`r`n", "`n").Replace("`n", "`r`n"))
    }
} else { . (Join-Path $PSScriptRoot "full_zip\fill_stage.ps1"); $script:LauncherFiles = @{}; Add-FullZipFiles $stage $ToolsFrom ([bool]$WithPs3Tool) $Launcher ($launcherSig -and $launcherSig.State -eq "signed") }
# the same lines Setup.exe writes after its own download (its update compares them with GitHub)
[System.IO.File]::WriteAllText((Join-Path $stage "port-version.txt"),
    # ("Full zip", not "Release": update_check.ps1 then compares the commit, so a refresh of the same version shows up)
    "$(if ($Full) { 'Full zip' } else { 'Release' }) v$Version ($name.zip)`r`nSamiEnazi/infamous2-port $($script:sha)`r`n")

# never a game file, firmware or key (the repository holds none; this makes sure)
$game = '\.(elf|self|sprx|prx|pkg|rap|edat|sdat|pup|iso)$|\.psarc|(^|\\)(EBOOT\.BIN|PARAM\.SFO|TROPHY\.TRP|TROPUSR\.DAT|TROPCONF\.SFM)$|(^|\\)TROP_?\d*\.SFM$|(^|\\)recomp_achievements[^\\]*\.json$'
$bad = Get-ChildItem -LiteralPath $stage -Recurse -File | Where-Object { $_.FullName.Substring($stage.Length + 1) -match $game }
if ($bad) { $bad | ForEach-Object { "  GAME FILE: $($_.FullName.Substring($stage.Length + 1))" }; throw "game files in the zip: nothing made" }
$json = Get-Content -LiteralPath (Join-Path $stage "recomplauncher.json") -Raw | ConvertFrom-Json
foreach ($p in $(if ($Full) { @() } else { @($json.start.program) + @($json.prepare.program) })) {
    if (-not (Test-Path -LiteralPath (Join-Path $stage $p))) { throw "recomplauncher.json starts $p, which is not in the zip" }
}
# its settings are the F2 menu's (the table Setup.exe's launcher is built from): tools\make_rl_settings.py makes them
if (Get-Command python -ErrorAction SilentlyContinue) {
    & python -I (Join-Path $stage "tools\make_rl_settings.py") --check --root $stage
    if ($LASTEXITCODE) { throw "recomplauncher.json's settings are not the F2 table's: run python -I tools\make_rl_settings.py and commit" }
} else { Write-Warning "no python here: recomplauncher.json's settings were not checked against the F2 table" }

# (RecompLauncher uses the other zip; tools\inf2.ps1 reads its list of settings in tools\)
if ($Full) { Move-Item -LiteralPath (Join-Path $stage "recomplauncher.json") -Destination (Join-Path $stage "tools\recomplauncher.json") }
# no program in either zip: by its name, or by the "MZ" every Windows program starts with
$exes = @(Get-ChildItem -LiteralPath $stage -Recurse -File -Force | Where-Object {
    if ($_.Extension -in ".exe", ".dll", ".scr", ".com", ".msi") { return $true }
    $s = [System.IO.File]::OpenRead($_.FullName); try { $s.ReadByte() -eq 0x4D -and $s.ReadByte() -eq 0x5A } finally { $s.Close() }
})
# except the full zip's launcher (its two files, at the top and as just copied) and a Setup.exe that was asked for
if ($Full) { $exes = @($exes | Where-Object { $n = $_.FullName.Substring($stage.Length + 1); -not ($LauncherFiles[$n] -and (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash -eq $LauncherFiles[$n]) }) }
elseif ($SetupExe) { $exes = @($exes | Where-Object { $_.FullName -ne (Join-Path $stage "Setup.exe") }) }
if ($exes) { $exes | ForEach-Object { "  PROGRAM: $($_.FullName.Substring($stage.Length + 1))" }; throw "programs in the zip: nothing made" }
"  programs (.exe, .dll) in it: $(if ($Full -and $Launcher) { 'the launcher (inFAMOUS 2.exe, SDL3.dll)' } elseif ($SetupExe) { 'Setup.exe' } else { 'none' })$(if ($Full) { ', and those inside setup-files'' archives' })"
$zip = Join-Path $Out "$name.zip"
Remove-Item -LiteralPath $zip -ErrorAction SilentlyContinue
# Entry by entry with "/" in the names: Windows PowerShell's ZipFile.CreateFromDirectory writes "\", which the
# ZIP format does not allow (other unzippers make files named "tools\play.ps1")
$fs = [System.IO.File]::Open($zip, [System.IO.FileMode]::CreateNew)
$za = New-Object System.IO.Compression.ZipArchive($fs, [System.IO.Compression.ZipArchiveMode]::Create)
# Every entry dated 26 hours ago (GitHub #21/#22): a ZIP's times have no time zone, so this PC's local times came
# out hours in the FUTURE west of it, and ninja then re-ran CMake until it gave up ("build.ninja still dirty").
$stamp = [DateTimeOffset]::Now.AddHours(-26)
try {
    foreach ($f in Get-ChildItem -LiteralPath $stage -Recurse -File -Force) {
        $rel = $f.FullName.Substring($stage.Length + 1).Replace('\', '/')
        $f.LastWriteTime = $stamp.LocalDateTime     # the staged copy (an entry takes its file's time)
        $lv = if ($rel -match '^setup-files/.+\.(zip|whl|xz)$') { "NoCompression" } else { "Optimal" }   # (archives already)
        [void][System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile($za, $f.FullName, $rel, [System.IO.Compression.CompressionLevel]::$lv)
    }
} finally { $za.Dispose(); $fs.Dispose() }
Remove-Item -LiteralPath $stage -Recurse -Force
$z = [System.IO.Compression.ZipFile]::OpenRead($zip)
try {
    $names = @($z.Entries | ForEach-Object { $_.FullName })
    $top = @($names | Where-Object { $_ -notmatch '/' })
} finally { $z.Dispose() }
if ($names | Where-Object { $_ -match '\\' }) { throw "$zip has entries with a backslash" }
foreach ($f in $(if ($Full) { "AGENTS.md", "Install inFAMOUS 2.cmd", "How to install.txt", "Sony files - download links.txt", "port-version.txt" } else { "AGENTS.md", "recomplauncher.json", "RecompLauncher.cmd", "port-version.txt" })) { if ($top -notcontains $f) { throw "$f is not at the top of $zip" } }
foreach ($f in @("engine/CMakeLists.txt", "base/infamous2-lle/CMakeLists.txt") + $guns) { if ($names -notcontains $f) { throw "$f is not in $zip" } }
"  $($names.Count) files, $([math]::Round((Get-Item $zip).Length / 1MB, 1)) MB, at the top: $($top -join ', ')"
"  sha256 $((Get-FileHash $zip -Algorithm SHA256).Hash.ToLower())"
$zip
