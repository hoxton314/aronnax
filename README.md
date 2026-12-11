Aronnax
====
Aronnax is a fork of [Nemo](https://github.com/linuxmint/nemo), the Cinnamon file manager, that doubles as
your file picker: it ships an `xdg-desktop-portal` FileChooser backend, so the "Open" and "Save" dialogs of
your apps are Aronnax windows, with its sidebar, bookmarks, network places, editable location bar and views.

It installs next to Nemo without conflicts. Everything that lands on the system is renamed (binaries,
`/usr/share/aronnax`, `org.aronnax.*` GSettings, the `org.Aronnax` D-Bus name, `libaronnax-extension`,
`~/.config/aronnax`, `~/.local/share/aronnax`). The source keeps Nemo's file and symbol names so upstream
changes merge cleanly; `upstream` is tracked as a git remote.

To start from your Nemo settings: `dconf dump /org/nemo/ | dconf load /org/aronnax/`

Named after Professor Aronnax, the narrator of *Twenty Thousand Leagues Under the Seas*, who catalogued
everything Captain Nemo showed him.

Upstream: Nemo
====
Nemo is a free and open-source software and official file manager of the Cinnamon desktop environment. 
It is a fork of GNOME Files (formerly named Nautilus).

Nemo also manages the Cinnamon desktop.
Since Cinnamon 6.0 (Mint 21.3), users can enhance their own Nemo with Spices named Actions.


History
====
Nemo started as a fork of the GNOME file manager Nautilus v3.4. Version 1.0.0 was released in July 2012 along with version 1.6 of Cinnamon,
reaching version 1.1.2 in November 2012.

Developer Gwendal Le Bihan named the project "nemo" after Jules Verne's famous character Captain Nemo, who is the captain of the Nautilus.

Features
====
Nemo v1.0.0 had the following features as described by the developers:
1. Ability to SSH into remote servers
2. Native support for FTP (File Transfer Protocol) and MTP (Media Transfer Protocol)
3. All the features Nautilus 3.4 had and which are missing in Nautilus 3.6 (all desktop icons, compact view, etc.)
4. Open in terminal (integral part of Nemo)
5. Open as root (integral part of Nemo)
6. Uses GVfs and GIO
7. File operations progress information (when copying or moving files, one can see the percentage and information about the operation on the window title and so also in the window list)
8. Proper GTK bookmarks management
9. Full navigation options (back, forward, up, refresh)
10. Ability to toggle between the path entry and the path breadcrumb widgets
11. Many more configuration options
