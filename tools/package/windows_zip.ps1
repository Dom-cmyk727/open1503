# Builds a standalone Windows x64 release archive: open1503-<version>-windows-x86_64.zip
# plus SHA256SUMS.txt. Mirrors tools/package/linux_tarball.sh.
#
# Usage:
#   powershell -ExecutionPolicy Bypass -File tools/package/windows_zip.ps1 [-Version 0.1.0-alpha.1] [-ExePath ...] [-OutDir build/package]
param(
    [string]$Version = "",
    [string]$ExePath = "",
    [string]$OutDir = ""
)

$ErrorActionPreference = "Stop"
$Root = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path

if (-not $Version) {
    $cm = Get-Content (Join-Path $Root "CMakeLists.txt") -Raw
    $base = "0.1.0"
    if ($cm -match 'project\([^)]*VERSION\s+([0-9.]+)') { $base = $Matches[1] }
    $hash = (git -C $Root rev-parse --short=7 HEAD 2>$null)
    if ($hash) { $Version = "$base-g$($hash.Trim())" } else { $Version = $base }
}

if (-not $ExePath) {
    $candidates = @(
        (Join-Path $Root "build\ninja-release\src\app\open1503.exe"),
        (Join-Path $Root "build\msvc\src\app\Release\open1503.exe")
    )
    foreach ($c in $candidates) {
        if (Test-Path $c) { $ExePath = $c; break }
    }
}
if (-not $ExePath -or -not (Test-Path $ExePath)) {
    throw "open1503.exe not found. Build target 'open1503' in Release mode first or pass -ExePath."
}

if (-not $OutDir) { $OutDir = Join-Path $Root "build\package" }
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

$Name = "open1503-$Version-windows-x86_64"
$StageRoot = Join-Path $OutDir "_stage_$Name"
$PkgDir = Join-Path $StageRoot $Name
$ZipPath = Join-Path $OutDir "$Name.zip"

if (Test-Path $StageRoot) { Remove-Item -Recurse -Force $StageRoot }
if (Test-Path $ZipPath) { Remove-Item -Force $ZipPath }

New-Item -ItemType Directory -Force -Path (Join-Path $PkgDir "data") | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $PkgDir "licenses") | Out-Null

Copy-Item $ExePath (Join-Path $PkgDir "open1503.exe")
Copy-Item -Recurse (Join-Path $Root "data\ui") (Join-Path $PkgDir "data\ui")
Copy-Item -Recurse (Join-Path $Root "data\maps") (Join-Path $PkgDir "data\maps")
Copy-Item -Recurse (Join-Path $Root "data\effects") (Join-Path $PkgDir "data\effects")
Copy-Item (Join-Path $Root "LICENSE") (Join-Path $PkgDir "LICENSE")
Copy-Item (Join-Path $Root "THIRD_PARTY_NOTICES.md") (Join-Path $PkgDir "THIRD_PARTY_NOTICES.md")
Copy-Item (Join-Path $Root "tools\package\licenses\*.txt") (Join-Path $PkgDir "licenses\")

$ReadmeWin = @"
OPEN1503 $Version - Early Alpha Release (Windows x64)
=====================================================

OPEN1503 is an open-source, clean-room C++20 engine reimplementation for Anno 1503
(licensed under GNU GPL v3.0; see LICENSE and THIRD_PARTY_NOTICES.md).

IMPORTANT: This archive contains NO original game files. You must have a legally
purchased copy of Anno 1503 - History Edition (Steam) or Anno 1503 A.D. (GOG Classic)
installed on your computer.

Quick Start
-----------
1. Extract this entire folder somewhere (keep data/ next to open1503.exe).
2. Double-click open1503.exe.
   OPEN1503 auto-detects standard Steam History Edition and GOG Classic installs.
3. If your game is installed in a custom directory, launch from PowerShell with:
     .\open1503.exe --game-dir "C:\Path\To\Anno 1503 - History Edition"
   or set the environment variable:
     `$env:OPEN1503_GAME_DIR = "C:\Path\To\Anno 1503 - History Edition"
     .\open1503.exe

Requirements
------------
- Windows 10 / 11 (64-bit)
- Vulkan / Direct3D 12 compatible GPU with up-to-date drivers
- Microsoft Visual C++ Redistributable (x64, 2015-2022) - already present on most gaming PCs
- Legal installation of Anno 1503 (History Edition or Classic)

Useful CLI Options
------------------
- open1503.exe                           Launch into Main Menu
- open1503.exe --endless --players 4     Start an Endless match immediately
  (add --map-size / --island-size small|medium|large|huge, --seed <n>)
- open1503.exe --load <file.o153save>    Load a save file directly
- open1503.exe --lang de                 Force German (or en for English)
- open1503.exe --skip-intro              Skip the intro video
- open1503.exe --host --name Governor    Host a Multiplayer Lobby (UDP 15030)
- open1503.exe --join <ip> --name Name   Join a Multiplayer Lobby
- open1503.exe --mp-self-test            Run local 6-peer (5+1 JIP) UDP lockstep check

Controls
--------
- Arrow keys / WASD (+ Shift) / R-drag : Pan camera
- Mouse wheel / + - / Home             : Smooth zoom / reset zoom to 1:1
- Q / E                                : Rotate camera 90 degrees
- B / R (, . MClick) / F / X           : Build Menu / rotate ghost / auto-fill / demolish
- Right-click (Shift + R-click)        : Move/sail/attack (hold Shift to queue waypoints)
- G / M / F4                           : Land/board Scout / build Market / cycle ships
- K (C) / T / U / L                    : Kontor / Trade Routes / Research / Chronicle
- F11 / F2 (Tab) / F1 (Shift+F1)       : Diplomacy / Statistics / Hotkeys (FPS overlay)
- F3                                   : Toggle Enhanced Water vs Original Water
- P / F5 / F6 / F7 / F8                : Pause / 1x / 2x / 4x / 8x speed (MP max 2x)
- F10 / F9 / Enter / Esc               : Quick Save / Quick Load / MP Chat / Menu

Early Alpha Disclaimer
----------------------
This is a very early public preview build. Expect rough edges, missing features,
and save-format changes between alpha releases. Please report issues at:
  https://github.com/Dom-cmyk727/open1503/issues

"@
[System.IO.File]::WriteAllText((Join-Path $PkgDir "README-windows.txt"), $ReadmeWin, [System.Text.UTF8Encoding]::new($false))

Add-Type -AssemblyName System.IO.Compression.FileSystem
[System.IO.Compression.ZipFile]::CreateFromDirectory($StageRoot, $ZipPath, [System.IO.Compression.CompressionLevel]::Optimal, $false)

$Hash = (Get-FileHash -Algorithm SHA256 $ZipPath).Hash.ToLowerInvariant()
$SumsPath = Join-Path $OutDir "SHA256SUMS.txt"
[System.IO.File]::WriteAllText($SumsPath, "$Hash  $Name.zip`n", [System.Text.UTF8Encoding]::new($false))

Remove-Item -Recurse -Force $StageRoot
$SizeMB = [Math]::Round((Get-Item $ZipPath).Length / 1MB, 2)
Write-Host "Built: $ZipPath ($SizeMB MB)"
Write-Host "SHA256: $Hash"
