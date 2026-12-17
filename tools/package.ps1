<#
.SYNOPSIS
  Builds a signed Dora.msix and a Dora.appinstaller for auto-updating installs (personal use).

.DESCRIPTION
  - Signs with a self-signed "CN=Sipos Bence" certificate (made once, kept in CurrentUser\My; the
    public part is exported to dist\Dora.cer). The Publisher in Package.appxmanifest must match.
  - Bumps the package version (third number) unless -Version is given, and writes it back to
    src\Dora.App\Package.appxmanifest (commit that change: it is the release number).
  - Writes everything to dist\ (ignored by git):
      dist\Dora.msix          the app (fixed name, the .appinstaller points at it)
      dist\Dora.appinstaller  install / update entry point
      dist\deps\*.msix|appx   frameworks Dora needs (Windows App Runtime, VC++ runtime)
      dist\Dora.cer           the certificate to trust (once per machine)

  Windows checks dist\Dora.appinstaller every time Dora starts, and updates in the background
  when a newer version is there. So: run this script again -> next start of Dora updates.

.EXAMPLE
  ./tools/package.ps1                 # next build number, e.g. 0.1.3.0 -> 0.1.4.0
  ./tools/package.ps1 -Version 0.2.0.0
  ./tools/package.ps1 -BaseUri https://github.com/siposbnc/dora/releases/latest/download
                                      # for sharing: the installer and its files are downloaded
                                      # from there (tools/release.ps1 does this and uploads them)

  First install (once):
    1. Trust the certificate (elevated PowerShell):
         Import-Certificate -FilePath D:\Dev\dora\dist\Dora.cer -CertStoreLocation Cert:\LocalMachine\TrustedPeople
    2. Remove the development registration if there is one (build.ps1 -Deploy):
         Get-AppxPackage Dora.FileManager | Remove-AppxPackage
    3. Install:  Add-AppxPackage -AppInstallerFile D:\Dev\dora\dist\Dora.appinstaller
       (or double-click Dora.appinstaller)
