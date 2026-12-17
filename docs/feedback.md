## To be reviewed

### Selection, view panel, rename, cut, first tab again (2026-12-17, fourth round)
- Random items get muted as if they were hidden.
  - Fixed: holding a row to drag it makes it see-through (60%), and some paths (a drag that never started, a new press, the list refreshing mid-drag) left that container see-through. List containers are reused for other items, so random rows looked dimmed. Now only the row being dragged is see-through, and every reused container starts at full opacity.
- Clicking empty space should clear the selection.
  - Done: a plain click on empty space (no drag; not with Ctrl or Shift) selects nothing.
- The view panel should only be as tall as it needs.
  - Done: the slider is as tall as the three modes beside it.
- Renaming (and new files/folders) should happen in the name itself, not in a separate field.
  - Done: the edit box is laid exactly over the row's own name (same font and place, in every view), which hides meanwhile; no border, fill or clear button.
  - Icons: the text is centred like the name. The box is as wide as the text, centred on the tile, and stays centred while typing (a text box does not centre its own text here).
- Ctrl+X/C/V should work on the active folder, and cut files should look cut.
  - Done: the keys work wherever the keyboard is in the window (not while typing in a field). Cut items are dimmed (40%) until pasted or the clipboard holds something else.
- Keep the rounded corner; the first tab's bottom must still touch the card.
  - Done: the square corner is gone; the tab strip starts 14 px further in, so the first tab sits on the card's straight edge.

### Sidebar, hidden files, first tab, details panel (2026-12-17, third round)
- Pinned and Drives sections should be collapsible.
  - Done: click the PINNED or DRIVES label (chevron after it) to fold or unfold; remembered. Design system: Sidebar.
- Hidden files/folders (when shown) should be muted.
  - Done: icon and name at 55% in every view (design system: FileRow).
- First tab's bottom-left still leaves a 1-2 px gap because of the card's rounded corner.
  - Done: while the first tab is selected, the card's top-left corner is square.
- Details panel: selecting a file shows its details in a right-side panel; text files get a preview.
  - Done (its own toggle, as you chose): Alt+Shift+P, ... > Details panel, or the panel button left of the view chip; remembered. Preview: text files show their first lines (up to 200, 16 KB), other files a thumbnail or their large icon, folders the folder glyph. Facts: type, size, modified, created, attributes, and the sub-folder for search results. Several selected: count, total size. Nothing selected: the folder (contents, free space, location). Hidden below 900 px of card width. Cloud-only/offline files are not read. Design system: DetailsPanel.

### Views, tabs and folder icons (2026-12-17, second round)
- The selection checkbox flashes for a moment whenever items are re-rendered (zooming).
  - Done: the check is collapsed on rows that are not in a multi-selection, so new rows have nothing to fade out. Checked with frames 30-180 ms after a zoom step: no checks. It still fades in when picked; it now disappears at once when dropped.
- Tabs should show the opened folder's or location's icon.
  - Done: Desktop, Downloads, drives, This PC, Recycle Bin... show their Windows icon; a plain folder shows Dora's folder glyph (solid when it holds something). The spinner takes the icon's place while a slow folder loads.
- The active tab doesn't fully merge with the main panel (small gap).
  - Done: the card's background now runs under its 1 px border (that line was the gap), and the active tab has the card's colour.
- Ctrl+wheel doesn't work while the view panel is open.
  - Done: input passes through the panel's dismiss layer to the list; over the panel itself the wheel (with or without Ctrl) moves the slider.
- Folder icons: the current one for empty folders, the same icon solid for folders with something in them.
  - Done: checked in the background for the rows on screen (one directory read each, stops at the first entry); remembered until the folder changes. Cloud-only and offline folders are not read (outline).

### Views and icons (2026-12-17)
- .url doesn't have thumbnails.
  - Done: per-file icons are loaded on STA threads now (the .url handler gave the blank icon on MTA threads). Review: .url files on the Desktop.
- View mode: an icon on the bottom right that shows the zoom in percent; modes Details, Columns (no details, items in columns), Icons; Ctrl+mouse wheel controls view mode and zoom.
  - Done: the view chip and panel (design system: ViewControl), Ctrl+wheel and Ctrl+= / Ctrl+- along Details, Columns, Icons 50-300%. Review: everything in review-notes.md (top).
- Load time diagnostic in the bottom right not needed.
  - Done: removed (the log keeps the times); the footer shows free space.

