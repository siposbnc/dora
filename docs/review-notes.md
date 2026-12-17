# Notes for review: views and zoom, .url icons (2026-12-17)

Design: Dora Design System > ViewControl (https://claude.ai/artifact/1X1T77XtnqwUgRbLCctrDi).

- **View chip**, bottom right of each split: the view's icon and its zoom ("125%"; Columns and
  Details show their name). Click it for the view panel: Icons / Columns / Details and a slider.
- **Ctrl + mouse wheel** over the list moves one step: Details, Columns, then icons at 50, 75, 100,
  125, 150, 200, 250 and 300%. Wheel up = bigger. Ctrl+= / Ctrl+- do the same; Ctrl+Shift+6 / 5 / 3
  pick Details / Columns / Icons (Icons comes back at its last zoom). All in Settings > Shortcuts.
- **Columns** is names only (icon + name), top to bottom, then the next column; it scrolls sideways.
  Drag selection, drop targets, rename (F2), type-ahead and arrows work there too.
- The old Small / Medium / Large icons become Icons at 75 / 100 / 150%.
- The footer no longer shows load times; it shows the drive's free space next to the chip.
  The column chooser in the ... menu is now called "Show columns" (Columns is a view now).
- **.url icons**: Dora asked Windows for per-file icons on a thread type where the Internet Shortcut
  handler does not work, so every .url got the blank-document icon. Icons are now loaded on
  single-threaded (STA) workers. Checked outside the app: the same lookup gives icon 0 (blank) on an
  MTA thread and the real icon (50) on an STA one.
- **Checked on screen** (2026-12-17): .url icons in Details and Icons; Ctrl+wheel through Details,
  Columns, Icons 50% and 150% (the list does not scroll while Ctrl is held); the panel and the
  chip's accent look while it is open; picking Columns in the panel (it stays open); Columns
  wrapping (56 files in 3 columns); drag selection in Icons and Columns; F2 rename placement in Columns.
- **Please check:** the ... > View submenu (my window capture cannot see menus), light theme, and
  dropping files onto items in Columns. The rename box in Columns was widened afterwards (360 px).

# Notes for review: splits, shortcuts, window position, certificate (2026-12-16, evening)

**Install (your step).** `dist\Dora.cer` is now `CN=Sipos Bence`. In an admin PowerShell:
`Import-Certificate -FilePath D:\Dev\dora\dist\Dora.cer -CertStoreLocation Cert:\LocalMachine\TrustedPeople`,
then double-click `dist\Dora.appinstaller` (Dora 0.1.6.0, with everything below). The new publisher
makes it a new app identity next to the dev one (`CN=Dora Dev`): its settings, pins and session
start fresh. Remove the dev one when you no longer need it:
`Get-AppxPackage Dora.FileManager | Where-Object Publisher -eq 'CN=Dora Dev' | Remove-AppxPackage`.
Tell me once it is installed: I will publish 0.1.7.0 and check that it updates itself.

**Window splitting** (design: https://claude.ai/artifact/GxTNBpj84ikN4MyrxRGdeQ)
- Up to 4 splits, side by side or stacked; each has its own tabs, header, list and footer. The
  active one has a violet outline; the others dim their selected tab, folder name and selection.
- Make one: Ctrl+\ (right), Ctrl+Shift+\ (down), F6 when there is one split, ... > Split, or drag a
  tab onto a split (the half it becomes lights up, "Split right" etc.). Drop a tab on another
  split's tab strip to move it. Drag the gap between splits to resize. F6 goes to the next split.
- Closing a split's last tab closes the split. ... > Split > Close split moves its tabs next door.
- Files dragged into another split behave exactly as within one: a folder row is the target,
  empty space means that split's folder, Ctrl copies, Shift moves.
- Narrow splits show fewer parent folders, a search icon instead of the box (click it or Ctrl+F),
  and Name/Modified/Size only.
- The layout and every split's tabs are saved in the session. You start Dora with "Open This PC",
  so you will only see that with Settings > When Dora starts > "Open the tabs from last time".

**Shortcuts** (Settings > Shortcuts): every command by group with its keys. Click a key, press the
new one (Esc cancels, Backspace removes it). A key that another command had is moved and that is
said under the title. Reset all shortcuts. Menus and tooltips show your keys.

**Window position**: Dora reopens where it was closed, same size and screen (maximized too). A
saved spot on a screen that is no longer there is ignored.

Tested on screen: splitting (keys and F6), switching the active split by clicking, the active /
other looks, dragging files onto a folder in another split, the tab drop zones, the Shortcuts page,
the narrow header, window position across a restart. Core tests: 49 pass (layout, session, keys).

**Please check by hand** (my test harness was unreliable here)
- Drag a tab to another split and onto a split's edge. My harness moves the mouse in jumps, which
  made the drag pick up the neighbouring tab once; with a real mouse it should take the tab you
  grabbed. If not, tell me which tab moved.
- Record a shortcut in Settings > Shortcuts with real keys. My clicks moved focus out of the
  dialog, so my keys went to the window instead. (Window commands now never run while Settings
  is open.)
- During my second test Dora closed several times while idle (a normal close, no crash). If that
  was you, fine; if not, tell me and I will dig into it.

---

# Notes for review: unified design and logo (2026-12-16, afternoon)

What you asked: use Claude Design for UI choices, make menus, dropdowns and Settings match the
main window, and give Dora a logo that doesn't reference Dora the Explorer.

- **Design system** in Claude Design: https://claude.ai/artifact/1X1T77XtnqwUgRbLCctrDi (private
  to you). Colour tokens for dark and light, type, corners, shadows, eight components with
  guidelines and previews, and the logo. docs/design.md says how the app applies it.
