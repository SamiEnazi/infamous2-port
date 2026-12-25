# After an update that brought a new "inFAMOUS 2.exe", the new one goes on by itself. tools\installer\build.cmd, then this:
#   powershell -NoProfile -ExecutionPolicy Bypass -File tests\installer\test_new_program.ps1
# The real program with a made-up port and a made-up update. Its window shows for a few seconds. No game, no download.
$ErrorActionPreference = "Stop"
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$from = Join-Path $repo "work\installer"; $p = Join-Path $repo "work\tmp\new program\my port"; $bad = 0; $n = 0
function Check([string]$What, [bool]$Ok) { $script:n++; if (-not $Ok) { $script:bad++ }; "$(if ($Ok) { 'ok  ' } else { 'BAD ' }) $What" }
function Put([string]$File, [string]$Text) { New-Item -ItemType Directory -Force (Split-Path -Parent "$p\$File") | Out-Null; [IO.File]::WriteAllText("$p\$File", $Text) }
function Running { @(Get-CimInstance Win32_Process -Filter "Name='inFAMOUS 2.exe'" | Where-Object { $_.ExecutablePath -eq "$p\inFAMOUS 2.exe" -or $_.ExecutablePath -eq "$p\work\update\before\inFAMOUS 2.exe" }) }
if (Test-Path -LiteralPath $p) { Remove-Item -LiteralPath $p -Recurse -Force }
Put "tools\setup_build.ps1" "# (made up)"; Put "work\settings-moved-in.txt" "x"; Put "game\disc\PS3_GAME\PARAM.SFO" "x"
Put "work\port\build\Infamous2Recomp.exe" "x"; Put "work\port\build\Infamous2Game.dll" "x"; Put "settings.ini" "PS3_DISCORD=0`r`n"
Copy-Item -LiteralPath "$from\inFAMOUS 2.exe", "$from\SDL3.dll" -Destination $p
New-Item -ItemType Directory -Force "$p\new", "$p\work\update\before" | Out-Null; Copy-Item -LiteralPath "$from\inFAMOUS 2.exe" -Destination "$p\new"
(Get-Item -LiteralPath "$p\new\inFAMOUS 2.exe").LastWriteTime = Get-Date
# what an update does with the program, and nothing else; "$Same": there is no new one in it
Put "tools\run_steps.ps1" @'
param([string]$Do)
$r = Split-Path -Parent $PSScriptRoot
"== putting the new version in place", "== done", "== exit 0" | Set-Content -LiteralPath "$r\work\setup.log" -Encoding utf8
if (Test-Path -LiteralPath "$r\new\inFAMOUS 2.exe") {
    Move-Item -LiteralPath "$r\inFAMOUS 2.exe" "$r\work\update\before\inFAMOUS 2.exe" -Force
    Move-Item -LiteralPath "$r\new\inFAMOUS 2.exe" "$r\inFAMOUS 2.exe"
}
exit 0
'@
function Update([int]$Seconds = 25) {
    $a = Start-Process -FilePath "$p\inFAMOUS 2.exe" -ArgumentList "--update" -PassThru -WindowStyle Minimized
    $t = [Diagnostics.Stopwatch]::StartNew()
    while ($t.Elapsed.TotalSeconds -lt $Seconds -and -not ((Running) | Where-Object { $_.CommandLine -like "*--updated*" })) { Start-Sleep -Milliseconds 300 }
    Start-Sleep 1
    $a
}
try {
    $a = Update; $r = @(Running)
    Check "the new program was started" (@($r | Where-Object { $_.CommandLine -like "*--updated*" -and $_.ExecutablePath -eq "$p\inFAMOUS 2.exe" }).Count -eq 1)
    Check "and the old one is gone" ($a.HasExited -and $r.Count -eq 1)
    $r | ForEach-Object { Stop-Process -Id $_.ProcessId -Force }; Start-Sleep 1
    $a = Update 8; $r = @(Running)
    Check "an update without a new one: the same program stays" (-not $a.HasExited -and $r.Count -eq 1 -and $r[0].CommandLine -notlike "*--updated*")
} finally { Running | ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue } }
Start-Sleep 1; Remove-Item -LiteralPath (Split-Path -Parent $p) -Recurse -Force -ErrorAction SilentlyContinue
"$n checks, $bad bad"; exit [int]($bad -gt 0)
