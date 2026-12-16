# Design

The source of truth is the **Dora Design System** in Claude Design (private):
https://claude.ai/artifact/1X1T77XtnqwUgRbLCctrDi. It holds the colour tokens for both themes, the type
scale, spacing, corners, shadows, the component guidelines with previews (Menu, Tooltip, Dialog,
Button, TextField, Choice, FileRow, Tabs) and the logo files.

## How the app applies it

- **Palette**: `src/Dora.App/App.xaml` defines one `Dora*Brush` per token. `MainWindow::ApplyTheme`
  (`palette[]` in `MainWindow.xaml.cpp`) recolours those same brushes for dark or light, so every
  surface follows a theme change live. A new token needs an entry in both places.
- **Stock controls**: App.xaml points the WinUI resource keys of every control Dora uses at the
  palette: menus (`MenuFlyout*`, `ToggleMenuFlyoutItem*`, with the system acrylic turned off),
  tooltips, `ContentDialog`, buttons (secondary by default, `DoraPrimaryButton` for the accent one),
  check boxes, radio buttons, text fields and the address box's suggestion list. Focus visuals are
  a 1px `DoraOutlineBrush` outline everywhere.
- **Menus built in code** (item, background, tab, pin, place and column menus) get their icons in
  `DoraMutedBrush` via `dora_brush()`.
- **The classic Windows menu** is drawn by Windows; Dora only switches it between dark and light
  (`app::SetMenuTheme`).

## The mark

`assets/logo/`: `dora-mark.svg` (two violets, the same in both themes), `dora-mark-mono.svg` (one
ink), `dora-wordmark.svg`. The title bar draws the mark as XAML paths (`MainWindow.xaml`, top).
`python tools/make-icons.py` renders the MSIX logos in `src/Dora.App/Assets` (all `scale-*` and
`targetsize-*` sizes, plus a white lock-screen version) from the SVG using headless Edge.

The name nods to Dora the Explorer; the mark deliberately does not (no character, backpack or map).

## Changing the design

Change the token in the design system first, then mirror it in App.xaml and `palette[]`. Keep one
hue (the accent); keep keyboard focus subtle; keep floating surfaces on `overlay`.
