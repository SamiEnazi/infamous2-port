# Every released installer and updater (v0.1.0 to v0.7.2) stays on players' PCs and calls the NEW version's scripts.
# This checks the present scripts against what those old programs pass in and read back. It builds nothing, downloads
# nothing and changes nothing outside work\tmp\test_old_updaters (removed at the end). The table of who does what:
# work\old_updaters.md (where the contracts below come from).
#   powershell -NoProfile -ExecutionPolicy Bypass -File tests\installer\test_old_updaters.ps1
# Lines: "ok   <check>", "BAD  <check>: <why>", "note <something to do before a release>", at the end "<n> bad".
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$script:bad = 0
function Check([string]$What, [bool]$Good, [string]$Why = "") {
    if ($Good) { Write-Host "ok   $What" } else { $script:bad++; Write-Host "BAD  $What$(if ($Why) { ": $Why" })" }
}
function Full([string]$Rel) { Join-Path $root $Rel }
function Has([string]$Rel) { Test-Path -LiteralPath (Full $Rel) }
$asts = @{}
function Get-Ast([string]$Rel) {
    if (-not $asts.ContainsKey($Rel)) {
        $t = $null; $e = $null
        $asts[$Rel] = [System.Management.Automation.Language.Parser]::ParseFile((Full $Rel), [ref]$t, [ref]$e)
        Check "$Rel parses" (-not $e.Count) "$($e | Select-Object -First 1)"
    }
    $asts[$Rel]
}
# every string in a script (comments are not strings), as written between the quotes
function Get-Strings([string]$Rel) {
    @((Get-Ast $Rel).FindAll({ param($n) $n -is [System.Management.Automation.Language.StringConstantExpressionAst] -or
                                        $n -is [System.Management.Automation.Language.ExpandableStringExpressionAst] }, $true) |
        ForEach-Object { $_.Value })
}
function Test-Prints([string[]]$Scripts, [string]$Start, [string]$Who) {
    $hit = $false
    foreach ($s in $Scripts) { if (@(Get-Strings $s | Where-Object { $_.StartsWith($Start, [StringComparison]::Ordinal) }).Count) { $hit = $true } }
    Check "$($Scripts -join ' / ') prints '$Start' ($Who)" $hit "no string in the script starts with it"
}

# ---------------------------------------------------------------- 1. who calls which script, with what

