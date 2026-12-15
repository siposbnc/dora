# Dora — Performance & Reliability Measurement Plan

> **Status: deferred.** Not executed yet. Kept here so the work is ready when needed.
> Every claim that Dora is "faster" or "more reliable" than File Explorer must come from this plan.

## 1. What we compare

Dora vs. File Explorer (same machine, same build of Windows, same folder, same view mode).
Record Windows build, hardware, disk type, and Dora commit for every run.

## 2. Metrics

| ID | Metric | Definition |
|---|---|---|
| M1 | Cold start | Process launch → first window frame with content (after reboot / standby list flushed) |
| M2 | Warm start | Same, second launch |
| M3 | Time to first item | Navigation command → first row rendered |
| M4 | Time to complete listing | Navigation command → last row available, sort applied |
| M5 | UI responsiveness | Longest UI-thread stall during M4 (target: no frame > 16 ms blocked by I/O) |
| M6 | Sort / filter latency | Column click or keystroke → list re-rendered |
| M7 | Scroll smoothness | Dropped frames while flinging through a 100k-item folder (details + thumbnail view) |
| M8 | Memory | Private working set: idle, after 100k-item folder, after 10 tabs |
| M9 | Network resilience | Behaviour when a UNC share is slow / offline: UI must not freeze; time until error shown |
| M10 | Copy throughput | Large file / many small files, local → local and local → SMB |
| M11 | Search | Time to first / all results for name search in a 1M-file tree |
| R1 | Crash rate | Crashes per 100 hours of use (from local minidumps) |
| R2 | Extension isolation | Faulting shell extension → Dora keeps running (Explorer as comparison) |

## 3. Test corpus (to generate with a script)

- `flat-1k`, `flat-10k`, `flat-100k` — files in one folder, mixed extensions
- `images-5k` — JPEG/PNG/HEIC for thumbnail tests
- `deep-tree` — 1M files, depth 12
- `unicode-longpath` — names > 260 chars, emoji, RTL, combining characters
- `links` — symlinks, junctions, a junction loop
- `onedrive` — a folder of cloud-only placeholders (must not hydrate)
- `smb` — a share on another machine + a deliberately offline share
- `mtp` — phone connected (when supported)

## 4. Method

- Instrument Dora with TraceLogging events: `NavigateStart`, `FirstItem`, `EnumComplete`,
  `SortComplete`, `FrameStall`. Explorer is measured externally.
- Capture with **WPR** (`wpr -start GeneralProfile -start CPU -start DiskIO -filemode`),
  analyse in **WPA**.
- UI automation (UIA or WinAppDriver-style script) drives identical steps in both apps.
- Cold runs: reboot or flush the standby list (RAMMap → Empty Standby List).
- 10 runs per scenario, report median and p95.

## 5. Pass criteria

To be set after the first baseline run against Explorer.
