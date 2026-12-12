# Sony's own files for this port (the PS3 firmware and the game's updates), for players who want to download them
# themselves: the links, read from tools\sony_files.py (the one list there is), and the folder to put the files in.
# Dot-sourced by tools\setup.ps1, tools\setup_common.ps1 and tools\make_release_zip.ps1 -Full.
#   Get-SonyLinks [-Title <BCES01143 ...>]   the files: Title, Version, What, Size (bytes), Url, Name
#   Get-SonyOwnDir                           <port folder>\Sony files (the player's folder: read, never deleted)
#   Get-SonyOwnFile $Link                    the player's file with that size there, or $null (its checksum is
#                                            checked by sony_files.py before it is used)
#   Write-SonyLinksText <file>               "Sony files - download links.txt" of the full zip
$script:SonyDiscNames = [ordered]@{ "BCES01143" = "Europe"; "BCES01144" = "Europe (second version)"; "BCES01229" = "Turkey"; "BCUS98125" = "USA"; "BCAS20181" = "Asia" }

function Get-SonyLinks([string]$Title = "", [string]$From = "") {
    if (-not $From) { $From = Join-Path $PSScriptRoot "sony_files.py" }
    $t = [IO.File]::ReadAllText($From).Replace("`r", "")
    $fw = [regex]::Match($t, '(?s)FW_MD5 = "([0-9a-f]{32})".*?FW_SIZE = (\d+).*?FW_URLS = \("([^"]+)" \+ FW_MD5 \+ "([^"]+)"')
    if (-not $fw.Success) { throw "tools\sony_files.py: the firmware's link was not found in it" }
    $u = $fw.Groups[3].Value + $fw.Groups[1].Value + $fw.Groups[4].Value
    $out = @([pscustomobject]@{ Title = ""; Version = "4.93"; What = "PS3 firmware 4.93"; Size = [long]$fw.Groups[2].Value; Url = $u; Name = "PS3UPDAT.PUP" })
    $n = 0
    foreach ($b in [regex]::Matches($t, '(?s)"(BC[A-Z]{2}\d{5})": \[(.*?)\n    \]')) {
        foreach ($p in [regex]::Matches($b.Groups[2].Value, '\("0(\d\.\d\d)", (\d+), "[0-9a-f]{40}",\s*"(http[^"]+)"\)')) {
            $n++
            if ($Title -and $b.Groups[1].Value -ne $Title) { continue }
            $url = $p.Groups[3].Value
            $out += [pscustomobject]@{ Title = $b.Groups[1].Value; Version = $p.Groups[1].Value; What = "Game update $($p.Groups[1].Value)"; Size = [long]$p.Groups[2].Value; Url = $url; Name = $url.Substring($url.LastIndexOf('/') + 1) }
        }
    }
    if ($n -ne 3 * $script:SonyDiscNames.Count) { throw "tools\sony_files.py: $n update links found in it, not $(3 * $script:SonyDiscNames.Count)" }
    $out
}

function Get-SonyOwnDir { Join-Path (Split-Path -Parent $PSScriptRoot) "Sony files" }

function Get-SonyOwnFile($Link) {
    $f = Get-ChildItem -LiteralPath (Get-SonyOwnDir) -File -ErrorAction SilentlyContinue | Where-Object { $_.Length -eq $Link.Size } | Select-Object -First 1
    if ($f) { $f.FullName } else { $null }
}

function Write-SonyLinksText([string]$Out, [string]$From = "") {
    $all = @(Get-SonyLinks -From $From)
    $mb = { param($b) "{0:N0} MB" -f ($b / 1MB) }
    $l = @(
        "SONY'S FILES: DOWNLOAD LINKS (optional)", "",
        "You don't have to do anything with this list. Setup downloads these files from Sony by itself.",
        "It is here for people who want to download them on their own. The links go to Sony's servers.", "",
        "What to do:",
        "  1. Download the PS3 firmware, and the three updates for YOUR disc. The code (BCES01143 and so on) is",
        "     printed on the disc and on the spine of the box. The install window shows it too, once you have",
        "     chosen your game (tick ""I'll download Sony's files myself"").",
        "  2. Put the files in the folder ""Sony files"", next to this text file. Don't unpack them.",
        "  3. Start ""Install inFAMOUS 2.cmd"". It checks each file before it uses it. What is missing or damaged",
        "     comes from Sony as usual. Your files in ""Sony files"" are not changed or deleted.", "",
        "The digital (PSN) version needs only the PS3 firmware.", "", "",
        "PS3 FIRMWARE 4.93, for every version   (PS3UPDAT.PUP, $(& $mb $all[0].Size))", "", $all[0].Url, "")
    foreach ($t in $script:SonyDiscNames.Keys) {
        $p = @($all | Where-Object { $_.Title -eq $t })
        $l += @("", "$t - $($script:SonyDiscNames[$t]) disc   (three updates, $(& $mb ($p | Measure-Object Size -Sum).Sum) together)", "")
        foreach ($x in $p) { $l += @("Update $($x.Version), $(& $mb $x.Size):", $x.Url, "") }
    }
    [IO.File]::WriteAllText($Out, ($l -join "`r`n"), (New-Object Text.UTF8Encoding($false)))
}
