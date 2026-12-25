# tools\report.ps1 with a made-up log full of private data, in work\tmp\cd\report (removed at the end). Never -Open:
# no browser, no issue, the clipboard is left alone. Fails when anything private is left.
#   powershell -NoProfile -ExecutionPolicy Bypass -File tests\installer\test_report.ps1
$ErrorActionPreference = "Stop"
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$base = Join-Path $repo "work\tmp\cd\report"
if (Test-Path -LiteralPath $base) { Remove-Item -LiteralPath $base -Recurse -Force }
$script:bad = 0; $script:n = 0
function Check([bool]$Ok, [string]$What) { $script:n++; if (-not $Ok) { $script:bad++; "FAIL  $What" } }
$utf8 = New-Object Text.UTF8Encoding $false
function Put([string]$Path, $Lines) { New-Item -ItemType Directory -Force -Path (Split-Path -Parent $Path) | Out-Null; [IO.File]::WriteAllLines($Path, [string[]]$Lines, $utf8) }

$port = Join-Path $base "Zorblat Quux's games\my port"
New-Item -ItemType Directory -Force -Path (Join-Path $port "tools") | Out-Null
foreach ($f in "report.ps1", "setup_errors.ps1", "setup_common.ps1", "safe_paths.ps1", "port_paths.ps1") { Copy-Item -LiteralPath (Join-Path $repo "tools\$f") -Destination (Join-Path $port "tools") }
Put (Join-Path $port "port-version.txt") "Full zip v9.9.9 (x.zip)", "SamiEnazi/infamous2-port 0123456789abcdef0123456789abcdef01234567"
$gamePath = "E:\Rips of Wibble\inFAMOUS 2 (Europe)"
Put (Join-Path $port "work\setup-source.txt") $gamePath, "F:\Keys Flarn\game.dkey"

$private = "Zorblat", "Quux", "Wibble", "Flarn", "Grommit", "SNORKEL-PC", "snorkel-pc", "zorb@mail.example", "192.168.77.13", "fe80::1c2d:3e4f:5a6b", "2001:db8:85a3:0:0:8a2e:370:7334",
           "00112233445566778899aabbccddeeff", "A1 B2 C3 D4 E5 F6 07 18 29 3A 4B 5C 6D 7E 8F 90", "EP9000-NPEA00319_00-TRIALSHP06021747", "S-1-5-21-1111111111-2222222222-3333333333-1001",
           "s3cr3tTok", "hunter2", "ghp_abcdefghijklmnopqrstuvwxyz0123456789", "Blorptown", "OtherPerson", "nasbox", "Vorpal"
$log = @(
    "> setup_build.ps1"
    "  your port folder: $port"
    "  built through C:\ProgramData\inFAMOUS2-port\b\ab12cd34ef (a link with a plain name)"
    "== [1/10] checking   (0 min so far)"
    "  your game: $gamePath (folder, disc, BCES01143)"
    "RPCS3: D:\Vorpal stuff\rpcs3"
)
$log += 1..80 | ForEach-Object { "    filler line $_ of the build, with C:\Windows\System32\kernel32.dll and more words to make it long" }
$log += @(
    "  compile log: C:\ProgramData\inFAMOUS2-port\b\ab12cd34ef\work\x.obj"
    "  user Grommit on SNORKEL-PC (snorkel-pc), mail zorb@mail.example"
    "  C:\Users\Grommit\AppData\Local\Temp\a.tmp"
    "  c:/users/OtherPerson/Documents/thing.txt"
    "  G:\Blorptown\more Blorptown\file.bin and H:/Blorptown/x/y.txt"
    "  \\nasbox\share\Blorptown\file"
    "  server 192.168.77.13 and fe80::1c2d:3e4f:5a6b%12 and 2001:db8:85a3:0:0:8a2e:370:7334"
    "  disc key 00112233445566778899aabbccddeeff"
    "  key bytes A1 B2 C3 D4 E5 F6 07 18 29 3A 4B 5C 6D 7E 8F 90"
    "  License (.rap): EP9000-NPEA00319_00-TRIALSHP06021747.rap"
    "  sid S-1-5-21-1111111111-2222222222-3333333333-1001"
    "  GET https://example.com/file?token=s3cr3tTok&x=1 and https://bob:hunter2@example.com/ ghp_abcdefghijklmnopqrstuvwxyz0123456789"
    "  game again: E:/Rips of Wibble/inFAMOUS 2 (Europe)/PS3_GAME/PARAM.SFO; key F:\Keys Flarn\game.dkey"
    "  rpcs3 again: D:\Vorpal stuff\rpcs3\rpcs3.exe"
)
$log += "== [8/10] translating the game and compiling it (the long part)   (12 min so far)", "  compile log: work\logs\module.log",
        "  at Get-Thing, $port\tools\setup_build.ps1: line 5",
        "== FAILED: the compiler crashed for Grommit in $port\work. It stopped in step 8 of 10.", "== exit 1"
