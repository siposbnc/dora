# Dora — Architecture & Product Decisions

Dora is a native replacement for the **File Explorer window** on Windows 11.
`explorer.exe` (desktop, taskbar, file dialogs) keeps running untouched.
Personal-use project; the name is an intentional reference.

Goals, in priority order when they conflict: **reliability → performance → utility**.

---

## D1. Language & UI stack — C++20, C++/WinRT, WinUI 3 (Windows App SDK)

**Decision:** Everything in C++20. UI in WinUI 3 via C++/WinRT. Core engine as a
UI-independent static library.

**Why C++ over Rust**
- Every API Dora lives on is COM / Win32 shell (`IShellFolder`, `IShellItem`,
  `IContextMenu`, `IFileOperation`, `IPreviewHandler`, `IDropTarget`, Cloud Filter API).
  Headers, docs and samples are C++-first; WinDbg/VS debugging of COM is best there.
- WinUI 3 is officially supported from C++/WinRT; it is not supported from Rust.
  Rust would force either a hand-rolled Win32/Direct2D UI or a webview (rejected: not native).
- One language for UI + engine = no FFI layer to maintain.

**Reliability with C++:** modern C++ only (RAII via WIL `wil::com_ptr`, `wil::unique_handle`,
no raw `new`/`delete`), MSVC `/W4 /WX`, `/analyze`, AddressSanitizer in test builds,
unit tests on the core library.

**Known risk — WinUI 3 list performance.** Mitigation: virtualized `ItemsView`/`ListView`,
`x:Bind`, minimal item templates, all I/O off the UI thread.
**Escape hatch:** if the prototype gate (see MVP §0) fails, the file list becomes a custom
Direct2D/DirectWrite control hosted in a `SwapChainPanel`; the rest of the UI stays WinUI.

## D2. Process model

| Process | Role | When |
|---|---|---|
| `Dora.exe` | UI, navigation, enumeration, file ops | MVP |
| `Dora.ShellHost.exe` | Hosts third-party shell code (thumbnail providers, preview handlers, later context-menu handlers) so a buggy extension cannot crash Dora | MVP (thumbnails) → v1.x (menus, previews) |
| `Dora.Indexer` (service) | NTFS USN journal / MFT index for instant global search | Post-MVP |

## D3. Packaging — MSIX (packaged, full trust)

Answer to "which handles auto-update and context-menu integration better": **MSIX**.

- **Auto-update:** an `.appinstaller` file (on a local folder or share) makes Windows' App
  Installer check for and apply updates on launch — no custom updater code.
  An unpackaged app would need its own updater.
- **Context menus:** there are two directions.
  - *Showing other apps' menu entries inside Dora* — works the same packaged or not.
  - *Adding "Open in Dora" to Explorer's Windows 11 top-level menu* requires
    **package identity** (`desktop4:FileExplorerContextMenus` + `IExplorerCommand`).
    Unpackaged apps only get the "Show more options" legacy menu.
- Also: clean install/uninstall, Windows App SDK runtime dependency handled automatically,
  `desktop6:Service` available later for the indexer.
- **Signing:** personal use → self-signed certificate, imported once into
  `LocalMachine\TrustedPeople`. No paid certificate needed.
- Caveat: MSIX redirects some AppData/registry writes. Dora keeps settings in
  `ApplicationData` and does not write to HKLM, so this is a non-issue.

## D4. Build & tooling

- **IDE: JetBrains Rider** (no Visual Studio IDE). Toolchain: **VS Build Tools 2022**
  (MSVC, MSBuild, Windows SDK 26100, UWP/Windows App SDK C++ build tools).
- Solution format `.sln`/`.vcxproj` (WinUI 3 C++ is MSBuild-only; Rider opens it natively).
  Projects are hand-written (no VS templates). Target x64; ARM64 only if ever needed.
- Not available without the VS IDE: XAML Hot Reload, Live Visual Tree. Accepted.
- NuGet (packages.config): Windows App SDK 2.7 components, C++/WinRT 2.0, WIL. Tests use vendored
  doctest (single header) instead of vcpkg + GoogleTest: no extra toolchain, builds offline.
- Git; CI later (GitHub Actions `windows-latest`) — not required for personal use.
- Diagnostics: TraceLogging ETW provider from day one (feeds the benchmarks in
  [benchmarks.md](benchmarks.md)), local crash minidumps.

## D5. Scope boundaries

- **Not replacing:** desktop, taskbar, Open/Save dialogs, `explorer.exe` itself.
- **Becoming the default folder handler** (Win+E, "Open folder location"): **last** phase.
- **Measurements:** deferred; plan documented in [benchmarks.md](benchmarks.md).
