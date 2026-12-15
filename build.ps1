<#
.SYNOPSIS
  Builds Dora with the installed Visual Studio Build Tools (no IDE needed).
.EXAMPLE
  ./build.ps1                       # Debug x64, all projects
  ./build.ps1 -Configuration Release
  ./build.ps1 -Test                 # build, then run the core unit tests
#>
param(
    [ValidateSet('Debug', 'Release')] [string] $Configuration = 'Debug',
    [string] $Platform = 'x64',
    [string] $Target = 'Build',
    [switch] $Test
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
if ($LASTEXITCODE) { exit $LASTEXITCODE }

if ($Test) {
    & "$root\bin\$Platform\$Configuration\Dora.Core.Tests\Dora.Core.Tests.exe"
    exit $LASTEXITCODE
}