### Navigation
- Autocomplete suggestions during URL typing, matching anywhere ("d files" -> both Program Files folders; "d files cabal" -> CABAL Online (EU)).
  - Done: the address box (Ctrl+L / click the path) suggests folders as you type. Each word is one folder level deeper and matches anywhere in a name (start of name ranks first, then start of a word, then anywhere). A one-letter first word is a drive; without one, the search starts in the current folder and the local drives. Several words can narrow one name ("d program files"). Typed paths ("D:\Pro") complete the last part, also matching anywhere. Verified with your exact examples.
- Smart URL navigation with "fragments": "d de dor" + Enter goes to D:\Dev\Dora.
  - Done: Enter on words (not a path) jumps to the best match. Arrow keys + Enter pick another suggestion.
  - Review: ranking prefers start-of-name matches and shorter names; tell me if it picks the wrong folder somewhere.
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
  - Esc now cancels a drag that started in Dora (fixed later): the drag image goes away at once and nothing is dropped. Verified by pressing Esc over a valid target and letting go there.

### Context Menu
- Alt+Right arrow should open the context menu on the selected item.
  - Done: in the list with a selection, Alt+Right opens Dora's menu at the first selected row. Elsewhere (nothing selected, typing a path) Alt+Right is still Forward; mouse button 5 is Forward too.
- Right click shows a horizontal resize pointer until moved.
  - Done: the menu now opens 3 px away from the pointer, so the pointer is no longer on the menu's edge (checked: normal arrow after right-click).

- Column toggles and views: confirmed OK by you (2026-12-16).

### Window splitting, shortcuts, window position (2026-12-16)
- Dual pane needs a full rework into window splitting. Active split highlighted. Drag and drop between splits works the same as within one.
  - Done: up to 4 splits, side by side or stacked, each with its own tabs, header, list and footer. The active split has a violet outline; the others dim their selected tab, folder name and selection. Drag the gap between splits to resize.
  - Done: make a split with F6 (when there is one), Ctrl+\ (right), Ctrl+Shift+\ (down), ... > Split, or by dragging a tab onto a split (the half it becomes lights up). Drop a tab on another split's tab strip to move it there. Closing a split's last tab closes the split; ... > Split > Close split moves its tabs to the next split.
  - Done: files dragged into another split work exactly as within one (folder rows are targets; Ctrl copies, Shift moves). Verified on screen.
  - Done: the layout and each split's tabs are remembered (when Settings > When Dora starts is "Open the tabs from last time").
  - Design: https://claude.ai/artifact/GxTNBpj84ikN4MyrxRGdeQ
  - Confirmed by you: dragging tabs works.
- Shortcuts need to be configurable.
  - Done: Settings > Shortcuts lists every command by group. Click a key, press the new one (Esc cancels, Backspace removes). A key taken from another command is reported. Reset all. Menus and tooltips show the current keys.
  - Confirmed by you: recording works. Dragging tabs works too.
  - You asked for alternative keys (Search has Ctrl+F and Ctrl+E). Done: each key is its own chip; click one to change it, + to add another, Backspace while recording removes that key. Review: add a second key to a command.
- Dora should reopen where (and on which screen) it was closed.
  - Done: position, size, screen and maximized state are saved on close and restored on start; a spot on a screen that is gone is ignored. Verified on screen.
- Certificate in my name.
  - Done: publisher CN=Sipos Bence; dist/Dora.cer and the signed 0.1.4.0 package are made.

### Design (2026-12-16)
- Utilize Claude Design at every UI and design choice. Menus/context menu/dropdowns/settings don't share the main window's design; unify the UI everywhere. The app needs a logo, without referencing Dora the Explorer (name only).
  - Done: a Dora design system in Claude Design (https://claude.ai/artifact/1X1T77XtnqwUgRbLCctrDi): both themes' colour tokens, type scale, corners, shadows, guidelines and previews for Menu, Tooltip, Dialog, Button, TextField, Choice, FileRow, Tabs, plus the logo. See docs/design.md.
  - Done: App.xaml now points every stock control at Dora's palette: all menus (item, empty-space, tab, pin, column, + and ... menus and their submenus) use a solid Dora surface instead of the grey acrylic, with Dora corners, muted icons, faint shortcuts and accent ticks. Settings uses Dora's card, section labels like PINNED, violet check boxes and radio buttons, a violet Save button. Tooltips, the address box's suggestion list, text fields and the Subfolders chip match too. Keyboard focus is a thin outline everywhere (no thick white box).
  - Done: the logo is a folder whose front panel is a "D", in two violets. It's in the title bar and is the app icon in every Windows size (taskbar, Start, splash). Files: assets/logo; tools/make-icons.py makes the PNGs.
  - Review: open each menu, Settings, a tooltip and the address suggestions in dark and light. The classic Windows menu stays Windows' own (it only follows dark/light).
