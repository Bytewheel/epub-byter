#!/bin/sh
# Refresh the release tarball checksum in the epub-byter-bin AUR package.
#
# Usage: ./refresh-bin-checksums.sh <version>
#   e.g. ./refresh-bin-checksums.sh 0.1.0
#
# Requires the release workflow (.github/workflows/release.yml) to have
# published the v<version> release first. Regenerates .SRCINFO when makepkg
# is available.
set -eu

ver="${1:?usage: refresh-bin-checksums.sh <version>}"
dir="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
pkgbuild="${dir}/epub-byter-bin/PKGBUILD"

base="https://github.com/Bytewheel/epub-byter/releases/download/v${ver}"
sum="$(curl -fsSL "${base}/epub-byter-${ver}-linux-x86_64.tar.gz.sha256" | awk '{print $1}')"

case "${sum}" in
  '' | *[!0-9a-f]*)
    echo "error: could not fetch a valid sha256 from ${base}" >&2
    exit 1
    ;;
esac

sed -i -e "s|^sha256sums=('.*')|sha256sums=('${sum}')|" "${pkgbuild}"
echo "sha256sums=('${sum}') set in ${pkgbuild}"

if command -v makepkg >/dev/null 2>&1; then
  (cd "${dir}/epub-byter-bin" && makepkg --printsrcinfo > .SRCINFO)
  echo "regenerated ${dir}/epub-byter-bin/.SRCINFO"
else
  echo "note: makepkg not found; update epub-byter-bin/.SRCINFO by hand"
fi
