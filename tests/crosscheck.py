#!/usr/bin/env python3
#
# Cross-checks the codec against FFmpeg's IFF decoder.
#
# Generates small test images, encodes each with ilbm-tool in every format,
# mask and compression combination, decodes the result with FFmpeg and
# compares it with the source image. Also decodes every file with
# `ilbm-tool decode` and compares that with the source and with FFmpeg.
#
#   crosscheck.py [--skip-tool-decode] [--verbose] ILBM_TOOL FFMPEG
#
# Expected agreement with the source image:
#   - 24-bit ILBM, indexed ILBM, EHB, PBM and RGB8: exact.
#   - RGBN: each component is the 4-bit value q = (v * 15 + 127) / 255,
#     decoded as q * 17 by ilbm-tool. FFmpeg converts its RGB444 output to
#     RGBA as q << 4, without copying the upper bits into the lower ones.
#   - HAM6/HAM8: within HAM_BUDGET per image; images whose colors the base
#     palette can hold exactly (HAM6: up to 16 colors with 4 bits per
#     channel; HAM8: up to 64 colors with distinct upper 6 bits) are exact.
#   - Pixels written as the transparent color (mask color on indexed formats)
#     take that palette color and are not compared with the source.
# Masks are not compared: FFmpeg ignores ILBM masks in its RGB output.
#
# Expected agreement of `ilbm-tool decode` with FFmpeg: exact, except
#   - RGBN, where FFmpeg gives q << 4 (see above), and
#   - HAM8 modify pixels. A HAM8 modify replaces the upper 6 bits of a
#     component and keeps the lower 2 bits of the previous value, as AGA
#     hardware does; FFmpeg instead copies the upper 2 bits of the new value
#     into the lower 2. The two differ by up to 3 per component.
#
# Files FFmpeg cannot decode correctly are not compared with FFmpeg; their
# `ilbm-tool decode` output is still compared with the source:
#   - 24-plane ILBM with a mask plane: rejected ("bpp too large for palette").
#   - Uncompressed 8-plane indexed ILBM with a mask plane: FFmpeg's
#     uncompressed path reads the planes as direct RGB instead of palette
#     indices.
#
# This program is free software; you can redistribute it and/or modify it
# under the terms of the GNU General Public License version 2 as published by
# the Free Software Foundation. See the file COPYING.

import os
import subprocess
import sys
import tempfile

# HAM error budget per image: mean and maximum absolute error per component,
# against the source.
HAM_BUDGET = {
    "ham6": {"mean": 20.0, "max": 160},
    "ham8": {"mean": 10.0, "max": 96},
}

# FFmpeg differs from the AGA HAM8 model in the lower 2 bits of modified
# components (see above).
HAM8_TOOL_TOLERANCE = 3

THRESHOLD = 128
TRANSPARENT_INDEX = 0


class Image:
    def __init__(self, name, width, height, alpha, pixel):
        self.name = name
        self.width = width
        self.height = height
        self.alpha = alpha
        # RGBA tuples, row by row.
        self.pixels = [pixel(x, y) for y in range(height) for x in range(width)]
        self.colors = []
        seen = set()
        for p in self.pixels:
            if p[:3] not in seen:
                seen.add(p[:3])
                self.colors.append(p[:3])

    def pam(self):
        depth = 4 if self.alpha else 3
        tupltype = "RGB_ALPHA" if self.alpha else "RGB"
        header = ("P7\nWIDTH %d\nHEIGHT %d\nDEPTH %d\nMAXVAL 255\nTUPLTYPE %s\nENDHDR\n"
                  % (self.width, self.height, depth, tupltype)).encode("ascii")
        body = bytearray()
        for p in self.pixels:
            body.extend(p[:depth])
        return header + bytes(body)

    def opaque(self, i):
        return not self.alpha or self.pixels[i][3] >= THRESHOLD


