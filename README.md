<img src="assets/logo/dora-wordmark.svg" alt="Dora" height="48">

# Dora

A fast, reliable, minimal replacement for the File Explorer window on Windows 11.
`explorer.exe` (desktop, taskbar, file dialogs) keeps running; Dora replaces only the folder window.

Personal project. Native C++20 · C++/WinRT · WinUI 3 · MSIX.

## Install

Windows 11 x64: [docs/install.md](docs/install.md). In short: trust `Dora.cer` once, then open
`Dora.appinstaller` from the [latest release](https://github.com/siposbnc/dora/releases/latest).
Dora updates itself when a new release is out.

## Docs

- [Decisions](docs/decisions.md): stack, process model, packaging, tooling, scope
- [MVP](docs/MVP.md): approved feature list (all MVP items built)
- [Review notes](docs/review-notes.md): what changed lately and what to try
- [Feedback](docs/feedback.md): your feedback items and their status
- [Benchmarks](docs/benchmarks.md): measurement plan (deferred)
- [Design](docs/design.md): the design system (tokens, components, the mark) and how the app applies it
- Design system in Claude Design (private): https://claude.ai/artifact/1X1T77XtnqwUgRbLCctrDi
- First UI mockup (private): https://claude.ai/artifact/B5QVYrLFmeLxP1eqyY4DVE

## Building

Requirements: Windows 11, Visual Studio Build Tools 2022 with the C++ desktop and
Windows App SDK C++ build tools, Windows SDK 10.0.26100. IDE: JetBrains Rider (or any).

```powershell
./build.ps1 -Configuration Release -Test -Deploy
dora D:\some\folder
```

Details, the installable package (MSIX + auto-update) and diagnostics: [docs/building.md](docs/building.md). Measurements so far: [docs/perf-notes.md](docs/perf-notes.md).
