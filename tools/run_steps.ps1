# What "inFAMOUS 2.exe" (tools\installer) starts for Install and Update: it runs the port's own script in this console
# window and writes the same lines to work\setup.log, which the program reads for its progress bar. Nothing else.
#   tools\run_steps.ps1 -Do install [-Game <folder | .iso | .pkg>] [-Key <.dkey | .ird | .rap>]    -> tools\setup_build.ps1
#   tools\run_steps.ps1 -Do update                                                              -> tools\update_port.ps1
# The log's last line is "== exit <code>". An RPCS3 folder named in config.local.json is used as before.
param([Parameter(Mandatory = $true)][ValidateSet("install", "update")][string]$Do, [string]$Game = "", [string]$Key = "")
$root = Split-Path -Parent $PSScriptRoot
$env:PORT_SETUP_LOG = "work\setup.log"   # (tools\setup_errors.ps1 names it when something goes wrong)
try { $Host.UI.RawUI.WindowTitle = "inFAMOUS 2 PC port - $Do (closing this window stops it)" } catch {}
New-Item -ItemType Directory -Force (Join-Path $root "work") | Out-Null
$fs = [IO.File]::Open((Join-Path $root "work\setup.log"), "Create", "Write", "ReadWrite")
$log = New-Object IO.StreamWriter($fs, (New-Object Text.UTF8Encoding $false))
$log.AutoFlush = $true

if ($Do -eq "install") {
    $a = @("-File", (Join-Path $PSScriptRoot "setup_build.ps1"), "-NoAsk", "-Cleanup")
    if ($Game) { $a += @("-Source", $Game) }
    if ($Key) { $a += @($(if ($Key -like "*.rap") { "-Rap" } else { "-DiscKey" }), $Key) }
} else { $a = @("-File", (Join-Path $PSScriptRoot "update_port.ps1")) }
try {
    $rp = [string]([IO.File]::ReadAllText((Join-Path $root "config.local.json")) | ConvertFrom-Json).rpcs3
    if ($rp -and (Test-Path -LiteralPath (Join-Path $rp "rpcs3.exe"))) { $a += @("-Rpcs3", $rp) }
} catch {}

[Console]::OutputEncoding = [Text.Encoding]::UTF8   # the script writes UTF-8 into the pipe
$code = 1; $said = $false; $last = ""
try {
    & (Join-Path $PSHOME "powershell.exe") -NoProfile -ExecutionPolicy Bypass @a 2>&1 | ForEach-Object {
        $log.WriteLine("$_"); "$_"
        if ("$_" -like "== FAILED:*") { $said = $true } elseif ("$_".Trim()) { $last = "$_".Trim() }
    }
    $code = $LASTEXITCODE
} catch { $last = "$_" }
finally {
    # the script itself did not run or was ended: it had no chance to say why
    if ($code -and -not $said) {
        $l = "== FAILED: Setup's script ended before it could say why$(if ($last) { " (its last line: $last)" }). Press Try again: what is done so far is kept. If it stops again, ask on the port's GitHub page and add the log, work\setup.log"
        $log.WriteLine($l); $l
    }
    $log.WriteLine("== exit $code"); $log.Close() }
exit $code
