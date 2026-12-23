# The install window ("Install inFAMOUS 2.cmd" of the full zip, and Setup.cmd): the player picks the game (folder, .iso
# or .pkg), presses Install, watches, presses Play. Everything it does is in plain scripts in this folder; the work
# itself is tools\setup_build.ps1 (an update: tools\update_port.ps1, which runs it). Nothing is installed in Windows, no
# administrator rights are asked for, and no program of the port's own runs before the player presses Play, except the
# bundled Python and clang that the build needs.
#   tools\setup.ps1 [-Game <folder | .iso | .pkg>] [-Rpcs3 <RPCS3 folder>]
#   tools\setup.ps1 -Update [-To <version>] [-Note <a line to show>] [-Rpcs3 <folder>]   (F2 > Update: update_check.ps1)
param([string]$Game = "", [string]$Rpcs3 = "", [switch]$Update, [string]$To = "", [string]$Note = "")
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
. (Join-Path $PSScriptRoot "setup_common.ps1")
. (Join-Path $PSScriptRoot "port_paths.ps1")
. (Join-Path $PSScriptRoot "sony_links.ps1")
Add-Type -AssemblyName System.Windows.Forms, System.Drawing
[System.Windows.Forms.Application]::EnableVisualStyles()

$logPath = Join-Path $root "work\setup.log"
$errPath = Join-Path $root "work\setup-errors.log"
$bld = Join-Path $root "work\port\build"
$ps = Join-Path $PSHOME "powershell.exe"
$script:proc = $null; $script:src = $null; $script:links = @(); $script:blocked = $true; $script:frac = 0.0
$W = 720

