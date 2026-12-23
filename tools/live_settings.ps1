# One run (about 3.5 minutes) that changes the graphics settings while the game plays, as the F2 menu does: during the level's
# load, the quality presets, resolution, dynamic resolution, anti-aliasing, every upscaler, shadows, effects, HD textures and
# full screen, some twice in a row. A picture after each change; tools\live_settings_report.py counts the errors, says what each
# change did and puts all pictures on one sheet. It takes the game lock by itself. The screen is full for about 15 s near the end.
#   tools\live_settings.ps1 -Tag p13i -Build <folder with Infamous2Recomp.exe>
#   -Start "PS3RECOMP_MSAA=2"    settings to start with (MSAA is read at the start only: a run of its own)
#   -HdTex <folder>              a texture pack; without one the switch is still turned on and off
#   -NoLoad                      no changes while the level loads
#   -NoFullScreen                the window stays a window: when somebody is at the PC
#   -Only "fsr3|full_screen"      only the rows whose name matches, one after the other, no changes while the level loads
#   -DryRun                      write the steps, say what would be run, start nothing
#   -ReportOnly                  read the recording that is there again
# Each change is made by the game's own clock (PS3RECOMP_LIVE_TEST, PS3RECOMP_OVERLAY_MENU_AT); the driver waits for the line the
# game writes about it: no line in time = the game stands, and the run ends as a failure.
param(
    [string]$Tag = "live",
    [string]$Build = "",
    [string]$Start = "",
    [string]$HdTex = "",
    [string]$Save = "m07-bertrand",
    [string]$Main = "",                 # the main checkout: its game lock, fast.ps1, saves and recordings
    [string]$Only = "",
    [string]$Cache = "",                # a COPY of a shader cache, never the player's
    [switch]$NoLoad, [switch]$NoFullScreen, [switch]$Priority, [switch]$DryRun, [switch]$ReportOnly
)
if (-not $Main) { $Main = Split-Path -Parent ([string](& git -C $PSScriptRoot rev-parse --path-format=absolute --git-common-dir)).Replace('/', '\') }
if (-not $Cache) { $Cache = Join-Path $Main "wt-proj\pc-next\work\vkc" }
$rec = "live-$Tag"
$recDir = Join-Path $Main "native\recordings\$rec"
$out = Join-Path (Split-Path -Parent $PSScriptRoot) "work\tmp\live\$Tag"
$report = Join-Path $PSScriptRoot "live_settings_report.py"
if ($ReportOnly) { & python $report $recDir; exit $LASTEXITCODE }

# seconds after the first picture; the picture's name; the changes, one a frame ('+' = the very next frame).
# load_*: while the level loads (about 8 to 20 s with a warm cache), no picture. The presets come first: the menu's rows
# do not see what the test switch sets after them. Full screen needs a build with a4dd80f4 (after p13k): before it the test
# switch ran on another thread than the window's, and both would wait for each other.
$rows = @(
    @(9,   "load_1440p",         "PS3RECOMP_RENDER_SCALE=2"),
    @(10.5,"load_twice",         "PS3RECOMP_RENDER_SCALE=1+PS3RECOMP_RENDER_SCALE=1.5"),
    @(12,  "load_drs_shadows",   "PS3_PC_DRS=0+PS3_PC_DRS=1+PS3RECOMP_SHADOW_RES=4"),
    @(13.5,"load_upscaler",      "PS3RECOMP_UPSCALER=fsr3+PS3RECOMP_UPSCALE_MODE=quality"),
    @(16,  "load_back",          "PS3RECOMP_UPSCALE_MODE=off+PS3RECOMP_UPSCALER=auto+PS3RECOMP_SHADOW_RES=2"),
    @(38,  "preset_low",         "quality=low"),
    @(45,  "preset_ultra",       "quality=ultra"),
    @(52,  "preset_twice",       "quality=medium+quality=high"),
    @(60,  "720p",               "PS3RECOMP_RENDER_SCALE=1"),
    @(66,  "4k",                 "PS3RECOMP_RENDER_SCALE=3"),
    @(73,  "1080p_twice",        "PS3RECOMP_RENDER_SCALE=1+PS3RECOMP_RENDER_SCALE=1.5"),
    @(79,  "drs_off",            "PS3_PC_DRS=0"),
    @(85,  "drs_off_on",         "PS3_PC_DRS=1+PS3_PC_DRS=0+PS3_PC_DRS=1"),
    @(92,  "fxaa",               "PS3RECOMP_AA=fxaa"),
    @(98,  "smaa_temporal",      "PS3RECOMP_AA=smaat"),
    @(104, "aa_off_smaa",        "PS3RECOMP_AA=off+PS3RECOMP_AA=smaa"),
    @(110, "fsr3_quality",       "PS3RECOMP_UPSCALER=fsr3+PS3RECOMP_UPSCALE_MODE=quality"),
    @(117, "fsr3_performance",   "PS3RECOMP_UPSCALE_MODE=performance"),
    @(123, "dlss_performance",   "PS3RECOMP_UPSCALER=dlss"),
    @(130, "dlss_native",        "PS3RECOMP_UPSCALE_MODE=100"),
    @(136, "fsr1_balanced",      "PS3RECOMP_UPSCALER=fsr1+PS3RECOMP_UPSCALE_MODE=balanced"),
    @(142, "dlss_no_drs",        "PS3_PC_DRS=0+PS3RECOMP_UPSCALER=dlss"),
    @(149, "fsr3_drs_twice",     "PS3RECOMP_UPSCALER=fsr3+PS3_PC_DRS=1+PS3RECOMP_UPSCALE_MODE=off+PS3RECOMP_UPSCALE_MODE=quality"),
    @(156, "upscaler_off",       "PS3RECOMP_UPSCALE_MODE=off+PS3RECOMP_UPSCALER=auto"),
    @(162, "shadows_4096",       "PS3RECOMP_SHADOW_RES=4+PS3RECOMP_SOFT_SHADOWS=0"),
    @(168, "shadows_1024",       "PS3RECOMP_SHADOW_RES=1+PS3RECOMP_SHADOW_RES=2+PS3RECOMP_SHADOW_RES=1"),
    @(174, "effects_low",        "PS3RECOMP_FX_RES=1+PS3RECOMP_SSAO=0"),
    @(180, "effects_full",       "PS3RECOMP_FX_RES=full+PS3RECOMP_SSAO=2+PS3RECOMP_SHADOW_RES=2+PS3RECOMP_SOFT_SHADOWS=2"),
    @(186, "hdtex_on",           "PS3_HDTEX=1"),
    @(193, "hdtex_off_on_off",   "PS3_HDTEX=0+PS3_HDTEX=1+PS3_HDTEX=0"),
    @(200, "full_screen",        "PS3RECOMP_VK_FULLSCREEN=1"),
    @(207, "full_screen_1440p",  "PS3RECOMP_RENDER_SCALE=2"),
    @(214, "window_1080p",       "PS3RECOMP_VK_FULLSCREEN=0+PS3RECOMP_RENDER_SCALE=1.5")
)
$clips = "fsr3|dlss|fsr1|upscaler_off|smaa|full_screen|window"      # 4 frames in a row (0.4 s each) after these: does the picture shake?
if ($Only) { $NoLoad = $true; $at = 38; $rows = @($rows | Where-Object { $_[1] -notlike "load_*" -and $_[1] -match $Only } | ForEach-Object { , @($at, $_[1], $_[2]); $at += 8 }) }
if (-not $rows.Count) { throw "-Only '$Only': no such row" }
$ci = [Globalization.CultureInfo]::InvariantCulture
$live = @(); $menu = @(); $steps = @("# made by tools\live_settings.ps1", "#! seconds 330", "#! worldmark 30"); $play = @(); $n = 0
foreach ($r in $rows) {
    $t = [double]$r[0]; $loading = $r[1] -like "load_*"
    if (($loading -and $NoLoad) -or ($NoFullScreen -and $r[1] -like "full_screen*")) { continue }
    $changes = $r[2] -split '\+'; $i = 0
    foreach ($c in $changes) {
        if ($c -like "quality=*") { $menu += ($t + 0.5 * $i).ToString($ci) + ":" + $c; $seen = "\[overlay\] quality preset: " + $c.Substring(8) }
        else { $live += $t.ToString($ci) + ":" + $c; $seen = "\[live\] test: .* " + [regex]::Escape($c) + " \(" }
        $play += "wait $seen " + $(if ($play.Count) { 40 } else { 260 })
        $i++
    }
    if ($changes[0] -like "quality=*") { $menu += ($t + 1.5).ToString($ci) + ":close" }   # the script opens the menu for a preset
    if (-not $loading) { $n++; $play += "sleep 3"; $play += ("shot {0:D2}_{1}" -f $n, $r[1]); if ($r[1] -match $clips) { $play += ("clip {0:D2}_{1} 4 40" -f $n, $r[1]) } }
    elseif ($r[1] -eq "load_back") { $play += "anchorfile 260", "sleep 2", "shot 00_start" }
}
if ($NoLoad) { $play = @("anchorfile 260", "sleep 2", "shot 00_start") + $play }
$steps += $play + @("sleep 2", "close")
New-Item -ItemType Directory -Force $out | Out-Null
$out = (Resolve-Path $out).Path
$file = Join-Path $out "live_settings.steps"
[System.IO.File]::WriteAllLines($file, [string[]]$steps)

$x = @(("PS3RECOMP_LIVE_TEST=" + ($live -join '|')), ("PS3RECOMP_OVERLAY_MENU_AT=" + ($menu -join ',')), "PS3RECOMP_VK_WINDOW_SIZE=1600x900",
       "PS3_PC_DRS=1", "PS3RECOMP_RENDER_SCALE=1.5", "PS3RECOMP_AA=smaa")
if ($HdTex) { $x += "PS3_HDTEX_DIR=" + (Resolve-Path $HdTex).Path }
if ($Start) { $x += $Start }
foreach ($v in $x) { if ($v -notmatch '^\w+=' -or $v -match '[\s;]') { throw "not one variable: $v" } }      # fast.ps1 cuts them apart at ";"
$menuLen = ($menu -join ',').Length; if ($menuLen -gt 500 -or $menu.Count -gt 16) { throw "the menu's script is too long ($menuLen, $($menu.Count) entries): the game reads 511 characters, 16 entries" }
$exe = if ($Build) { Join-Path (Resolve-Path $Build).Path "Infamous2Recomp.exe" } else { "" }
$from = "$Main\work\saves\$Save\gamedata"
# The game never sets a display mode (its full screen is a window the size of the desktop), and its settings go to the recording's
# own settings.ini. All the same, before the lock is given away: no game of this run is left, the display is what it was.
function Get-Display {
    $v = @(Get-CimInstance Win32_VideoController -ErrorAction SilentlyContinue | Where-Object { $_.CurrentHorizontalResolution })
    ($v | ForEach-Object { "{0}x{1} {2} Hz" -f $_.CurrentHorizontalResolution, $_.CurrentVerticalResolution, $_.CurrentRefreshRate }) -join ', '
}
function Restore-Display([string]$was, [datetime]$began) {
    foreach ($p in @(Get-Process Infamous2Recomp -ErrorAction SilentlyContinue)) {
        if ($p.Path -eq $exe -and $p.StartTime -ge $began) { "a game of this run was still there: ended"; $p.Kill(); [void]$p.WaitForExit(10000) }
    }
    $now = Get-Display
    if ($was -and $now -and $was -ne $now) {
        Add-Type -Namespace '' -Name LiveDisp -MemberDefinition '[DllImport("user32.dll")] public static extern int ChangeDisplaySettingsW(System.IntPtr mode, uint flags);'
        [void][LiveDisp]::ChangeDisplaySettingsW([IntPtr]::Zero, 0)      # back to the desktop's saved mode
        Start-Sleep -Seconds 2
        "the display was $was, became $now, is $(Get-Display) again"
    } else { "display: $now, as before" }
}
$cmd = "`$was = Get-Display; `$began = Get-Date; try { & '$Main\tools\fast.ps1' -Tag '$rec' -Exe '$exe' -Steps '$file' -SaveFrom '$from' -Extra '$($x -join ';')' -NoPictureCheck *>&1 | Out-File -Encoding utf8 '$out\run.out' } finally { Restore-Display `$was `$began }"
if ($DryRun) { "steps: $file ($($steps.Count) lines, $n pictures after a change)"; "shader cache: $Cache"; $cmd; exit 0 }
if (-not $exe -or -not (Test-Path $exe)) { throw "-Build: no Infamous2Recomp.exe in '$Build'" }
if (-not (Test-Path $from)) { throw "no save $from" }
if (-not (Test-Path $Cache)) { throw "-Cache: no folder $Cache (a copy of a shader cache; never the player's)" }
$own = @((Join-Path $env:LOCALAPPDATA "ps3recomp"), (Join-Path $Main "work\shader_cache"))
foreach ($o in $own) { if ((Resolve-Path $Cache).Path.StartsWith($o, [StringComparison]::OrdinalIgnoreCase)) { throw "-Cache is the player's own shader cache: give a copy" } }
$env:PS3RECOMP_VK_SHADER_CACHE = (Resolve-Path $Cache).Path
Remove-Item env:PS3_PC_RENDER -ErrorAction SilentlyContinue
Remove-Item "$recDir\driver.tsv", "$recDir\run.json", "$recDir\stderr_live.tsv", "$recDir\shot_*.png", "$recDir\clip_*.png" -ErrorAction SilentlyContinue   # an older run is not read as this one
& "$Main\tools\with_game_lock.ps1" -Who $rec -Cmd $cmd -Priority:$Priority
& python $report $recDir --steps $file
exit $LASTEXITCODE
