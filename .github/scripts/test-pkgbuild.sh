#!/usr/bin/env bash
# Build the staged AUR package from the local tarball (no download) to prove the PKGBUILD
# works before anything is published. makepkg uses a source file that already exists in the
# build directory instead of fetching it, and verifies its checksum. Dependencies must already
# be installed (install-deps.sh); makepkg runs with --nodeps because it cannot run as root.
#
#   test-pkgbuild.sh OUT_DIR VERSION      (OUT_DIR as given to stage-release.sh)
set -euo pipefail

out=${1:?output dir}
version=${2:?version}
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
cp "$out/aur/PKGBUILD" "$out/aronnax-${version}.tar.gz" "$work/"
(cd "$work" && makepkg --nodeps --force --noconfirm)
pkg=$(ls "$work"/aronnax-"${version}"-1-x86_64.pkg.tar.*)
tar -tf "$pkg" | grep -v '^\.' | grep -v '/$' | sort > "$work/contents"
"$here/check-install.sh" "$work/contents"
mkdir "$work/root"
tar -xf "$pkg" -C "$work/root"
"$here/check-names.sh" "$work/root"
cp "$pkg" "$out/"
rm -rf "$work"
echo "ok: $(basename "$pkg")"
