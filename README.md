# Nema Files 0.9.1

The file manager of Nema Desktop. C + GTK3.

## Build and install (Arch / Helwan)

    makepkg -si

Needs: gtk3, gvfs, shared-mime-info, libarchive (bsdtar). Optional: udisks2 (USB and
internal disks, mounting .iso/.img), gvfs-mtp / gvfs-gphoto2 (phones), gvfs-smb (Windows shares),
poppler (PDF preview), libjpeg-turbo (lossless JPEG rotation), imagemagick (rotate PNG/GIF/BMP),
polkit (Open as Administrator).

## Features

**Window**
- Nemo-style menu bar (File, Edit, View, Go, Bookmarks, Help) with the same commands; hide it with Ctrl+M
  (also: toolbar, sidebar, status bar from the View menu)
- breadcrumb path bar: click any folder of the path; Ctrl+L (or the pencil) types a path
- tabs, and a split view (F3) with a second folder: copy / move to the other pane with Shift+F5 / Shift+F6
- list view with choosable columns (size, type, modified, permissions, owner, group, access date: View > Visible Columns),
  icon view, zoom, sort by name / size / type / date, reverse
- sidebar with places, bookmarks, disks and Trash; Bookmarks menu (add, edit, the saved list)
- Arabic interface, right to left (follows the system language)
- remembers window, sidebar, view, columns, sort, recent places (~/.config/nema-files/settings.ini)

**Files**
- drag and drop between folders, tabs, windows, the sidebar and Trash (move by default, hold Ctrl to copy);
  copy and paste works with other file managers
- Copy to… / Move to… (folder picker), Duplicate, Make link, Paste into folder, Open as Administrator (pkexec)
- progress with speed and time left; name conflicts: Skip / Keep both / Replace (Merge for folders)
- Undo (Ctrl+Z) and Redo (Ctrl+Y): copy, move, trash, restore, rename, create, compress/extract. A replaced file goes
  to the trash first. A step that fails or is cancelled stays in the list.
- rename many items at once (F2): find/replace or a number sequence, live preview, one undo step
- compress (zip, tar.gz, tar.xz, 7z) and extract here
- File > New Document: the files of ~/Templates
- select all / invert / select or deselect items matching a pattern
- Properties: details, folder size, free space, permissions, owner and group, "apply to enclosed items",
  checksums (MD5, SHA-1, SHA-256) with a paste-and-compare box
- Image tools: Rotate right / left, Flip (lossless for JPEG with jpegtran, EXIF kept; permissions kept)
- Trash: Edit > Auto-Empty Trash… removes items older than N days when the program starts (home trash)

**Search** (Ctrl+F)
- by name in this folder, or in all folders below it ("Include subfolders", up to 5000 results)
- "Search inside files": text files up to 1 MB (plain text, source, JSON, XML, YAML...). Binary files are skipped.
  With "Include subfolders" off it only looks in this folder.

**Extend it**
- Actions and scripts in the right-click menu: see "Actions and scripts" below
- preview pane (Shift+F3): text, images, first page of a PDF; thumbnails in the icon view
- recent places, Network, Connect to server (smb://, sftp://, ftp://, dav://); unmounted disks and shares are mounted when opened
- desktop icons: `nema-files --desktop` shows ~/Desktop as icons (see below)

## Shortcuts

Ctrl+T new tab, Ctrl+W close, Ctrl+N window, Ctrl+L location, Ctrl+F search,
Ctrl+H hidden files, Ctrl+C/X/V, Ctrl+Z undo, Ctrl+Y redo, F2 rename, Delete trash,
Shift+Delete delete, Ctrl+Shift+N new folder, F3 split view, Shift+F3 preview, Shift+F5 / Shift+F6 copy / move to the other pane,
Ctrl+M menu bar, F4 terminal, F5 reload,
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
