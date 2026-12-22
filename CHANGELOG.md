0.9.3: "Open terminal here" follows NEMA_TERMINAL from ~/.config/nema/nema.conf, then hel-terminal, then xterm (no generic terminals, like
       `nema-open terminal`, so the two now open the same one; before, Nema Files also tried x-terminal-emulator, gnome-terminal and others).
0.9.2: the desktop's right-click menu now shows the same .action entries as the file windows (so "Open as Administrator" appears there too) and, on empty space,
       "Settings" (only when nema-settings is installed); Arabic text for both.
0.9.1: fixes: checksum job freed after it finishes or when Properties is closed (also while calculating); the trash is emptied item by item and the
       .trashinfo is kept when an item could not be deleted (retried next start); rotated images keep permissions and are written through a temporary file;
       JPEG rotation uses jpegtran -perfect and falls back to ImageMagick for sizes it cannot turn losslessly; animated GIFs keep all frames;
       content search only opens text files up to 1 MB, checks the whole file for binary data, and stays in this folder when "Include subfolders" is off;
       README updated.
0.9.0: search inside the text of files (tick "Search inside files"); Rotate right/left and Flip for images (lossless for JPEG, keeps EXIF; PNG etc. via ImageMagick);
       Edit > Auto-Empty Trash… (items older than N days are removed when the program starts).
0.8.0: custom actions and scripts in the right-click menu (~/.config/nema-files/actions/*.action, ~/.config/nema-files/scripts/), Mount disk image (.iso/.img) and
       Hel Compress entries when installed; Copy to… / Move to… (folder picker); File > New Document from ~/Templates; file checksums
       (MD5, SHA-1, SHA-256) with a paste-and-compare box in Properties.
0.7.0: breadcrumb path bar (click any folder of the path; Ctrl+L or the pencil to type); split view (F3) with copy/move to the other pane (Shift+F5 / Shift+F6);
       choose list columns (permissions, owner, group, access date) from View > Visible Columns; File > Open as Administrator (pkexec);
       big folders: 60 000 files now load in seconds (before they never finished); Arabic text for the new menus.
       The preview pane moved to Shift+F3 because F3 is the split view (as in Nemo).
0.6.0: Nemo-style menu bar (File, Edit, View, Go, Bookmarks, Help) with all the Nemo functions: new window/tab/folder/file, open in tab/window/terminal,
       close tab/window/all, duplicate, make link, paste into folder, select all/invert/by pattern, show hidden files, icon/list view,
       show/hide menu bar (Ctrl+M), toolbar, sidebar, status bar, zoom, sort by name/size/type/date + reverse, Go to places/Computer/Trash/Network/recent,
       bookmarks menu (add/edit/list), About. Menu state (checks, undo text, greyed items) follows the window.
0.5.0: desktop icons can be placed freely with the mouse and keep their place after a restart; rubber-band
       selection; drop on a folder icon; Arrange icons by name.
0.4.0: desktop icons (nema-files --desktop); undo of a folder moved across disks restores empty folders and permissions.
0.3.1: dragging a multi-selection (list and icon view) keeps all selected items; a plain click on one of them still selects only it.
0.3.0: redo; undo of replaced files; failed undo steps stay in the list; trash restore picks the newest
       item (missing dates handled); partial copy/move never deletes the source; clipboard paste from
       other file managers; settings-save errors shown; owner/group and recursive permissions;
       search in subfolders; speed and time left; preview pane (text/image/PDF); compress/extract;
       batch rename; bookmarks, recent places, connect to server, network, mount on demand, free
       space; sidebar options; customizable shortcuts; fuller context menu.
0.2.0: drag and drop, thumbnails, Open with, conflict dialog, undo, permissions, Arabic UI, remembered settings.
0.1.0: first version.
