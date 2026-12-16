# Dora — Performance & Reliability Measurement Plan

> **Status:** M8 (memory) measured 2026-12-16, see "Results" at the end. The rest is still deferred.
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

## Results

### M8 Memory (2026-12-16)

Machine: Intel Core i9-9900K, 32 GB, Windows build 26300. Dora at commit e8c8d59 (Release).
Corpus: D:\Dev\dora-corpus. Script: `./tools/bench-memory.ps1` (starts Dora on each folder, waits
until it is listed, 4 s to settle, median of 3 runs). "Private WS" is the private working set, the
"Memory" column of Task Manager.

| Case | Private WS | Private bytes | Thumbnail process |
|---|---|---|---|
| Empty folder (just started) | 32 MB | 92 MB | not running |
| 1,000 files | 54 MB | 121 MB | not running |
| 10,000 files | 53 MB | 119 MB | not running |
| 100,000 files | 64 MB | 132 MB | not running |

Single runs, driven with keys in one window:

| Case | Private WS | Private bytes | Thumbnail process |
|---|---|---|---|
| 100k files, medium icons | 75 MB | 143 MB | not running (no pictures) |
| 9 pictures, medium icons | 83 MB | 151 MB | 3 MB |
| 9 pictures, large icons | 56 MB | 120 MB | 3 MB |
| 10 tabs (9 x Home, 1 x 10k files) | 74 MB | 144 MB | 3 MB |
| 4 splits, 13 tabs | 81 MB | 150 MB | 3 MB |

Leak check (one window, folder changes between 10k and 1k files): 35 MB at start, 60 MB after
20 changes, then flat: 61, 62, 62, 62, 62 MB after 40-120 changes, and 62 MB after a visit to the
100k folder and back. No growth after the first folders' icons and type names are cached.

Reading: the list is virtualised (only visible rows exist), so 100x more files costs about 10 MB
more. Most of the rest is WinUI itself (an empty window is ~32 MB). File Explorer is compared below.

### M8 Memory: Dora vs. File Explorer (2026-12-16)

Same machine, folders and timing. Explorer windows normally live inside the shell's explorer.exe
(with the desktop and taskbar); `explorer /separate` gives a window its own process, measured as a
whole like Dora's. Script: `./tools/bench-memory-explorer.ps1` (Explorer has no "listed" signal,
so it waits until the process has been idle for 2 s, then 4 s more). Private working set:

| Case | Dora | File Explorer |
|---|---|---|
| Empty folder | 32 MB | 60 MB |
| 1,000 files | 54 MB | 60 MB |
| 10,000 files | 53 MB | 62 MB |
| 100,000 files | 64 MB | 84 MB |
| 100k files, medium icons | 75 MB | 84 MB |
| 9 pictures, medium icons | 83 MB + 3 MB thumbnail process | 74 MB (thumbnails made in-process) |
| 9 pictures, large icons | 56 MB + 3 MB | 74 MB |
| 10 tabs (9 x Home, 1 x 10k files) | 74 MB | 84 MB |
| 4 splits, 13 tabs | 81 MB | (no splits in Explorer) |

Leak check, same 120 folder changes: Dora 35 -> 60 -> 61, 62, 62, 62, 62 -> 62 MB;
Explorer 60 -> 75 -> 72, 76, 78, 79, 79 -> 77 MB. Both level off; Explorer still crept up by a few
MB between 40 and 100 changes.

Reading: Dora uses less memory in every case except "9 pictures, medium icons" (Dora had just come
from the 100k folder in icon view in that run; the large-icons step after it was 56 MB). The
largest gaps are at start (about half) and with 100k files (20 MB less). Caveat: a separate
Explorer process loads the full shell; an Explorer window inside the existing shell process costs
less extra memory, because it shares what the shell has already loaded.

