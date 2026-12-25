# The installer's window with the scripts it runs: tools\installer\build.cmd pictures, then this. No game, no download; it opens no page.
#   powershell -NoProfile -ExecutionPolicy Bypass -File tests\installer\test_window.ps1 [-Keep]
param([switch]$Keep)
$ErrorActionPreference = "Stop"
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$exe = Join-Path $repo "work\installer-pictures\inFAMOUS 2.exe"
$t = Join-Path $repo "work\tmp\window"
$bad = 0; $n = 0
function Check([string]$What, [bool]$Ok) { $script:n++; if (-not $Ok) { $script:bad++ }; "$(if ($Ok) { 'ok  ' } else { 'BAD ' }) $What" }
if (Test-Path -LiteralPath $t) { Remove-Item -LiteralPath $t -Recurse -Force }
$p = Join-Path $t "my port"
New-Item -ItemType Directory -Force "$p\work\logs", "$t\pics", "$t\zip\hdtex" | Out-Null
Copy-Item -LiteralPath (Join-Path $repo "tools") -Destination $p -Recurse
Copy-Item -LiteralPath (Join-Path $repo "port-version.txt") -Destination $p -ErrorAction SilentlyContinue
[IO.File]::WriteAllText("$p\work\settings-moved-in.txt", "x")
foreach ($k in "0123456789abcdef", "fedcba9876543210") { [IO.File]::WriteAllText("$t\zip\hdtex\$k.hd3", "A" * 5000) }
Add-Type -AssemblyName System.IO.Compression.FileSystem
[IO.Compression.ZipFile]::CreateFromDirectory("$t\zip", "$t\HD textures.zip")
$clip = "$t\clip.txt"; $env:PORT_REPORT_CLIPBOARD = $clip
function Window([string]$Page, [string]$Do, [string]$Shot) {
    $a = "--folder `"$p`" --page $Page --shot `"$t\pics\$Shot.bmp`" --do `"$Do`""
    $x = Start-Process -FilePath $exe -ArgumentList $a -PassThru -Wait
    Check "$Shot`: a picture (exit $($x.ExitCode))" ($x.ExitCode -eq 0 -and (Test-Path -LiteralPath "$t\pics\$Shot.bmp"))
}
try {
    Window "install" "drop=$t\HD textures.zip,wait" "hd-dropped"
    Check "the textures are unpacked" (@(Get-ChildItem -LiteralPath "$p\hdtex" -Filter *.hd3 -ErrorAction SilentlyContinue).Count -eq 2)
    Check "and turned on" ([IO.File]::ReadAllText("$p\settings.ini") -match '(?m)^PS3_HDTEX=1\r?$')
    [IO.File]::WriteAllText("$t\other.zip", "PK no zip")
    Window "install" "drop=$t\other.zip,wait" "hd-wrong"
    Check "a broken zip is called one" ([IO.File]::ReadAllText("$p\work\add_hdtex-lines.txt") -match 'FAILED: The zip is broken')
    [IO.File]::WriteAllText("$p\work\setup.log", "== [8/10] translating the game and compiling it (the long part)`r`n  C:\Users\$env:USERNAME\Games\x`r`n== FAILED: the compiler stopped.`r`n== exit 1`r`n")
    Window "failed" "click:735:357,wait" "report"
    Check "the report's page would be opened" ((Test-Path -LiteralPath "$p\work\opened.txt") -and [IO.File]::ReadAllText("$p\work\opened.txt") -match 'issues/new\?')
    Check "without the player's name" ((Test-Path -LiteralPath "$p\work\report.txt") -and -not ( [IO.File]::ReadAllText("$p\work\report.txt") -match [regex]::Escape("\$env:USERNAME\")))
    if (Test-Path -LiteralPath "$p\tools\check_game.ps1") {
        New-Item -ItemType Directory -Force "$t\nothing" | Out-Null
        [IO.File]::WriteAllText("$t\bad.iso", "this is no disc")
        Window "install" "drop=$t\bad.iso,wait" "iso-wrong"
        Check "the check's answer came" ((Test-Path -LiteralPath "$p\work\check_game-lines.txt") -and [IO.File]::ReadAllText("$p\work\check_game-lines.txt") -match '(?m)^result: ')
    } else { "     tools\check_game.ps1 is not there yet" }
} finally { Remove-Item env:PORT_REPORT_CLIPBOARD -ErrorAction SilentlyContinue }
"$n checks, $bad bad; pictures: $t\pics"
if (-not $bad -and -not $Keep) { Remove-Item -LiteralPath $t -Recurse -Force }
exit $bad