- **Menus**: every Dora menu (right-click on files and on empty space, tabs, pins, sidebar places,
  column labels, the + and ... buttons, all submenus) now uses Dora's own solid surface instead of
  Windows' grey acrylic: 12 px corners, thin border, muted icons, faint shortcuts, violet ticks.
  Keyboard focus in menus is a thin grey outline (the old thick white box is gone).
- **Settings**: Dora's card, section labels like PINNED/DRIVES, violet check boxes and radio
  buttons, violet Save button, flat footer.
- **Also matched**: tooltips, the address box's suggestion list, text fields (violet edge while
  typing, no underline), the search box (violet edge while focused), the Subfolders chip (violet
  when on).
- **Logo**: a folder whose front panel is a capital D, in two violets. It's in the title bar and is
  the app icon in every Windows size (taskbar, Start, Alt+Tab, splash). Files: assets/logo.
  `python tools/make-icons.py` regenerates the PNGs.
- The package version is now 0.1.3.0 (the new icons needed a re-registration; removing the
  package would have wiped your settings).

Tested on screen (with your OK): all of the above, in dark and in light. Your theme setting is
back on "Same as Windows".

**Please check**
- Hover the + and ... buttons after switching theme in Settings: until Dora restarts, the hover
  colour can stay from the previous theme. A fresh start is correct. I haven't found the cause yet.
- The classic Windows menu (Classic context menu, or Shift+right-click) is still Windows' own; it
  only follows dark/light. That can't be restyled without rebuilding it ourselves.
- Do you like the mark? If not, tell me what to change and I'll do another round in Claude Design.

---

# Notes for review (2026-12-16)

All items from `docs/feedback.md` are done and moved to its "To be reviewed" section. After that I
built the rest of the MVP list (`docs/MVP.md`). Everything there was tried in the running app,
except the MSIX install (marked ◐, needs your admin step) and the two "Please check" points below.
This page says what changed and what to try. Each line is something you can do in under a minute.

Build and run as usual: `./build.ps1 -Configuration Release -Deploy`, then `dora`.
Core tests: 40 pass (`./build.ps1 -Test`).
Speed is unchanged: 100k-file folder on screen in ~135 ms, first rows ~26 ms.

## What to try

### Address box (feedback items)
- Ctrl+L, type `d files` and `d files cabal`: suggestions match anywhere in folder names.
- Ctrl+L, `d de dor`, Enter: goes to D:\Dev\dora.
- Ctrl+L, `shell:Downloads`, `%TEMP%`, `"C:\Windows"` (quoted): all work. F4 also opens the box.

### Search (Ctrl+F or Ctrl+E)
- Type in the search box: the folder filters as you type (`*.log`-style wildcards work too).
- Click "Subfolders" (or turn it on and press Enter): searches below the folder; results stream in
  with "in <subfolder>" after the name. Esc goes back to the folder.

### Keyboard in the list
- Type letters: jumps to the first name starting with them (same letter again = next match).
- F2: rename in place, with the name selected without its extension. Enter keeps it, Esc cancels.
- New folder (Ctrl+Shift+N or the + button) starts renaming it right away.
- Clicking empty space in the list now gives it the keys (type-ahead, F2, arrows work at once).

### Sidebar
- Pinned: drag a folder onto "PINNED", or right-click a folder > Pin to sidebar. Right-click a pin:
  open in new tab, move up, unpin.
- This PC (drives with label and free space), Network (computers; `\\server` lists its shares),
  Recycle Bin.
