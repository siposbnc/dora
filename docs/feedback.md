## Navigation

- Autocomplete suggestions during URL typing.  Search should not look only for "starts with" matches. Typing "d files" should find and recommend both D:\Program Files and D:\Program Files(x86). Narrowing further the search "d files cabal" should find "D:\Program Files (x86)\CABAL Online (EU)"
- Smart URL navigation with "fragments". Typing "d de dor" should instantly find and navigate into D:\Dev\Dora.


## To be reviewed

### Navigation
- Enter should work as 'Open' on all items. Left/Right arrow should move a folder up or move inside the selected folder respectively.
  - Done: Enter opens the whole selection (files in their apps; one folder opens here, several folders open as new tabs). Left = up (the folder you came from gets selected), Right = into the selected folder. Also works in an empty folder now (it used to ignore keys there).
- Alt+Enter should work as 'Open with' on non-folder items.
  - Done: Alt+Enter on a file opens Windows' "Open with" chooser. On a folder it shows Properties (folders have no "Open with"). The menu shows Alt+Enter next to "Open with…".
- Ctrl+arrow navigation: when multiple items are selected, the grey outline should appear on selected items too.
  - Done: within a multi-selection the outline follows the keyboard cursor on selected rows as well.

### Dragging
- Drop the popup; show visual feedback on the target instead.
  - Done: no caption popup. A folder row under the pointer gets an accent outline; "this folder" (empty space) outlines the whole list; tabs, breadcrumb parents and sidebar places/drives light up. Copy vs move: the dragged image gets a "+" badge and the outline turns dashed while copying.
  - Review: drags coming from other apps (Explorer) still show Windows' small copy/move glyph, because Dora has no image of their files.
- The drag image should appear instantly when holding the mouse down.
  - Done: after ~180 ms of holding still, the drag starts and the image appears without moving. A slow click that never moves does nothing (no accidental drop/duplicate).
- Pressing Ctrl/Shift doesn't change the drag action.
  - Done: Ctrl = copy, Shift = move, read straight from the keyboard; the change shows immediately, even without moving the mouse (verified with Ctrl while holding still: "+" badge and dashed outline, and the file was copied).
  - Known limit: Esc does not cancel a drag that started in Dora (WinUI's drag has no cancel). Let go somewhere harmless instead. Looking for a fix.

### Context Menu
- Alt+Right arrow should open the context menu on the selected item.
  - Done: in the list with a selection, Alt+Right opens Dora's menu at the first selected row. Elsewhere (nothing selected, typing a path) Alt+Right is still Forward; mouse button 5 is Forward too.
- Right click shows a horizontal resize pointer until moved.
  - Done: the menu now opens 3 px away from the pointer, so the pointer is no longer on the menu's edge (checked: normal arrow after right-click).
