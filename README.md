# IFF-ILBM plug-in for GIMP 3

This plug-in opens and exports [IFF] images in [GIMP] 3.0 and later. IFF-[ILBM]
is the bitmap format of the Amiga; the plug-in also handles the related
PBM, ACBM, RGBN and RGB8 formats.

It works with GIMP 3.0 and 3.2 on Linux (including the Flatpak), Windows
(x64 and arm64) and macOS (Apple Silicon and Intel).

## Features

### Import

- File types: ILBM, PBM (DeluxePaint chunky images), ACBM (contiguous
  bitmaps), RGBN and RGB8.
- 1 to 8 planes with a palette, opened as an indexed image.
- Extra Half-Brite (EHB): opened as an indexed image with 64 colors, the
  upper 32 at half brightness.
- HAM5, HAM6, HAM7 and HAM8, opened as RGB.
- 24-bit and 32-bit (alpha in the upper 8 planes) true-color ILBM, and
  RGBN and RGB8.
- Transparency from a mask plane, a transparent color index, or the alpha
  planes of 32-bit images.
- Uncompressed and ByteRun1 data, and the column-wise compression (VDAT)
  that Atari ST DeluxePaint writes.
- Files with an ANIM, CAT or LIST around the images: the first image is
  opened and a message says that the rest was skipped. Properties shared
  through the PROP chunks of a LIST apply to that image.
- Palettes that only use 12-bit colors (`0xR0G0B0`) are expanded to full
  brightness, as the Amiga displays them, unless the BMHD's CMAPOK flag says
  the palette holds 8-bit values. Exported files set that flag, so their
  palettes come back unchanged.
- Without a CAMG chunk, 6-plane files with up to 16 palette entries are
  treated as HAM6 and those with 17 to 32 entries as EHB.
- The DPI chunk sets the image resolution; without it, a non-square pixel
  aspect from the BMHD raises the horizontal or vertical resolution so that
  GIMP shows the pixels in their intended shape. The ANNO
  chunk becomes the image comment. The CAMG view modes are kept with the
  image and written back on export.
- Thumbnails in GIMP's file dialogs.

Damaged files are opened as far as their data goes; a message lists what
was wrong (data cut short, compressed rows overrunning, pixels using colors
beyond the palette, and so on).

### Export

Export with **File > Export As** and a file name ending in `.iff`, `.ilbm`
or `.lbm`. The export dialog has these options:

| Option | Values | Notes |
| --- | --- | --- |
| Format | Standard, HAM6, HAM8, PBM, RGBN, RGB8 | Standard writes a planar ILBM with a palette for indexed and grayscale images, and a 24-plane ILBM for RGB images. |
| Compress (ByteRun1) | on/off | Applies to ILBM and PBM. RGBN and RGB8 always use their own run-length coding. |
| Detect Extra Half-Brite palettes | on/off | Writes an indexed image with 33 to 64 colors as a 6-plane EHB file when the upper half of the palette is the lower half at half brightness. |
| Transparency | Mask plane, Transparent color index, None | Mask plane adds a mask plane (ILBM) or sets the genlock bit (RGBN, RGB8); PBM has no mask plane and marks transparent pixels with a palette index that no opaque pixel uses. |
| Alpha threshold | 0.0 to 1.0 | Pixels with at least this opacity are written opaque. |
| Transparent index | 0 to 255 | Palette index written for transparent pixels with "Transparent color index". |
| Save comment | on/off | Writes the image comment as an ANNO chunk, in ISO 8859-1. |

- HAM6 and HAM8 accept RGB and indexed images and choose 16 or 64 base
  colors.
- PBM needs an indexed image; GIMP offers to convert other images.
- Grayscale images are written with a palette of the gray levels they use.
- The image resolution is written as a DPI chunk and as the BMHD pixel
  aspect.
- Images with several layers are merged by GIMP before export.

### Relation to GIMP's own IFF loader

GIMP 3 can come with its own IFF loader (`file-iff`), which only imports.
This plug-in registers its loader with a higher priority, so GIMP uses it
for IFF files when both are installed. The built-in loader can still be
chosen with "Select File Type" in the Open dialog.

## Installation

Release archives are on the [releases page]. Each archive has a folder
`file-ilbm` with the plug-in in it. Copy that folder, not only the file,
into the `plug-ins` folder of your GIMP configuration: GIMP 3 only runs a
plug-in from a folder with the same name as the executable. Then restart
GIMP.