# a command-line argument quoted the way Windows splits them again
function ConvertTo-Arg([string]$s) {
    if ($s.Length -and $s.IndexOfAny([char[]]" `t`"") -lt 0) { return $s }
    $b = New-Object System.Text.StringBuilder('"'); $bs = 0
    foreach ($ch in $s.ToCharArray()) {
        if ($ch -eq '\') { $bs++; continue }
        if ($ch -eq '"') { [void]$b.Append('\', $bs * 2 + 1).Append('"'); $bs = 0; continue }
        [void]$b.Append('\', $bs).Append($ch); $bs = 0
    }
    [void]$b.Append('\', $bs * 2).Append('"')
    $b.ToString()
}
function Show-Box([string]$Text, [string]$Buttons = "OK", [string]$Icon = "Information") { [System.Windows.Forms.MessageBox]::Show($f, $Text, "inFAMOUS 2 PC port", $Buttons, $Icon) }

# ---------------------------------------------------------------- the window: rows from top to bottom

$f = New-Object System.Windows.Forms.Form
$f.Text = if ($Update) { "inFAMOUS 2 PC port - Update" } else { "inFAMOUS 2 PC port - Install" }
$f.Font = New-Object System.Drawing.Font("Segoe UI", 9)
$f.FormBorderStyle = "FixedSingle"; $f.MaximizeBox = $false; $f.AutoSize = $true; $f.AutoSizeMode = "GrowAndShrink"; $f.StartPosition = "CenterScreen"
$ico = Join-Path $PSScriptRoot "setup.ico"
if (Test-Path -LiteralPath $ico) { $f.Icon = New-Object System.Drawing.Icon $ico }
$flow = New-Object System.Windows.Forms.FlowLayoutPanel
$flow.FlowDirection = "TopDown"; $flow.WrapContents = $false; $flow.AutoSize = $true; $flow.AutoSizeMode = "GrowAndShrink"
$flow.Padding = New-Object System.Windows.Forms.Padding(12, 10, 12, 12)
$f.Controls.Add($flow)

function New-Row([int]$H) {
    $p = New-Object System.Windows.Forms.Panel
    $p.Size = New-Object System.Drawing.Size($W, $H); $p.Margin = New-Object System.Windows.Forms.Padding(0, 0, 0, 6)
    $flow.Controls.Add($p); $p
}
function Add-Label($Row, [string]$Text, [int]$X, [int]$Y, [int]$Wd, [int]$H, [switch]$Bold) {
    $l = New-Object System.Windows.Forms.Label
    $l.Text = $Text; $l.UseMnemonic = $false; $l.SetBounds($X, $Y, $Wd, $H)
    if ($Bold) { $l.Font = New-Object System.Drawing.Font("Segoe UI Semibold", 10) }
    $Row.Controls.Add($l); $l
}
function Add-Button($Row, [string]$Text, [int]$X, [int]$Y, [int]$Wd, [scriptblock]$OnClick) {
    $b = New-Object System.Windows.Forms.Button
    $b.Text = $Text; $b.SetBounds($X, $Y, $Wd, 27); $b.Add_Click($OnClick)
    $Row.Controls.Add($b); $b
}
function Add-Text($Row, [int]$Y, [int]$Wd, [string]$Name) {
    $t = New-Object System.Windows.Forms.TextBox
    $t.SetBounds(0, $Y, $Wd, 24); $t.AccessibleName = $Name
    $Row.Controls.Add($t); $t
}
function Select-Folder([string]$What, [string]$From) {
    $d = New-Object System.Windows.Forms.FolderBrowserDialog
    $d.Description = $What; if ($From -and (Test-Path -LiteralPath $From -PathType Container)) { $d.SelectedPath = $From }
    if ($d.ShowDialog($f) -eq "OK") { $d.SelectedPath } else { "" }
}
function Select-File([string]$What, [string]$Filter) {
    $d = New-Object System.Windows.Forms.OpenFileDialog
    $d.Title = $What; $d.Filter = $Filter
    if ($d.ShowDialog($f) -eq "OK") { $d.FileName } else { "" }
}

$r = New-Row $(if ($Update) { 62 } else { 78 })
$h = Add-Label $r $(if ($Update) { "Updating inFAMOUS 2$(if ($To) { " to $To" })" } else { "inFAMOUS 2 on your PC" }) 0 0 $W 28
$h.Font = New-Object System.Drawing.Font("Segoe UI Semibold", 14)
[void](Add-Label $r $(if ($Update) { "Your saves, settings, controls and mods stay. A copy of your saves is made first. This takes a few minutes; the window shows how far it is." }
                      else { "You need your own copy of inFAMOUS 2. This makes the PC version from it, in this folder ($root). Your copy is not changed, and nothing is installed in Windows. Setup still downloads one small file from the port's GitHub page (ps3tool.py, which unpacks your game's files), and Sony's update and firmware from Sony." }) 0 28 $W 50)

if ($Note) { $noteRow = New-Row 36; $nl = Add-Label $noteRow $Note 0 0 $W 36; $nl.ForeColor = [System.Drawing.Color]::DarkGoldenrod }

# 1. the game
$gameRow = New-Row 74
[void](Add-Label $gameRow "1. Choose your game" 0 0 $W 20 -Bold)
$tGame = Add-Text $gameRow 23 464 "Your game"
$bFolder = Add-Button $gameRow "Game folder..." 472 21 110 { $p = Select-Folder "Your game: the folder that holds PS3_GAME (from the disc), or the PSN version's folder (it holds PARAM.SFO and USRDIR)" $tGame.Text; if ($p) { $tGame.Text = $p; Update-Checks } }
$bFile = Add-Button $gameRow ".iso or .pkg file..." 588 21 132 { $p = Select-File "Your game: a disc image (.iso) or the PSN version's package (.pkg)" "inFAMOUS 2 (*.iso;*.pkg)|*.iso;*.pkg|All files|*.*"; if ($p) { $tGame.Text = $p; Update-Checks } }
$lGame = Add-Label $gameRow "" 0 52 $W 20

# the key or license file: shown only for a game that needs one
$keyRow = New-Row 68
$lKey = Add-Label $keyRow "" 0 0 $W 34
$tKey = Add-Text $keyRow 38 600 "Key or license file"
$bKey = Add-Button $keyRow "Choose file..." 608 36 112 { $p = Select-File "The file that unlocks your copy" "Disc key or license (*.dkey;*.ird;*.rap)|*.dkey;*.ird;*.rap|All files|*.*"; if ($p) { $tKey.Text = $p; Update-Checks } }

# 2. options
$optRow = New-Row 46
$cSony = New-Object System.Windows.Forms.CheckBox
$cSony.Text = "I'll download Sony's files myself (otherwise Setup gets them from Sony's servers)"; $cSony.SetBounds(0, 0, $W, 22)
$cRp = New-Object System.Windows.Forms.CheckBox
$cRp.Text = "I have RPCS3 (optional: Sony's files, licenses and DLC are copied from it when it has them)"; $cRp.SetBounds(0, 23, $W, 22)
$optRow.Controls.Add($cSony); $optRow.Controls.Add($cRp)

$rpRow = New-Row 28
$tRp = Add-Text $rpRow 2 600 "RPCS3 folder"
[void](Add-Button $rpRow "RPCS3 folder..." 608 0 112 { $p = Select-Folder "The RPCS3 folder: the one that holds rpcs3.exe" $tRp.Text; if ($p) { $tRp.Text = $p; Update-Checks } })

$sonyRow = New-Row 172
$lSony = Add-Label $sonyRow "" 0 0 $W 34
$lvSony = New-Object System.Windows.Forms.ListView
$lvSony.SetBounds(0, 36, $W, 102); $lvSony.View = "Details"; $lvSony.FullRowSelect = $true; $lvSony.HeaderStyle = "Nonclickable"; $lvSony.HideSelection = $false
[void]$lvSony.Columns.Add("File", 150); [void]$lvSony.Columns.Add("Size", 60); [void]$lvSony.Columns.Add("In the folder?", 95); [void]$lvSony.Columns.Add("Link (Sony's server)", 390)
$sonyRow.Controls.Add($lvSony)
[void](Add-Button $sonyRow "Download selected in browser" 0 143 190 {
    if (-not $lvSony.SelectedItems.Count) { [void](Show-Box "Choose a file in the list first."); return }
    foreach ($i in $lvSony.SelectedItems) { Start-Process $i.Tag.Url }
})
[void](Add-Button $sonyRow "Copy all links" 198 143 110 { if ($script:links.Count) { [System.Windows.Forms.Clipboard]::SetText((($script:links | ForEach-Object { $_.Url }) -join "`r`n")) } })
[void](Add-Button $sonyRow "Open the folder for them" 316 143 170 { $d = Get-SonyOwnDir; New-Item -ItemType Directory -Force $d | Out-Null; Start-Process explorer.exe (ConvertTo-Arg $d) })
[void](Add-Button $sonyRow "Check again" 494 143 100 { Update-Checks })

# 3. the checks and the work
$list = New-Object System.Windows.Forms.ListView
$listRow = New-Row 150
$list.SetBounds(0, 0, $W, 150); $list.View = "Details"; $list.FullRowSelect = $true; $list.HeaderStyle = "Nonclickable"; $list.ShowItemToolTips = $true
[void]$list.Columns.Add("", 62); [void]$list.Columns.Add("Check", 150); [void]$list.Columns.Add("", 484)
$listRow.Controls.Add($list)

$goRow = New-Row 34
$bGo = Add-Button $goRow $(if ($Update) { "Update" } else { "Install" }) 0 0 150 {
    # while the shaders are made the install is complete already: this button leaves the rest of them to the game
    if ($script:shaders -ge 0) { try { [IO.File]::WriteAllText((Join-Path $root "work\skip-shaders"), "") } catch {} } else { Start-Work }
}
$script:shaders = -1
$bGo.Height = 32; $bGo.Font = New-Object System.Drawing.Font("Segoe UI Semibold", 10)
$bPlay = Add-Button $goRow "Play" 158 0 110 {
    Start-Process $ps -ArgumentList "-NoProfile -ExecutionPolicy Bypass -File $(ConvertTo-Arg (Join-Path $PSScriptRoot 'play.ps1'))" -WorkingDirectory $root -WindowStyle Minimized
    $f.Close()
}
$bPlay.Height = 32; $bPlay.Font = $bGo.Font
$bLog = Add-Button $goRow "Open the log" 610 0 110 { if (Test-Path -LiteralPath $logPath) { Start-Process notepad.exe (ConvertTo-Arg $logPath) } }
$bLog.Height = 32
$barRow = New-Row 14
$bar = New-Object System.Windows.Forms.ProgressBar
$bar.SetBounds(0, 0, $W, 14); $bar.Maximum = 1000; $barRow.Controls.Add($bar)
$stRow = New-Row 66
$status = Add-Label $stRow "" 0 0 $W 66
$logRow = New-Row 110
$log = New-Object System.Windows.Forms.TextBox
$log.SetBounds(0, 0, $W, 110); $log.Multiline = $true; $log.ReadOnly = $true; $log.ScrollBars = "Vertical"; $log.Font = New-Object System.Drawing.Font("Consolas", 8.25)
$logRow.Controls.Add($log)

# ---------------------------------------------------------------- what the player chose

function Test-Busy { [bool]($script:proc -and -not $script:proc.HasExited) }
function Test-Built { -not @(Get-MissingGameFiles $bld).Count -and (Get-OwnCopy $root) -eq "whole" }
function Set-KeyNeed([string]$Kind, [string]$Id) {   # "key", "rap" or "" (not needed)
    $keyRow.Visible = [bool]$Kind
    if ($Kind -eq "key") { $lKey.Text = "This disc image is encrypted. If Setup can't find its key in the image or next to it, choose the key file here (.dkey or .ird, made when the disc was dumped)." }
    elseif ($Kind -eq "rap") { $lKey.Text = "The digital (PSN) version is unlocked with your own license for it: choose your $(if ($Id) { "$Id.rap" } else { '.rap' }) file (the one your PS3 or RPCS3 uses for this game)." }
}
function Get-KeyArgs {
    $k = $tKey.Text.Trim()
    if (-not $keyRow.Visible -or -not $k) { return @{ DiscKey = ""; Rap = "" } }
    if ($k -like "*.rap") { @{ DiscKey = ""; Rap = $k } } else { @{ DiscKey = $k; Rap = "" } }
}
function Get-Rpcs3Pick { if ($cRp.Checked) { $tRp.Text.Trim() } else { "" } }

function Update-Sony {
    $sonyRow.Visible = $cSony.Checked -and -not $Update
    $lvSony.Items.Clear(); $script:links = @()
    $title = if ($script:src) { [string]$script:src.Title } else { "" }
    $all = @(Get-SonyLinks $title)
    $script:links = if ($title -like "BC*") { $all } else { @($all[0]) }
    foreach ($l in $script:links) {
        $have = Get-SonyOwnFile $l
        $i = New-Object System.Windows.Forms.ListViewItem($l.What)
        [void]$i.SubItems.Add(("{0:N0} MB" -f ($l.Size / 1MB))); [void]$i.SubItems.Add($(if ($have) { "yes" } else { "not yet" })); [void]$i.SubItems.Add($l.Url)
        $i.Tag = $l; $i.ForeColor = if ($have) { [System.Drawing.Color]::DarkGreen } else { [System.Drawing.SystemColors]::WindowText }
        [void]$lvSony.Items.Add($i)
    }
    $lSony.Text = if ($title -like "BC*") { "Sony's files for your disc ($title). Download them, put them in the folder 'Sony files' without unpacking them, then press Install. Setup checks each one, and leaves your files there." }
                  elseif ($title -like "NP*") { "The digital version needs only Sony's PS3 firmware. Download it, put it in the folder 'Sony files' without unpacking it, then press Install." }
                  else { "Choose your game first: the update links depend on your disc. The firmware is the same for every version." }
}

function Update-Checks {
    if (Test-Busy) { return }
    $f.UseWaitCursor = $true; $status.Text = "Checking..."; $f.Refresh()
    try {
        $g = $tGame.Text.Trim().Trim('"'); $rp = Get-Rpcs3Pick; $k = Get-KeyArgs
        $script:src = if ($g) { Get-GameSource $g $rp } else { $null }
        if ($script:src) {
            $psn = $script:src.Title -like "NP*"
            if (-not $keyRow.Visible) { if ($script:src.Kind -eq "iso" -and $script:src.Encrypted) { Set-KeyNeed "key" "" } }
            elseif (-not $psn -and -not $script:src.Encrypted) { Set-KeyNeed "" "" }
        }
        $list.BeginUpdate(); $list.Items.Clear()
        $script:blocked = -not $g
        if ($g) {
            $rows = Get-SetupChecks -Disc $g -Rpcs3 $rp -DiscKey $k.DiscKey -Rap $k.Rap
            foreach ($w in $rows) {
                $it = New-Object System.Windows.Forms.ListViewItem($(if ($w.Ok -eq $true) { "OK" } elseif ($w.Ok -eq $false) { "PROBLEM" } else { "note" }))
                [void]$it.SubItems.Add($w.Name); [void]$it.SubItems.Add([string]$w.Detail); $it.ToolTipText = [string]$w.Detail
                $it.ForeColor = if ($w.Ok -eq $true) { [System.Drawing.Color]::DarkGreen } elseif ($w.Ok -eq $false) { [System.Drawing.Color]::Firebrick } else { [System.Drawing.SystemColors]::GrayText }
                if ($w.Ok -eq $false) { [void]$list.Items.Insert(0, $it); $script:blocked = $true } else { [void]$list.Items.Add($it) }
                if ($w.Ok -eq $false -and $w.Name -eq "License (.rap)") { Set-KeyNeed "rap" ([string]$script:src.ContentId) }
            }
            $pb = @($rows | Where-Object { $_.Ok -eq $false })[0]
            $gr = @($rows | Where-Object { $_.Name -like "Game folder" -or $_.Name -like "Game disc*" -or $_.Name -like "Game package*" })[0]
            $lGame.Text = if ($gr) { [string]$gr.Detail } else { "" }
            $script:takes = [string]@($rows | Where-Object { $_.Name -eq "Time" })[0].Detail
            $lGame.ForeColor = if ($gr -and $gr.Ok -eq $false) { [System.Drawing.Color]::Firebrick } else { [System.Drawing.Color]::DarkGreen }
        } else { $lGame.Text = "The disc's files (the folder with PS3_GAME), a disc image, or the PSN version."; $lGame.ForeColor = [System.Drawing.SystemColors]::GrayText }
        Update-Sony
        $status.Text = if (-not $g) { "Choose your game to start." }
                       elseif ($script:blocked) { "$($pb.Name): $($pb.Detail)" }
                       elseif (Test-Built) { "The game is built. Press Play, or Install to build it again." }
                       else { "Ready. Press Install: it takes $(if ($script:takes) { $script:takes } else { 'about 5 to 30 minutes' }). You can use your PC meanwhile." }
    } catch { $script:blocked = $true; $status.Text = "The checks did not work: $($_.Exception.Message)" }
    finally { $list.EndUpdate(); $f.UseWaitCursor = $false; Update-Buttons }
}
function Update-Buttons {
    $busy = Test-Busy
    $bGo.Enabled = ($busy -and $script:shaders -ge 0) -or (-not $busy -and ($Update -or -not $script:blocked))
    $bPlay.Enabled = -not $busy -and (Test-Built)
    $bLog.Enabled = Test-Path -LiteralPath $logPath
    foreach ($c in $gameRow, $keyRow, $optRow, $rpRow, $sonyRow) { $c.Enabled = -not $busy }
}

# ---------------------------------------------------------------- the work, in its own process; its lines are the log

# how much of the whole each step of setup_build.ps1 is, in percent, and the copy that goes on beside them
$Weight = @(0, 1, 8, 17, 1, 0, 0, 0, 69, 2, 2)
$CopyShare = 0.25; $ShaderShare = 0.05
# where in the long step 8 each of its parts begins ("[ppu]" ...), and how much of it that part is, in percent
$Part = @{ inputs = 0, 1; port = 1, 1; firmware = 2, 5; ppu = 7, 13; spu = 20, 2; jobs = 22, 14; compile = 36, 64 }

function Start-Work {
    if (-not $Update) {
        if ($cSony.Checked) {
            $miss = @($script:links | Where-Object { -not (Get-SonyOwnFile $_) })
            $need = @($list.Items | Where-Object { $_.SubItems[1].Text -in "PS3 firmware files", "Game update 1.04" -and $_.Text -eq "note" })
            if ($miss.Count -and $need.Count) {
                $t = "Not in the folder 'Sony files' yet:`n`n$(($miss | ForEach-Object { '  ' + $_.What + '  (' + $_.Name + ')' }) -join "`n")`n`nShould Setup download what is missing from Sony's servers?`n(No: go back, and put the files there first.)"
                if ((Show-Box $t "YesNo" "Question") -ne "Yes") { Update-Checks; return }
            }
        }
        $a = @("-NoProfile", "-ExecutionPolicy", "Bypass", "-File", (Join-Path $PSScriptRoot "setup_build.ps1"), "-Source", $tGame.Text.Trim().Trim('"'), "-Cleanup")
        $k = Get-KeyArgs
        if ($k.DiscKey) { $a += @("-DiscKey", $k.DiscKey) }
        if ($k.Rap) { $a += @("-Rap", $k.Rap) }
    } else { $a = @("-NoProfile", "-ExecutionPolicy", "Bypass", "-File", (Join-Path $PSScriptRoot "update_port.ps1")) }
    $rp = Get-Rpcs3Pick
    if ($rp) { $a += @("-Rpcs3", $rp) }
    New-Item -ItemType Directory -Force (Split-Path $logPath) | Out-Null
    $env:PORT_SETUP_LOG = "work\setup.log"
    $bGo.Text = if ($Update) { "Update" } else { "Install" }
    $script:frac = 0.0; $bar.Value = 0; $log.Text = ""; $status.ForeColor = [System.Drawing.SystemColors]::ControlText
    $status.Text = if ($Update) { "Updating..." } else { "Installing..." }
    $script:proc = Start-Process $ps -ArgumentList (($a | ForEach-Object { ConvertTo-Arg $_ }) -join " ") -WorkingDirectory $root -NoNewWindow -PassThru -RedirectStandardOutput $logPath -RedirectStandardError $errPath
    [void]$script:proc.Handle   # (kept open: ExitCode is empty without it)
    Update-Buttons
    $timer.Start()
}

function Read-Log {
    try {
        $fs = [IO.File]::Open($logPath, "Open", "Read", "ReadWrite")
        try { $sr = New-Object IO.StreamReader($fs, [Text.Encoding]::UTF8); $sr.ReadToEnd() -split "`r?`n" | Where-Object { $_.Trim() } } finally { $fs.Close() }
    } catch { @() }
}
function Show-Progress($Lines) {
    $step = 0; $name = ""; $p = 0; $what = ""; $copy = -1; $sh = -1; $in = 0, 100
    foreach ($l in $Lines) {
        if ($l -match '^== \[(\d+)/(\d+)\] (.+?)(\s+\(\d+ min so far\))?$') { $step = [int]$Matches[1]; $name = $Matches[3]; $p = 0; $what = ""; $in = 0, 100 }
        elseif ($step -eq 8 -and $l -match '^\s*\[([a-z]+)\]$' -and $Part[$Matches[1]]) { $in = $Part[$Matches[1]]; $p = 0 }
        elseif ($l -match '^== (?!FAILED|done)(.+)$') { $name = $Matches[1]; $p = 0; $what = "" }
        elseif ($l -match '^\s*progress:\s*(\d+)%\s*(.*)$') { $p = [int]$Matches[1]; $what = $Matches[2] }
        elseif ($l -match '^\s*copy:\s*(\d+)%') { $copy = [int]$Matches[1] }
        elseif ($l -match '^\s*shaders:\s*(\d+)%\s*(.*)$') { $sh = [int]$Matches[1]; $name = "preparing the game's shaders, so you don't wait for them in the game"; $what = $Matches[2]; $p = $sh }
        elseif ($l -match '^\s*shaders:') { $sh = -1 }
    }
    $first = if ($Update) { 15 } else { 0 }
    if (-not $step) { $x = $first * $p / 100 }
    else {
        $done = 0; for ($i = 1; $i -lt $step -and $i -lt $Weight.Count; $i++) { $done += $Weight[$i] }
        $x = $first + (100 - $first) * ($done + $(if ($step -lt $Weight.Count) { $Weight[$step] * ($in[0] + $in[1] * $p / 100) / 100 } else { 0 })) / 100
    }
    if ($copy -ge 0) { $x = (1 - $CopyShare) * $x + $CopyShare * $copy }
    $x = if ($sh -ge 0) { 100 - $ShaderShare * (100 - $sh) } else { (1 - $ShaderShare) * $x }
    if ($sh -ne $script:shaders) {
        if (($sh -ge 0) -ne ($script:shaders -ge 0)) { $bGo.Text = if ($sh -ge 0) { "Skip" } elseif ($Update) { "Update" } else { "Install" } }
        $script:shaders = $sh; Update-Buttons
    }
    $script:frac = [Math]::Max($script:frac, $x)
    $bar.Value = [int][Math]::Min(1000, 10 * $script:frac)
    if ($name) { $status.Text = "$([int]$script:frac)%  $(if ($step) { "Step $step of 10: " })$name$(if ($what) { "`n$what ($p%)" })$(if ($copy -ge 0 -and $copy -lt 100) { "`nAt the same time: your game's files into this folder ($copy%)" })" }
}

$timer = New-Object System.Windows.Forms.Timer
$timer.Interval = 1000
$timer.Add_Tick({
    $over = $script:proc.HasExited
    $lines = @(Read-Log)
    if ($lines.Count) {
        $t = ($lines | Select-Object -Last 60) -join "`r`n"
        if ($t -ne $log.Text) { $log.Text = $t; $log.SelectionStart = $t.Length; $log.ScrollToCaret() }
        Show-Progress $lines
    }
    if (-not $over) { return }
    $timer.Stop(); if ($script:shaders -ge 0) { $script:shaders = -1; $bGo.Text = if ($Update) { "Update" } else { "Install" } }
    $why = @($lines | Where-Object { $_ -like "== FAILED:*" } | Select-Object -Last 1) -replace '^== FAILED:\s*', ''
    if ($script:proc.ExitCode -eq 0 -and (Test-Built)) {
        $bar.Value = 1000
        Update-Buttons
        $status.Text = "Done. Press Play$(if (-not $Update) { ", or use the shortcut on your desktop" })."
        $status.ForeColor = [System.Drawing.Color]::DarkGreen
        $bPlay.Focus() | Out-Null
        return
    }
    $status.ForeColor = [System.Drawing.Color]::Firebrick
    $bGo.Text = "Try again"
    $need = @($lines | Where-Object { $_ -match '^\s*needs: (disc-key|rap)' } | Select-Object -Last 1)
    if ($need -match 'needs: disc-key') { Set-KeyNeed "key" "" }
    elseif ($need -match 'needs: rap\s*(\S*)') { Set-KeyNeed "rap" $Matches[1] }
    Update-Buttons
    if (-not $why) { $why = try { ((Get-Content -LiteralPath $errPath -Tail 3) -join " ").Trim() } catch { "" } }
    $status.Text = if ($need) { $lKey.Text } elseif ($why) { "It stopped: $why" } else { "It stopped before it was done. See the log." }
    if ($why -like "antivirus:*") { [void](Show-Box (Get-MissingGameHelp $root @(Get-MissingGameFiles $bld)) "OK" "Warning") }
    elseif ($need) { [void](Show-Box $lKey.Text "OK" "Information") }
    else { [void](Show-Box "It stopped:`n`n$why`n`nWhat was done so far is kept: press Try again to go on.$(if ($Update) { ' The game you had still works.' })" "OK" "Warning") }
})

$cSony.Add_CheckedChanged({ Update-Sony })
$cRp.Add_CheckedChanged({ $rpRow.Visible = $cRp.Checked; if ($tRp.Text) { Update-Checks } })
$tGame.Add_Leave({ if (-not $script:src -or $script:lastGame -ne $tGame.Text) { $script:lastGame = $tGame.Text; Update-Checks } })
$f.Add_Activated({ if ($cSony.Checked -and -not (Test-Busy) -and -not $Update) { Update-Sony } })
$f.Add_FormClosing({
    if (-not (Test-Busy)) { return }
    $ask = if ($script:shaders -ge 0) { "Your game is ready. Only its shaders are still being prepared. Stop that?`n`nThe game makes the rest at its first title screen." }
           else { "It is still working. Stop it?`n`nWhat is done so far is kept; start this again to go on." }
    if ((Show-Box $ask "YesNo" "Question") -ne "Yes") { $_.Cancel = $true; return }
    # the build and what it started (Python, clang)
    try { & (Join-Path $env:WINDIR "System32\taskkill.exe") /T /F /PID $script:proc.Id | Out-Null } catch {}
})

$keyRow.Visible = $false; $sonyRow.Visible = $false
if (-not $Rpcs3) { try { $Rpcs3 = [string](Get-Content -LiteralPath (Join-Path $root "config.local.json") -Raw -ErrorAction Stop | ConvertFrom-Json).rpcs3 } catch {} }
if ($Rpcs3) { $tRp.Text = $Rpcs3; $cRp.Checked = $true }
$rpRow.Visible = $cRp.Checked
if ($Update) { foreach ($c in $gameRow, $optRow, $rpRow, $listRow) { $c.Visible = $false } }
elseif ($Game) { $tGame.Text = $Game }
else {   # the copy in this folder; or, after a Setup that was stopped before that copy was whole, the game chosen then
    $before = Read-SetupPick $root; $had = Get-OwnCopy $root
    if ($had -eq "whole") { $tGame.Text = Join-Path $root "game\disc" }
    elseif ($before) { $tGame.Text = $before.Source }
}
$script:lastGame = $tGame.Text
$f.Add_Shown({ $f.Activate(); if ($Update) { Start-Work } else { Update-Checks } })
[void]$f.ShowDialog()
