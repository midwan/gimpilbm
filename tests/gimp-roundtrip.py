# Round-trip tests of the file-ilbm plug-in, run inside GIMP's Python
# (python-fu-eval) by tests/run-gimp-tests.py.
#
# Each case creates an image in GIMP, exports it with file-ilbm-export,
# loads the file again with file-ilbm-load and compares the two.
# The sentinel line is printed only when every case passed.
#
# This program is free software; you can redistribute it and/or modify it
# under the terms of the GNU General Public License version 2 as published by
# the Free Software Foundation. See the file COPYING.

import math
import os
import random
import struct
import tempfile
import traceback

import gi

gi.require_version("Gimp", "3.0")
gi.require_version("Gegl", "0.4")
gi.require_version("Babl", "0.1")
from gi.repository import Babl, Gegl, Gimp, Gio  # noqa: E402

SENTINEL = "GIMPILBM-ROUNDTRIP: ALL PASSED"

RGB_U8 = "R'G'B' u8"
RGBA_U8 = "R'G'B'A u8"

OUT_DIR = os.environ.get("ILBM_TEST_DIR") or tempfile.mkdtemp(prefix="gimpilbm-")
RESULT_FILE = os.environ.get("ILBM_TEST_RESULT")


def report(line):
    print(line, flush=True)
    if RESULT_FILE:
        with open(RESULT_FILE, "a", encoding="utf-8") as f:
            f.write(line + "\n")


class Failure(Exception):
    pass


def check(condition, message):
    if not condition:
        raise Failure(message)


# --- GIMP helpers -----------------------------------------------------------

def pdb():
    return Gimp.get_pdb()


def last_error():
    try:
        return pdb().get_last_error()
    except Exception:  # noqa: BLE001 - only used to decorate a failure message
        return "(no error message)"


def rect(width, height):
    return Gegl.Rectangle.new(0, 0, width, height)


def colormap_bytes(image):
    result = image.get_palette().get_colormap(Babl.format(RGB_U8))
    data = result[0] if isinstance(result, tuple) else result
    return bytes(data)


def new_image(width, height, base, layer_type, pixels, buffer_format=None,
              palette=None):
    """Creates a one-layer image. For indexed images pixels holds indices
    (and alpha) in the layer's own format."""
    image = Gimp.Image.new(width, height, base)
    if palette is not None:
        image.get_palette().set_colormap(Babl.format(RGB_U8), bytes(palette))
    layer = Gimp.Layer.new(image, "Background", width, height, layer_type,
                           100.0, Gimp.LayerMode.NORMAL)
    image.insert_layer(layer, None, 0)
    fmt = buffer_format or Babl.get_name(layer.get_format())
    buf = layer.get_buffer()
    buf.set(rect(width, height), fmt, bytes(pixels))
    buf.flush()
    layer.update(0, 0, width, height)
    return image


def only_layer(image):
    layers = image.get_layers()
    check(len(layers) == 1, "expected 1 layer, found %d" % len(layers))
    return layers[0]


def read_pixels(image, fmt=None):
    layer = only_layer(image)
    w, h = layer.get_width(), layer.get_height()
    if fmt is None:
        fmt = Babl.get_name(layer.get_format())
    data = layer.get_buffer().get(rect(w, h), 1.0, fmt,
                                  Gegl.AbyssPolicy.CLAMP)
    return bytes(data)


def set_comment(image, text):
    # Gimp.Parasite.new() takes the data as signed bytes.
    data = [b - 256 if b > 127 else b for b in text.encode("utf-8") + b"\0"]
    image.attach_parasite(Gimp.Parasite.new("gimp-comment",
                                            Gimp.PARASITE_PERSISTENT, data))


def get_parasite(image, name):
    parasite = image.get_parasite(name)
    if parasite is None:
        return None
    return bytes(b & 0xFF for b in parasite.get_data())


def get_comment(image):
    data = get_parasite(image, "gimp-comment")
    if data is None:
        return None
    return data.rstrip(b"\0").decode("utf-8")


