#!/bin/sh
# Meson dist script: writes gimp-ilbm-plugin.spec with the project version to
# the top of the dist tarball, so that "rpmbuild -tb gimpilbm-<version>.tar.xz"
# works.
# Usage (from meson.build): dist-spec.sh <version>
set -eu

version=$1

# Read the template from the tree being packaged, not from the checkout, so
# that with "meson dist --allow-dirty" the spec matches the committed files.
template="$MESON_DIST_ROOT/build-aux/rpm/gimp-ilbm-plugin.spec.in"

# The changelog date is the date of the commit being packaged, so the tarball
# is reproducible.
date=$(LC_ALL=C git -C "$MESON_SOURCE_ROOT" log -1 --format=%cd --date=format:'%a %b %d %Y')

sed -e "s/@VERSION@/$version/g" -e "s/@DATE@/$date/g" "$template" \
  > "$MESON_DIST_ROOT/gimp-ilbm-plugin.spec"
