# Nema Files 0.4.0

The file manager of Nema Desktop. C + GTK3.

## Build and install (Arch / Helwan)

    makepkg -si

Needs: gtk3, gvfs, shared-mime-info, libarchive (bsdtar). Optional: udisks2 (USB and
internal disks), gvfs-mtp / gvfs-gphoto2 (phones), gvfs-smb (Windows shares), poppler
(PDF preview).

## Features

- tabs, list and icon view, sidebar with places, bookmarks, disks and Trash
- search (Ctrl+F): this folder and all folders below it ("Include subfolders", up to 5000 results)
- drag and drop between folders, tabs, windows, the sidebar and Trash
  (move by default, hold Ctrl to copy)
- copy and paste works with other file managers (GNOME, KDE, plain text with paths or URIs)
- progress with speed and time left; name conflicts: Skip / Keep both / Replace (Merge for folders)
- Undo (Ctrl+Z) and Redo (Ctrl+Y or Ctrl+Shift+Z): copy, move, trash, restore, rename, create,
  compress/extract. A replaced file goes to the trash first, so undo brings it back. A step that
  fails or is cancelled stays in the list.
- preview pane (F3): text, images, first page of a PDF
- thumbnails in the icon view
- compress (zip, tar.gz, tar.xz, 7z) and extract here, from the context menu
- rename many items at once (select several, F2): find/replace or a number sequence, live preview, one undo step
- Properties: details, folder size, free space, permissions, owner and group (owner: root only),
  "apply to enclosed items" for folders
- context menu: open, open in new tab / window, open with, terminal in the folder, cut, copy,
  paste into folder, rename, make link, copy path, compress, extract, add to bookmarks, trash
- menu: recent places, Network, Connect to server (smb://, sftp://, ftp://, dav://), bookmarks,
  show/hide Desktop and Trash in the sidebar
- unmounted disks and shares are mounted when you open them; the status bar shows free space
- remembers window, sidebar, view, preview, sort, recent places (~/.config/nema-files/settings.ini)
- Arabic interface, right to left (follows the system language)
- desktop icons: `nema-files --desktop` shows ~/Desktop as icons (see below)
- undoing a move of a folder across disks puts the whole folder back, empty subfolders and their permissions included

## Shortcuts

Ctrl+T new tab, Ctrl+W close, Ctrl+N window, Ctrl+L location, Ctrl+F search,
Ctrl+H hidden files, Ctrl+C/X/V, Ctrl+Z undo, Ctrl+Y redo, F2 rename, Delete trash,
Shift+Delete delete, Ctrl+Shift+N new folder, F3 preview, F4 terminal, F5 reload,
Ctrl+D bookmark, Ctrl+K connect to server, Alt+Enter properties, Alt+Left/Right/Up navigation.

Change them in ~/.config/nema-files/shortcuts.ini (menu: Keyboard shortcuts…). Restart after editing.

    [shortcuts]
    trash=<Control>BackSpace
    compress=<Control><Shift>e
    network=F9

## Desktop icons

    nema-files --desktop

Shows the files of ~/Desktop (made if missing) as icons on a frameless desktop window. Drag an icon anywhere
and drop it: it stays there, also after a restart (positions are in ~/.config/nema-files/desktop-icons.ini;
right-click the empty desktop > "Arrange icons by name" to start over). Open, drag and drop onto folders,
rename, trash, context menu and Ctrl+Z all work as in the file manager. Folders open in a normal window;
`.desktop` launchers show the program's icon and name and start the program. Starts automatically in
sessions named ICEWM or X-Nema through /etc/xdg/autostart/nema-files-desktop.desktop; otherwise add
`nema-files --desktop &` to the session start file (for IceWM: ~/.icewm/startup).

Background: with a compositor the window is transparent, so the window manager's wallpaper shows. Without
one a window cannot be transparent, so it paints its own background: the picture named in
~/.config/nema-files/settings.ini

    [desktop]
    wallpaper=/home/you/Pictures/wallpaper.jpg

or a plain blue when no picture is set. Not done: placing icons freely (they are arranged in a grid by name),
and one desktop per monitor.

## Not tested here

USB drives, phones (MTP) and SMB shares need real hardware or a server; they go through gvfs and
udisks, which could not run in the development sandbox. Please try them and report.

## Not yet done

- other languages (add po/<lang>.po and the name to LANGS in the Makefile)

- desktop: one desktop per monitor

## Actions and scripts (0.8.0)

Right-click menu entries you can add without programming:

* **Actions**: a file `~/.config/nema-files/actions/NAME.action`:

      [Action]
      Name=Edit with Kate
      Name[ar]=تحرير بـ Kate
      Exec=kate %F          # %f first file, %F all files, %d this folder
      Selection=any         # one | many | any | none
      Extensions=txt;md     # optional
      Folder=no             # optional: yes = folders only, no = files only
      TryExec=kate          # optional: hidden when the program is missing

  Ready-made ones live in `/usr/share/nema-files/actions` (Mount disk image, Hel Compress); a file with the same name in your folder wins.
* **Scripts**: any executable file in `~/.config/nema-files/scripts/` shows under *Scripts* and receives the selected files as arguments
  (the folder is also in `$NEMA_FILES_DIR`).
