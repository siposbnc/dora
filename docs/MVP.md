# Dora — Suggested MVP Feature List

> **Status: approved 2026-12-15.** Decisions recorded at the bottom.

**MVP definition:** Dora can replace File Explorer for daily local and network file work,
without ever freezing and without crashing because of a third-party extension.

Legend: **[M]** MVP · **[S]** soon after (v1.x) · **[L]** later

---

## 0. Prototype gate (before any feature work)

- [M] ✅ **Passed 2026-12-15** (see perf-notes.md). Prototype: list a 100k-item folder in a virtualized WinUI 3 view with
  icons, sort by any column, scroll smoothly. If it can't, switch the file list to a
  custom Direct2D control (see decisions D1) before building the rest.

## 1. Window & navigation

- [M] ✅ Tabs: new, close, reorder by dragging, duplicate, reopen closed tab (Ctrl+Shift+T)
- [M] ✅ Restore the previous session (tabs + paths) on start and after a crash
- [M] ✅ Address bar: clickable breadcrumb, switches to text on click; autocomplete;
  accepts `%ENVVARS%`, `shell:` paths (`shell:Downloads`), UNC paths, quoted paths
- [M] ✅ Back / Forward / Up / Refresh, per-tab history, mouse buttons 4/5
- [M] ✅ Sidebar: pinned folders (drag to pin), user folders, drives with free-space bar,
  This PC, Recycle Bin, Network locations
- [M] ✅ Status bar: item count, selection count, selection size, free space
- [M] ✅ Dual pane (side-by-side split, F6 to switch pane)
- [S] ✅ Multiple windows; dragging between windows works (2026-12-17)
- [L] Workspaces (saved sets of tabs)

## 2. Views

- [M] ✅ Details view: Name, Date modified, Type, Size, plus user-addable columns
  (Date created, Attributes, Extension)
- [M] ✅ Icon view with thumbnails (small / medium / large)
- [M] ✅ Sort by any column, folders first, natural sort identical to Explorer (`StrCmpLogicalW`)
- [M] ✅ Toggles: hidden files, system files, file extensions
- [M] ✅ Light / dark theme following the system, Mica backdrop
- [S] Group by (type, date, size)
- [S] ✅ Per-folder remembered view settings (view, zoom, sort; Reset / Use for all) — 2026-12-17
- [S] ✅ Folder sizes (calculated in the background, cancellable) — 2026-12-17
- [L] List / tiles / gallery views

## 3. Locations Dora can open

- [M] ✅ Local drives, removable drives, UNC paths and mapped network drives
- [M] ✅ This PC, Recycle Bin (view, restore, delete, empty)
- [M] ✅ OneDrive and other cloud folders, with sync status; **never** downloads files just because a folder was listed
- [M] ✅ Long paths (> 260 chars), Unicode names, symlinks/junctions (with loop protection)
- [S] Zip files as folders (through the shell namespace)
- [S] Phones and cameras (MTP), Libraries
- [L] FTP/SFTP/WebDAV, cloud APIs

## 4. Speed & reliability (built in from the start)

- [M] ✅ Listing never runs on the UI thread; results appear as they arrive; navigating away cancels it
- [M] ✅ Slow or offline network share: the UI keeps working, with a "connecting…" state and a timeout
- [M] ✅ Live updates when files change on disk (change notifications, batched)
- [M] ✅ Icon/thumbnail loading in the background with a cache; visible rows load first
- [M] ✅ **Third-party thumbnail providers run in `Dora.ShellHost.exe`**, so a crash there does not take Dora down
- [M] ✅ Local crash dumps + ETW logging
- [S] Context-menu and preview handlers also isolated out-of-process

## 5. File operations

- [M] ✅ Copy, cut, paste, delete to the Recycle Bin, permanent delete (Shift+Del),
  rename inline (F2 selects the name without the extension), new folder, new text file
- [M] ✅ Done through `IFileOperation`: Explorer-compatible conflict handling, elevation,
  Recycle Bin, progress, running in the background
- [M] ✅ Clipboard and drag-and-drop compatible with Explorer and other apps, both directions
- [M] ✅ Open, Open with…, Run as administrator, Properties (native dialog)
- [M] ✅ Copy path (Ctrl+Shift+C), copy as path with quotes
- [S] ✅ Undo / redo for rename, move, copy, new item, delete-to-bin (Ctrl+Z / Ctrl+Y) — 2026-12-17, to be tried
- [S] ✅ Dora's own copy queue: pause/resume, retry failed items, verify after copy,
  continues past errors instead of stopping — 2026-12-17 (pause and verify not tried in the app yet)
