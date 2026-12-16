<#
.SYNOPSIS
  Builds Dora with the installed Visual Studio Build Tools (no IDE needed).
.EXAMPLE
  ./build.ps1                       # Debug x64, all projects
  ./build.ps1 -Configuration Release
  ./build.ps1 -Test                 # build, then run the core unit tests
  ./build.ps1 -Deploy               # build, then register the app for this user (needs Developer Mode)
#>
param(
    [ValidateSet('Debug', 'Release')] [string] $Configuration = 'Debug',
    [string] $Platform = 'x64',
    [string] $Target = 'Build',
    [switch] $Test,
    [switch] $Deploy
)
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vsPath = & $vswhere -latest -products * -requires Microsoft.Component.MSBuild -property installationPath
if (-not $vsPath) { throw 'MSBuild not found. Install Visual Studio Build Tools 2022.' }
$msbuild = Join-Path $vsPath 'MSBuild\Current\Bin\MSBuild.exe'

# Restore NuGet packages (packages.config) for the app project.
& $msbuild "$root\Dora.sln" -t:Restore -p:RestorePackagesConfig=true -p:Configuration=$Configuration -p:Platform=$Platform -nologo -v:minimal
if ($LASTEXITCODE) { exit $LASTEXITCODE }

& $msbuild "$root\Dora.sln" -t:$Target -p:Configuration=$Configuration -p:Platform=$Platform -m -nologo -v:minimal
if ($LASTEXITCODE) {
    # Parallel compiles each map the large precompiled header; when the PC is short of memory that
    # fails (C3859/C1076). One compiler at a time still works.
    Write-Host 'Build failed; trying again with one compiler process at a time.'
    & $msbuild "$root\Dora.sln" -t:$Target -p:Configuration=$Configuration -p:Platform=$Platform -m:1 -p:CL_MPCount=1 -nologo -v:minimal
    if ($LASTEXITCODE) { exit $LASTEXITCODE }
}

if ($Test) {
    & "$root\bin\$Platform\$Configuration\Dora.Core.Tests\Dora.Core.Tests.exe"
    if ($LASTEXITCODE) { exit $LASTEXITCODE }
}

if ($Deploy) {
    # Debug builds depend on the debug C++ runtime frameworks; they ship with the Windows SDK.
    if ($Configuration -eq 'Debug') {
        $sdk = "${env:ProgramFiles(x86)}\Microsoft SDKs\Windows Kits\10\ExtensionSDKs"
        foreach ($name in 'Microsoft.VCLibs.140.00.Debug', 'Microsoft.VCLibs.140.00.Debug.UWPDesktop') {
            if (-not (Get-AppxPackage -Name $name | Where-Object Architecture -eq $Platform)) {
                $folder = if ($name -like '*UWPDesktop') { 'Microsoft.VCLibs.Desktop' } else { 'Microsoft.VCLibs' }
                $appx = Get-ChildItem "$sdk\$folder\14.0\Appx\Debug\$Platform" -Filter *.appx | Select-Object -First 1
                Write-Host "Installing framework $name"
                Add-AppxPackage -Path $appx.FullName
            }
        }
    }
    $layout = "$root\bin\$Platform\$Configuration\Dora.App"
    # Windows refuses to re-register the same package version from a different folder
    # (e.g. switching Debug <-> Release), so drop the old registration first.
    $existing = Get-AppxPackage -Name 'Dora.FileManager'
    if ($existing -and ($existing.InstallLocation -ne $layout)) {
        Write-Host "Removing registration from $($existing.InstallLocation)"
        Remove-AppxPackage -Package $existing.PackageFullName
    }
    Write-Host "Registering $layout\AppxManifest.xml"
    Add-AppxPackage -Register "$layout\AppxManifest.xml" -ForceApplicationShutdown
    $now = (Get-AppxPackage -Name 'Dora.FileManager').InstallLocation
    if ($now -ne $layout) { throw "Registration failed: package still points to '$now'" }
    Write-Host 'Done. Start it with: dora [folder]'
}
