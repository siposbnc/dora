## To be reviewed

### Undo / redo, preview pane (2026-12-17, fifth round)
- Undo / redo for file actions.
  - Done: Ctrl+Z undoes Dora's last rename, move, copy, new folder/file or delete to the Recycle Bin; Ctrl+Y (or Ctrl+Shift+Z) redoes it. Also in the right-click menu on empty space ("Undo rename", "Redo move (3 items)"). One history for every window; permanent delete (Shift+Del) cannot be undone. In a text field the keys still undo typing.
- Preview pane.
  - Done inside the details panel: PDFs, Word/Excel/PowerPoint files, fonts and anything else with a Windows preview handler show a live preview (scrollable), and the preview then fills the panel's height. Text files keep Dora's own text view; images keep the thumbnail. The panel's left edge can be dragged to make it wider (remembered). Design system: DetailsPanel.
- Dragging from one window to another already works (reported); marked done in MVP.md.

### Preview pane fixes (2026-12-17, sixth round)
- Cannot scroll in the PDF preview.
  - Fixed: WinUI takes every mouse click over its own window, child windows included, so the preview never got the mouse. The preview is now its own borderless window laid over the panel (it follows the window when moved or resized). The wheel scrolls it; a click gives it the keyboard (Page Down, arrows) and Dora's window keeps its active look. Tried: wheel, scrollbar drag, Page Down, moving the window.
- Resizing the panel closed it, and it could not be reopened.
  - Fixed: the panel hid itself whenever the list would get narrower than 600 px, so a wide panel (or a smaller window) made it vanish while the toggle still showed "on". Now it gives way instead (down to 240 px) and the list keeps 520 px; only a split too narrow even for that hides it. The drag handle is the panel's first 10 px.

### Folder sizes (2026-12-17)
- Folder sizes (MVP.md, views).
  - Done: in folders on this PC's own drives, each folder's size (everything inside, at any depth) fills the Size column as it is measured in the background, one folder at a time at low disk priority; the list does not move meanwhile. Leaving the folder stops it. Sorting by size puts folders in order once all are measured; selecting folders adds their size to the footer and the details panel (Size, and "Contains: 1 folder, 300 files"). Links/junctions are not followed; cloud-only folders are not opened (that would download them); network places are skipped. Results are kept 2 minutes, so coming back is instant. Settings > Show > Folder sizes turns it off. Design system: FileRow.
  - Known limit: a change deep inside a sub-folder is not noticed until the size is older than 2 minutes and the folder is opened again.

### Sidebar drives (2026-12-17)
- Drive labels clip.
  - Fixed: drive rows had a fixed 48 px height, too little for the two lines at larger display scaling; they now grow with their text (at least 48 px).
- Near-full drives should be red, not yellow.
  - Done: a new `danger` colour (design system token) for drives over 90% full.

### Command palette, content search, Open in Terminal (2026-12-17)
- Command palette (MVP.md, keyboard).
  - Done: Ctrl+Shift+P opens a list of every command (the same ones as Settings > Shortcuts, plus Windows Terminal's profiles) at the top of the window. Type any letters of a command in order ("nt" finds New tab); Up/Down, Enter runs it, Esc closes. With nothing typed, the commands used last come first (remembered). Toggles say what they will do ("Hide hidden files" when they show). New commands that had no key before, so they can now be given one in Settings > Shortcuts: Search inside files, New text document, Open in Terminal, Show hidden files / protected system files / file extensions. Design system: CommandPalette.
- Content search (MVP.md, search).
  - Done: a second chip in the search box, Contents. With it on, Enter finds the files here and below whose text contains the words, through the Windows Search index (its syntax works: "exact phrase", OR, -word). Results show like a subfolder search. A folder Windows doesn't index says so instead of searching slowly. At most one chip is on; the search box is a little wider (360 px) to fit both. Design system: TextField.
- Open in Terminal (MVP.md, shell integration).
  - Done: it was already in the right-click menu on empty space (and More on a folder). New: when Windows Terminal has more than one profile, More > "Open in Terminal as" lists them (PowerShell, Command Prompt, Ubuntu...), and the palette has "Open in Terminal: <profile>". Folder names with a semicolon open correctly now. Design system: Menu.
- "Command palette blends in too much with the background."
  - Done: the window behind the palette is dimmed with the dialog smoke, and the palette takes the dialog shadow. Design system: CommandPalette.
- Tried in the app: the palette (empty, typing, toggles' wording, Terminal profiles listed, running "Search inside files" from it); content search finding a file by a word inside it, a word that is nowhere, and a folder Windows doesn't index; More > Open in Terminal as with every profile. Not tried: actually starting a terminal with a chosen profile, and clicking rows in the palette with the mouse.

### Per-folder views, copy queue, batch rename (2026-12-17)
- Per-folder views (MVP.md, views).
  - Done: changing the view, zoom or sort in a folder remembers it for that folder (any tab or split); other folders use the view all folders use. Splits can now show different views. The view panel's last line says "This folder only" with Reset and Use for all, or "Same as all folders". Also in the palette: "Reset this folder's view", "Use this view for all folders". Kept in folder-views.txt (the 5,000 most recently changed folders). Design system: ViewControl.
  - Change: the view used to be one setting for every folder; that setting is now the view of folders without their own. A tab restored from last session takes its folder's view, not the sort it had.
- Copy queue (MVP.md, file operations).
  - Done: paste and drag-and-drop of files on drives and network shares go through Dora's own copier, one job after another. A Transfers row at the bottom of the sidebar shows progress and opens a panel: per job, progress, speed and time left, Pause/Resume and Cancel. Names that already exist are collected while everything else is copied, then asked once (Replace, Skip, Keep both: "name (2).ext"); folders merge as in Explorer. Failures don't stop the job; the panel lists them with the reason, Retry, and Retry with Windows (Windows' own copy, which can ask for administrator rights). Copying into the same folder makes "name - Copy". Moving within a drive is a rename. Settings > Copying > "Check each copy against the original" reads both files back (a move deletes only after the check). Ctrl+Z undoes a finished job. Closing Dora while transfers run asks first. Phones and other shell locations still use Windows' copy. Design system: Transfers.
- Batch rename (MVP.md, file operations).
  - Done: F2 (or Rename… in the menu) with several items selected opens a dialog: Replace text (match case, regular expression with $1, include extension) or Number them ("Trip {n}", start at, zero-padded). A live preview shows old → new and problems (same as another, already exists, characters Windows doesn't allow, reserved names); Rename stays off until there are none. Swaps (a ↔ b) work. One Ctrl+Z undoes it all. Design system: BatchRename.
- Tried in the app: batch rename with Replace text, then Ctrl+Z (all five names back); a folder switched to Icons keeps it while its parent stays Details, the view panel footer, Reset; copying a folder into one holding a clashing file with another file held open by a process: the row showed "Waiting for you", the panel the clash and the failure ("In use by another app"), Keep both made "file1 (2).txt", Retry copied the freed file; cut and paste of a folder within a drive (instant), then Ctrl+Z; copying a file into its own folder ("notes - Copy.txt"). Fixed while trying: the rename dialog didn't put the keys in its first field, its options ran past its edge, the view panel cut "This folder only", the finished row showed an empty ring.
- Not tried: Pause/Resume on a long copy, Retry with Windows, copying to another drive (progress, speed), verify, Use for all, and the question when closing during a transfer.