- Recycle Bin: each item shows where it came from and when it was deleted. Right-click: Restore,
  Delete permanently. Empty space: Empty Recycle Bin, Restore all. Dropping files on "Recycle Bin"
  in the sidebar deletes them.

### Views (... menu)
- View: Details / Columns / Icons (Ctrl+Shift+6 / 5 / 3), zoom with Ctrl+wheel (see the top). Icons show real
  thumbnails. They are made by `Dora.ShellHost.exe`, a separate process, so a broken thumbnail
  plug-in cannot crash Dora. I checked this by killing the host mid-way: Dora restarted it.
- Columns: right-click the column labels (or ... > Show columns) for Date created, Type, Extension,
  Attributes. Type is on by default. Every column sorts. Icon views sort from ... > Sort by.
- **Please check:** clicking the column toggles with the mouse. My test harness could only switch
  them with the keyboard (it had trouble clicking items in that menu); I am not sure whether that
  was only my harness.

### Two panes
- F6 opens a second pane and then switches between them. ... > Two panes turns it on and off, and
  the setting is remembered.
- Click into a pane to work in it. The header, search box and footer follow the active pane.
- Drag files onto the other pane: they go into its folder (the whole pane is outlined; Ctrl copies).
- With two panes, only Name, Modified and Size columns are shown (the panes are narrow).

### Look
- Settings (... > Settings or Ctrl+,): start with last tabs / Home / This PC / a folder; hidden,
  system files, extensions; theme Same as Windows / Light / Dark; Mica on/off.
- Light theme: everything recolours live, including menus and the classic context menu.

### Cloud folders (OneDrive)
- Rows in OneDrive show their status after the name: outline check = on this device, filled check
  = always kept here, cloud = online-only.
- **Please check:** an online-only file. There were none on this PC. Online-only files are never
  opened for icons or thumbnails, so listing a folder never downloads anything.

### Long paths and links
- Folders deeper than 260 characters work: listing, rename, copy/paste, live updates (tested with a
  389-character path in D:\Dev\dora-corpus\long). Long folder names are cut short with "…" in
  tabs (full path in the tooltip).
- A junction that loops back (D:\Dev\dora-corpus\loop\innerack points at its parent): a
  subfolder search finishes and does not follow it; opening it just works, like Explorer.

### Network
- A slow or unreachable share shows "Connecting to <host>…", then after at most 30 s "isn't
  answering. Press F5 to try again". The window keeps working meanwhile.

### Dragging
- Esc now cancels a drag started in Dora: the drag image goes away and nothing is dropped.

## Installable package (MSIX, auto-update)

`./tools/package.ps1` builds `dist\Dora.msix` (now 0.1.2.0, containing Dora.App.exe and
Dora.ShellHost.exe; contents and signature checked) + `dist\Dora.appinstaller`, signed with a
self-signed "CN=Dora Dev" certificate. The steps are in docs/building.md. **Not done by me:** the
first install. It needs one admin step, trusting `dist\Dora.cer`
(`Import-Certificate ... -CertStoreLocation Cert:\LocalMachine\TrustedPeople`), and that is a
machine-wide trust decision for you to make. After that, double-click `dist\Dora.appinstaller`.
Running package.ps1 again publishes an update, which Windows installs the next time Dora starts.
Remove the dev registration first: `Get-AppxPackage Dora.FileManager | Remove-AppxPackage`.

Checked so far without changing any trust settings: the files inside the package register and run
(Dora and Dora.ShellHost both started from the unpacked package; icon view showed thumbnails).
Still open: the signed install and the automatic update. Once the certificate is trusted, tell me
and I will publish 0.1.3.0 and confirm the update arrives on the next start.

## Diagnostics

- Crash dumps go to `%LOCALAPPDATA%\Packages\Dora.FileManager_*\LocalState\crashes` (newest 5
  kept). `dora --crash-test` checks the mechanism.
- ETW: `wpr -start tools\dora.wprp -filemode`, reproduce, `wpr -stop dora.etl`.
- Found and fixed during testing: switching to an icon view crashed Dora. That access violation
  also showed Dora's crash handler was being displaced by XAML's, so the handler is now
  re-installed after start-up.

## Known gaps / ideas for later

- In two-pane mode, dropping onto the other pane always goes into its current folder (not into a
  folder row inside it). That keeps it predictable; tell me if you want row targeting there too.
- The tab strip sometimes keeps its scroll arrows after many tabs are closed, until the window is
  resized. This is TabView's behaviour.
- Thumbnails are cached for the session only (no disk cache yet).
- A very long current-folder name is clipped (no "…") where the path heading meets the search box.
- The test folders I used are in D:\Dev\dora-corpus (menu-test, thumbs, long, loop); delete them any time.
