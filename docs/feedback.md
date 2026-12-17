## To be reviewed

### Undo / redo, preview pane (2026-12-17, fifth round)
- Undo / redo for file actions.
  - Done: Ctrl+Z undoes Dora's last rename, move, copy, new folder/file or delete to the Recycle Bin; Ctrl+Y (or Ctrl+Shift+Z) redoes it. Also in the right-click menu on empty space ("Undo rename", "Redo move (3 items)"). One history for every window; permanent delete (Shift+Del) cannot be undone. In a text field the keys still undo typing.
- Preview pane.
  - Done inside the details panel: PDFs, Word/Excel/PowerPoint files, fonts and anything else with a Windows preview handler show a live preview (scrollable), and the preview then fills the panel's height. Text files keep Dora's own text view; images keep the thumbnail. The panel's left edge can be dragged to make it wider (remembered). Design system: DetailsPanel.
- Dragging from one window to another already works (reported); marked done in MVP.md.