Put (Join-Path $port "work\setup.log") $log
Put (Join-Path $port "work\logs\module.log") (@("oldest compile line") + (1..70 | ForEach-Object { "clang: $_ $port\work\port\gen.cpp SNORKEL-PC ``````" }) + "newest compile line by Grommit")

function Run {
    $out = Join-Path $base "out.txt"
    $was = $env:USERNAME, $env:COMPUTERNAME, $env:USERPROFILE
    $env:USERNAME = "Grommit"; $env:COMPUTERNAME = "SNORKEL-PC"; $env:USERPROFILE = "C:\Users\Grommit"
    $env:PORT_REPORT_CLIPBOARD = Join-Path $base "clip.txt"   # (the real clipboard is left alone)
    try { $lines = @(& powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $port "tools\report.ps1") -Out $out) }
    finally { $env:USERNAME, $env:COMPUTERNAME, $env:USERPROFILE = $was; Remove-Item env:PORT_REPORT_CLIPBOARD }
    $code = $LASTEXITCODE
    $file = @([IO.File]::ReadAllLines($out))
    Check ($code -eq 0 -and $file[-1] -eq "== exit 0") "exit 0 in -Out ($($lines -join ' | '))"
    Check ($file.Count -eq $lines.Count + 1) "-Out has the same lines"
    $link = @($lines | Where-Object { $_ -like "link: *" })[0].Substring(6)
    New-Object psobject -Property @{ Link = $link; Body = [Uri]::UnescapeDataString($link); Report = [IO.File]::ReadAllText((Join-Path $port "work\report.txt")); Clip = [IO.File]::ReadAllText((Join-Path $base "clip.txt")) }
}

$r = Run
# the real names of this PC and account must not be in it either
$mine = @($env:USERNAME, $env:COMPUTERNAME, (Split-Path -Leaf $env:USERPROFILE)) | Where-Object { $_.Length -gt 2 -and "user", "admin", "owner" -notcontains $_ }
foreach ($w in $private + $mine) {
    Check ($r.Report.IndexOf($w, [StringComparison]::OrdinalIgnoreCase) -lt 0) "report.txt still has '$w'"
    Check ($r.Clip.Replace("SamiEnazi/infamous2-port", "").IndexOf($w, [StringComparison]::OrdinalIgnoreCase) -lt 0) "clipboard still has '$w'"
    Check ($r.Body.Replace("SamiEnazi/infamous2-port", "").IndexOf($w, [StringComparison]::OrdinalIgnoreCase) -lt 0) "link still has '$w'"
}
foreach ($s in "<port>", "<game>", "<user>", "<pc>", "<home>", "<ip>", "<key>", "<content id>", "<sid>", "<e-mail>", "<rpcs3>", "<key file>",
                "C:\Windows\System32\kernel32.dll", "port version: Full zip v9.9.9", "memory: ", "graphics: ", "processor: ", "antivirus: ", "port drive: ",
                "spaces: yes", "== [8/10]", "== FAILED: the compiler crashed", "newest compile line", "work\logs\module.log") {
    Check ($r.Report.Contains($s)) "report.txt misses '$s'"
}
Check ($r.Link.StartsWith("https://github.com/SamiEnazi/infamous2-port/issues/new?title=")) "the address"
Check ($r.Link.Length -lt 1900) "length $($r.Link.Length)"
Check ($r.Body.Contains("title=Install stopped in step 8: the compiler crashed")) "title"
foreach ($s in "port version: Full zip v9.9.9", "Windows: ", "processor: ", "memory: ", "graphics: ", "last step: == [8/10]", "stopped with: the compiler crashed",
               "Click here and press Ctrl+V to add the full report.") { Check ($r.Body.Contains($s)) "link misses '$s'" }
Check (([regex]::Matches($r.Body, '```')).Count -eq 2) "one code block"
Check ($r.Clip.StartsWith('```') -and $r.Clip.TrimEnd().EndsWith('```') -and ([regex]::Matches($r.Clip, '```')).Count -eq 2) "the clipboard is one code block"
Check ($r.Clip.Contains("newest compile line") -and -not $r.Clip.Contains("oldest compile line")) "the newest lines are kept"

# a very long reason, in letters that take much room in an address
Put (Join-Path $port "work\setup.log") @("== [3/10] copying", ("== FAILED: " + (([string][char]0x0645 * 5 + " ") * 200)))
$r = Run
Check ($r.Link.Length -lt 1900 -and $r.Body.Contains("stopped with: ") -and $r.Body.Contains("Ctrl+V")) "long reason: length $($r.Link.Length)"
$sample = $r.Report

# no log at all
Remove-Item -LiteralPath (Join-Path $port "work\setup.log")
$r = Run
Check ($r.Report.Contains("there is no setup log") -and $r.Body.Contains("title=Install problem")) "without a log"

if ($script:bad) { $sample } else { Remove-Item -LiteralPath $base -Recurse -Force }
"report: $($script:n - $script:bad) of $($script:n) checks passed"
exit [int]($script:bad -gt 0)
