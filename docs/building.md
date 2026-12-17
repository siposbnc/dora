# Building and running Dora

## Requirements

- Windows 11, **Developer Mode on** (Settings › System › For developers), needed to register a dev build.
- Visual Studio **Build Tools 2022** with: C++ desktop (MSVC v143), Windows 11 SDK 10.0.26100,
  Universal Windows Platform build tools, Windows App SDK C++ build tools. No Visual Studio IDE needed.
- Windows App SDK **2.7 runtime** (`Microsoft.WindowsAppRuntime.2`, x64): installed by most WinUI apps;
  otherwise install the MSIX files from `packages\Microsoft.WindowsAppSDK.Runtime.*\tools\MSIX\win10-x64`.
- IDE: JetBrains Rider opens `Dora.sln` directly.

## Commands

```powershell
./build.ps1                         # restore NuGet packages + build Debug x64
./build.ps1 -Test                   # + run core unit tests
./build.ps1 -Configuration Release -Deploy   # build + register the app for this user
dora D:\some\folder                 # start it (execution alias from the package)
```

`-Deploy` also installs the debug C++ runtime frameworks (from the Windows SDK) on first use, and
switches the registration when you move between Debug and Release.

## Useful options

| Option | Effect |
|---|---|
| `dora <folder>` | Open that folder (default: your user folder) |
| `--sort=name\|modified\|size` | Start with that sort order |
| `--exit-after-load` | Close as soon as the folder is on screen (scripted timing runs) |

The open tabs are saved to `session.txt` next to the log (atomically, on every change) and restored at start.
`dora <folder>` adds a tab to the restored session; `--exit-after-load` runs neither restore nor save.

Timings are appended to `%LOCALAPPDATA%\Packages\Dora.FileManager_fx6pcnr735x2c\LocalState\perf.log`.

## Tools

- `tools/make-corpus.ps1 -Root D:\Dev\dora-corpus`: test folders with 1k / 10k / 100k items.
- `tools/screenshot.ps1 -Out shot.png`: captures the Dora window (also when it is behind other windows).
- `tools/send-keys.ps1 '^t', '^l', 'D:\Dev{ENTER}'`: brings Dora to the front and types keys (scripted UI checks).
- Core micro-benchmark: `$env:DORA_BENCH_DIR='D:\Dev\dora-corpus\flat-100k'; bin\x64\Release\Dora.Core.Tests\Dora.Core.Tests.exe -ts=bench --no-skip`

## Package versions

Pinned in `src/Dora.App/packages.config` and the version properties at the top of `Dora.App.vcxproj`
(keep both in sync). Windows App SDK 2.x is split into component packages; Dora references only
Base, Foundation, InteractiveExperiences, WinUI and Runtime (not AI, ML, Widgets, Search).
C++/WinRT stays on 2.0.250303.1 until 3.x has been evaluated.

## Installable package (MSIX + auto-update)

`./tools/package.ps1` builds a signed `dist\Dora.msix` and `dist\Dora.appinstaller` (next build
number each run, written back to `Package.appxmanifest`). Signing uses a self-signed
`CN=Sipos Bence` certificate kept in your CurrentUser store; `dist\Dora.cer` is its public part.

First install, once per machine:

1. Trust the certificate (elevated PowerShell):
   `Import-Certificate -FilePath D:\Dev\dora\dist\Dora.cer -CertStoreLocation Cert:\LocalMachine\TrustedPeople`
2. Remove the development registration, if any: `Get-AppxPackage Dora.FileManager | Remove-AppxPackage`
3. Double-click `dist\Dora.appinstaller` (or `Add-AppxPackage -AppInstallerFile D:\Dev\dora\dist\Dora.appinstaller`).

Updates: run `./tools/package.ps1` again. Windows checks the `.appinstaller` each time Dora starts
and installs the newer version in the background (it is used from the next start).

## Releases for others (GitHub)

`./tools/release.ps1` (optionally `-Version 0.2.0.0 -Notes "..."`) makes a release that others
install from: it runs `package.ps1 -BaseUri https://github.com/siposbnc/dora/releases/latest/download`,
commits and tags the new version (`v0.1.7.0`), pushes `main` and the tag, and creates the GitHub
release with `Dora.appinstaller`, `Dora.msix`, `Dora.cer` and the framework packages.

Installs made from a release read `.../releases/latest/download/Dora.appinstaller` on every start,
so the next release reaches them automatically. How people install: [install.md](install.md).

Notes:
- Run it from a clean `main` with `gh` logged in.
- Keep the same signing certificate: a package signed by a different certificate cannot update
  existing installs (people would have to uninstall and trust the new `.cer`). The certificate
  lives in your CurrentUser store; back it up (Export-PfxCertificate) if you reinstall Windows.
- A local install from `dist\` (file:// installer) and a release install are the same app identity;
  whichever installer was used last decides where updates come from.

Diagnostics: crash dumps go to `%LOCALAPPDATA%\Packages\Dora.FileManager_*\LocalState\crashes`;
`wpr -start tools\dora.wprp -filemode` / `wpr -stop dora.etl` records Dora's ETW events.