# Args: the parameter names the old program passes. A script must accept them all and demand no others.
$calls = @(
    @{ Who = "Setup.exe v0.1.0-v0.4.2, Setup.cmd (tools\setup.ps1) of the same"; Script = "tools\setup_build.ps1"; Args = "Disc", "Rpcs3", "AcceptMsvcLicense", "NoShortcut", "Cleanup" }
    @{ Who = "Setup.exe v0.5.0-v0.5.4"; Script = "tools\setup_build.ps1"; Args = "Disc", "Rpcs3", "AcceptMsvcLicense", "NoShortcut", "Cleanup" }
    @{ Who = "Setup.exe v0.5.5-v0.5.7"; Script = "tools\setup_build.ps1"; Args = "Disc", "Rpcs3", "AcceptMsvcLicense", "NoShortcut", "Cleanup", "Pgo" }
    @{ Who = "Setup.exe v0.6.0-v0.7.2"; Script = "tools\setup_build.ps1"; Args = "Source", "Rpcs3", "DiscKey", "Rap", "NoShortcut", "NoAsk", "Cleanup", "Pgo" }
    @{ Who = "update_port.ps1 v0.7.0-v0.7.2"; Script = "tools\setup_build.ps1"; Args = "NoAsk", "Cleanup", "Rpcs3", "NoShortcut" }
    @{ Who = "inFAMOUS 2.exe v0.7.0-v0.7.2"; Script = "tools\run_steps.ps1"; Args = "Do", "Game", "Key" }
    @{ Who = "Setup.exe v0.5.0-v0.5.7"; Script = "tools\setup_checks.ps1"; Args = "Disc", "Rpcs3" }
    @{ Who = "Setup.exe v0.6.0-v0.7.2"; Script = "tools\setup_checks.ps1"; Args = "Disc", "Rpcs3", "DiscKey", "Rap" }
    @{ Who = "update_port.ps1 of a later version (the hand-over)"; Script = "tools\update_port.ps1"; Args = "Root", "From", "Rpcs3", "NoShortcut" }
    @{ Who = "inf2 update v0.7.x, run_steps.ps1"; Script = "tools\update_port.ps1"; Args = @("NoShortcut") }
    @{ Who = "shortcuts, Setup.exe --play, RecompLauncher"; Script = "tools\play.ps1"; Args = "Fullscreen", "Volume", "Fps", "SpuLighting", "NoLog", "NoHud", "NoKbm" }
    @{ Who = "update_check.ps1 v0.7.x"; Script = "tools\setup.ps1"; Args = "Update", "To", "Note", "Rpcs3" }
    @{ Who = "update_check.ps1, game's F2 > Update"; Script = "tools\update_check.ps1"; Args = "Root", "Force", "CacheOnly", "StartUpdate" }
)
foreach ($c in $calls) {
    $name = "$($c.Script) takes what $($c.Who) passes"
    if (-not (Has $c.Script)) { Check $name $false "the script is gone"; continue }
    $pb = (Get-Ast $c.Script).ParamBlock
    $params = @($pb.Parameters)
    $have = @($params | ForEach-Object { $_.Name.VariablePath.UserPath })
    $missing = @($c.Args | Where-Object { $have -notcontains $_ })
    $must = @(foreach ($p in $params) {
        foreach ($a in $p.Attributes) {
            if ($a.TypeName.Name -ne "Parameter") { continue }
            foreach ($n in $a.NamedArguments) {
                if ($n.ArgumentName -eq "Mandatory" -and ($n.ExpressionOmitted -or $n.Argument.Extent.Text -eq '$true')) { $p.Name.VariablePath.UserPath }
            }
        }
    })
    $extra = @($must | Where-Object { $c.Args -notcontains $_ })
    Check $name (-not $missing.Count -and -not $extra.Count) "$(if ($missing.Count) { "no parameter $($missing -join ', ') " })$(if ($extra.Count) { "demands $($extra -join ', ')" })"
}
if (Has "tools\run_steps.ps1") {
    $do = @((Get-Ast "tools\run_steps.ps1").ParamBlock.Parameters | Where-Object { $_.Name.VariablePath.UserPath -eq "Do" })
    $set = @($do | ForEach-Object { $_.Attributes } | Where-Object { $_.TypeName.Name -eq "ValidateSet" } | ForEach-Object { $_.PositionalArguments } | ForEach-Object { $_.Value })
    Check "run_steps.ps1 -Do takes install and update" (-not $set.Count -or ($set -contains "install" -and $set -contains "update"))
}

# ---------------------------------------------------------------- 2. the lines the old programs read

$build = "tools\setup_build.ps1"
Test-Prints @($build) "== [" "step n/m: every Setup.exe, launcher, setup.ps1, inf2, recomplauncher"
Test-Prints @($build) "== done" "Setup.exe needs it to call a build good"
Test-Prints @($build, "tools\setup_errors.ps1") "== FAILED: " "the reason shown to the player"
Test-Prints @($build) "  needs: disc-key" "Setup.exe v0.6+, launcher: asks for the key"
Test-Prints @($build) "  needs: rap " "Setup.exe v0.6+, launcher: asks for the license"
Test-Prints @($build) "  compile log: " "Setup.exe: the bar in step 8"
Test-Prints @($build) "  pgo: used" "Setup.exe v0.5.5+"
Test-Prints @($build) "  pgo: not used: " "Setup.exe v0.5.5+"
Test-Prints @($build) "  time: " "inFAMOUS 2.exe"
Test-Prints @($build, "tools\setup_common.ps1", "tools\setup_shaders.ps1", "tools\slim_tools.ps1") "  progress: " "the bar"
Test-Prints @("tools\setup_copy.ps1") "  copy: " "launcher, setup.ps1"
Test-Prints @("tools\setup_shaders.ps1") "  shaders: " "launcher, setup.ps1"
if (Has "tools\run_steps.ps1") {
    Test-Prints @("tools\run_steps.ps1") "== exit " "inFAMOUS 2.exe"
    Check "run_steps.ps1 writes work\setup.log (inFAMOUS 2.exe reads that file)" (@(Get-Strings "tools\run_steps.ps1" | Where-Object { $_ -eq "work\setup.log" }).Count -gt 0)
}
# inf2 v0.7.x moves its bar at these first words of update_port.ps1's "== " lines
$parts = @((Get-Ast "tools\update_port.ps1").FindAll({ param($n) $n -is [System.Management.Automation.Language.CommandAst] -and $n.GetCommandName() -eq "Part" }, $true) |
    ForEach-Object { if ($_.CommandElements.Count -gt 1) { [string]$_.CommandElements[1].Value } })
