<#
.SYNOPSIS
    Build a standalone Windows executable (360Central.exe) using PyInstaller.
.DESCRIPTION
    Creates/reuses a local build virtualenv (.build-venv-win), generates windows\AppIcon.ico,
    and packages 360Central into dist\360Central.exe (single-file by default, or fast-start
    folder bundle with -OneDir).
.PARAMETER OneDir
    Build a directory bundle (dist\360Central\360Central.exe) instead of a single-file .exe.
.PARAMETER Zip
    Also create a distributable ZIP archive (dist\360Central-win64.zip).
.PARAMETER Console
    Keep a console window visible for diagnostics/debugging.
.PARAMETER Python
    Optional explicit path to python.exe (3.10+).
.EXAMPLE
    .\windows\build_exe.ps1
.EXAMPLE
    .\windows\build_exe.ps1 -OneDir -Zip
#>
[CmdletBinding()]
param(
    [switch]$OneDir,
    [switch]$Zip,
    [switch]$Console,
    [string]$Python = ""
)

$ErrorActionPreference = "Stop"

$RootDir = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
Set-Location $RootDir

$VenvDir = Join-Path $RootDir ".build-venv-win"
$BuildDir = Join-Path $RootDir "build"
$DistDir = Join-Path $RootDir "dist"
$IconPath = Join-Path $RootDir "windows\AppIcon.ico"
$VersionFile = Join-Path $RootDir "windows\version_info.txt"
$LauncherPath = Join-Path $RootDir "windows\launcher.py"

function Test-ValidPython {
    param([string]$ExePath)
    if (-not $ExePath -or -not (Test-Path $ExePath)) { return $null }
    if ($ExePath -like "*\WindowsApps\*") { return $null }
    $prevEap = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        $ver = & $ExePath -c "import sys; print(f'{sys.version_info[0]}.{sys.version_info[1]}')" 2>$null
        if ($LASTEXITCODE -ne 0 -or -not $ver) { return $null }
        $parts = $ver.Trim().Split(".")
        $maj = [int]$parts[0]
        $min = [int]$parts[1]
        if ($maj -eq 3 -and $min -ge 10) {
            return @{ Path = $ExePath; Major = $maj; Minor = $min }
        }
    } catch {} finally {
        $ErrorActionPreference = $prevEap
    }
    return $null
}

function Find-BuildPython {
    if ($Python) {
        $info = Test-ValidPython $Python
        if (-not $info) {
            throw "Specified -Python '$Python' is not a valid Python 3.10+ executable."
        }
        return $info.Path
    }

    $candidates = @()

    # 1. Check standard per-user / system installs (prefer 3.13/3.12/3.11/3.10 for widest wheel coverage)
    $searchRoots = @(
        (Join-Path $env:LOCALAPPDATA "Programs\Python"),
        "C:\Program Files",
        "C:\"
    )
    foreach ($root in $searchRoots) {
        if (Test-Path $root) {
            Get-ChildItem -Path $root -Directory -Filter "Python3*" -ErrorAction SilentlyContinue | ForEach-Object {
                $exe = Join-Path $_.FullName "python.exe"
                $info = Test-ValidPython $exe
                if ($info) { $candidates += $info }
            }
        }
    }

    # 2. Check PATH (skipping Microsoft Store redirector)
    foreach ($cmdName in @("python", "python3")) {
        $cmd = Get-Command $cmdName -ErrorAction SilentlyContinue
        if ($cmd -and $cmd.Source) {
            $info = Test-ValidPython $cmd.Source
            if ($info) { $candidates += $info }
        }
    }

    if ($candidates.Count -gt 0) {
        # Prefer Python 3.10..3.13 over bleeding-edge versions lacking prebuilt wheels, highest minor first
        $preferred = $candidates | Where-Object { $_.Minor -le 13 } | Sort-Object -Property Minor -Descending
        if ($preferred) { return ($preferred | Select-Object -First 1).Path }
        return ($candidates | Sort-Object -Property Minor -Descending | Select-Object -First 1).Path
    }

    # 3. Try py launcher as last resort
    $pyLauncher = Get-Command "py" -ErrorAction SilentlyContinue
    if ($pyLauncher) {
        $resolved = & $pyLauncher.Source -3 -c "import sys; print(sys.executable)" 2>$null
        if ($LASTEXITCODE -eq 0 -and $resolved) {
            $info = Test-ValidPython $resolved.Trim()
            if ($info) { return $info.Path }
        }
    }

    throw "Python 3.10+ not found. Install Python from https://www.python.org/downloads/windows/ or pass -Python <path\to\python.exe>."
}

$VenvPython = Join-Path $VenvDir "Scripts\python.exe"
$VenvPip = Join-Path $VenvDir "Scripts\pip.exe"
$VenvPyInstaller = Join-Path $VenvDir "Scripts\pyinstaller.exe"

if (-not (Test-Path $VenvPython)) {
    $BasePython = Find-BuildPython
    Write-Host "==> Creating build virtualenv at $VenvDir (using $BasePython)" -ForegroundColor Cyan
    & $BasePython -m venv $VenvDir
    if ($LASTEXITCODE -ne 0) { throw "Failed to create virtual environment." }
}

$prevEap = $ErrorActionPreference
$ErrorActionPreference = "Continue"
& $VenvPython -c "import sys
try:
    import flask, internetarchive, requests, certifi, webview, pythonnet, PyInstaller, PIL
except Exception:
    sys.exit(1)"
