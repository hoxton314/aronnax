#!/usr/bin/env bash
# Stage a release: the source tarball of HEAD and a PKGBUILD/.SRCINFO for it with the real
# checksum. The tarball is uploaded to the GitHub release and is what the AUR package builds,
# so its checksum never depends on GitHub's on-the-fly tag archives.
#
#   stage-release.sh VERSION OUT_DIR
#
# OUT_DIR gets aronnax-VERSION.tar.gz and aur/ (PKGBUILD, .SRCINFO). A pre-release (a version
# with a "-", which makepkg does not allow) gets only the tarball.
set -euo pipefail

version=${1:?version}
out=${2:?output dir}
root=$(git rev-parse --show-toplevel)
name="aronnax-${version}"

mkdir -p "$out"
git -C "$root" archive --format=tar.gz --prefix="$name/" -o "$out/$name.tar.gz" HEAD
sum=$(sha256sum "$out/$name.tar.gz" | cut -d' ' -f1)

if [[ "$version" == *-* ]]; then
  echo "staged $name.tar.gz ($sum), no AUR package for a pre-release"
  exit 0
fi

mkdir -p "$out/aur"
cp "$root/aur/aronnax/PKGBUILD" "$out/aur/"
sed -i \
  -e "s/^pkgver=.*/pkgver=${version}/" \
  -e "s/^pkgrel=.*/pkgrel=1/" \
  -e "s/^sha256sums=.*/sha256sums=('${sum}')/" \
  "$out/aur/PKGBUILD"
(cd "$out/aur" && makepkg --printsrcinfo > .SRCINFO)

echo "staged $name.tar.gz ($sum)"