def build_images():
    images = []

    # Many colors: only the true-color formats and HAM apply.
    images.append(Image("gradient-64x32", 64, 32, False,
                        lambda x, y: (x * 255 // 63, y * 255 // 31, (x * y * 9 + 17) & 255, 255)))

    # A gradient with alpha, 221 colors; alpha around the threshold.
    alphas = (255, 0, 200, 127, 128, 255)
    images.append(Image("gradient-alpha-17x13", 17, 13, True,
                        lambda x, y: (x * 15 + 3, y * 19 + 5, (x * 7 + y * 11) & 255,
                                      alphas[(x + 2 * y) % len(alphas)])))

    column = ((0x12, 0x34, 0x56), (0xFE, 0xDC, 0xBA), (0x00, 0x80, 0x01))
    images.append(Image("column-1x9", 1, 9, False,
                        lambda x, y: column[y % 3] + (255,)))

    # Few-color art with long runs.
    art = [((i * 53 + 7) & 255, (i * 97 + 31) & 255, (i * 29 + 101) & 255) for i in range(12)]

    def art_pixel(x, y):
        dx, dy = x - 160, y - 100
        if dx * dx + dy * dy < 60 * 60:
            c = art[1 + (dx * dx + dy * dy) // 900]
        elif (x // 40 + y // 25) % 2:
            c = art[6 + (y // 50)]
        else:
            c = art[0]
        return c + (255,)

    images.append(Image("art-320x200", 320, 200, False, art_pixel))

    def art_alpha(x, y):
        c = art[(x // 5 + y // 4) % 5]
        a = 0 if 10 <= x < 20 and 5 <= y < 15 else 255
        return c + (a,)

    images.append(Image("art-alpha-33x20", 33, 20, True, art_alpha))

    # ByteRun1 codes that end exactly at the last pixel of an odd-width PBM
    # row (128-byte literal, 128-byte run), and long runs.
    def runs(x, y):
        if y == 0:
            c = art[0] if x < 3 else art[1 + (x & 1)]
        elif y == 1:
            c = art[3] if x == 0 else art[4]
        else:
            c = art[5 + x // 20]
        return c + (255,)

    images.append(Image("runs-131x3", 131, 3, False, runs))

    # 256 colors, 8 planes.
    images.append(Image("palette256-17x16", 17, 16, False,
                        lambda x, y: ((y * 17 + x) & 255, ((y * 17 + x) * 7 + 3) & 255,
                                      255 - ((y * 17 + x) & 255), 255)))

    # 64 colors whose upper half is the lower half at half brightness (c >> 1),
    # first seen in palette order.
    base = [((i * 37 + 11) & 255, (i * 91 + 45) & 255, (i * 13 + 200) & 255) for i in range(32)]
    ehb = base + [tuple(c >> 1 for c in b) for b in base]

    images.append(Image("ehb-33x2", 33, 2, False,
                        lambda x, y: ehb[min(x, 31) + 32 * y] + (255,)))

    # 16 colors with 4 bits per channel: exact through HAM6.
    four = [(((i * 5) & 15) * 0x11, ((i * 11 + 3) & 15) * 0x11, (15 - i) * 0x11) for i in range(16)]
    images.append(Image("ham4bit-17x4", 17, 4, False,
                        lambda x, y: four[(x + y * 17) % 16] + (255,)))

    # 3 colors: an odd CMAP size; one color has all low nibbles zero.
    three = ((0x80, 0x40, 0x20), (0x87, 0xA9, 0xCB), (0xED, 0x0F, 0x31))
    images.append(Image("three-33x3", 33, 3, False,
                        lambda x, y: three[(x // 3 + y) % 3] + (255,)))
    return images


def q4(v):
    return (v * 15 + 127) // 255


def ham_exact(image, fmt):
    """True when the HAM base palette can hold every color of the image."""
    if fmt == "ham6":
        return len(image.colors) <= 16 and all(c % 0x11 == 0 for col in image.colors for c in col)
    if len(image.colors) > 64:
        return False
    return len({tuple(c >> 2 for c in col) for col in image.colors}) == len(image.colors)


class Checker:
    def __init__(self, tool, ffmpeg, tool_decode, verbose, workdir):
        self.tool = tool
        self.ffmpeg = ffmpeg
        self.tool_decode = tool_decode
        self.verbose = verbose
        self.workdir = workdir
        self.failures = []
        self.files = 0
        self.ffmpeg_compared = 0
        self.tool_compared = 0
        self.skipped = {}
        self.ham_stats = {}

    def fail(self, label, message):
        self.failures.append("%s: %s" % (label, message))
        print("FAIL %s: %s" % (label, message), file=sys.stderr)

    def run(self, args):
        return subprocess.run(args, stdout=subprocess.PIPE, stderr=subprocess.PIPE)

    def ffmpeg_decode(self, path, image):
        r = self.run([self.ffmpeg, "-v", "error", "-nostdin", "-i", path,
                      "-frames:v", "1", "-f", "rawvideo", "-pix_fmt", "rgba", "-"])
        if r.returncode != 0:
            return None, r.stderr.decode("utf-8", "replace").strip()
        expected = image.width * image.height * 4
        if len(r.stdout) != expected:
            return None, "FFmpeg gave %d bytes, expected %d" % (len(r.stdout), expected)
        return [tuple(r.stdout[i * 4:i * 4 + 3]) for i in range(image.width * image.height)], None

    def tool_decode_file(self, path, image, label):
        pam = path + ".pam"
        r = self.run([self.tool, "decode", path, pam])
        if r.returncode != 0:
            self.fail(label, "ilbm-tool decode failed: %s" % r.stderr.decode("utf-8", "replace").strip())
            return None, None
        info = dict(field.split("=", 1) for field in r.stdout.decode("ascii").split())
        with open(pam, "rb") as f:
            data = f.read()
        end = data.index(b"ENDHDR\n") + 7
        header = data[:end].decode("ascii").split()
        depth = int(header[header.index("DEPTH") + 1])
        width = int(header[header.index("WIDTH") + 1])
        height = int(header[header.index("HEIGHT") + 1])
        if (width, height) != (image.width, image.height):
            self.fail(label, "ilbm-tool decode size %dx%d" % (width, height))
            return None, None
        body = data[end:]
        return [tuple(body[i * depth:i * depth + 3]) for i in range(width * height)], info

    def compare_source(self, label, image, decoded, expect, keyed, decoder):
        """Compares decoded RGB with the source; returns (mean, max) error."""
        total = 0
        worst = 0
        compared = 0
        bad = None
        for i, got in enumerate(decoded):
            if keyed and not image.opaque(i):
                continue
            src = image.pixels[i][:3]
            if expect == "rgbn":
                scale = 16 if decoder == "FFmpeg" else 17
                want = tuple(q4(c) * scale for c in src)
            else:
                want = src
            total += sum(abs(a - b) for a, b in zip(got, src))
            worst = max(worst, max(abs(a - b) for a, b in zip(got, src)))
            compared += 1
            if expect != "ham" and got != want and bad is None:
                bad = (i, got, want)
        if bad:
            i, got, want = bad
            self.fail(label, "%s pixel (%d,%d) is %s, expected %s"
                      % (decoder, i % image.width, i // image.width, got, want))
        return total / (3.0 * max(compared, 1)), worst

    def compare_decoders(self, label, image, fmt, tool, ff):
        for i, (a, b) in enumerate(zip(tool, ff)):
            if fmt == "rgbn":
                ok = a == tuple(c | (c >> 4) for c in b)
            elif fmt == "ham8":
                ok = max(abs(x - y) for x, y in zip(a, b)) <= HAM8_TOOL_TOLERANCE
            else:
                ok = a == b
            if not ok:
                self.fail(label, "ilbm-tool decode and FFmpeg differ at (%d,%d): %s vs %s"
                          % (i % image.width, i // image.width, a, b))
                return

    def check(self, image, pam, fmt, indexed, compress, mask):
        label = "%s %s%s%s mask=%s" % (image.name, fmt, " indexed" if indexed else "",
                                        "" if compress else " raw", mask)
        out = os.path.join(self.workdir, "%s-%s-%d-%d-%s.iff" % (image.name, fmt, indexed, compress, mask))
        args = [self.tool, "encode", "--format", fmt, "--mask", mask,
                "--threshold", str(THRESHOLD), "--transparent-index", str(TRANSPARENT_INDEX)]
        if indexed:
            args.append("--indexed")
        if not compress:
            args.append("--no-compress")
        r = self.run(args + [pam, out])
        if r.returncode != 0:
            self.fail(label, "ilbm-tool encode failed: %s" % r.stderr.decode("utf-8", "replace").strip())
            return
        self.files += 1

        palette_format = indexed and fmt in ("auto", "pbm")
        keyed = palette_format and image.alpha and \
            (mask == "color" or (fmt == "pbm" and mask == "plane"))
        planar_mask = image.alpha and mask != "none" and fmt in ("auto", "ham6", "ham8") \
            and not (palette_format and mask == "color")
        expect = {"rgbn": "rgbn", "ham6": "ham", "ham8": "ham"}.get(fmt, "exact")
        if expect == "ham" and ham_exact(image, fmt):
            expect = "exact"

        skip = None
        if fmt == "auto" and not indexed and planar_mask:
            skip = "24-plane ILBM with a mask plane"
        elif fmt == "auto" and indexed and planar_mask and not compress and len(image.colors) > 128:
            skip = "uncompressed 8-plane indexed ILBM with a mask plane"

        ff = None
        if skip:
            self.skipped.setdefault(skip, []).append(label)
        else:
            ff, error = self.ffmpeg_decode(out, image)
            if ff is None:
                self.fail(label, "FFmpeg could not decode: %s" % error)
            else:
                self.ffmpeg_compared += 1
                mean, worst = self.compare_source(label, image, ff, expect, keyed, "FFmpeg")
                if fmt.startswith("ham"):
                    self.ham_stats.setdefault((fmt, "FFmpeg"), []).append((label, mean, worst))

        if not self.tool_decode:
            return
        tool, info = self.tool_decode_file(out, image, label)
        if tool is None:
            return
        self.tool_compared += 1
        want_form = {"pbm": "PBM", "rgbn": "RGBN", "rgb8": "RGB8"}.get(fmt, "ILBM")
        if info.get("form") != want_form:
            self.fail(label, "ilbm-tool decode reports form %s" % info.get("form"))
        want_ham = {"ham6": "6", "ham8": "8"}.get(fmt, "0")
        if info.get("ham") != want_ham:
            self.fail(label, "ilbm-tool decode reports ham=%s" % info.get("ham"))
        if image.name.startswith("ehb") and fmt == "auto" and indexed:
            if info.get("ehb") != "1" or info.get("planes") != "6":
                self.fail(label, "not decoded as EHB: %s" % info)
        mean, worst = self.compare_source(label, image, tool, expect, keyed, "ilbm-tool")
        if fmt.startswith("ham"):
            self.ham_stats.setdefault((fmt, "ilbm-tool"), []).append((label, mean, worst))
        if ff is not None:
            self.compare_decoders(label, image, fmt, tool, ff)
        if self.verbose:
            print("ok %s" % label)

    def ehb_off(self, image, pam):
        """--no-ehb writes the 64 colors as an ordinary 6-plane palette."""
        label = "%s auto indexed --no-ehb" % image.name
        out = os.path.join(self.workdir, "%s-noehb.iff" % image.name)
        r = self.run([self.tool, "encode", "--format", "auto", "--indexed", "--no-ehb", pam, out])
        if r.returncode != 0:
            self.fail(label, "ilbm-tool encode failed")
            return
        ff, error = self.ffmpeg_decode(out, image)
        if ff is None:
            self.fail(label, "FFmpeg could not decode: %s" % error)
        else:
            self.compare_source(label, image, ff, "exact", False, "FFmpeg")
        if self.tool_decode:
            tool, info = self.tool_decode_file(out, image, label)
            if tool is not None:
                if info.get("ehb") != "0" or info.get("palette") != "64":
                    self.fail(label, "unexpected decode: %s" % info)
                self.compare_source(label, image, tool, "exact", False, "ilbm-tool")


def main(argv):
    tool_decode = True
    verbose = False
    args = []
    for a in argv[1:]:
        if a == "--skip-tool-decode":
            tool_decode = False
        elif a == "--verbose":
            verbose = True
        else:
            args.append(a)
    if len(args) != 2:
        print("usage: crosscheck.py [--skip-tool-decode] [--verbose] ILBM_TOOL FFMPEG",
              file=sys.stderr)
        return 2

    with tempfile.TemporaryDirectory(prefix="ilbm-crosscheck-") as workdir:
        checker = Checker(args[0], args[1], tool_decode, verbose, workdir)
        for image in build_images():
            pam = os.path.join(workdir, image.name + ".pam")
            with open(pam, "wb") as f:
                f.write(image.pam())

            masks = ["none", "plane", "color"] if image.alpha else ["none", "color"]
            variants = [(fmt, False) for fmt in ("auto", "rgbn", "rgb8", "ham6", "ham8")]
            if len(image.colors) <= 256:
                variants += [(fmt, True) for fmt in ("auto", "pbm", "rgbn", "rgb8", "ham6", "ham8")]
            for fmt, indexed in variants:
                compressions = (True, False) if fmt in ("auto", "pbm", "ham6", "ham8") else (True,)
                for compress in compressions:
                    for mask in masks:
                        checker.check(image, pam, fmt, indexed, compress, mask)
            if image.name.startswith("ehb"):
                checker.ehb_off(image, pam)

        print("%d files written, %d compared with FFmpeg, %d decoded with ilbm-tool%s"
              % (checker.files, checker.ffmpeg_compared, checker.tool_compared,
                 "" if tool_decode else " (skipped)"))
        for reason, labels in sorted(checker.skipped.items()):
            print("%d files not compared with FFmpeg: %s" % (len(labels), reason))

        for (fmt, decoder), stats in sorted(checker.ham_stats.items()):
            mean = sum(s[1] for s in stats) / len(stats)
            worst = max(s[2] for s in stats)
            print("%s via %s: mean abs error %.2f, max %d per component over %d files"
                  " (budget per file: mean %.1f, max %d)"
                  % (fmt, decoder, mean, worst, len(stats),
                     HAM_BUDGET[fmt]["mean"], HAM_BUDGET[fmt]["max"]))
            for label, m, w in stats:
                if m > HAM_BUDGET[fmt]["mean"] or w > HAM_BUDGET[fmt]["max"]:
                    checker.fail(label, "%s error mean %.2f max %d exceeds the budget"
                                 % (decoder, m, w))
                elif verbose:
                    print("  %-44s mean %6.2f max %3d" % (label, m, w))

        if checker.failures:
            print("%d mismatches" % len(checker.failures), file=sys.stderr)
            return 1
        print("all comparisons passed")
        return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
