# Download the third-party pieces the build needs into deps\ (tools\build_deps.cmd then builds glslang).
#   deps\Vulkan-Headers   KhronosGroup/Vulkan-Headers v1.3.296         (Apache-2.0 / MIT)
#   deps\glslang-src      KhronosGroup/glslang 15.1.0                  (BSD-3 and others)
#   deps\SDL3-3.4.22     libsdl-org SDL3-devel-3.4.22-VC.zip          (zlib; its include\SDL3\ is what the
#                         engine includes, <SDL3/SDL.h>; SDL2 until 2026-12-05)
# Only what Windows has: GitHub's ZIP archives of the two tags (no git), .NET for the download and
# the unpacking. "Already there" = the folder's .source file names the same tag (or an older
# Setup's git checkout).
# -Sdl3Only: just SDL3, all that "inFAMOUS 2.exe" (tools\installer) needs; its SHA-256 is fixed below.
param([switch]$Sdl3Only)
$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "setup_common.ps1")      # Save-Url
Add-Type -AssemblyName System.IO.Compression.FileSystem
$root = Split-Path -Parent $PSScriptRoot
$deps = Join-Path $root "deps"
New-Item -ItemType Directory -Force $deps | Out-Null

# A GitHub repo at a tag, as a ZIP, unpacked into $Dir without the archive's top folder.
function Get-RepoZip([string]$Repo, [string]$Tag, [string]$Dir) {
    $marker = Join-Path $Dir ".source"
    if ((Test-Path -LiteralPath (Join-Path $Dir ".git")) -or ((Test-Path -LiteralPath $marker) -and (Get-Content -LiteralPath $marker -Raw).Trim() -eq "$Repo $Tag")) {
        "  $(Split-Path $Dir -Leaf): already there"; return
    }
    $zip = Join-Path $deps "$(Split-Path $Dir -Leaf)-$Tag.zip"
    Save-Url "https://codeload.github.com/$Repo/zip/refs/tags/$Tag" $zip "$Repo $Tag"
    $tmp = "$Dir.unpack"
    foreach ($d in $tmp, $Dir) { Remove-Tree $d }
    [IO.Compression.ZipFile]::ExtractToDirectory($zip, $tmp)
    $top = Get-ChildItem -LiteralPath $tmp -Directory | Select-Object -First 1
    Move-Item -LiteralPath $top.FullName $Dir
    Remove-Tree $tmp
    Remove-Item -LiteralPath $zip
    Set-Content -LiteralPath $marker -Value "$Repo $Tag"
    "  $(Split-Path $Dir -Leaf): $Repo $Tag"
}
if (-not $Sdl3Only) {
    Get-RepoZip "KhronosGroup/Vulkan-Headers" "v1.3.296" (Join-Path $deps "Vulkan-Headers")
    Get-RepoZip "KhronosGroup/glslang" "15.1.0" (Join-Path $deps "glslang-src")
}

$sdl = Join-Path $deps "SDL3-3.4.22"
$sdlSha = "8E2ABF2C6A0D91593B1CC9AF6DA5368F916DA7FC8DEFAE1BB1921247BA30954B"
if (-not (Test-Path -LiteralPath (Join-Path $sdl "cmake\SDL3Config.cmake"))) {
    $dl = Join-Path $deps "sdl3-dl"
    New-Item -ItemType Directory -Force $dl | Out-Null
    $zip = Join-Path $dl "SDL3-devel-3.4.22-VC.zip"
    if (-not (Test-Path -LiteralPath $zip)) {
        Save-Url "https://github.com/libsdl-org/SDL/releases/download/release-3.4.22/SDL3-devel-3.4.22-VC.zip" $zip `
            "SDL3 3.4.22" $sdlSha
    }
    $h = (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash
    if ($h -ne $sdlSha) {
        Remove-Item -LiteralPath $zip; throw "SDL3 download has the wrong SHA-256 ($h): deleted, run again"
    }
    Remove-Tree $sdl      # a half-unpacked earlier try
    [IO.Compression.ZipFile]::ExtractToDirectory($zip, $deps)
} else { "  SDL3-3.4.22: already there" }
"deps ready"
