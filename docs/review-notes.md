# Notes for review: undo / redo, preview pane (2026-12-17, evening)

Built, unit-tested (55 core tests pass) and tried in the running app (Release, deployed):
rename, delete, copy, move and new folder each undone and redone; a PDF previewed live, the
preview hidden under Settings and back after it; the previewed PDF renamed without an "in use"
error. Found and fixed while testing: Windows reports a finished rename/move as
DONT_PROCESS_CHILDREN, which was first taken as "not done"; restoring a deleted file now finds
it among the Recycle Bin's own items. **Not tried yet**: dragging the panel's edge, the
Undo/Redo entries in the right-click menu, menus or tooltips over the preview.

## What to try

### Undo / redo
- Rename a file (F2), then Ctrl+Z: the old name comes back. Ctrl+Y: the new name again.
- Move files (cut/paste or drag into a folder), Ctrl+Z: they go back where they were.
- Copy files, Ctrl+Z: the copies go to the Recycle Bin.
- New folder (Ctrl+Shift+N), Ctrl+Z: it goes to the Recycle Bin.
- Delete (Del), Ctrl+Z: the files are restored from the Recycle Bin. Ctrl+Y deletes them again.
- Right-click on empty space: "Undo …" / "Redo …" at the top when there is something.
- In the path or search box, Ctrl+Z still undoes typing.
- Not recorded: Shift+Del, actions done in Explorer, restoring from Dora's Recycle Bin view.

### Preview pane (details panel, Alt+Shift+P)
- Select a PDF, a .docx/.xlsx (if Office is installed) or a font: after a moment the live preview
  replaces the thumbnail and the block grows to the panel's height. Scroll inside it.
- Select a text file: Dora's text view as before (176 px block).
- Open a menu, or hover a button whose tooltip falls over the preview: the preview hides while
  it is covered.
- Drag the panel's left edge: wider/narrower, remembered; with two splits both follow.
- Rename / cut / delete the previewed file: the preview lets go of it first, so it is not "in use".
- Preview handlers run in Windows' prevhost.exe, never inside Dora; one that cannot run that way
  is skipped (the thumbnail stays).

## Known gaps
- Keyboard focus moves into the preview when you click in it; click the list to get Dora's keys back.
