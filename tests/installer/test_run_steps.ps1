# An install that stands still or loses its internet connection goes on by itself: tools\run_steps.ps1 (the watcher) with
# made-up scripts, and Save-Url / Get-UrlText of tools\setup_common.ps1 with a small server on 127.0.0.1 (python).
#   powershell -NoProfile -ExecutionPolicy Bypass -File tests\installer\test_run_steps.ps1 [-Only steps | net] [-Keep]
# About 3 minutes; no game, no build, no internet. One case opens a small minimized console window.
param([string]$Only = "", [switch]$Keep)
$ErrorActionPreference = "Stop"
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$t = Join-Path $repo "work\tmp\run_steps"
$bad = 0; $n = 0
function Check([string]$What, [bool]$Ok, [string]$More = "") { $script:n++; if (-not $Ok) { $script:bad++ }; "$(if ($Ok) { 'ok  ' } else { 'BAD ' }) $What$(if (-not $Ok -and $More) { "`n       $More" })" }
function Put([string]$Path, [string]$Text) { New-Item -ItemType Directory -Force (Split-Path -Parent $Path) | Out-Null; [IO.File]::WriteAllText($Path, $Text, (New-Object Text.UTF8Encoding $true)) }
if (Test-Path -LiteralPath $t) { Remove-Item -LiteralPath $t -Recurse -Force }
New-Item -ItemType Directory -Force $t | Out-Null
$ps = Join-Path $PSHOME "powershell.exe"

# --- the watcher ---------------------------------------------------------------------------------------------------------
# A made-up port folder (a name with a space, brackets, & and an accent) whose setup_build.ps1 / update_port.ps1 is $Script.
function New-Port([string]$Name, [string]$Script, [string]$File = "setup_build.ps1") {
    $p = Join-Path $t "p [1] & $([char]0xE9) $Name"
    foreach ($f in "run_steps.ps1", "safe_paths.ps1") { New-Item -ItemType Directory -Force (Join-Path $p "tools") | Out-Null; Copy-Item -LiteralPath (Join-Path $repo "tools\$f") -Destination (Join-Path $p "tools") }
    Put (Join-Path $p "tools\$File") ("param([string]`$Source, [string]`$Rap, [string]`$DiscKey, [string]`$Rpcs3, [switch]`$NoAsk, [switch]`$Cleanup)`n" +
        "[Console]::OutputEncoding = [Text.Encoding]::UTF8`n`$root = Split-Path -Parent `$PSScriptRoot`n`$here = `$PSScriptRoot`n" +
        "[IO.File]::AppendAllText(`"`$root\starts.txt`", `"start again=`$env:PORT_SETUP_AGAIN`n`")`n`$first = -not `$env:PORT_SETUP_AGAIN`n" + $Script)
    $p
}
$script:lines = @(); $script:code = 0; $script:secs = 0; $script:starts = 0
function Run([string]$Port, [string[]]$More = @("-Do", "install")) {
    $w = [Diagnostics.Stopwatch]::StartNew()
    $i = New-Object Diagnostics.ProcessStartInfo $ps
    $i.Arguments = "-NoProfile -ExecutionPolicy Bypass -File `"$Port\tools\run_steps.ps1`" " + ($More -join " ")
    $i.UseShellExecute = $false; $i.CreateNoWindow = $true; $i.RedirectStandardOutput = $true; $i.StandardOutputEncoding = [Text.Encoding]::UTF8
    $p = [Diagnostics.Process]::Start($i)
    $script:window = $p.StandardOutput.ReadToEndAsync()
    if (-not $p.WaitForExit(120000)) { & taskkill.exe /T /F /PID $p.Id | Out-Null; $script:code = -99 } else { $script:code = $p.ExitCode }
    $script:secs = $w.Elapsed.TotalSeconds
    $script:lines = @([IO.File]::ReadAllLines((Join-Path $Port "work\setup.log")))
    $script:starts = @([IO.File]::ReadAllLines((Join-Path $Port "starts.txt"))).Count
}
function Has([string]$Like) { @($script:lines | Where-Object { $_ -like $Like }).Count }
# a child of the script that sleeps for a minute and leaves its number in child.txt
$sleeper = '$c = Start-Process powershell -ArgumentList "-NoProfile -Command Start-Sleep 60" -PassThru -WindowStyle Hidden; [IO.File]::AppendAllText("$root\child.txt", "$($c.Id)`n"); '

