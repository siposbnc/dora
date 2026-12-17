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