def export_image(image, path, **options):
    proc = pdb().lookup_procedure("file-ilbm-export")
    check(proc is not None, "file-ilbm-export is not registered")
    config = proc.create_config()
    config.set_property("run-mode", Gimp.RunMode.NONINTERACTIVE)
    config.set_property("image", image)
    config.set_property("file", Gio.File.new_for_path(path))
    config.set_property("include-comment", options.pop("include_comment", False))
    for key, value in options.items():
        config.set_property(key.replace("_", "-"), value)
    result = proc.run(config)
    status = result.index(0)
    check(status == Gimp.PDBStatusType.SUCCESS,
          "export failed (%s): %s" % (status, last_error()))


def run_load(proc_name, path):
    proc = pdb().lookup_procedure(proc_name)
    check(proc is not None, "%s is not registered" % proc_name)
    config = proc.create_config()
    config.set_property("run-mode", Gimp.RunMode.NONINTERACTIVE)
    config.set_property("file", Gio.File.new_for_path(path))
    result = proc.run(config)
    status = result.index(0)
    check(status == Gimp.PDBStatusType.SUCCESS,
          "%s failed (%s): %s" % (proc_name, status, last_error()))
    return result.index(1)


def load_image(path):
    return run_load("file-ilbm-load", path)


# --- IFF file inspection ----------------------------------------------------

def iff_chunks(path):
    """Returns the FORM type and {chunk id: data} of the top-level FORM."""
    with open(path, "rb") as f:
        data = f.read()
    check(data[:4] == b"FORM", "file does not start with FORM")
    form_type = data[8:12]
    chunks = {}
    pos = 12
    end = min(len(data), 8 + struct.unpack(">I", data[4:8])[0])
    while pos + 8 <= end:
        cid = data[pos:pos + 4]
        size = struct.unpack(">I", data[pos + 4:pos + 8])[0]
        chunks.setdefault(cid, data[pos + 8:pos + 8 + size])
        pos += 8 + size + (size & 1)
    return form_type, chunks


def bmhd(chunks):
    check(b"BMHD" in chunks, "no BMHD chunk")
    (w, h, _x, _y, planes, masking, compression, _pad, transparent,
     xa, ya, _pw, _ph) = struct.unpack(">HHhhBBBBHBBhh", chunks[b"BMHD"][:20])
    return {"width": w, "height": h, "planes": planes, "masking": masking,
            "compression": compression, "transparent": transparent,
            "x_aspect": xa, "y_aspect": ya}


# --- Test images ------------------------------------------------------------

def make_palette(n, rng):
    """n random colors, distinct, not all with a zero low nibble."""
    seen = set()
    palette = []
    while len(palette) < 3 * n:
        color = (rng.randrange(256), rng.randrange(256), rng.randrange(256))
        if color not in seen:
            seen.add(color)
            palette.extend(color)
    palette[0] |= 1
    return palette


def ehb_palette(rng):
    """32 colors followed by the same colors at half brightness."""
    lower = make_palette(32, rng)
    return lower + [c >> 1 for c in lower]


def indexed_pixels(width, height, n_colors, rng, alpha=None, avoid=None):
    out = bytearray()
    choices = [i for i in range(n_colors) if i != avoid]
    for i in range(width * height):
        # Every color appears at least once where the image is large enough.
        index = choices[i % len(choices)] if i < len(choices) else rng.choice(choices)
        out.append(index)
        if alpha is not None:
            out.append(alpha(rng))
    return out


