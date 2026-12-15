# Performance notes

Informal measurements taken while building. The formal method (and the Explorer comparison)
is in [benchmarks.md](benchmarks.md) and has not been run yet.

## 2026-12-15 — prototype gate (MVP §0)

Machine: the development PC. Folder: `flat-100k` from `tools/make-corpus.ps1` (2,000 folders,
98,000 files, NTFS on D:). Release build, warm cache, window in the foreground.

| Step | 1k | 10k | 100k |
|---|---|---|---|
| First rows on screen | 25 ms | 64 ms | 25–42 ms |
| Enumerate (all entries) | 1–5 ms | 18 ms | 89–138 ms |
| Sort (name, natural, folders first) | 1 ms | 9 ms | 71–132 ms |
| Whole sorted list on screen | 26 ms | 64 ms | **169–279 ms** |

Core library alone (no UI), 100k: enumerate 72–87 ms, sort by name 105–150 ms, copy 8–12 ms.

**Gate result: passed.** A virtualized WinUI 3 `ListView` over a native vector handles 100k items;
only visible rows create WinRT objects. No need for a custom Direct2D list.

Still to check by hand: scrolling smoothness with the mouse wheel / scrollbar drag in 100k.

## Lessons

- Sorting partial snapshots on the enumerating thread made 100k take 4–5 s. Intermediate updates
  are now only sent for slow locations (after 500 ms), at most every 750 ms.
- When launched in the background (not foreground), timings roughly doubled: Windows lowers the
  priority of background apps. Measure with the window in front.
- Debug builds are ~5x slower at sorting (checked iterators). Measure Release only.

## Ideas, not done yet

- Compute sort keys during enumeration (parallel), and keep them between re-sorts.
- Sort on more than one core for very large folders.