#>
param(
    [string] $Version,
    [string] $Platform = 'x64',
    # Where the files will be downloaded from (all in one place, flat: Dora.appinstaller,
    # Dora.msix and the frameworks). Empty: this PC's dist folder (personal use).
    [string] $BaseUri
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$dist = Join-Path $root 'dist'
$manifestPath = Join-Path $root 'src\Dora.App\Package.appxmanifest'

# --- certificate ---------------------------------------------------------------------------------
[xml]$manifest = Get-Content $manifestPath -Raw
$publisher = $manifest.Package.Identity.Publisher
$cert = Get-ChildItem Cert:\CurrentUser\My | Where-Object { $_.Subject -eq $publisher -and $_.HasPrivateKey -and $_.NotAfter -gt (Get-Date) } |
    Sort-Object NotAfter -Descending | Select-Object -First 1
if (-not $cert) {
    Write-Host "Creating signing certificate $publisher"
    $cert = New-SelfSignedCertificate -Type CodeSigningCert -Subject $publisher -CertStoreLocation Cert:\CurrentUser\My `
        -NotAfter (Get-Date).AddYears(5) -KeyUsage DigitalSignature -FriendlyName 'Dora signing (self-signed)' `
        -TextExtension @('2.5.29.19={text}')
}

# --- version -------------------------------------------------------------------------------------
$current = [version]$manifest.Package.Identity.Version
if (-not $Version) { $Version = '{0}.{1}.{2}.0' -f $current.Major, $current.Minor, ($current.Build + 1) }
$text = Get-Content $manifestPath -Raw
$text = $text -replace '(<Identity[^>]*?Version=")[^"]+(")', "`${1}$Version`${2}"
Set-Content $manifestPath $text -NoNewline
Write-Host "Version $current -> $Version"

# --- build and sign ------------------------------------------------------------------------------
$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.Component.MSBuild -property installationPath
$msbuild = Join-Path $vs 'MSBuild\Current\Bin\MSBuild.exe'
& $msbuild "$root\Dora.sln" -t:Restore -p:RestorePackagesConfig=true -p:Configuration=Release -p:Platform=$Platform -nologo -v:minimal
if ($LASTEXITCODE) { throw 'restore failed' }
$packages = Join-Path $dist 'packages'
if (Test-Path $packages) { Remove-Item $packages -Recurse -Force }
& $msbuild "$root\src\Dora.App\Dora.App.vcxproj" -p:Configuration=Release -p:Platform=$Platform `
    -p:GenerateAppxPackageOnBuild=true -p:AppxPackageSigningEnabled=true -p:PackageCertificateThumbprint=$($cert.Thumbprint) `
    -p:AppxBundle=Never -p:UapAppxPackageBuildMode=SideloadOnly "-p:AppxPackageDir=$packages\\" -m -nologo -v:minimal
if ($LASTEXITCODE) {
    # Short of memory for parallel compiles (C3859/C1076): one compiler at a time.
    & $msbuild "$root\src\Dora.App\Dora.App.vcxproj" -p:Configuration=Release -p:Platform=$Platform `
        -p:GenerateAppxPackageOnBuild=true -p:AppxPackageSigningEnabled=true -p:PackageCertificateThumbprint=$($cert.Thumbprint) `
        -p:AppxBundle=Never -p:UapAppxPackageBuildMode=SideloadOnly "-p:AppxPackageDir=$packages\\" -m:1 -p:CL_MPCount=1 -nologo -v:minimal
    if ($LASTEXITCODE) { throw 'build failed' }
}

$built = Get-ChildItem $packages -Recurse -Filter 'Dora.App_*.msix' | Select-Object -First 1
if (-not $built) { throw 'no package produced' }
Copy-Item $built.FullName (Join-Path $dist 'Dora.msix') -Force
Export-Certificate -Cert $cert -FilePath (Join-Path $dist 'Dora.cer') | Out-Null

# --- frameworks ----------------------------------------------------------------------------------
$deps = Join-Path $dist 'deps'
New-Item -ItemType Directory -Force $deps | Out-Null
$dependencies = @()
$runtime = Get-ChildItem $built.Directory.FullName -Recurse -Filter 'Microsoft.WindowsAppRuntime*.msix' |
    Where-Object { $_.Directory.Name -eq $Platform } | Select-Object -First 1
if ($runtime) { Copy-Item $runtime.FullName $deps -Force; $dependencies += Get-Item (Join-Path $deps $runtime.Name) }
$sdk = "${env:ProgramFiles(x86)}\Microsoft SDKs\Windows Kits\10\ExtensionSDKs"
foreach ($folder in 'Microsoft.VCLibs', 'Microsoft.VCLibs.Desktop') {
    $appx = Get-ChildItem "$sdk\$folder\14.0\Appx\Retail\$Platform" -Filter *.appx -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($appx) { Copy-Item $appx.FullName $deps -Force; $dependencies += Get-Item (Join-Path $deps $appx.Name) }
}

# Identity of a package file (name, version, publisher) from its manifest.
function Get-PackageIdentity($path) {
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $zip = [System.IO.Compression.ZipFile]::OpenRead($path)
    try {
        $entry = $zip.Entries | Where-Object FullName -eq 'AppxManifest.xml'
        $reader = New-Object System.IO.StreamReader($entry.Open())
        [xml]$m = $reader.ReadToEnd(); $reader.Close()
        return $m.Package.Identity
    } finally { $zip.Dispose() }
}

function To-Uri($path) {
    if ($BaseUri) { return $BaseUri.TrimEnd('/') + '/' + [System.Uri]::EscapeDataString((Split-Path $path -Leaf)) }
    ([System.Uri](Resolve-Path $path).Path).AbsoluteUri
}

# --- .appinstaller -------------------------------------------------------------------------------
$main = Get-PackageIdentity (Join-Path $dist 'Dora.msix')
$depXml = ($dependencies | ForEach-Object {
    $id = Get-PackageIdentity $_.FullName
    $arch = if ($id.ProcessorArchitecture) { $id.ProcessorArchitecture } else { $Platform }
    "    <Package Name=`"$($id.Name)`" Publisher=`"$($id.Publisher)`" Version=`"$($id.Version)`" ProcessorArchitecture=`"$arch`" Uri=`"$(To-Uri $_.FullName)`" />"
}) -join "`r`n"
$installerPath = Join-Path $dist 'Dora.appinstaller'
$installer = @"
<?xml version="1.0" encoding="utf-8"?>
<AppInstaller xmlns="http://schemas.microsoft.com/appx/appinstaller/2021" Version="$Version" Uri="$(if ($BaseUri) { $BaseUri.TrimEnd('/') + '/Dora.appinstaller' } else { ([System.Uri]$installerPath).AbsoluteUri })">
  <MainPackage Name="$($main.Name)" Publisher="$($main.Publisher)" Version="$($main.Version)" ProcessorArchitecture="$Platform" Uri="$(To-Uri (Join-Path $dist 'Dora.msix'))" />
  <Dependencies>
$depXml
  </Dependencies>
  <UpdateSettings>
    <OnLaunch HoursBetweenUpdateChecks="0" ShowPrompt="false" UpdateBlocksActivation="false" />
    <AutomaticBackgroundTask />
    <ForceUpdateFromAnyVersion>false</ForceUpdateFromAnyVersion>
  </UpdateSettings>
</AppInstaller>
"@
Set-Content $installerPath $installer -Encoding UTF8
Write-Host "Done: $installerPath (Dora $Version)"
