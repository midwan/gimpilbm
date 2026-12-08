#!/bin/sh
# Build the universal plug-in ZIP and, when an Installer identity is available,
# a stapled .pkg. Release credentials are supplied by the tag workflow only.
# GPL-2.0-only; see COPYING.

set -eu

if [ "$#" -ne 4 ]; then
  echo "usage: $0 snapshot|release BINARY VERSION OUTPUT_STEM" >&2
  exit 2
fi
mode=$1
binary=$2
version=$3
output=$4
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)

case $mode in
  snapshot) make_installer=1 ;;
  release)
    : "${APPLE_DEVID_CERT_BASE64:?Missing APPLE_DEVID_CERT_BASE64}"
    : "${APPLE_DEVID_CERT_P12_PASSWORD:?Missing APPLE_DEVID_CERT_P12_PASSWORD}"
    : "${APPLE_CODESIGN_IDENTITY:?Missing APPLE_CODESIGN_IDENTITY}"
    : "${APPLE_TEAM_ID:?Missing APPLE_TEAM_ID}"
    : "${APPLE_NOTARY_APPLE_ID:?Missing APPLE_NOTARY_APPLE_ID}"
    : "${APPLE_NOTARY_APP_PASSWORD:?Missing APPLE_NOTARY_APP_PASSWORD}"
    case $APPLE_CODESIGN_IDENTITY in
      'Developer ID Application: '*) ;;
      *) echo 'APPLE_CODESIGN_IDENTITY must name a Developer ID Application certificate' >&2; exit 1 ;;
    esac
    if [ -n "${APPLE_INSTALLER_CERT_BASE64:-}${APPLE_INSTALLER_CERT_P12_PASSWORD:-}${APPLE_INSTALLER_IDENTITY:-}" ]; then
      : "${APPLE_INSTALLER_CERT_BASE64:?Missing APPLE_INSTALLER_CERT_BASE64}"
      : "${APPLE_INSTALLER_CERT_P12_PASSWORD:?Missing APPLE_INSTALLER_CERT_P12_PASSWORD}"
      : "${APPLE_INSTALLER_IDENTITY:?Missing APPLE_INSTALLER_IDENTITY}"
      case $APPLE_INSTALLER_IDENTITY in
        'Developer ID Installer: '*) ;;
        *) echo 'APPLE_INSTALLER_IDENTITY must name a Developer ID Installer certificate' >&2; exit 1 ;;
      esac
      make_installer=1
    else
      echo 'Developer ID Installer credentials not configured: publishing the notarized ZIP without a .pkg.'
      make_installer=0
    fi
    ;;
  *) echo "Unknown packaging mode: $mode" >&2; exit 2 ;;
esac

umask 077
work=$(mktemp -d)
keychain=
cleanup ()
{
  if [ -n "$keychain" ]; then
    security delete-keychain "$keychain" >&2 || :
  fi
  rm -rf "$work"
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM

mkdir -p "$work/dist/file-ilbm"
plugin="$work/dist/file-ilbm/file-ilbm"
install -m 755 "$binary" "$plugin"
cp "$root/README.md" "$root/COPYING" "$work/dist/"
chmod 644 "$work/dist/README.md" "$work/dist/COPYING"
chmod 755 "$work/dist/file-ilbm"

if [ "$mode" = release ]; then
  keychain="$work/release.keychain-db"
  keychain_password=$(openssl rand -hex 32)
  security create-keychain -p "$keychain_password" "$keychain"
  security unlock-keychain -p "$keychain_password" "$keychain"

  printf '%s' "$APPLE_DEVID_CERT_BASE64" | base64 --decode > "$work/application.p12"
  security import "$work/application.p12" -k "$keychain" -f pkcs12 \
    -P "$APPLE_DEVID_CERT_P12_PASSWORD" -T /usr/bin/codesign
  if [ "$make_installer" = 1 ]; then
    printf '%s' "$APPLE_INSTALLER_CERT_BASE64" | base64 --decode > "$work/installer.p12"
    security import "$work/installer.p12" -k "$keychain" -f pkcs12 \
      -P "$APPLE_INSTALLER_CERT_P12_PASSWORD" -T /usr/bin/productsign
  fi
  security set-key-partition-list -S apple-tool:,apple: -s -k "$keychain_password" "$keychain"
  codesign --force --keychain "$keychain" --sign "$APPLE_CODESIGN_IDENTITY" \
    --options runtime --timestamp --entitlements "$here/file-ilbm.entitlements" "$plugin"
  codesign --display --verbose=4 "$plugin" 2>&1 | grep -Fxq "TeamIdentifier=$APPLE_TEAM_ID"
else
  codesign --force --sign - "$plugin"
fi
codesign --verify --strict --all-architectures "$plugin"

(cd "$work/dist" && zip -rq -X "$work/plugin.zip" file-ilbm README.md COPYING)
submission="$work/plugin.zip"
if [ "$make_installer" = 1 ]; then
  sh "$here/make-pkg.sh" "$plugin" "$version" "$work/unsigned.pkg"
  if [ "$mode" = release ]; then
    productsign --sign "$APPLE_INSTALLER_IDENTITY" --keychain "$keychain" --timestamp \
      "$work/unsigned.pkg" "$work/plugin.pkg"
    pkgutil --check-signature "$work/plugin.pkg"
    # Apple issues tickets for the installer and the identical binary in its payload.
    submission="$work/plugin.pkg"
  else
    mv "$work/unsigned.pkg" "$work/plugin.pkg"
  fi
fi

if [ "$mode" = release ]; then
  if ! xcrun notarytool submit "$submission" --wait --output-format json \
    --apple-id "$APPLE_NOTARY_APPLE_ID" --password "$APPLE_NOTARY_APP_PASSWORD" \
    --team-id "$APPLE_TEAM_ID" > "$work/notary.json" ||
    ! jq -e '.status == "Accepted"' "$work/notary.json" >/dev/null; then
    cat "$work/notary.json" >&2
    echo 'Notarization did not succeed; no release archives were written.' >&2
    exit 1
  fi
  cat "$work/notary.json"
  if [ "$make_installer" = 1 ]; then
    xcrun stapler staple "$work/plugin.pkg"
    xcrun stapler validate "$work/plugin.pkg"
  fi
fi

if [ "$make_installer" = 1 ]; then
  mv "$work/plugin.pkg" "$output.pkg"
fi
mv "$work/plugin.zip" "$output.zip"