foreach ($w in "looking", "unpacking", "keeping", "putting") { Check "update_port.ps1 still has a part '== $w ...' (inf2 v0.7.x)" (@($parts | Where-Object { $_ -like "$w*" }).Count -gt 0) }
# the next version's updater is only given the job when this exact text is in it
Check "update_port.ps1 holds the text [string]`$From (the hand-over is found by it)" ([IO.File]::ReadAllText((Full "tools\update_port.ps1")).Contains('[string]$From'))

# ---------------------------------------------------------------- 3. files the old programs expect

foreach ($f in "tools\setup_build.ps1", "tools\setup_common.ps1", "tools\setup_checks.ps1", "tools\play.ps1", "tools\setup.ico",
               "tools\after_update.py", "tools\slim_assets.json", "tools\run_steps.ps1", "tools\update_port.ps1", "tools\update_check.ps1",
               "tools\recomplauncher.ps1", "tools\rl_zip\RecompLauncher.cmd", "recomplauncher.json", "setup.sh", "tools\setup.sh",
               "engine\CMakeLists.txt", "base\infamous2-lle\CMakeLists.txt") {
    Check "$f is there" (Has $f)
}
$exe = @(Get-Strings "tools\port_paths.ps1") -join "`n"
foreach ($f in "Infamous2Recomp.exe", "Infamous2Game.dll", "Infamous2Game_v2.dll") { Check "the build's $f keeps its name (Setup.exe, launcher)" ($exe.Contains($f)) }

