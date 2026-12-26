#!/usr/bin/env bash
# Look for Nemo's names in an installed tree where Aronnax's should be: commands, settings,
# D-Bus names and data directories. The sources keep Nemo's names, so a new one from upstream
# is easy to miss.
#
#   check-names.sh ROOT      (the directory that contains usr/)
set -euo pipefail

usr=${1:?installed root}/usr
found=0

report() {
  if [ -n "$2" ]; then
    echo "::error::Nemo's names in ${1#"$usr"/}:"
    printf '%s\n' "$2" | cut -c1-200
    found=1
  fi
}

# Commands, schemas (the previewer is Nemo's own program) and directories.
code='(^|[^[:alnum:]_./-])nemo --|pkexec nemo|nemo-(desktop|open-with|connect-server|autorun-software|action-layout-editor|extensions-list) [^{]|org\.nemo\.[^P]|(share|config)/nemo(/|$)|"nemo/'

for f in "$usr"/bin/aronnax* "$usr"/lib/aronnax-extensions-list "$usr"/lib/libaronnax-extension.so \
         "$usr"/share/aronnax/layout-editor/*.py; do
  [ -f "$f" ] || continue
  report "$f" "$(strings -n 4 "$f" | grep -E "$code" || true)"
done

# Texts and desktop integration: any mention, except of the action file format and its wiki.
for f in "$usr"/share/applications/*.desktop "$usr"/share/dbus-1/services/* \
         "$usr"/share/polkit-1/actions/* "$usr"/share/xdg-desktop-portal/portals/* \
         "$usr"/share/aronnax/*.md "$usr"/share/aronnax/actions/*.nemo_action \
         "$usr"/share/man/man1/*; do
  [ -f "$f" ] || continue
  case "$f" in
    *.gz) text=$(zcat "$f") ;;
    *) text=$(cat "$f") ;;
  esac
  report "$f" "$(printf '%s\n' "$text" |
    sed -E 's/\[Nemo Action\]|Nemo[ -][Aa]ctions?|linuxmint\/nemo\/wiki|libnemo-private\/nemo-|based on Nemo//g' |
    grep -wiE 'nemo' | grep -vE '^(Name|Comment)\[|cinnamon-desktop-editor -mnemo' || true)"
done

[ "$found" = 0 ] && echo "ok: no leftover Nemo names"
exit "$found"