- [L] ✅ Batch rename — 2026-12-17
- [L] File tags

## 6. Shell integration

- [M] ✅ Right-click menu: the full native shell context menu, including third-party entries
- [S] ✅ Preview pane (native preview handlers, out of process, in the details panel) — 2026-12-17, to be tried
- [S] ✅ "Open terminal here" (Windows Terminal profiles) — 2026-12-17, to be tried
- [S] "Open in Dora" in Explorer's Windows 11 context menu (needs the MSIX package)
- [L] Dora's own redesigned menu: common commands first, then the full menu
- [L] Set as default folder handler (Win+E, "Open folder location"); final phase

## 7. Search

- [M] ✅ Filter-as-you-type in the current folder (Ctrl+F or just start typing in a filter box)
  — typing in the search box filters; typing in the list itself is type-ahead (next item), as in Explorer
- [M] ✅ Type-ahead selection in the list (Explorer behaviour)
- [M] ✅ Recursive name search under the current folder (wildcards, background, results stream in, cancellable)
- [S] ✅ Content search via Windows Search where indexed (the "Contents" chip) — 2026-12-17, to be tried
- [L] Instant system-wide search from a background indexer (USN journal/MFT)

## 8. Keyboard

- [M] ✅ Explorer shortcuts: Ctrl+T/W/Tab, Ctrl+L/Alt+D/F4, Alt+←/→/↑, F2, F5, Del, Shift+Del,
  Alt+Enter, Ctrl+Shift+N, Ctrl+A, Enter, Backspace (= up a folder)
- [S] ✅ Command palette (Ctrl+Shift+P) with every command — 2026-12-17, to be tried
- [S] ✅ User-remappable shortcuts (Settings > Shortcuts)

## 9. Settings & distribution

- [M] ✅ Minimal settings page: start location, view toggles, theme
- [L] Configurable Backspace behaviour (up / back)
- [M] ✅ MSIX package, self-signed, auto-update — published as GitHub releases (`tools/release.ps1`,
  first release v0.1.7.0 on 2026-12-17); installs update themselves on start. Install guide: docs/install.md.

## Status (2026-12-16)

Every [M] item was checked in the running app, except where marked ◐. Long paths (a
389-character folder: list, rename, copy/paste, live update) and junction loops (subfolder search
finishes and does not follow links; opening a junction works, as in Explorer) were tested
separately. Not verified: the MSIX install/update (see above), mouse-clicking the column toggles
(the test harness could only use the keyboard there), and the online-only OneDrive icon (no such
files on this PC).

## Known gaps (moved from review notes, 2026-12-17)

- In two-pane mode, dropping onto the other pane always goes into its current folder (not into a
  folder row inside it).
- The tab strip sometimes keeps its scroll arrows after many tabs are closed, until the window is
  resized (TabView's behaviour).
- Thumbnails are cached for the session only (no disk cache yet).
- A very long current-folder name is clipped (no "…") where the path heading meets the search box.
- Not yet verified: installing from the GitHub release on another PC; the signing certificate is
  not backed up yet (updates need the same certificate).

## Explicitly NOT in MVP

Default-handler takeover, Open/Save dialogs, plugins/extensibility API, archive creation,
FTP/cloud clients, git integration, tagging, performance benchmarking (plan only: see `benchmarks.md`).

---

## Decisions (answered 2026-12-15)

1. **Dual pane:** keep for v1.x [S], or move into the MVP?
  - Move to MVP.
2. **Copy engine:** MVP uses `IFileOperation` (Explorer behaviour, fast to build). Is the custom
   copy queue (pause/resume/retry/verify) in v1.x good, or is it a must-have for MVP?
  - It is good.
3. **Isolating context menus:** MVP isolates only thumbnail providers; context-menu handlers run
   in-process until v1.x (they're harder to move out of process because of window handles). OK?
  - Ok.
4. **Backspace:** goes up a folder (classic) or back (Explorer since Windows Vista)?
  - Up a folder. Maybe configurable later.
5. **Anything you use daily in Explorer** or another file manager that's missing here?
  - Nothing else planned for MVP.