# every script that the entry scripts load must be in the release too: a release zip holds committed files only
$eap = $ErrorActionPreference; $ErrorActionPreference = "Continue"
$tracked = @(& git -C $root ls-files 2>$null)
$ErrorActionPreference = $eap
$loaded = @{}
foreach ($s in "tools\setup_build.ps1", "tools\update_port.ps1", "tools\run_steps.ps1", "tools\setup.ps1", "tools\play.ps1") {
    foreach ($v in Get-Strings $s) { if ($v -match '^(tools\\)?([A-Za-z0-9_]+\.ps1)$') { $loaded["tools\" + $Matches[2]] = $s } }
}
foreach ($f in @($loaded.Keys | Sort-Object)) {
    Check "$f (named by $($loaded[$f])) is there" (Has $f)
    if ((Has $f) -and $tracked.Count -and $tracked -notcontains $f.Replace('\', '/')) { "note $f is not committed yet: a release made now would not have it" }
}

# ---------------------------------------------------------------- 4. Setup.exe's checks, run for real (a made-up folder)

$tmp = Full "work\tmp\test_old_updaters"
New-Item -ItemType Directory -Force (Join-Path $tmp "PS3_GAME") | Out-Null
try {
    $eap = $ErrorActionPreference; $ErrorActionPreference = "Continue"
    $json = (& (Join-Path $PSHOME "powershell.exe") -NoProfile -NonInteractive -ExecutionPolicy Bypass -File (Full "tools\setup_checks.ps1") -Disc $tmp) -join "`n"
    $ErrorActionPreference = $eap
    $rows = $null
    try { $rows = @(($json.Substring($json.IndexOf('['))) | ConvertFrom-Json | ForEach-Object { $_ }) } catch {}
    Check "setup_checks.ps1 answers with a JSON list of Ok, Name, Detail (Setup.exe)" ([bool]($rows -and $rows.Count -and
        -not @($rows | Where-Object { -not ($_.PSObject.Properties.Name -contains "Ok" -and $_.Name -and $_.PSObject.Properties.Name -contains "Detail") }).Count))
} finally { Remove-Item -LiteralPath $tmp -Recurse -Force -ErrorAction SilentlyContinue }
$fn = @((Get-Ast "tools\setup_common.ps1").FindAll({ param($n) $n -is [System.Management.Automation.Language.FunctionDefinitionAst] -and $n.Name -eq "Get-SetupChecks" }, $true))
$fp = @()
if ($fn.Count) { $fp = @($(if ($fn[0].Parameters) { $fn[0].Parameters } else { $fn[0].Body.ParamBlock.Parameters }) | ForEach-Object { $_.Name.VariablePath.UserPath }) }
Check "setup_common.ps1 has Get-SetupChecks -Disc -Rpcs3 (Setup.exe v0.1.0-v0.4.2 calls it itself)" ($fp -contains "Disc" -and $fp -contains "Rpcs3")
foreach ($n in "Disc key", "License (.rap)") { Check "a check row is still named '$n' (Setup.exe v0.6+ goes by the name)" (@(Get-Strings "tools\setup_common.ps1") -contains $n) }

# ---------------------------------------------------------------- 5. release assets and version lines

$make = "tools\make_release_zip.ps1"
$assign = @((Get-Ast $make).FindAll({ param($n) $n -is [System.Management.Automation.Language.AssignmentStatementAst] -and $n.Left.Extent.Text -eq '$name' }, $true))
if ($assign.Count) {
    foreach ($v in @(@{ Full = $true; P = '^inFAMOUS2-port-v[\d.]+-Windows-full\.zip$'; Who = "update_port.ps1 v0.7.x" },
                     @{ Full = $false; P = '^inFAMOUS2-port-v[\d.]+-Windows-x64\.zip$'; Who = "RecompLauncher" })) {
        $z = & { param($Version, $Full, $expr) Invoke-Expression $expr; "$name.zip" } "9.8.7" $v.Full $assign[0].Extent.Text
        Check "$make names the zip so that $($v.Who) finds it ($z)" ($z -match $v.P)
    }
} else { Check "$make sets `$name" $false "the line that names the zips was not found" }
$linux = [IO.File]::ReadAllText((Full "tools\make_release_zip_linux.py"))
Check "the Linux zip is still named inFAMOUS2-port-v<version>-Linux-x64 (RecompLauncher)" ($linux.Contains('f"inFAMOUS2-port-v{a.version}-Linux-x64"'))
$ms = @(Get-Strings $make)
Check "$make writes port-version.txt's 'SamiEnazi/infamous2-port <commit>' line (every update check)" (@($ms | Where-Object { $_.Contains("SamiEnazi/infamous2-port `$(") }).Count -gt 0)
Check "$make's first line is 'Full zip v..' or 'Release v..' (update_check.ps1)" ($ms -contains "Full zip" -and $ms -contains "Release")
foreach ($f in ".port-files", "port-version.txt") {
    $need = @(Get-Strings "tools\update_port.ps1") -contains $f
    Check "update_port.ps1 v0.7.x's needed file $f is still made" ($need -and $(if ($f -eq ".port-files") { @(Get-Strings "tools\publish_export.ps1") -contains $f } else { $ms -match [regex]::Escape($f) }))
}

# ---------------------------------------------------------------- 6. the public main branch (Setup.exe downloads it)

$px = (Get-Ast "tools\publish_export.ps1").ParamBlock.Parameters
foreach ($n in "ToolkitSha", "PortBaseSha") {
    $p = @($px | Where-Object { $_.Name.VariablePath.UserPath -eq $n })
    Check "publish_export.ps1 still pins $n (Setup.exe v0.4.2 and older stop without it)" ($p.Count -and $p[0].DefaultValue -and $p[0].DefaultValue.Value -match '^[0-9a-f]{40}$')
}
$ps = @(Get-Strings "tools\publish_export.ps1") -join "`n"
foreach ($t in "toolkit", "community/erikomis-infamous2-recomp", ".gitmodules", ".port-files") { Check "publish_export.ps1 still makes '$t'" $ps.Contains($t) }
if ($tracked.Count) {
    # Setup.exe v0.6.x unpacks main with .NET's 260-character limit: main's longest path must not grow (118 in v0.7.2)
    $long = @($tracked | Where-Object { $_ -notmatch '^(PLAN\.md|research/|patches/toolkit/|tools/gun_|tools/amp_|tools/weapons/|tools/blender/)' } | Sort-Object Length -Descending)[0]
    Check "no path in the public files is longer than 118 characters (Setup.exe v0.6.x)" ($long.Length -le 118) "$($long.Length): $long"
}

# ---------------------------------------------------------------- 7. RecompLauncher and Linux

$rl = [IO.File]::ReadAllText((Full "recomplauncher.json")) | ConvertFrom-Json
Check "recomplauncher.json starts RecompLauncher.cmd / setup.sh with --prepare and --play" (
    @($rl.prepare.program) -contains "RecompLauncher.cmd" -and @($rl.prepare.program) -contains "setup.sh" -and
    @($rl.prepare.args)[0] -eq "--prepare" -and @($rl.start.args)[0] -eq "--play")
$rls = @(Get-Strings "tools\recomplauncher.ps1") -join "`n"
foreach ($o in "prepare", "play", "dry-run", "pgo", "no-rpcs3", "game", "rap", "disc-key", "disc") {
    Check "tools\recomplauncher.ps1 knows the option $o" ($rls -match "(?m)(^|-)$([regex]::Escape($o))($|=)" -or
        [IO.File]::ReadAllText((Full "tools\recomplauncher.ps1")).Contains("`"$o`"") -or $rls.Contains("--$o"))
}
$sh = [IO.File]::ReadAllText((Full "setup.sh"))
foreach ($o in "--prepare", "--dry-run", "--play", "--disc", "--game", "--game=*", "--disc=*", "--rap=*", "--disc-key=*") {
    Check "setup.sh takes $o (recomplauncher.json of v0.6.4 and later)" ($sh.Contains($o))
}
$tsh = [IO.File]::ReadAllText((Full "tools\setup.sh"))
foreach ($o in "--disc|--game)", "--rap)", "--disc-key)", "--pgo)", "--no-pgo)") { Check "tools\setup.sh takes $o" ($tsh.Contains($o)) }

# ---------------------------------------------------------------- 8. the launcher for installs an older program made

$setupBuild = @((Get-Ast $build).FindAll({ param($n) $n -is [System.Management.Automation.Language.CommandAst] -and $n.GetCommandName() -eq "Update-PortLauncher" }, $true))
Check "setup_build.ps1 puts inFAMOUS 2.exe into the folder (old updaters cannot)" ($setupBuild.Count -gt 0 -and (Has "tools\launcher.ps1"))
if (Has "tools\launcher.ps1") {
    Check "the engine zip and tools\launcher.ps1 agree on launcher\inFAMOUS 2.exe" (
        (@(Get-Strings "tools\launcher.ps1") -contains "launcher\inFAMOUS 2.exe") -and
        [IO.File]::ReadAllText((Full "tools\make_slim_assets.py")).Contains('"launcher/inFAMOUS 2.exe"'))
}
"note release: pass --launcher to tools\make_slim_assets.py and -Launcher to make_release_zip.ps1 -Full"
if ([IO.File]::ReadAllText((Full "tools\installer\version.h")) -match 'PORT_VERSION_FILE\s+"([\d.]+)"') {
    if ([version]$Matches[1] -le [version]"0.7.0.0") { "note tools\installer\version.h says $($Matches[1]), as in the last releases: an install that has inFAMOUS 2.exe keeps the old one unless this goes up" }
}

""
"$script:bad bad"
if ($script:bad) { exit 1 }
exit 0
