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

### Using Aronnax as the file chooser

xdg-desktop-portal picks the FileChooser backend per desktop, from `~/.config/xdg-desktop-portal/<desktop>-portals.conf`
(`<desktop>` is `$XDG_CURRENT_DESKTOP` in lower case, e.g. `hyprland`, `sway`, `gnome`):

```ini
[preferred]
default=hyprland;gtk
org.freedesktop.impl.portal.FileChooser=aronnax
```

Keep your existing `default=` line and add the FileChooser one, then restart the portal:
`systemctl --user restart xdg-desktop-portal`. Aronnax is D-Bus activated, so it does not need to run beforehand.
Apps that use the portal (Flatpaks, Firefox/Chromium with their portal setting, Electron, Qt with
`QT_QPA_PLATFORMTHEME=xdgdesktopportal`, GTK with `GTK_USE_PORTAL=1`) then get an Aronnax window with an
Open/Save bar at the bottom. The picker supports Open and Select Folder (single/multiple), Save and Save Files
(both ask before replacing files), and the app's file type filters. Picked files on network shares are returned
as their gvfs FUSE paths so any app can open them.

Named after Professor Aronnax, the narrator of *Twenty Thousand Leagues Under the Seas*, who catalogued
everything Captain Nemo showed him.

### Extensions

Aronnax loads extensions from `/usr/lib/aronnax/extensions-3.0` and links them against `libaronnax-extension`
(pkg-config `libaronnax-extension`, GIR namespace `Aronnax`). Binary Nemo extensions cannot be loaded as they
are: they link `libnemo-extension` and would register the same GTypes twice. They build unchanged against
Aronnax by switching the pkg-config name and install directory. The plan is an `aronnax-extensions`
repository based on upstream `nemo-extensions` (python, media-columns, fileroller, image-converter, terminal);
the `dory-extensions` fork was reviewed and adds nothing upstream doesn't have.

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
