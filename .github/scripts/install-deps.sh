#!/usr/bin/env bash
# Install everything the AUR package needs to build (depends + makedepends), as root, on Arch.
# The PKGBUILD is the single list of dependencies for CI, the release build and users.
#
#   install-deps.sh [EXTRA_PACKAGE...]
set -euo pipefail

root=$(cd "$(dirname "$0")/../.." && pwd)
# shellcheck disable=SC1091
source "$root/aur/aronnax/PKGBUILD"
# shellcheck disable=SC2154 # they are set by the PKGBUILD
pacman -Syu --noconfirm --needed base-devel git "${depends[@]}" "${makedepends[@]}" "$@"
