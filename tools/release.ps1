#Requires -Version 7
<#
.SYNOPSIS
    Builds and packages CreationEngineRaytracing for Skyrim and/or Fallout 4.

.DESCRIPTION
    For each game: configures (if needed), builds, then installs the "Mod" component into a staging
    folder under dist/ via `cmake --install --prefix`, so the MO2 deploy folder is not touched.
    Produces one mod archive per game (Data layout: SKSE|F4SE/Plugins incl. PDB, + Shaders).

.EXAMPLE
    ./tools/release.ps1
    ./tools/release.ps1 -Game Fallout4 -Config Release
    ./tools/release.ps1 -Version 0.1.0 -Publish
#>
[CmdletBinding()]
param(
    [ValidateSet('All', 'Skyrim', 'Fallout4')]
    [string]$Game = 'All',

    [ValidateSet('RelWithDebInfo', 'Release')]
    [string]$Config = 'RelWithDebInfo',

    # Defaults to the project() version in CMakeLists.txt plus the short commit hash.
    [string]$Version,

    # Configure presets to build from (binary dir is build/<preset>).
    [string]$SkyrimPreset = 'SKYRIM-AUTO-DEPLOYMENT',
    [string]$Fallout4Preset = 'FO4-AUTO-DEPLOYMENT',

    # Re-run the configure step even if the build dir already exists.
    [switch]$Reconfigure,

    # Skip the build and only package the existing binaries.
    [switch]$NoBuild,

    # Create a draft GitHub release (tag v<Version>) with the archives. Requires the gh CLI.
    [switch]$Publish
)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true

$Root = Split-Path -Parent $PSScriptRoot
$DistDir = Join-Path $Root 'dist'

function Invoke-Step([string]$Name, [scriptblock]$Block) {
    Write-Host "==> $Name" -ForegroundColor Cyan
    & $Block
}

if (-not $Version) {
    $cmakeLists = Get-Content (Join-Path $Root 'CMakeLists.txt') -Raw
    if ($cmakeLists -notmatch 'VERSION\s+(\d+\.\d+\.\d+)') { throw 'Could not read project version from CMakeLists.txt' }
    $sha = (git -C $Root rev-parse --short HEAD).Trim()
    $Version = "$($Matches[1])-$sha"
}

if (git -C $Root status --porcelain --untracked-files=no) {
    Write-Warning 'Working tree has uncommitted changes; the package will not match the commit.'
}

$targets = @(
    @{ Name = 'Skyrim';   Preset = $SkyrimPreset;   Xse = 'SKSE' }
    @{ Name = 'Fallout4'; Preset = $Fallout4Preset; Xse = 'F4SE' }
) | Where-Object { $Game -eq 'All' -or $_.Name -eq $Game }

New-Item -ItemType Directory -Force $DistDir | Out-Null
$artifacts = @()

foreach ($t in $targets) {
    $buildDir = Join-Path $Root "build/$($t.Preset)"
    $modDir = Join-Path $DistDir "stage/$($t.Name)"

    if (-not $NoBuild) {
        if ($Reconfigure -or -not (Test-Path (Join-Path $buildDir 'CMakeCache.txt'))) {
            Invoke-Step "$($t.Name): configure ($($t.Preset))" {
                cmake -S $Root --preset $t.Preset
            }
        }

        if ($t.Name -eq 'Fallout4') {
            # The CMake ExternalProject never re-runs xmake, so make sure CommonLibF4 is current.
            Invoke-Step 'Fallout4: build CommonLibF4 (xmake)' {
                $missing = git -C (Join-Path $Root 'extern/CommonLibF4') submodule status --recursive | Where-Object { $_ -match '^-' }
                if ($missing) {
                    throw "Uninitialized CommonLibF4 submodules:`n$($missing -join "`n")`nRun: git -C extern/CommonLibF4 submodule update --init --recursive"
                }
                Push-Location (Join-Path $Root 'extern/CommonLibF4')
                try {
                    # Same mode cmake/CommonLibF4.cmake links against; also needed on a fresh checkout (CI).
                    xmake f -P . -m releasedbg -y
                    xmake build -P . -y
                } finally { Pop-Location }
            }
        }

        Invoke-Step "$($t.Name): build ($Config)" {
            cmake --build $buildDir --config $Config --target CreationEngineRaytracing
        }
    }

    Invoke-Step "$($t.Name): stage" {
        if (Test-Path $modDir) { Remove-Item -Recurse -Force $modDir }
        cmake --install $buildDir --config $Config --component Mod --prefix $modDir

        # Debug layer is only for local validation runs.
        Get-ChildItem $modDir -Recurse -Filter 'd3d12SDKLayers.dll' | Remove-Item -Force
    }

    $dll = Join-Path $modDir "$($t.Xse)/Plugins/CreationEngineRaytracing.dll"
    if (-not (Test-Path $dll)) { throw "$($t.Name): $dll was not staged" }

    Invoke-Step "$($t.Name): archive" {
        $modZip = Join-Path $DistDir "CreationEngineRaytracing-$($t.Name)-$Version.zip"
        if (Test-Path $modZip) { Remove-Item -Force $modZip }

        Add-Type -AssemblyName System.IO.Compression.FileSystem
        [IO.Compression.ZipFile]::CreateFromDirectory($modDir, $modZip, 'Optimal', $false)
        $script:artifacts += $modZip
    }
}

Write-Host "`nPackages:" -ForegroundColor Green
$artifacts | Sort-Object | ForEach-Object { Write-Host "  $_ ($([math]::Round((Get-Item $_).Length / 1MB, 1)) MB)" }

if ($Publish) {
    if (-not (Get-Command gh -ErrorAction SilentlyContinue)) { throw 'gh CLI not found (winget install GitHub.cli)' }
    $tag = "v$Version"
    $sha = (git -C $Root rev-parse HEAD).Trim()
    Invoke-Step "Publish draft release $tag" {
        gh release create $tag @artifacts --repo Gistix/CreationEngineRaytracing --target $sha `
            --title "CreationEngineRaytracing $Version" --generate-notes --draft
    }
}
