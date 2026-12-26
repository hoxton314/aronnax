################################################################################
# Aronnax installs next to Nemo, so every file that lands on the system is
# renamed. The upstream nemo.* sources are kept as-is (they carry translations
# and keep upstream merges conflict-free) and rewritten at build time.

sed = find_program('sed')
aronnax_names = files('aronnax-names.sed')

# Main launcher: own name, icon and WM class; drop the translated "Files"
# names of the main entry so it isn't shown as a second "Files" app.
custom_target('desktop-file',
  input: 'nemo.desktop',
  output: app_name + '.desktop',
  command: [sed,
    '-e', '0,/^[[]Desktop Action/{/^Name[[]/d}',
    '-e', 's/^Name=Files$/Name=Aronnax/',
    '-e', 's/^Exec=nemo /Exec=@0@ /'.format(app_name),
    '-e', 's/^Icon=system-file-manager$/Icon=@0@/'.format(app_name),
    '-e', '/^StartupNotify=false$/a StartupWMClass=@0@'.format(app_name),
    '-e', '/^StartupNotify=false$/a GenericName=File Manager',
    '@INPUT@'],
  capture: true,
  install: true,
  install_dir: get_option('datadir') / 'applications',
)

custom_target('autorun-desktop-file',
  input: 'nemo-autorun-software.desktop',
  output: app_name + '-autorun-software.desktop',
  command: [sed, '-e', 's/nemo-autorun-software/@0@-autorun-software/g'.format(app_name), '@INPUT@'],
  capture: true,
  install: true,
  install_dir: get_option('datadir') / 'applications',
)

# nemo-autostart.desktop (starts nemo-desktop on login) is intentionally not
# installed: Aronnax does not draw the desktop by default.

################################################################################
dataConf = configuration_data()
dataConf.set('bindir', join_paths(get_option('prefix'), get_option('bindir')))

custom_target('dbus-service',
  input: 'nemo.service.in',
  output: app_name + '.service',
  command: [sed,
    '-e', 's/^Name=org.Nemo$/Name=org.Aronnax/',
    '-e', 's|@bindir@/nemo |@0@/@1@ |'.format(dataConf.get('bindir'), app_name),
    '@INPUT@'],
  capture: true,
  install: true,
  install_dir: get_option('datadir') / 'dbus-1' / 'services',
)

# org.freedesktop.FileManager1 is not D-Bus-activatable for Aronnax, so it
# doesn't fight Nemo over it. A running Aronnax still claims the name if it
# is free.

################################################################################

# nemo.xml is generated from nemo.xml.in by ../generate_additional_file
install_data('nemo.xml',
  install_dir: get_option('datadir') / 'mime' / 'packages',
  rename: app_name + '.xml',
)

################################################################################

custom_target('polkit-policy',
  input: 'org.nemo.root.policy.in',
  output: 'org.@0@.root.policy'.format(app_name),
  command: [sed,
    '-e', 's/"org.nemo.root"/"org.@0@.root"/'.format(app_name),
    '-e', 's/Nemo/Aronnax/',
    '-e', 's|linuxmint/nemo|hoxton314/aronnax|',
    '-e', 's|<message .*|<message>Authentication is required to run Aronnax as root</message>|',
    '-e', 's|<icon_name>.*<|<icon_name>@0@<|'.format(app_name),
    '-e', 's|@bindir@/nemo<|@0@/@1@<|'.format(dataConf.get('bindir'), app_name),
    '@INPUT@'],
  capture: true,
  install: true,
  install_dir: get_option('datadir') / 'polkit-1' / 'actions',
)

# The gtksourceview language specs (nemo_action.lang, nemo_search_helper.lang)
# are left to the Nemo package: they're identical and would only conflict.

################################################################################

subdir('icons')

################################################################################
# xdg-desktop-portal backend: select it in ~/.config/xdg-desktop-portal/<desktop>-portals.conf with
#   org.freedesktop.impl.portal.FileChooser=aronnax

install_data('aronnax.portal',
  install_dir: get_option('datadir') / 'xdg-desktop-portal' / 'portals',
)
