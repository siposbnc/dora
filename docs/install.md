# Installing Dora

Dora is a file manager for Windows 11 (x64) that replaces the File Explorer window. It installs
from GitHub and keeps itself up to date: each time it starts, Windows checks for a newer
version and installs it in the background.

## Once: trust the certificate

Dora is signed with its author's own certificate, not one Windows knows already. Tell Windows
to trust it for app installs (this does not trust it for anything else):

1. Download **Dora.cer** from the [latest release](https://github.com/siposbnc/dora/releases/latest).
2. Open **PowerShell as administrator** (Start, type PowerShell, right-click, Run as administrator)
   and run:

   ```powershell
   Import-Certificate -FilePath "$env:USERPROFILE\Downloads\Dora.cer" -CertStoreLocation Cert:\LocalMachine\TrustedPeople
   ```

   (Or double-click Dora.cer, **Install Certificate**, **Local Machine**, **Place all certificates
   in the following store**, **Browse**, **Trusted People**, **Next**, **Finish**.)

## Install

1. Download **Dora.appinstaller** from the [latest release](https://github.com/siposbnc/dora/releases/latest).
2. Double-click it and choose **Install**. Windows downloads Dora and what it needs (the Windows
   App Runtime and the Visual C++ runtime) from the same release.

Start it from the Start menu (**Dora**), or from a terminal: `dora` or `dora D:\some\folder`.

## Updates

Nothing to do. Whenever a new release is published, Dora updates the next time it starts.

## If something goes wrong

- **The Install button is greyed out, or it says the publisher is not trusted**: the certificate
  step was skipped or went into another store. Repeat it (Local Machine, Trusted People).
- **"App installation is blocked by policy"**: on managed (work) PCs, sideloading may be turned
  off by the administrator.
- **A Windows on ARM PC**: Dora is built for x64 only for now.

## Uninstall

Settings > Apps > Installed apps > Dora > Uninstall. The certificate can stay; to remove it too:

```powershell
Get-ChildItem Cert:\LocalMachine\TrustedPeople | Where-Object Subject -eq 'CN=Sipos Bence' | Remove-Item
```
