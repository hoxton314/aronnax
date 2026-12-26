#!/usr/bin/env bash
# Check an installed file list: the key Aronnax files are there, and no file collides with
# Arch's nemo package (Aronnax must install side by side with Nemo). Needs the pacman files
# database (`pacman -Fy`, as root).
#
#   check-install.sh LIST      (one path per line, relative to /, files only)
set -euo pipefail

list=${1:?file list}

for f in usr/bin/aronnax \
         usr/share/applications/aronnax.desktop \
         usr/share/dbus-1/services/org.Aronnax.service \
         usr/share/glib-2.0/schemas/org.aronnax.gschema.xml \
         usr/share/xdg-desktop-portal/portals/aronnax.portal \
         usr/lib/pkgconfig/libaronnax-extension.pc; do
  grep -qx "$f" "$list" || { echo "::error::$f is not installed"; exit 1; }
done

nemo=$(mktemp)
if ! pacman -Flq nemo 2>/dev/null | grep -v '/$' | sort > "$nemo" || [ ! -s "$nemo" ]; then
  echo "::error::no file list for nemo; run pacman -Fy first"
  exit 1
fi
clashes=$(comm -12 "$nemo" <(sort "$list"))
rm -f "$nemo"
if [ -n "$clashes" ]; then
  echo "::error::files that would conflict with the nemo package:"
  echo "$clashes"
  exit 1
fi
echo "ok: $(wc -l < "$list") files, none shared with nemo"