if ($Only -ne "net") {
    $env:PORT_STEPS_STILL_S = "6"; $env:PORT_STEPS_LOOK_S = "2"

    $p = New-Port "hangs once" ('"== [8/10] translating the game (this is long)   (2 min so far)"; if ($first) { ' + $sleeper + '$c.WaitForExit() }; "== done"; exit 0')
    Run $p
    Check "a child that hangs: started again by itself, then it ends well" ($code -eq 0 -and $starts -eq 2 -and (Has "  again: *at ""translating the game"", so it was started again*") -eq 1) ($lines -join " / ")
    Check "the log ends with its exit line" ($lines[-1] -eq "== exit 0")
    Check "the log says what still ran" ((Has "  details: nothing moved for * x powershell *") -eq 1)
    $child = [int]([IO.File]::ReadAllLines((Join-Path $p "child.txt"))[0])
    Check "what the script had started is ended too" (-not (Get-Process -Id $child -ErrorAction SilentlyContinue))
    Check "the window shows the same lines" (($window.Result -split "`r?`n" | Where-Object { $_ }).Count -eq $lines.Count - 1) $window.Result

    $p = New-Port "beats" 'if ($first) { for ($i = 0; $i -lt 60; $i++) { "  progress: $(11 + $i)% Translating the game''s code: 26,121 of 26,238 functions, 0:$("{0:00}" -f $i) so far"; Start-Sleep 1 } }; "== done"; exit 0'
    Run $p
    Check "only the time goes on in its lines (GitHub #198): started again" ($code -eq 0 -and $starts -eq 2) "$code $starts $secs s"

    $p = New-Port "hangs always" '"== [8/10] translating the game"; Start-Sleep 60'
    Run $p
    Check "it hangs every time: twice again, then it says so" ($code -eq 1 -and $starts -eq 3 -and (Has "  again: *") -eq 2 -and (Has "== FAILED: Setup stood still 3 times, the last time at ""translating the game"". Restart the PC*") -eq 1 -and (Has "== FAILED:*") -eq 1 -and $lines[-1] -eq "== exit 1") ($lines -join " / ")

    $p = New-Port "slow lines" 'foreach ($i in 1..6) { "  $i of 6"; Start-Sleep 3 }; "== done"; exit 0'
    Run $p
    Check "a line now and then is enough" ($code -eq 0 -and $starts -eq 1)

    $p = New-Port "busy cpu" '& powershell -NoProfile -Command "`$t = Get-Date; while (((Get-Date) - `$t).TotalSeconds -lt 14) {}"; "== done"; exit 0'
    Run $p
    Check "quiet but busy with the processor: left alone" ($code -eq 0 -and $starts -eq 1 -and $secs -gt 13) "$secs s"

    $p = New-Port "busy disk" '& powershell -NoProfile -Command "`$b = New-Object byte[] 40000; foreach (`$i in 1..28) { [IO.File]::WriteAllBytes((Join-Path `$env:TEMP ''inf2-steps-test.bin''), `$b); Start-Sleep -Milliseconds 500 }; Remove-Item (Join-Path `$env:TEMP ''inf2-steps-test.bin'')"; "== done"; exit 0'
    Run $p
    Check "quiet but writing slowly (80 KB/s): left alone" ($code -eq 0 -and $starts -eq 1 -and $secs -gt 13) "$secs s"

    $p = New-Port "much" 'foreach ($i in 1..20000) { "  line $i of a long text, long enough to fill any pipe soon"; if ($i % 10 -eq 0) { [Console]::Error.WriteLine("  err $i") } }; "== done"; exit 0'
    Run $p
    Check "it writes a lot (20,000 lines and 2,000 on the error side): all in the log" ($code -eq 0 -and (Has "  line *") -eq 20000 -and (Has "  err *") -eq 2000) "$secs s, $(Has '  line *') $(Has '  err *')"

    $p = New-Port "in place" '"== putting the new version in place"; Start-Sleep 14; "== [1/10] checking"; "== done"; exit 0' "update_port.ps1"
    Run $p @("-Do", "update")
    Check "never ended while an update puts its files in place" ($code -eq 0 -and $starts -eq 1 -and $secs -gt 13) "$secs s"
    $p = New-Port "after place" '"== putting the new version in place"; "  3 files"; "== [1/10] checking"; if ($first) { Start-Sleep 60 }; "== done"; exit 0' "update_port.ps1"
    Run $p @("-Do", "update")
    Check "but in the steps after it" ($code -eq 0 -and $starts -eq 2)
    $p = New-Port "after done" '"== done"; Start-Sleep 12; exit 0'
    Run $p
    Check "never ended after it said it is done" ($code -eq 0 -and $starts -eq 1 -and $secs -gt 11) "$secs s"

    $p = New-Port "left behind" '$i = New-Object Diagnostics.ProcessStartInfo "powershell.exe", "-NoProfile -Command Start-Sleep 25"; $i.UseShellExecute = $false; [void][Diagnostics.Process]::Start($i); "== done"; exit 0'
    Run $p
    Check "a program left behind that holds the pipe is not waited for" ($code -eq 0 -and $secs -lt 15) "$secs s"

    $p = New-Port "no word" '"  so far so good"; exit 7'
    Run $p
    Check "it ends without a word: the reason line and its exit code" ($code -eq 7 -and (Has "== FAILED: *its last line: so far so good*Try again*work\setup.log") -eq 1 -and $lines[-1] -eq "== exit 7") ($lines -join " / ")
    $p = New-Port "own words" '"== FAILED: the drive is full"; exit 1'
    Run $p
    Check "it said why: nothing is added" ($code -eq 1 -and $lines.Count -eq 2) ($lines -join " / ")

    $p = New-Port "asks" '$l = [Console]::In.ReadLine(); "  got [$l]"; & cmd.exe /c "set /p x=? & exit 0"; "== done"; exit 0'
    Run $p
    Check "nothing can wait for a key" ($code -eq 0 -and $starts -eq 1 -and (Has "  got ``[``]") -eq 1) ($lines -join " / ")

    $p = New-Port "words" '"  source=<$Source>"; "  rap=<$Rap>"; "  key=<$DiscKey>"; "  rpcs3=<$Rpcs3>"; "  $NoAsk $Cleanup"; exit 0'
    $g = Join-Path $t "a game [x] & 100% caf$([char]0xE9)"; New-Item -ItemType Directory -Force "$g\rp 3" | Out-Null; Put "$g\rp 3\rpcs3.exe" "MZ"
    Put (Join-Path $p "config.local.json") (@{ rpcs3 = "$g\rp 3" } | ConvertTo-Json)
    Run $p @("-Do", "install", "-Game", "`"$g\\`"", "-Key", "`"$g\it's.rap`"")
    Check "folders and names come through as they are" ((Has "  source=<$([WildcardPattern]::Escape("$g\"))>") -eq 1 -and (Has "  rap=<$([WildcardPattern]::Escape("$g\it's.rap"))>") -eq 1 -and (Has "  key=<>") -eq 1 -and (Has "  rpcs3=<$([WildcardPattern]::Escape("$g\rp 3"))>") -eq 1 -and (Has "  True True") -eq 1) ($lines -join " / ")

    $p = New-Port "no job" '"== [1/10] one"; Start-Sleep 9; "== done"; exit 0'
    Put (Join-Path $p "tools\safe_paths.ps1") 'throw "not on this PC"'
    Run $p
    Check "a PC that lets it watch nothing: it runs as before" ($code -eq 0 -and $starts -eq 1) ($lines -join " / ")

    # the old console window (conhost), put into its "select" mode as a click with QuickEdit does
    Add-Type -Namespace StepsTest -Name Win -MemberDefinition @'
[DllImport("user32.dll")] public static extern IntPtr SendMessageTimeoutW(IntPtr h, uint m, IntPtr w, IntPtr l, uint f, uint t, out IntPtr r);
[DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr FindWindowW(string c, string title);
'@
    $p = New-Port "select" 'foreach ($i in 1..20) { "  $i of 20"; Start-Sleep -Milliseconds 500 }; "== done"; exit 0'
    $i = New-Object Diagnostics.ProcessStartInfo "$env:WINDIR\System32\conhost.exe", "powershell.exe -NoProfile -ExecutionPolicy Bypass -File `"$p\tools\run_steps.ps1`" -Do install"
    $i.UseShellExecute = $true; $i.WindowStyle = "Minimized"
    $c = [Diagnostics.Process]::Start($i); $h = [IntPtr]::Zero
    foreach ($k in 1..150) { Start-Sleep -Milliseconds 200; foreach ($as in "", "Administrator: ") { if ($h -eq [IntPtr]::Zero) { $h = [StepsTest.Win]::FindWindowW("ConsoleWindowClass", "${as}inFAMOUS 2 PC port - install (closing this window stops it)") } }; if ($h -ne [IntPtr]::Zero) { break } }
    Start-Sleep -Seconds 1
    $r = [IntPtr]::Zero; [void][StepsTest.Win]::SendMessageTimeoutW($h, 0x112, [IntPtr]0xFFF2, [IntPtr]::Zero, 2, 3000, [ref]$r)
    $over = $c.WaitForExit(30000); if (-not $over) { & taskkill.exe /T /F /PID $c.Id | Out-Null }
    $lines = @([IO.File]::ReadAllLines((Join-Path $p "work\setup.log")))
    Check "text selected in its window: the install goes on and ends" ($h -ne [IntPtr]::Zero -and $over -and $lines[-1] -eq "== exit 0" -and (Has "  20 of 20") -eq 1) "$h $over $($lines[-1])"
    Remove-Item env:PORT_STEPS_STILL_S, env:PORT_STEPS_LOOK_S
}

# --- the downloads -------------------------------------------------------------------------------------------------------
if ($Only -ne "steps") {
    . (Join-Path $repo "tools\setup_common.ps1")
    Put (Join-Path $t "server.py") @'
import http.server, sys, os, time
port, log, data = int(sys.argv[1]), sys.argv[2], open(sys.argv[3], "rb").read()
seen = {}
class H(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        p = self.path; k = seen[p] = seen.get(p, 0) + 1
        rng = self.headers.get("Range")
        with open(log, "a") as f: f.write(f"{p} {rng} {self.headers.get('User-Agent')} {self.headers.get('Accept')}\n")
        if p.startswith("/404"): return self.send_error(404)
        if p.startswith("/403"): return self.send_error(403)
        if p.startswith("/limit"):
            self.send_response(403); self.send_header("X-RateLimit-Remaining", "0"); self.send_header("X-RateLimit-Reset", str(int(time.time()) + 600)); self.send_header("Content-Length", "0"); return self.end_headers()
        if p.startswith("/503") and k < 3: return self.send_error(503)
        body = b"x" * len(data) if p.startswith("/bad") else ('{"tag_name": "v9.9.9", "name": "caf\u00e9"}'.encode() if p.startswith("/text") else data)
        at = int(rng[6:-1]) if rng and "norange" not in p else 0
        self.send_response(206 if at else 200)
        if at: self.send_header("Content-Range", f"bytes {at}-{len(body) - 1}/{len(body)}")
        self.send_header("Content-Length", str(len(body) - at)); self.end_headers()
        part = body[at:]
        if ("cut" in p and k < 4) or "always" in p:      # the connection is gone half way
            self.wfile.write(part[:len(part) // 2]); self.wfile.flush(); self.close_connection = True; self.connection.shutdown(2); return
        self.wfile.write(part)
    def log_message(self, *a): pass
class S(http.server.ThreadingHTTPServer): allow_reuse_address = False
S(("127.0.0.1", port), H).serve_forever()
'@
    $data = New-Object byte[] 6000000; (New-Object Random 7).NextBytes($data)
    $file = Join-Path $t "data.bin"; [IO.File]::WriteAllBytes($file, $data)
    $sha = (Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash
    $l = New-Object Net.Sockets.TcpListener ([Net.IPAddress]::Loopback), 0; $l.Start(); $port = $l.LocalEndpoint.Port; $l.Stop()
    $u = "http://127.0.0.1:$port"; $asked = Join-Path $t "asked.txt"; $script:srv = $null
    function Start-Server { $script:srv = Start-Process python -ArgumentList "-I", "`"$t\server.py`"", "$port", "`"$asked`"", "`"$file`"" -PassThru -WindowStyle Hidden }
    function Wait-Server { foreach ($k in 1..50) { try { (New-Object Net.Sockets.TcpClient "127.0.0.1", $port).Close(); return } catch { Start-Sleep -Milliseconds 100 } } }
    # one download: $o its lines, $why the reason when it gave up, $got whether the file is right, $ask the requests
    function Load([string]$Path, [string]$Sum = $sha, [long]$Size = 6000000, [string]$To = "") {
        $script:out = if ($To) { $To } else { Join-Path $t ("dl [1] " + $Path.Replace("/", "")) }
        [IO.File]::WriteAllText($asked, "")
        $w = [Diagnostics.Stopwatch]::StartNew(); $script:why = ""; $script:o = New-Object Collections.ArrayList
        try { Save-Url "$u$Path" $out "the tools" $Sum $Size | ForEach-Object { [void]$script:o.Add($_) } } catch { $script:why = $_.Exception.Message }
        $script:secs = $w.Elapsed.TotalSeconds
        $script:got = (Test-Path -LiteralPath $out) -and (Get-FileHash -LiteralPath $out -Algorithm SHA256).Hash -eq $sha
        $script:ask = @([IO.File]::ReadAllLines($asked) | ForEach-Object { ($_ -split ' ')[1] })
    }
    $env:PORT_NET_WAIT_S = "60"
    try {
        # nobody there for 5 seconds, then the server comes
        $late = Start-Job -ArgumentList $t, $port, $asked, $file { param($t, $port, $asked, $file) Start-Sleep 5; $x = Start-Process python -ArgumentList "-I", "`"$t\server.py`"", "$port", "`"$asked`"", "`"$file`"" -PassThru -WindowStyle Hidden; $x.Id }
        Load "/late"
        Check "no connection for a while: it waits, says so, and goes on" ($got -and -not $why -and @($o | Where-Object { $_ -match '^  waiting: no internet connection, trying again \(\d+\)$' }).Count -ge 1) "$why / $($o -join ' / ')"
        $script:srv = Get-Process -Id ([int](Receive-Job $late -Wait -AutoRemoveJob))
        Wait-Server

        Load "/cut"
        Check "the connection drops half way three times: it goes on from the part it has" ($got -and ($ask -join ",") -eq "None,bytes=3000000-,bytes=4500000-,bytes=5250000-") "$why / $($ask -join ',') / $($o -join ' / ')"
        Load "/cutnosha" "" 0
        Check "without a checksum it starts from the beginning each time" ($got -and ($ask -join ",") -eq "None,None,None,None") "$why / $($ask -join ',')"
        Load "/503"
        Check "the server has a problem: it waits and says which" ($got -and @($o | Where-Object { $_ -like "  waiting: 127.0.0.1 has a problem (503), trying again (*" }).Count -eq 2) ($o -join " / ")
        Load "/404"
        Check "not there any more: it ends at once, in plain words" (-not $got -and $ask.Count -eq 1 -and $secs -lt 5 -and $why -like "the tools is not on 127.0.0.1 any more (404). Get the newest version*") "$secs s / $why"
        Load "/403"
        Check "refused: at once" ($ask.Count -eq 1 -and $why -like "127.0.0.1 does not give out the tools (403).*") $why
        Load "/bad"
        Check "damaged twice: once more from the beginning, then it ends" (-not $got -and ($ask -join ",") -eq "None,None" -and $why -like "the tools arrived damaged twice*" -and -not (Test-Path -LiteralPath "$out.part")) "$($ask -join ',') / $why"
        [IO.File]::WriteAllBytes((Join-Path $t "dl [1] old.part"), (New-Object byte[] 1000000))
        Load "/old"
        Check "an old part that is damaged: once more from the beginning" ($got -and ($ask -join ",") -eq "bytes=1000000-,None") "$($ask -join ',') / $why"
        Load "/x" -To (Join-Path $t "no such folder\x.bin")
        Check "the file can't be written: three quick tries, then why" ($secs -lt 15 -and $why -like "the tools could not be written (*") "$secs s / $why"
        $e = $null; try { throw (New-Object IO.IOException "full", -2147024784) } catch { $e = $_ }
        $f = Get-NetFault $e "the tools"
        Check "a full drive is not waited for" ($f.Kind -eq "no" -and $f.Text -like "the drive is full*")

        $w = @(foreach ($k in 1..7) { Get-NetWait 1 $k 600 }) -join ","
        Check "the waits grow" ($w -eq "3,6,12,24,30,30,30" -and (Get-NetWait 599 9 600) -eq 1 -and (Get-NetWait 601 9 600) -eq 0) $w
        Check "a PC that slept for hours gets some tries after it" ((Get-NetWait 9000 1 600) -eq 3 -and (Get-NetWait 9000 6 600) -eq 0)

        $m = Get-UrlText "$u/text" -Accept "application/vnd.github+json" 6>&1
        Check "Get-UrlText: the text and nothing else" (@($m).Count -eq 1 -and ($m | ConvertFrom-Json).tag_name -eq "v9.9.9" -and ($m | ConvertFrom-Json).name -eq "caf$([char]0xE9)")
        Check "it asks for what GitHub wants" ([IO.File]::ReadAllText($asked) -match 'inFAMOUS2-port-setup application/vnd\.github\+json')
        $m = $null; $m = Get-UrlText "$u/503text" 6>$null
        Check "Get-UrlText waits too" ($m.Length -gt 1000)
        $why = ""; try { [void](Get-UrlText "$u/limit" 6>$null) } catch { $why = $_.Exception.Message }
        Check "GitHub's limit is said at once" ($why -match '^GitHub has answered too many questions .* in (9|10) minutes$') $why
        $why = ""; try { [void](Get-UrlText "$u/404" "the list of versions" 6>$null) } catch { $why = $_.Exception.Message }
        Check "Get-UrlText: not there: at once" ($why -like "the list of versions is not on 127.0.0.1 any more (404).*") $why

        $env:PORT_NET_WAIT_S = "8"
        Load "/always/norange"
        Check "it always drops and never gets further: it ends too" (-not $got -and $secs -gt 7 -and $secs -lt 40 -and $why -like "no internet connection for *, after 2 MB of it.*") "$secs s / $why"
        Stop-Process -Id $srv.Id -Force; $srv.WaitForExit()
        Load "/gone"
        Check "no connection at all: it ends after its time, in plain words" ($secs -gt 7 -and $secs -lt 25 -and $why -like "no internet connection for * while downloading the tools. Check the connection, then press Try again*") "$secs s / $why"
        $w = [Diagnostics.Stopwatch]::StartNew(); $why = ""
        $m = @(try { Get-UrlText "$u/text" "GitHub" 4 6>&1 } catch { $why = $_.Exception.Message })
        Check "Get-UrlText -Seconds: a shorter limit" ($why -like "127.0.0.1 could not be reached: there is no internet connection.*" -and $w.Elapsed.TotalSeconds -lt 15 -and @($m | Where-Object { "$_" -like "  waiting: no internet connection, trying again (*" }).Count -ge 1) "$why / $($m -join ' / ')"
    } finally {
        Remove-Item env:PORT_NET_WAIT_S
        if ($srv -and -not $srv.HasExited) { Stop-Process -Id $srv.Id -Force }
    }
}
if (-not $Keep) { Remove-Item -LiteralPath $t -Recurse -Force -ErrorAction SilentlyContinue }
"$($n - $bad) of $n checks passed"
exit [int]($bad -gt 0)
