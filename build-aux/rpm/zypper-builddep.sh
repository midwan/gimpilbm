#!/bin/sh
# Installs the BuildRequires of a spec file with zypper, which has no
# equivalent of "dnf builddep" for a local spec.
# Usage: zypper-builddep.sh <spec>
set -eu

# rpmspec prints "name >= version"; zypper wants it without spaces.
rpmspec -q --buildrequires "$1" | sed 's/ //g' | xargs zypper --non-interactive install
