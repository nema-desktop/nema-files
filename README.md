# Nema Files 0.2.0

The file manager of Nema Desktop. C + GTK3.

## Build and install (Arch / Helwan)

    makepkg -si

## Features

- tabs, list and icon view, filter (Ctrl+F), sidebar with places and Trash
- drag and drop: between folders, tabs and windows, onto the sidebar, onto Trash
  (move by default, hold Ctrl to copy)
- image thumbnails in the icon view
- Open with: applications for the file type, "Other application" and "always use"
- name conflicts: Skip / Keep both / Replace (Merge for folders), "apply to all"
- Undo (Ctrl+Z): copy, move, trash, restore, rename, create. A copy is undone by moving
  it to the trash; a replaced file cannot be brought back
- Properties: details, folder size, permissions (owner, group, others)
- remembers window size, sidebar width, view, hidden files and sort order
  (~/.config/nema-files/settings.ini)
- Arabic interface, right to left (follows the system language)

## Shortcuts

Ctrl+T new tab, Ctrl+W close, Ctrl+N window, Ctrl+L location, Ctrl+F filter,
Ctrl+H hidden files, Ctrl+C/X/V, Ctrl+Z undo, F2 rename, Delete trash,
Shift+Delete delete, Ctrl+Shift+N new folder, F4 terminal, F5 reload,
Alt+Enter properties, Alt+Left/Right/Up navigation.

## Not yet done

- recursive search (Ctrl+F filters the current folder only)
- changing owner and group, applying permissions to the contents of a folder
- byte-level progress and remaining time
- compress/extract in the context menu
- redo; undoing a move that crossed disks does not restore empty folders
- desktop icons (nemo-desktop is still needed for them)
- other languages (add po/<lang>.po and the name to LANGS in the Makefile)
