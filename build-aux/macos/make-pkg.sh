#!/bin/sh
#
# Builds an unsigned macOS installer package for the current user's
# GIMP 3.0 and 3.2 plug-in folders, following
# https://developer.gimp.org/resource/distributing-plug-ins/macos-plugin-publishing/
#
# Usage: make-pkg.sh BINARY VERSION OUTPUT.pkg
#
# The package is not signed. Signing needs a "Developer ID Installer"
# certificate (productbuild --sign) and notarization (xcrun notarytool), both
# of which need a paid Apple developer account.
#
# This program is free software; you can redistribute it and/or modify it
# under the terms of the GNU General Public License version 2 as published by
# the Free Software Foundation. See the file COPYING.

set -eu

if [ $# -ne 3 ]; then
  echo "usage: $0 BINARY VERSION OUTPUT.pkg" >&2
  exit 2
fi

binary=$1
version=$2
output=$3
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

# The distribution supports only the home domain: payload paths are relative
# to that home, with no install scripts, cross-user writes or /tmp staging.
umask 022
for series in 3.0 3.2; do
  payload="$work/root/Library/Application Support/GIMP/$series/plug-ins/file-ilbm"
  mkdir -p "$payload"
  install -m 755 "$binary" "$payload/file-ilbm"
done
mkdir -p "$work/packages"

pkgbuild --identifier io.github.midwan.gimpilbm.pkg \
         --version "$version" \
         --root "$work/root" \
         --install-location / \
         "$work/packages/temp_plugin.pkg"

sed "s/@VERSION@/$version/" "$here/distribution.xml" > "$work/distribution.xml"

productbuild --distribution "$work/distribution.xml" \
             --package-path "$work/packages" \
             "$output"