| System | Plug-in folder for GIMP 3.2 |
| --- | --- |
| Linux | `~/.config/GIMP/3.2/plug-ins/` |
| Windows | `%APPDATA%\GIMP\3.2\plug-ins\` |
| macOS | `~/Library/Application Support/GIMP/3.2/plug-ins/` |

For GIMP 3.0, use `3.0` instead of `3.2`. The folder exists once GIMP has
been started; create `plug-ins` if it is missing. The folder that GIMP
uses is also listed under **Edit > Preferences > Folders > Plug-ins**.

After copying, the result must look like this (Windows: `file-ilbm.exe`):

```
plug-ins/
  file-ilbm/
    file-ilbm
```

### Linux

Use `gimpilbm-<version>-linux-x86_64.zip` or `-linux-aarch64.zip`. The
binary is built on Debian 13 against GIMP 3.0 and needs glibc 2.34 or later
and GIMP 3.0 or later from your distribution. Make sure it stays
executable:

```sh
chmod +x ~/.config/GIMP/3.2/plug-ins/file-ilbm/file-ilbm
```

The official GIMP AppImage reads the same folder; it is not tested in CI.

### Flatpak

For GIMP installed from Flathub, install the extension bundle instead of
the zip:

```sh
flatpak install --user org.gimp.GIMP.Plugin.ILBM-x86_64.flatpak
```

Use the `aarch64` bundle on 64-bit ARM. The extension is installed next to
GIMP and is found without copying any files.

### Windows

Use `gimpilbm-<version>-windows-x64.zip`, or `-windows-arm64.zip` for GIMP
on Windows on ARM, and copy the `file-ilbm` folder to
`%APPDATA%\GIMP\3.2\plug-ins\`.

### macOS

Use `gimpilbm-<version>-macos-universal.zip`, which runs on Apple Silicon
and Intel Macs with macOS 11 or later, and copy the `file-ilbm` folder to
`~/Library/Application Support/GIMP/3.2/plug-ins/`.

If the release includes `gimpilbm-<version>-macos-universal.pkg`, you can use
that instead. It installs into the current user's GIMP 3.0 and 3.2 plug-in
folders, without requiring administrator access. The signed installer has
Apple's notarization ticket attached. The ZIP contains the same notarized
executable, but macOS may need an internet connection to check its ticket.

## Building from source

Requirements:

- A C11 compiler, [Meson] 0.60 or later, Ninja and pkg-config (or pkgconf).
- The GIMP 3 development files (`gimp-3.0.pc` and `gimpui-3.0.pc`), version
  3.0.0 or later. They come with distribution packages and with the
  official GIMP packages for Windows and macOS (the [GIMP SDK]).

```sh
meson setup build
meson compile -C build
meson test -C build
```

The plug-in is `build/file-ilbm` (`build/file-ilbm.exe` on Windows). Copy
it into a `file-ilbm` folder in your plug-in folder as described above, or
let Meson install it:

```sh
# Into GIMP's system plug-in folder (usually needs root):
meson install -C build
# Into your own plug-in folder:
meson setup build -Dplugindir="$HOME/.config/GIMP/3.2/plug-ins" --reconfigure
meson install -C build
```

Build options (`meson setup build -Doption=value`):

| Option | Default | Description |
| --- | --- | --- |
| `plugin` | `auto` | Build the GIMP plug-in. `disabled` builds only the codec and its tests, without GIMP. |
| `plugindir` | GIMP's system plug-in folder | Folder that receives `file-ilbm/`. |
| `tests` | `true` | Build the codec unit tests. |
| `fuzzing` | `false` | Build the libFuzzer target `fuzz-ilbm` (clang only). |
| `macos-min-version` | `11.0` | macOS deployment target; must not be newer than the `LSMinimumSystemVersion` of GIMP.app. |
| `macos-gimp-app` | `/Applications/GIMP.app` | GIMP.app whose libraries the plug-in loads at run time (its `Contents/lib` becomes the rpath). |

### Linux

On Debian 13 or later and Ubuntu 25.04 or later:

```sh
sudo apt install gcc meson ninja-build pkgconf libgimp-3.0-dev
```

### RPM package (Fedora, openSUSE and others)

Download the x86-64 RPM for your distribution from the [releases page].
On Fedora, run `sudo dnf install ./<file>.rpm`. On openSUSE Tumbleweed,
run `sudo zypper install ./<file>.rpm`.

`meson dist` makes a source tarball with a `gimp-ilbm-plugin.spec` in it,
made from `build-aux/rpm/gimp-ilbm-plugin.spec.in`. Build the RPM straight
from that tarball:

```sh
meson setup build
meson dist -C build
rpmbuild -tb build/meson-dist/gimpilbm-<version>.tar.xz
```

`meson dist` packages the last commit, not uncommitted changes.

### Windows

1. Install GIMP 3.2 with the official installer and choose the "Full"
   installation, which includes the development files. A per-user install
   goes to `%LocalAppData%\Programs\GIMP 3`.
2. pkg-config cannot handle the space in that path. Make a junction
   without spaces, in a Command Prompt:

   ```bat
   mklink /J C:\gimp "%LocalAppData%\Programs\GIMP 3"
   ```

3. Install [MSYS2] and, in its CLANG64 shell (CLANGARM64 on arm64):

   ```sh
   pacman -S --needed mingw-w64-clang-x86_64-{clang,meson,ninja,pkgconf}
   meson setup build -Dpkg_config_path=C:/gimp/lib/pkgconfig
   meson compile -C build
   ```

   On arm64 the packages are `mingw-w64-clang-aarch64-...`.

### macOS

1. Copy GIMP.app from the official GIMP disk image for your architecture
   to `/Applications`. Its `Contents` folder holds the GIMP SDK.
2. Install the Xcode command line tools and, with [Homebrew],
   `brew install meson ninja pkgconf`.
3. Build against the SDK in GIMP.app:

   ```sh
   meson setup build -Dpkg_config_path=/Applications/GIMP.app/Contents/lib/pkgconfig
   meson compile -C build
   ```

The binary targets macOS 11 like GIMP.app and finds GIMP's libraries
through the rpath `/Applications/GIMP.app/Contents/lib`. A universal binary
is made from an arm64 and an x86_64 build, each built against the GIMP.app
of its architecture, and is then signed ad hoc:

```sh
lipo -create -output file-ilbm build-arm64/file-ilbm build-x86_64/file-ilbm
codesign --force --sign - file-ilbm
```

`build-aux/macos/package.sh snapshot` builds an ad-hoc ZIP and an unsigned
test installer without credentials. CI uses Developer ID signing and Apple
notarization only for `v*` tags. It fails the macOS release build if the
Application credentials are missing or Apple doesn't accept the submission.

Release signing uses `APPLE_DEVID_CERT_BASE64`, `APPLE_DEVID_CERT_P12_PASSWORD`,
`APPLE_CODESIGN_IDENTITY`, `APPLE_TEAM_ID`, and `APPLE_NOTARY_APP_PASSWORD` from
GitHub Actions secrets. Set the repository variable `APPLE_NOTARY_APPLE_ID`
if the notary account differs from BlitterStudio's.
The signing tools resolve the identity selectors; they need not be full
certificate names. CI checks the executable for a Developer ID Application
signature from the configured team before submitting it to Apple.

To publish a signed `.pkg` alongside the ZIP, also grant the repository
access to `APPLE_INSTALLER_CERT_BASE64`, `APPLE_INSTALLER_CERT_P12_PASSWORD`
and `APPLE_INSTALLER_IDENTITY`. These must describe a Developer ID Installer
identity, not the Application identity. With none of these three secrets
configured, CI publishes only the notarized ZIP. A partial set fails the
build rather than producing an unsigned installer. See GIMP's [macOS plug-in
publishing guide][macOS plug-in publishing guide].

### Flatpak

The extension manifest is
`build-aux/flatpak/org.gimp.GIMP.Plugin.ILBM.json`. It builds this source
tree against the GIMP Flatpak and installs the plug-in to
`/app/extensions/ILBM/plug-ins/file-ilbm/`, which GIMP's Flatpak searches:

```sh
flatpak-builder --user --install --install-deps-from=flathub --force-clean \
  build-flatpak build-aux/flatpak/org.gimp.GIMP.Plugin.ILBM.json
