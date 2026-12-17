<#
.SYNOPSIS
  Publishes a Dora release on GitHub, so others can install it and get updates automatically.

.DESCRIPTION
  1. Builds and signs the package with tools/package.ps1, pointing the installer at the latest
     GitHub release (https://github.com/<repo>/releases/latest/download/...).
  2. Commits the new version number (src/Dora.App/Package.appxmanifest) and tags it v<version>.
  3. Pushes main and the tag, then creates the GitHub release with these files:
       Dora.appinstaller   what people open to install; Windows checks it for updates
       Dora.msix           the app
       Dora.cer            the certificate people trust once (see docs/install.md)
       the frameworks      Windows App Runtime and the VC++ runtime packages

  Every install made from a release updates itself to the next one: Windows re-reads
  .../releases/latest/download/Dora.appinstaller each time Dora starts.

  Needs: a clean working tree on main, and the GitHub CLI (gh) logged in.

.EXAMPLE
  ./tools/release.ps1                   # next build number
  ./tools/release.ps1 -Version 0.2.0.0
  ./tools/release.ps1 -Notes "Details panel, folding sidebar"
#>
param(
    [string] $Version,
    [string] $Notes,
    [string] $Repo = 'siposbnc/dora'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$dist = Join-Path $root 'dist'
$manifestPath = Join-Path $root 'src\Dora.App\Package.appxmanifest'

# git and gh write progress to stderr; with $ErrorActionPreference = 'Stop' (and the output
# redirected) PowerShell turns that into a terminating error. Judge them by exit code instead.
function Invoke-Native([scriptblock] $command, [string] $what) {
    $saved = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try { & $command 2>&1 | ForEach-Object { "$_" } | Write-Host }
    finally { $ErrorActionPreference = $saved }
    if ($LASTEXITCODE) { throw "$what failed (exit code $LASTEXITCODE)" }
}

Push-Location $root
try {
    if (git status --porcelain) { throw 'Commit or stash your changes first: a release is made from a clean main.' }
    if ((git rev-parse --abbrev-ref HEAD) -ne 'main') { throw 'Releases are made from main.' }
    gh auth status *> $null
    if ($LASTEXITCODE) { throw 'Log in to GitHub first: gh auth login' }

    # Build, sign, write the installer for the GitHub download location.
    $base = "https://github.com/$Repo/releases/latest/download"
    $packageArgs = @{ BaseUri = $base }
    if ($Version) { $packageArgs.Version = $Version }
    & (Join-Path $PSScriptRoot 'package.ps1') @packageArgs
    [xml]$manifest = Get-Content $manifestPath -Raw
    $Version = $manifest.Package.Identity.Version
    $tag = "v$Version"

    # The version number is part of the source: commit and tag it.
    Invoke-Native { git add $manifestPath } 'git add'
    Invoke-Native { git commit -m "Release $Version" } 'git commit'
    Invoke-Native { git tag $tag } 'git tag'
    Invoke-Native { git push origin main } 'git push main'
    Invoke-Native { git push origin $tag } 'git push tag'

    $files = @(
        (Join-Path $dist 'Dora.appinstaller'),
        (Join-Path $dist 'Dora.msix'),
        (Join-Path $dist 'Dora.cer')
    ) + (Get-ChildItem (Join-Path $dist 'deps') -File | ForEach-Object FullName)

    if (-not $Notes) { $Notes = "Dora $Version. To install, see https://github.com/$Repo/blob/main/docs/install.md" }
    Invoke-Native { gh release create $tag @files --repo $Repo --title "Dora $Version" --notes $Notes --latest } 'gh release create'
    Write-Host "Released ${tag}: https://github.com/$Repo/releases/tag/$tag"
    Write-Host "Installer: $base/Dora.appinstaller"
}
finally {
    Pop-Location
}