def rgb_pixels(width, height, rng, alpha=None, smooth=False):
    out = bytearray()
    for y in range(height):
        for x in range(width):
            if smooth:
                out.extend((x * 255 // max(1, width - 1),
                            y * 255 // max(1, height - 1), 100))
            else:
                out.extend((rng.randrange(256), rng.randrange(256),
                            rng.randrange(256)))
            if alpha is not None:
                out.append(alpha(rng))
    return out


def random_alpha(rng):
    return rng.choice((0, 0, 60, 127, 128, 200, 255, 255, 255))


# --- Comparison -------------------------------------------------------------

def threshold_byte(value):
    return int(math.floor(value * 255.0 + 0.5))


def compare_rgba(expected, actual, width, height, has_alpha, threshold,
                 tolerance, mean_tolerance=None):
    """expected and actual are R'G'B'A u8. Alpha in expected is thresholded;
    colors are compared only for opaque pixels."""
    check(len(actual) == width * height * 4, "pixel buffer size differs")
    total = 0
    count = 0
    worst = 0
    for i in range(width * height):
        e = expected[i * 4:i * 4 + 4]
        a = actual[i * 4:i * 4 + 4]
        exp_alpha = (255 if e[3] >= threshold else 0) if has_alpha else 255
        if a[3] != exp_alpha:
            raise Failure("pixel %d,%d: alpha %d, expected %d"
                          % (i % width, i // width, a[3], exp_alpha))
        if exp_alpha == 0:
            continue
        for c in range(3):
            diff = abs(e[c] - a[c])
            worst = max(worst, diff)
            total += diff
            count += 1
            if mean_tolerance is None and diff > tolerance:
                raise Failure("pixel %d,%d: color %s, expected %s"
                              % (i % width, i // width, tuple(a[:3]),
                                 tuple(e[:3])))
    if mean_tolerance is not None and count:
        mean = total / count
        if mean > mean_tolerance or worst > tolerance:
            raise Failure("color error mean %.2f (limit %.2f), max %d (limit %d)"
                          % (mean, mean_tolerance, worst, tolerance))


# --- Cases --------------------------------------------------------------------

class Case:
    def __init__(self, name, width, height, kind, *, colors=0, palette=None,
                 alpha=None, fmt="auto", transparency="mask",
                 transparent_index=0, threshold=0.5, tolerance=0,
                 mean_tolerance=None, planes=None, form=b"ILBM",
                 base=None, comment=None, resolution=None, smooth=False,
                 ehb=True, avoid_index=None):
        self.name = name
        self.width = width
        self.height = height
        self.kind = kind
        self.colors = colors
        self.palette = palette
        self.alpha = alpha
        self.fmt = fmt
        self.transparency = transparency
        self.transparent_index = transparent_index
        self.threshold = threshold
        self.tolerance = tolerance
        self.mean_tolerance = mean_tolerance
        self.planes = planes
        self.form = form
        self.base = base
        self.comment = comment
        self.resolution = resolution
        self.smooth = smooth
        self.ehb = ehb
        self.avoid_index = avoid_index


def build_source(case, rng):
    w, h = case.width, case.height
    if case.kind == "indexed":
        palette = case.palette if case.palette is not None else make_palette(case.colors, rng)
        pixels = indexed_pixels(w, h, len(palette) // 3, rng, case.alpha,
                                case.avoid_index)
        layer_type = (Gimp.ImageType.INDEXEDA_IMAGE if case.alpha
                      else Gimp.ImageType.INDEXED_IMAGE)
        return new_image(w, h, Gimp.ImageBaseType.INDEXED, layer_type, pixels,
                         palette=palette)
    if case.kind == "gray":
        palette = case.palette
        out = bytearray()
        for i in range(w * h):
            out.append(palette[i % len(palette)] if i < len(palette)
                       else rng.choice(palette))
            if case.alpha:
                out.append(case.alpha(rng))
        layer_type = (Gimp.ImageType.GRAYA_IMAGE if case.alpha
                      else Gimp.ImageType.GRAY_IMAGE)
        return new_image(w, h, Gimp.ImageBaseType.GRAY, layer_type, out,
                         "Y'A u8" if case.alpha else "Y' u8")
    pixels = rgb_pixels(w, h, rng, case.alpha, case.smooth)
    layer_type = Gimp.ImageType.RGBA_IMAGE if case.alpha else Gimp.ImageType.RGB_IMAGE
    return new_image(w, h, Gimp.ImageBaseType.RGB, layer_type, pixels,
                     RGBA_U8 if case.alpha else RGB_U8)


def run_case(case, compress, rng):
    source = build_source(case, rng)
    loaded = None
    try:
        if case.comment is not None:
            set_comment(source, case.comment)
        if case.resolution is not None:
            source.set_resolution(*case.resolution)
        src_palette = (colormap_bytes(source)
                       if case.kind == "indexed" else None)
        src_indices = read_pixels(source) if case.kind == "indexed" else None
        expected = read_pixels(source, RGBA_U8)

        path = os.path.join(OUT_DIR, "%s-%s.iff"
                            % (case.name, "rle" if compress else "raw"))
        export_image(source, path, format=case.fmt, compression=compress,
                     ehb=case.ehb, transparency=case.transparency,
                     alpha_threshold=case.threshold,
                     transparent_index=case.transparent_index,
                     include_comment=case.comment is not None)

        form_type, chunks = iff_chunks(path)
        check(form_type == case.form, "FORM type %r, expected %r"
              % (form_type, case.form))
        header = bmhd(chunks)
        check((header["width"], header["height"]) == (case.width, case.height),
              "BMHD size %dx%d" % (header["width"], header["height"]))
        if case.planes is not None:
            check(header["planes"] == case.planes, "BMHD has %d planes, expected %d"
                  % (header["planes"], case.planes))
        if case.form in (b"ILBM", b"PBM "):
            check(header["compression"] == (1 if compress else 0),
                  "BMHD compression %d" % header["compression"])

        loaded = load_image(path)
        check((loaded.get_width(), loaded.get_height()) == (case.width, case.height),
              "loaded size %dx%d" % (loaded.get_width(), loaded.get_height()))
        check(loaded.get_base_type() == case.base, "base type %s, expected %s"
              % (loaded.get_base_type(), case.base))

        has_alpha = bool(case.alpha) and case.transparency != "none"
        check(only_layer(loaded).has_alpha() == has_alpha,
              "loaded alpha %s, expected %s" % (only_layer(loaded).has_alpha(), has_alpha))

        threshold = threshold_byte(case.threshold)
        actual = read_pixels(loaded, RGBA_U8)
        compare_rgba(expected, actual, case.width, case.height, has_alpha,
                     threshold, case.tolerance, case.mean_tolerance)

        # Lossless indexed formats keep palette and indices.
        if case.kind == "indexed" and case.fmt in ("auto", "pbm"):
            check(colormap_bytes(loaded) == src_palette,
                  "palette differs: %d colors loaded, %d exported"
                  % (len(colormap_bytes(loaded)) // 3, len(src_palette) // 3))
            indices = read_pixels(loaded)
            step = 2 if case.alpha else 1
            out_step = 2 if has_alpha else 1
            for i in range(case.width * case.height):
                if has_alpha and indices[i * out_step + 1] == 0:
                    continue
                if indices[i * out_step] != src_indices[i * step]:
                    raise Failure("pixel %d: index %d, expected %d"
                                  % (i, indices[i * out_step], src_indices[i * step]))

        if case.kind == "gray":
            levels = sorted(set(case.palette))
            expect = bytes(v for level in levels for v in (level, level, level))
            check(colormap_bytes(loaded) == expect,
                  "gray palette differs: %s" % list(colormap_bytes(loaded)))

        if case.comment is not None:
            check(get_comment(loaded) == case.comment,
                  "comment %r, expected %r" % (get_comment(loaded), case.comment))

        if case.resolution is not None:
            _, xres, yres = loaded.get_resolution()
            want = tuple(round(r) for r in case.resolution)
            check((round(xres), round(yres)) == want,
                  "resolution %.2fx%.2f, expected %dx%d" % (xres, yres, *want))
            xa, ya = header["x_aspect"], header["y_aspect"]
            check(xa * case.resolution[0] == ya * case.resolution[1] or
                  abs(xa / ya - case.resolution[1] / case.resolution[0]) < 0.01,
                  "aspect %d:%d for resolution %s" % (xa, ya, case.resolution))

        return path
    finally:
        source.delete()
        if loaded is not None:
            loaded.delete()


def cases():
    idx = Gimp.ImageBaseType.INDEXED
    rgb = Gimp.ImageBaseType.RGB
    rng = random.Random(1)
    gray_levels = [0, 17, 64, 99, 128, 200, 255]
    return [
        Case("indexed-2", 17, 5, "indexed", colors=2, planes=1, base=idx),
        Case("indexed-16", 33, 9, "indexed", colors=16, planes=4, base=idx,
             comment="Amiga ILBM \u00e4\u00f6\u00fc", resolution=(72.0, 72.0)),
        Case("indexed-32", 1, 31, "indexed", colors=32, planes=5, base=idx),
        Case("indexed-256", 64, 40, "indexed", colors=256, planes=8, base=idx,
             resolution=(100.0, 50.0)),
        Case("indexed-ehb", 40, 20, "indexed", palette=ehb_palette(rng),
             planes=6, base=idx),
        Case("indexed-64-no-ehb", 40, 20, "indexed", palette=ehb_palette(rng),
             planes=6, base=idx, ehb=False),
        Case("indexed-12bit-palette", 15, 3, "indexed",
             palette=[0x00, 0x00, 0x00, 0x80, 0x40, 0x20, 0xF0, 0xF0, 0xF0],
             planes=2, base=idx),
        Case("indexed-alpha-mask", 31, 7, "indexed", colors=16, planes=4,
             base=idx, alpha=random_alpha),
        Case("indexed-alpha-color", 31, 7, "indexed", colors=16, planes=4,
             base=idx, alpha=random_alpha, transparency="color",
             transparent_index=15, avoid_index=15, threshold=0.3),
        Case("indexed-alpha-none", 19, 7, "indexed", colors=8, planes=3,
             base=idx, alpha=random_alpha, transparency="none"),
        Case("indexed-pbm", 23, 11, "indexed", colors=200, planes=8, base=idx,
             fmt="pbm", form=b"PBM "),
        Case("indexed-alpha-pbm", 23, 11, "indexed", colors=16, planes=8,
             base=idx, fmt="pbm", form=b"PBM ", alpha=random_alpha,
             transparent_index=15, avoid_index=15),
        Case("rgb", 45, 13, "rgb", planes=24, base=rgb,
             comment="24-bit", resolution=(300.0, 300.0)),
        Case("rgba", 21, 13, "rgb", planes=24, base=rgb, alpha=random_alpha),
        Case("gray", 29, 9, "gray", palette=gray_levels, planes=3, base=idx),
        Case("gray-alpha", 29, 9, "gray", palette=gray_levels, planes=3,
             base=idx, alpha=random_alpha),
        Case("gray-12bit-levels", 9, 9, "gray", palette=[0, 0x80, 0xF0],
             planes=2, base=idx),
        Case("rgbn", 37, 11, "rgb", form=b"RGBN", fmt="rgbn", planes=13,
             base=rgb, tolerance=8),
        Case("rgbn-alpha", 37, 11, "rgb", form=b"RGBN", fmt="rgbn", planes=13,
             base=rgb, tolerance=8, alpha=random_alpha),
        Case("rgbn-indexed", 37, 11, "indexed", colors=16, form=b"RGBN",
             fmt="rgbn", planes=13, base=rgb, tolerance=8),
        Case("rgb8", 37, 11, "rgb", form=b"RGB8", fmt="rgb8", planes=25,
             base=rgb),
        Case("rgb8-alpha", 37, 11, "rgb", form=b"RGB8", fmt="rgb8", planes=25,
             base=rgb, alpha=random_alpha),
        Case("ham6", 63, 17, "rgb", fmt="ham6", planes=6, base=rgb,
             smooth=True, tolerance=96, mean_tolerance=12.0),
        Case("ham8", 63, 17, "rgb", fmt="ham8", planes=8, base=rgb,
             smooth=True, tolerance=48, mean_tolerance=4.0),
        Case("ham8-alpha", 63, 17, "rgb", fmt="ham8", planes=8, base=rgb,
             smooth=True, tolerance=48, mean_tolerance=4.0,
             alpha=random_alpha),
        Case("ham6-indexed", 63, 17, "indexed", colors=8, fmt="ham6",
             planes=6, base=rgb, tolerance=96, mean_tolerance=12.0),
    ]


def run_rgb_pbm(compress, rng):
    """An RGB image exported as PBM: GIMP must convert it to indexed first."""
    w, h = 13, 5
    colors = [(10, 20, 30), (200, 100, 50), (255, 255, 255), (1, 2, 3)]
    pixels = bytearray()
    for i in range(w * h):
        pixels.extend(colors[i % 4] if i < 4 else rng.choice(colors))
    source = new_image(w, h, Gimp.ImageBaseType.RGB, Gimp.ImageType.RGB_IMAGE,
                       pixels, RGB_U8)
    loaded = None
    try:
        expected = read_pixels(source, RGBA_U8)
        path = os.path.join(OUT_DIR, "rgb-as-pbm-%s.iff"
                            % ("rle" if compress else "raw"))
        export_image(source, path, format="pbm", compression=compress)
        form_type, _chunks = iff_chunks(path)
        check(form_type == b"PBM ", "FORM type %r" % form_type)
        check(source.get_base_type() == Gimp.ImageBaseType.RGB,
              "export changed the source image")
        loaded = load_image(path)
        check(loaded.get_base_type() == Gimp.ImageBaseType.INDEXED,
              "PBM did not load as indexed")
        compare_rgba(expected, read_pixels(loaded, RGBA_U8), w, h, False, 128, 0)
    finally:
        source.delete()
        if loaded is not None:
            loaded.delete()


def check_registration():
    for name in ("file-ilbm-load", "file-ilbm-load-thumb", "file-ilbm-export"):
        check(pdb().procedure_exists(name), "%s is not registered" % name)


def check_generic_load(path):
    """gimp-file-load must pick file-ilbm-load for a .iff file. Only this
    loader attaches the ilbm-camg parasite."""
    image = Gimp.file_load(Gimp.RunMode.NONINTERACTIVE, Gio.File.new_for_path(path))
    check(image is not None, "gimp-file-load failed: %s" % last_error())
    try:
        check(get_parasite(image, "ilbm-camg") is not None,
              "gimp-file-load did not use file-ilbm-load (no ilbm-camg parasite)")
    finally:
        image.delete()


def check_thumbnail(path, width, height):
    proc = pdb().lookup_procedure("file-ilbm-load-thumb")
    check(proc is not None, "file-ilbm-load-thumb is not registered")
    config = proc.create_config()
    config.set_property("file", Gio.File.new_for_path(path))
    config.set_property("thumb-size", 128)
    result = proc.run(config)
    check(result.index(0) == Gimp.PDBStatusType.SUCCESS,
          "thumbnail load failed: %s" % last_error())
    image = result.index(1)
    try:
        check((result.index(2), result.index(3)) == (width, height),
              "thumbnail reports %dx%d" % (result.index(2), result.index(3)))
    finally:
        image.delete()


def check_ehb_file(path):
    _form, chunks = iff_chunks(path)
    check(b"CAMG" in chunks, "EHB file has no CAMG chunk")
    camg = struct.unpack(">I", chunks[b"CAMG"][:4])[0]
    check(camg & 0x80, "CAMG 0x%08x lacks the EHB bit" % camg)
    check(len(chunks.get(b"CMAP", b"")) == 32 * 3,
          "EHB CMAP has %d entries" % (len(chunks.get(b"CMAP", b"")) // 3))


def main():
    if RESULT_FILE and os.path.exists(RESULT_FILE):
        os.remove(RESULT_FILE)

    failures = 0
    rng = random.Random(1998)

    def step(name, func, *args):
        nonlocal failures
        try:
            result = func(*args)
            report("PASS %s" % name)
            return result
        except Exception as e:  # noqa: BLE001 - every failure is reported
            failures += 1
            report("FAIL %s: %s" % (name, e))
            if not isinstance(e, Failure):
                for line in traceback.format_exc().splitlines():
                    report("    " + line)
            return None

    step("registration", check_registration)
    if failures:
        report("GIMPILBM-ROUNDTRIP: %d FAILED" % failures)
        return

    paths = {}
    for compress in (True, False):
        step("rgb-as-pbm compression=%s" % compress, run_rgb_pbm, compress, rng)
    for case in cases():
        for compress in (True, False):
            path = step("%s compression=%s" % (case.name, compress),
                        run_case, case, compress, rng)
            if path:
                paths[(case.name, compress)] = path

    ehb = paths.get(("indexed-ehb", True))
    if ehb:
        step("indexed-ehb file has 32 CMAP entries and the EHB bit",
             check_ehb_file, ehb)
    no_ehb = paths.get(("indexed-64-no-ehb", True))
    if no_ehb:
        step("indexed-64-no-ehb file has 64 CMAP entries",
             lambda p: check(len(iff_chunks(p)[1].get(b"CMAP", b"")) == 64 * 3,
                             "CMAP is not 64 entries"), no_ehb)

    sample = paths.get(("indexed-16", True))
    if sample:
        step("gimp-file-load uses file-ilbm-load", check_generic_load, sample)
        step("file-ilbm-load-thumb", check_thumbnail, sample, 33, 9)
    else:
        failures += 1
        report("FAIL generic load: no indexed-16 file to load")

    if failures:
        report("GIMPILBM-ROUNDTRIP: %d FAILED" % failures)
    else:
        report(SENTINEL)


main()