$hasDeps = ($LASTEXITCODE -eq 0)
$ErrorActionPreference = $prevEap

if (-not $hasDeps) {
    Write-Host "==> Installing Python dependencies, pywebview & PyInstaller" -ForegroundColor Cyan
    $prevEap = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    & $VenvPip install -r (Join-Path $RootDir "requirements.txt") pywebview pyinstaller
    $pipInstallRc = $LASTEXITCODE
    $ErrorActionPreference = $prevEap
    if ($pipInstallRc -ne 0) { throw "Failed to install dependencies, pywebview, or PyInstaller." }
}

Write-Host "==> Generating windows\AppIcon.ico" -ForegroundColor Cyan
New-Item -ItemType Directory -Force -Path $BuildDir, $DistDir | Out-Null
& $VenvPython (Join-Path $RootDir "windows\make_icon.py") $IconPath
if ($LASTEXITCODE -ne 0) { throw "Failed to generate AppIcon.ico." }

$ModeFlag = if ($OneDir) { "--onedir" } else { "--onefile" }
$UiFlag = if ($Console) { "--console" } else { "--windowed" }

Write-Host "==> Building 360Central.exe ($ModeFlag $UiFlag)" -ForegroundColor Cyan
$WorkPath = Join-Path $BuildDir "pyinstaller-win"
if (Test-Path $WorkPath) { Remove-Item -Recurse -Force $WorkPath }
if ($OneDir) {
    $OldDir = Join-Path $DistDir "360Central"
    if (Test-Path $OldDir) {
        try { Remove-Item -Recurse -Force $OldDir }
        catch { throw "Could not replace $OldDir (is 360Central.exe still running? Quit it from the system tray and retry)." }
    }
} else {
    $OldExe = Join-Path $DistDir "360Central.exe"
    if (Test-Path $OldExe) {
        try { Remove-Item -Force $OldExe }
        catch { throw "Could not replace $OldExe (is 360Central.exe still running? Quit it from the system tray and retry)." }
    }
}

$env:PYINSTALLER_CONFIG_DIR = if ($env:PYINSTALLER_CONFIG_DIR) { $env:PYINSTALLER_CONFIG_DIR } else { Join-Path $BuildDir "pyi_cache" }

$pyiArgs = @(
    "--noconfirm",
    "--clean",
    $ModeFlag,
    $UiFlag,
    "--name", "360Central",
    "--icon", $IconPath,
    "--version-file", $VersionFile,
    "--distpath", $DistDir,
    "--workpath", $WorkPath,
    "--specpath", $BuildDir,
    "--paths", $RootDir,
    "--add-data", "$RootDir\templates;templates",
    "--add-data", "$RootDir\static;static",
    "--add-data", "$RootDir\shared;shared",
    "--add-data", "$RootDir\xbox360-dash;xbox360-dash",
    "--add-data", "$RootDir\xbox360-plugin;xbox360-plugin",
    "--add-data", "$IconPath;windows",
    "--hidden-import", "app",
    "--hidden-import", "xbox360_manager",
    "--hidden-import", "ai_assistant",
    "--hidden-import", "companion_server",
    "--hidden-import", "stream_receiver",
    "--hidden-import", "PIL.Image",
    "--hidden-import", "PIL.ImageDraw",
    "--hidden-import", "PIL.ImageFilter",
    "--hidden-import", "PIL.ImageFont",
    "--hidden-import", "PIL.JpegImagePlugin",
    "--hidden-import", "clr",
    "--hidden-import", "webview.platforms.winforms",
    "--hidden-import", "webview.platforms.edgechromium",
    "--collect-all", "internetarchive",
    "--collect-all", "webview",
    "--collect-all", "pythonnet",
    "--collect-all", "clr_loader",
    "--collect-data", "certifi",
    $LauncherPath
)

$prevEap = $ErrorActionPreference
$ErrorActionPreference = "Continue"
& $VenvPyInstaller @pyiArgs
$pyiRc = $LASTEXITCODE
$ErrorActionPreference = $prevEap
if ($pyiRc -ne 0) { throw "PyInstaller build failed." }

$OutputExe = if ($OneDir) { Join-Path $DistDir "360Central\360Central.exe" } else { Join-Path $DistDir "360Central.exe" }
if (-not (Test-Path $OutputExe)) {
    throw "Build completed but expected executable was not found at $OutputExe"
}

if ($Zip) {
    $ZipPath = Join-Path $DistDir "360Central-win64.zip"
    if (Test-Path $ZipPath) { Remove-Item -Force $ZipPath }
    Write-Host "==> Creating $ZipPath" -ForegroundColor Cyan
    if ($OneDir) {
        Compress-Archive -Path (Join-Path $DistDir "360Central") -DestinationPath $ZipPath -CompressionLevel Optimal
    } else {
        Compress-Archive -Path $OutputExe -DestinationPath $ZipPath -CompressionLevel Optimal
    }
}

$ExeSizeMB = [math]::Round((Get-Item $OutputExe).Length / 1MB, 1)
Write-Host ""
Write-Host "==> Done!" -ForegroundColor Green
Write-Host "    Executable : $OutputExe ($ExeSizeMB MB)"
if ($Zip) {
    $ZipPath = Join-Path $DistDir "360Central-win64.zip"
    Write-Host "    Archive    : $ZipPath"
}
Write-Host "    Tip        : Double-click 360Central.exe to launch, or right-click -> Run as administrator for FAT32 formatting."
