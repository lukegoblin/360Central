<#
.SYNOPSIS
    Compiles 360CentralDash.vcxproj with the local Microsoft Xbox 360 SDK (XDK)
    and Visual Studio 2010 / .NET 4.0 MSBuild, then packages Apps/360Central/ into a ZIP.

.DESCRIPTION
    This script never embeds or redistributes any Microsoft XDK binaries.
    It detects the user's locally installed XDK (%XEDK% or standard Program Files path),
    invokes MSBuild.exe for Platform="Xbox 360", verifies the compiled 360Central.xex,
    and invokes package_dash.py to emit dist/360Central-Xbox360.zip and
    cache/packages/360Central-Xbox360-local.zip.
#>
param(
    [ValidateSet("Release", "Debug")]
    [string]$Configuration = "Release",

    [string]$XedkDir = "",

    [switch]$SkipPackage
)

$ErrorActionPreference = "Stop"

$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$DashDir   = Split-Path -Parent $ScriptDir
$RepoRoot  = Split-Path -Parent $DashDir
$Vcxproj   = Join-Path $DashDir "360CentralDash.vcxproj"

Write-Host "=== 360Central Xbox 360 Dashboard Build ($Configuration) ==="
Write-Host "Repo root : $RepoRoot"
Write-Host "Project   : $Vcxproj"

if (-not (Test-Path $Vcxproj)) {
    Write-Error "Project file not found: $Vcxproj"
    exit 1
}

# 1. Resolve XEDK installation
$xedkCandidates = @()
if ($XedkDir) { $xedkCandidates += $XedkDir }
if ($env:XEDK) { $xedkCandidates += $env:XEDK }
$xedkCandidates += "C:\Program Files (x86)\Microsoft Xbox 360 SDK"
$xedkCandidates += "C:\Program Files\Microsoft Xbox 360 SDK"

$resolvedXedk = $null
foreach ($cand in $xedkCandidates) {
    if ($cand -and (Test-Path (Join-Path $cand "include\xbox\xtl.h"))) {
        $resolvedXedk = $cand
        break
    }
}

if (-not $resolvedXedk) {
    Write-Error "Microsoft Xbox 360 SDK (XDK) not found. Set the XEDK environment variable or install the SDK (expected include\xbox\xtl.h). See xbox360-dash/BUILD.md."
    exit 2
}

$env:XEDK = $resolvedXedk
Write-Host "XEDK      : $resolvedXedk"

$imageXexPath = Join-Path $resolvedXedk "bin\win32\imagexex.exe"
if (-not (Test-Path $imageXexPath)) {
    Write-Warning "imagexex.exe not found at $imageXexPath - MSBuild Xbox 360 XEX post-build step may fail."
} else {
    Write-Host "ImageXex  : $imageXexPath"
}

# 2. Resolve MSBuild v4.0 (VS2010 / .NET Framework 4.0)
$msbuildCandidates = @(
    "C:\Windows\Microsoft.NET\Framework\v4.0.30319\MSBuild.exe",
    "C:\Windows\Microsoft.NET\Framework64\v4.0.30319\MSBuild.exe"
)
$msbuildPath = $null
foreach ($cand in $msbuildCandidates) {
    if (Test-Path $cand) {
        $msbuildPath = $cand
        break
    }
}

if (-not $msbuildPath) {
    Write-Error "MSBuild v4.0 not found (expected C:\Windows\Microsoft.NET\Framework\v4.0.30319\MSBuild.exe). Install Visual Studio 2010 + .NET Framework 4.0."
    exit 3
}
Write-Host "MSBuild   : $msbuildPath"

# 3. Verify VS2010 / Xbox 360 platform toolset props
$xboxProps = "C:\Program Files (x86)\MSBuild\Microsoft.Cpp\v4.0\Platforms\Xbox 360\Microsoft.Cpp.Xbox 360.default.props"
if (-not (Test-Path $xboxProps)) {
    Write-Warning "Xbox 360 MSBuild platform props not found at $xboxProps. Make sure the XDK Visual Studio 2010 integration was installed."
}

