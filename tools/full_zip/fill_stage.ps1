# What the full zip has beyond the repository's files (tools\make_release_zip.ps1 -Full dot-sources this).
# $Launcher: the folder with "inFAMOUS 2.exe" and SDL3.dll as tools\installer\build.cmd made them ("": a zip without it);
# $Signed: that exe is signed (make_release_zip.ps1 has checked by whom).
function Add-FullZipFiles([string]$Stage, [string[]]$From, [bool]$NeedPs3Tool, [string]$Launcher = "", [bool]$Signed = $false) {
    if ($NeedPs3Tool -and -not (Test-Path -LiteralPath (Join-Path $Stage "tools\ps3tool.py"))) { throw "tools\ps3tool.py is not in that commit: make the zip from the public repository's clone (-Repo), or without -WithPs3Tool" }
    $here = Join-Path $Stage "tools\full_zip"
    Copy-Item -LiteralPath (Join-Path $here "Install inFAMOUS 2.cmd"), (Join-Path $here "How to install.txt") -Destination $Stage
    # (git archive writes LF: a .cmd and Notepad on older Windows want CRLF)
    foreach ($f in "Install inFAMOUS 2.cmd", "How to install.txt", "Setup.cmd", "Play inFAMOUS 2.cmd") {
        $p = Join-Path $Stage $f
        [IO.File]::WriteAllText($p, [IO.File]::ReadAllText($p).Replace("`r`n", "`n").Replace("`n", "`r`n"))
    }

    # the four tool files as published: name, size and SHA-256 of tools\slim_assets.json
    $set = Join-Path $Stage "setup-files"
    New-Item -ItemType Directory -Force $set | Out-Null
    $man = Get-Content -LiteralPath (Join-Path $Stage "tools\slim_assets.json") -Raw | ConvertFrom-Json
    $at = @{}
    foreach ($a in $man.assets) {
        $ok = $null
        foreach ($d in $From) {
            $p = Join-Path $d $a.name
            if ((Test-Path -LiteralPath $p) -and (Get-Item -LiteralPath $p).Length -eq [long]$a.size -and (Get-FileHash -LiteralPath $p -Algorithm SHA256).Hash -eq $a.sha256) { $ok = $p; break }
        }
        if (-not $ok) { throw "$($a.name) with the manifest's SHA-256 is in none of: $($From -join ', ')" }
        Copy-Item -LiteralPath $ok -Destination $set
        $at[$a.role] = Join-Path $set $a.name
        "  setup-files\$($a.name): $($a.size) bytes, SHA-256 as published"
    }

    if ($Launcher) {
        foreach ($f in "inFAMOUS 2.exe", "SDL3.dll") {
            Copy-Item -LiteralPath (Join-Path $Launcher $f) -Destination $Stage
            $h = (Get-FileHash -LiteralPath (Join-Path $Stage $f) -Algorithm SHA256).Hash
            $script:LauncherFiles += @{ $f = $h }
            "  ${f}: $((Get-Item -LiteralPath (Join-Path $Stage $f)).Length) bytes, sha256 $($h.ToLower())"
        }
        if ($Signed) {   # the guide says it is not signed: not for a signed one
            $p = Join-Path $Stage "How to install.txt"
            $t = [IO.File]::ReadAllText($p)
            $new = [regex]::Replace($t, '(?s)Windows may say it does not know this program:.*?then "Run anyway"\.', "Windows may ask first: the program is new. Click `"More info`". If the publisher`r`n     is `"SignPath Foundation`", who signs this project's programs, click `"Run anyway`". If it is anything else, don't`r`n     run it: download the zip again.")
            if ($new -eq $t) { throw "How to install.txt has no sentence about the signature any more: change fill_stage.ps1 too" }
            [IO.File]::WriteAllText($p, $new)
        }
    } else {   # the guide's first way is the launcher
        $p = Join-Path $Stage "How to install.txt"
        [IO.File]::WriteAllText($p, [IO.File]::ReadAllText($p).Replace('Double-click "inFAMOUS 2.exe"', 'Double-click "Install inFAMOUS 2.cmd"'))
    }

    # the license texts, from the archives themselves; SDL3's, glslang's and the Vulkan headers' from tools\full_zip\licenses
    $lic = Join-Path $Stage "licenses"
    New-Item -ItemType Directory -Force $lic | Out-Null
    Copy-Item -LiteralPath (Join-Path $here "licenses.txt") -Destination (Join-Path $lic "READ ME.txt")
    Copy-Item -Path (Join-Path $here "licenses\*.txt") -Destination $lic
    function Copy-Entry([string]$Zip, [string]$Like, [string]$To) {
        $z = [IO.Compression.ZipFile]::OpenRead($Zip)
        try {
            $e = @($z.Entries | Where-Object { $_.FullName -like $Like })
            if ($e.Count -ne 1) { throw "$Like in $(Split-Path -Leaf $Zip): $($e.Count) found, not 1" }
            [IO.Compression.ZipFileExtensions]::ExtractToFile($e[0], (Join-Path $lic $To), $true)
        } finally { $z.Dispose() }
    }
    if ($Launcher) {   # the launcher's SDL3.dll is the one the published engine archive has
        Copy-Entry $at.engine "SDL3.dll" "SDL3.check"
        $c = Join-Path $lic "SDL3.check"
        if ((Get-FileHash -LiteralPath $c -Algorithm SHA256).Hash -ne $LauncherFiles["SDL3.dll"]) { throw "the launcher's SDL3.dll is not the one in $(Split-Path -Leaf $at.engine)" }
        Remove-Item -LiteralPath $c -Force
    }
    Copy-Entry $at.python "LICENSE.txt" "Python.txt"
    Copy-Entry $at.pycrypto "*.dist-info/licenses/LICENSE.rst" "pycryptodome.txt"
    Copy-Entry $at.pycrypto "*/mldsa-native/LICENSE" "pycryptodome-mldsa-native.txt"
    Copy-Entry $at.pycrypto "*/mlkem-native/LICENSE" "pycryptodome-mlkem-native.txt"
    Copy-Entry $at.engine "nvngx_dlss_LICENSE.txt" "NVIDIA-DLSS.txt"
    Copy-Entry $at.engine "amd_fidelityfx_LICENSE.md" "AMD-FidelityFX.txt"
    & (Join-Path $env:WINDIR "System32\tar.exe") -xf $at.toolchain -C $lic LICENSE.TXT
    if ($LASTEXITCODE -or -not (Test-Path -LiteralPath (Join-Path $lic "LICENSE.TXT"))) { throw "no LICENSE.TXT in $(Split-Path -Leaf $at.toolchain)" }
    Move-Item -LiteralPath (Join-Path $lic "LICENSE.TXT") -Destination (Join-Path $lic "LLVM.txt") -Force

    # the links to Sony's files, from the list Setup itself uses, and the folder to put them in
    . (Join-Path $Stage "tools\sony_links.ps1")
    Write-SonyLinksText (Join-Path $Stage "Sony files - download links.txt") (Join-Path $Stage "tools\sony_files.py")
    New-Item -ItemType Directory -Force (Join-Path $Stage "Sony files") | Out-Null
    [IO.File]::WriteAllText((Join-Path $Stage "Sony files\Put Sony's files here.txt"),
        "Optional. If you downloaded the PS3 firmware (PS3UPDAT.PUP) or the game's updates (.pkg) from Sony yourself,`r`nput them in this folder and press Install. The links are in 'Sony files - download links.txt', one folder up.`r`nSetup checks them before it uses them, and doesn't change or delete them. An empty folder is fine too.`r`n")
    "  licenses\, Sony files - download links.txt, How to install.txt"
}
