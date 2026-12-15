# Dora

A fast, reliable, minimal replacement for the File Explorer window on Windows 11.
`explorer.exe` (desktop, taskbar, file dialogs) keeps running; Dora replaces only the folder window.

Personal project. Native C++20 · C++/WinRT · WinUI 3 · MSIX.

## Docs

- [Decisions](docs/decisions.md): stack, process model, packaging, tooling, scope
- [MVP](docs/MVP.md): approved feature list
- [Benchmarks](docs/benchmarks.md): measurement plan (deferred)
- UI mockup: Claude Design canvas (private): https://claude.ai/artifact/B5QVYrLFmeLxP1eqyY4DVE

## Building

Requirements: Windows 11, Visual Studio Build Tools 2022 with the C++ desktop and
Windows App SDK C++ build tools, Windows SDK 10.0.26100. IDE: JetBrains Rider (or any).

```powershell
./build.ps1 -Configuration Release -Test -Deploy
dora D:\some\folder
```

Details: [docs/building.md](docs/building.md). Measurements so far: [docs/perf-notes.md](docs/perf-notes.md).