```

## Tests

The image codec in `src/ilbm*.c` does not depend on GIMP or GLib, so its
tests run anywhere:

```sh
meson setup build -Dplugin=disabled
meson test -C build
```

When Python 3 and FFmpeg are installed, `meson test` also compares the
decoder with FFmpeg's IFF decoder.

With sanitizers:

```sh
meson setup build-asan -Dplugin=disabled -Db_sanitize=address,undefined -Db_lundef=false
meson test -C build-asan
```

Fuzzing with clang and libFuzzer:

```sh
CC=clang meson setup build-fuzz -Dplugin=disabled -Dtests=false -Dfuzzing=true \
  -Db_sanitize=address,undefined -Db_lundef=false
meson compile -C build-fuzz
mkdir -p corpus
./build/test-decode corpus   # seeds: the unit tests' hand-made files
./build-fuzz/fuzz-ilbm -max_total_time=60 corpus
```

The integration test runs a built plug-in inside a headless GIMP with a
temporary configuration folder, exports and re-opens images in every
format, and checks the results:

```sh
python3 tests/run-gimp-tests.py --plugin build/file-ilbm [--gimp-console PATH]
```

Without `--gimp-console` it looks for `gimp-console-3.2`, `gimp-console-3.0`
or `gimp-console` on the PATH and in the usual install locations.

`tools/iffparser.py` lists the chunks of IFF files and checks that ILBM and
PBM bodies have the size the header promises; `-v` lists every ByteRun1
run.

The GitHub Actions workflow in `.github/workflows/ci.yml` runs all of this
on Linux, Windows and macOS and builds the release archives.

## Changes in 1.0.5

- Added x86-64 RPMs for Fedora and openSUSE Tumbleweed. The release also
  includes the Meson source tarball for building an RPM locally.

## Changes in 1.0.4

- macOS release downloads are signed with Developer ID and notarized by Apple.
- The macOS installer, when available, installs into the current user's
  GIMP plug-in folders without a postinstall script.

## Changes in 1.0.0

- Ported to GIMP 3.0 and 3.2. Fixes [unwind/gimpilbm#8].
- The image codec was rewritten as a separate library with unit tests,
  sanitizer builds, a fuzzer, and a comparison against FFmpeg's decoder.
  The old code is no longer used.
- Builds with Meson. The Makefiles and the Visual Studio project were
  removed. Release builds for Linux, Windows, macOS and Flatpak come from
  CI.
- Export of palette and 24-bit ILBM images works again; the previous code
  had that part disabled.
- Export to Windows builds of GIMP works ([unwind/gimpilbm#4]).
- Extra Half-Brite images open with their 64 colors; 64-color palettes
  were doubled before. EHB images are exported as EHB when the palette
  allows it ([unwind/gimpilbm#6]).
- Indexed images with a gray palette open as indexed images and can be
  exported again; grayscale images are exported with a gray palette
  ([unwind/gimpilbm#7]).
- New export formats: HAM6 (disabled in 0.10.2 because it did not work),
  HAM8, PBM, RGBN and RGB8. Transparency as a mask plane or as a
  transparent color, comment, resolution and pixel aspect.
- New import support: ACBM, Atari ST VDAT compression, 32-bit ILBM with
  alpha, HAM5 and HAM7, DEST chunks, and the first image in ANIM, CAT and
  LIST files.
- A CMAP chunk whose length is not a multiple of 3 no longer overflows the
  palette buffer. All chunk sizes and image dimensions are checked against
  the file size before use.
- The loader takes precedence over GIMP's built-in import-only IFF loader.

## History

This plug-in was written by Johannes Teveßen.

It was forked by Emil Brink (<emil@obsession.se>) in early 2012, since Mr
Teveßen seemed to have stopped maintaining it, and the most recent version
of the original did not build against the GIMP of the time (2.6.11).

Before releasing the fork in early 2012, Emil Brink made multiple attempts
to contact Mr Teveßen, and later learned that he passed away in 2003. In
his words: "I'm very sorry for the loss of all those who knew him, and
humbly dedicate my work on this code to his memory. I hope he would
appreciate that his code at least gets to live on."

The first forked version was numbered 0.9.9. Dimitris Panokostas
(<midwan@gmail.com>) updated the fork for GIMP 2.10 and ported it to
GIMP 3 as version 1.0.0. Changes before the fork are in `ChangeLog`.

### 0.10.2

This is kind of an "anti-release", since it doesn't add anything new.

- Disable the "Save as HAM" mode, since it's become clear it doesn't work at
  all.

### 0.10.1

- Fix bug that actually caused all saved images to be "slightly" corrupt, by
  having malformed `BODY`-type chunks.

### 0.9.12

- Fix bug that prevented images with mask to load properly. Instead you got
  the left half, with the right one blank.

### 0.9.11

- Fix bug that broke writing the `CAMG` chunk, it was given the wrong size
  which resulted in the file being corrupt.

### 0.9.10

- Change date written in the `ANNO` chunk, it was left at 2002.
- Updated date shown in the GIMP's plug-in browser.
- Corrected Mr Teveßen's name in the plug-in browser, had incorrectly-encoded
  `ß`.
- Added the skeleton for an IFF/ILBM parser tool written in Python.

### Changes after forking

- Modified to compile using current versions of GIMP.
- Changed a lot of coding style things.
- Rely on gimptool for building.
- Removed use of autoconf/automake.
- Added code to detect when the colors look 12-bit, and automatically
  "smear" them into proper 24-bit colors. This helps retain the intended
  saturation. The smearing is only done if all colors are "0xR0G0B0".

<details>
<summary>Original README of version 0.9.4</summary>

```
 *  This is the IFF-ILBM Gimp plugin by Johannes Teveßen,
 *  eMail: <j.tevessen@gmx.net>
 *
 *  Short:
 *    IFF (InterchangeFileFormat) is a universal data
 *    exchange format developed by Electronic Arts.
 *    It has shipped with the legendary Amiga computers
 *    for years. IFF-ILBM (InterLeavedBitMap) is a
 *    subtype for storing bitmapped images in a non-
 *    chunky, line oriented format.  Great for pictures
 *    upto 256 colors, quite tricky for 24bit ones.
 *      IFF is very extensible; programs shall skip
 *    unknown chunks (blocks of information).  Different
 *    types of data can be stored in the same file
 *    using a recursive or stringent structure.  This
 *    feature is rarely used.  Compression (using a
 *    runlength algorithm) is bad.
 *      Being born into the Amiga custom chipset, IFF-
 *    ILBM supports a CAMG (CommodoreAMiGa) chunk
 *    containing Amiga native flags for the screenmode
 *    (resolution and decoding algorithm) to use.
 *    This includes HAM (Hold-And-Modify, a choice-
 *    reduced 4096..16M mode), EHB (Extra-HalfBrite,
 *    supports twice as many colors, but the upper
 *    half is a mirror of the lower half in 50%
 *    intensity), and asymmetric LoRes, Interlaced,
 *    HiRes, and SuperHiRes modes.  This allowes
 *    geometries of 1:1, 1:2, 1:4, and 2:1.  Two
 *    aspect fields contain more exact informations,
 *    but they're often not fulfilled correctly.
 *      If CAMG is missing, for example, one can
 *    only guess for HAM.
 *
 *  Used code fragments:
 *
 *  o ByteRun1 encode/decoder:
 *    Parts lent from packer.c/unpacker.c by Jerry Morrison
 *    and Steve Shaw, Electronic Arts. This code is placed
 *    in the Public Domain, dated 1985-11-15
 *  o GIMP plugin skeleton:
 *    Code of xpm.c and jpeg.c (GPL)1995 Spencer Kimball and Peter Mattis
 *    and png.c (GPL)1998 Michael Sweet and Daniel Skarda
 *    used as a template
```

</details>

## License

GNU General Public License version 2; see `COPYING`. Authors are listed in
`AUTHORS`.

[GIMP]: https://www.gimp.org/
[IFF]: https://en.wikipedia.org/wiki/Interchange_File_Format
[ILBM]: https://en.wikipedia.org/wiki/ILBM
[Meson]: https://mesonbuild.com/
[MSYS2]: https://www.msys2.org/
[Homebrew]: https://brew.sh/
[GIMP SDK]: https://developer.gimp.org/resource/sdk/
[macOS plug-in publishing guide]: https://developer.gimp.org/resource/distributing-plug-ins/macos-plugin-publishing/
[releases page]: https://github.com/BlitterStudio/gimpilbm/releases
[unwind/gimpilbm#4]: https://github.com/unwind/gimpilbm/issues/4
[unwind/gimpilbm#6]: https://github.com/unwind/gimpilbm/issues/6
[unwind/gimpilbm#7]: https://github.com/unwind/gimpilbm/issues/7
[unwind/gimpilbm#8]: https://github.com/unwind/gimpilbm/issues/8