# 4. Run MSBuild
Write-Host ""
Write-Host "[1/2] Compiling 360Central.xex via MSBuild..."
$msbuildArgs = @(
    $Vcxproj,
    "/t:Build",
    "/p:Configuration=$Configuration",
    "/p:Platform=Xbox 360",
    "/m",
    "/v:minimal"
)

& $msbuildPath @msbuildArgs
$buildExit = $LASTEXITCODE
if ($buildExit -ne 0) {
    Write-Error "MSBuild failed with exit code $buildExit."
    exit $buildExit
}

# 5. Locate compiled XEX
$xexCandidates = @(
    (Join-Path $DashDir "Xbox 360\$Configuration\360Central.xex"),
    (Join-Path $DashDir "Xbox 360\$Configuration\360CentralDash.xex")
)
$builtXex = $null
foreach ($cand in $xexCandidates) {
    if (Test-Path $cand) {
        $builtXex = $cand
        break
    }
}

if (-not $builtXex) {
    Write-Error "Build succeeded, but compiled XEX was not found under xbox360-dash\Xbox 360\$Configuration\."
    exit 4
}

$xexSize = (Get-Item $builtXex).Length
Write-Host "Built XEX : $builtXex ($xexSize bytes)"

# 5b. Also build optional resident Guide/Audio plugin (360CentralPlugin.xex) if present
$builtPluginXex = $null
$pluginVcxproj = Join-Path $RepoRoot "xbox360-plugin\360CentralPlugin.vcxproj"
if (Test-Path $pluginVcxproj) {
    Write-Host ""
    Write-Host "[1b/2] Compiling 360CentralPlugin.xex (Guide branding + in-game Bluetooth audio)..."
    $plugArgs = @(
        $pluginVcxproj,
        "/t:Build",
        "/p:Configuration=$Configuration",
        "/p:Platform=Xbox 360",
        "/m",
        "/v:minimal"
    )
    & $msbuildPath @plugArgs
    if ($LASTEXITCODE -eq 0) {
        $plugCandidate = Join-Path $RepoRoot "xbox360-plugin\Xbox 360\$Configuration\360CentralPlugin.xex"
        if (Test-Path $plugCandidate) {
            $builtPluginXex = $plugCandidate
            Write-Host "Built Plug: $builtPluginXex ($((Get-Item $builtPluginXex).Length) bytes)"
        }
    } else {
        Write-Warning "360CentralPlugin.vcxproj build failed (exit $LASTEXITCODE); continuing with Dashboard-only package."
    }
}

if ($SkipPackage) {
    Write-Host "Skipping packaging (-SkipPackage specified)."
    exit 0
}

# 6. Package into Apps/360Central/ zip
Write-Host ""
Write-Host "[2/2] Packaging 360Central-Xbox360.zip..."
$pythonCandidates = @(
    (Join-Path $RepoRoot ".build-venv-win\Scripts\python.exe"),
    "python.exe",
    "python"
)
$pythonExe = $null
foreach ($cand in $pythonCandidates) {
    if (Test-Path $cand) {
        $pythonExe = $cand
        break
    }
    $cmd = Get-Command $cand -ErrorAction SilentlyContinue
    if ($cmd) {
        $pythonExe = $cmd.Source
        break
    }
}

if (-not $pythonExe) {
    Write-Error "Python interpreter not found to run package_dash.py."
    exit 5
}

$packageScript = Join-Path $ScriptDir "package_dash.py"
$outZip = Join-Path $RepoRoot "dist\360Central-Xbox360.zip"
$cacheZip = Join-Path $RepoRoot "cache\packages\360Central-Xbox360-local.zip"

$pkgArgs = @($packageScript, "--xex", $builtXex, "--out", $outZip, "--cache-copy", $cacheZip)
if ($builtPluginXex) {
    $pkgArgs += @("--plugin-xex", $builtPluginXex)
}
& $pythonExe @pkgArgs
$pkgExit = $LASTEXITCODE
if ($pkgExit -ne 0) {
    Write-Error "Packaging failed with exit code $pkgExit."
    exit $pkgExit
}

Write-Host ""
Write-Host "=== Build & Package Complete ==="
Write-Host "Package   : $outZip"
Write-Host "CacheCopy : $cacheZip"
exit 0
