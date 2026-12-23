# The copy of the player's saves in saves-backup\<yyyyMMdd-HHmmss>\: tools\play.ps1 makes one before each session,
# "inf2 saves backup" (tools\inf2.ps1) one when asked. Only when the saves changed since the last copy: files.txt in
# each copy says what was in it. -Keep: how many copies stay (0 = all of them).
# Returns @{ Files = <save files>; New = <made one now>; Dir = <the newest copy, or ""> }.
function Backup-PortSaves([string]$Root, [int]$Keep = 0) {
    $saves = Join-Path $Root "game\gamedata\dev_hdd0\home\00000001\savedata"
    $bk = Join-Path $Root "saves-backup"
    $now = @(Get-ChildItem -LiteralPath $saves -Recurse -File -ErrorAction SilentlyContinue)
    if (-not $now.Count) { return @{ Files = 0; New = $false; Dir = "" } }
    $sig = ($now | Sort-Object FullName | ForEach-Object { "{0}|{1}|{2}" -f $_.FullName.Substring($saves.Length), $_.Length, $_.LastWriteTimeUtc.Ticks }) -join "`n"
    $last = Get-ChildItem -LiteralPath $bk -Directory -ErrorAction SilentlyContinue | Where-Object { $_.Name -match '^[0-9]{8}-[0-9]{6}$' } | Sort-Object Name | Select-Object -Last 1
    $lastSig = if ($last -and (Test-Path -LiteralPath "$($last.FullName)\files.txt")) { [System.IO.File]::ReadAllText("$($last.FullName)\files.txt") } else { "" }
    if ($sig -eq $lastSig) { return @{ Files = $now.Count; New = $false; Dir = $last.FullName } }
    $dst = Join-Path $bk (Get-Date -Format "yyyyMMdd-HHmmss")
    while (Test-Path -LiteralPath $dst) { Start-Sleep -Seconds 1; $dst = Join-Path $bk (Get-Date -Format "yyyyMMdd-HHmmss") }   # never over another copy
    [void][IO.Directory]::CreateDirectory($dst)   # (New-Item reads [ ] in a folder's name as a pattern)
    Get-ChildItem -LiteralPath $saves | Copy-Item -Destination $dst -Recurse -Force
    [System.IO.File]::WriteAllText("$dst\files.txt", $sig)
    if ($Keep -gt 0) {
        Get-ChildItem -LiteralPath $bk -Directory | Where-Object { $_.Name -match '^[0-9]{8}-[0-9]{6}$' } | Sort-Object Name -Descending | Select-Object -Skip $Keep |
            ForEach-Object { Remove-Item -LiteralPath $_.FullName -Recurse -Force }
    }
    @{ Files = $now.Count; New = $true; Dir = $dst }
}
