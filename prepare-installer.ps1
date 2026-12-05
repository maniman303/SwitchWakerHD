#Requires -Version 5.1
# prepare-installer.ps1 - Builds the project's Windows installer (SwitchWakerHD-Installer.exe,
# installer/build.ps1, WPF/.NET 4.8) then prints the exe's full path.
# Running that exe afterwards produces a fresh, switch-ready build. No arguments.

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

$repo    = $PSScriptRoot
$builder = Join-Path $repo 'installer\build.ps1'
$outDir  = Join-Path $repo 'installer\bin'
$exe     = Join-Path $outDir 'SwitchWakerHD-Installer.exe'

if (-not (Test-Path -LiteralPath $builder -PathType Leaf)) {
    throw "Installer builder not found: $builder"
}

# The vendored hd-minimap source (mods/ZeldaWWHDMods, a git submodule): the built installer builds the minimap
# in from it (no download); make sure it is checked out next to this repo's tools.
$submodule = Join-Path $repo 'mods\ZeldaWWHDMods'
if ((Get-Command git -ErrorAction SilentlyContinue) -and (Test-Path -LiteralPath (Join-Path $repo '.git'))) {
    git -C $repo submodule update --init --recursive -- mods/ZeldaWWHDMods
}
if (-not (Test-Path -LiteralPath (Join-Path $submodule 'hd-minimap\manifest.json') -PathType Leaf)) {
    Write-Warning "hd-minimap source not found at $submodule\hd-minimap; the installer cannot build the minimap in (git submodule update --init --recursive)."
}

New-Item -ItemType Directory -Path $outDir -Force | Out-Null
# Remove any stale/locked previous exe so the output is guaranteed to come from this run.
try { if (Test-Path -LiteralPath $exe) { Remove-Item -LiteralPath $exe -Force -ErrorAction SilentlyContinue } } catch { }

& $builder

if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) {
    throw "Installer was not produced: $exe"
}

$exePath = (Resolve-Path -LiteralPath $exe).Path
Write-Host ''
Write-Host "Installer exe: $exePath"
Write-Output $exePath
