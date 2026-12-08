#!/usr/bin/env python3
#
# IFF chunk lister for debugging the IFF-ILBM GIMP plug-in.
#
# Prints the chunk tree of IFF files, decodes BMHD, CAMG, CMAP, DPI and text
# chunks, and checks that ILBM and PBM bodies hold the amount of data the
# BMHD describes. With -v every ByteRun1 run is listed.
#
# Created in April 2016, by Emil Brink <emil@obsession.se>.
# Ported to Python 3 in 2026.
#
# This program is free software; you can redistribute it and/or modify it
# under the terms of the GNU General Public License version 2 as published by
# the Free Software Foundation. See the file COPYING.

import argparse
import struct
import sys

CONTAINERS = (b"FORM", b"LIST", b"CAT ", b"PROP")
TEXT_CHUNKS = (b"ANNO", b"AUTH", b"NAME", b"(c) ", b"TEXT")
BMHD_FIELDS = ("Width", "Height", "X", "Y", "Depth", "Masking", "Compression",
               None, "TransparentColor", "XAspect", "YAspect",
               "PageWidth", "PageHeight")
CAMG_FLAGS = ((0x0004, "LACE"), (0x0080, "EHB"), (0x0800, "HAM"),
              (0x8000, "HIRES"), (0x0020, "SUPERHIRES"))


class IffError(Exception):
    pass


def chunk_id(raw):
    return raw.decode("latin-1")


def iter_chunks(data, start, end):
    """Yields (id, offset of data, size) for the chunks in data[start:end]."""
    pos = start
    while pos < end:
        if end - pos < 8:
            raise IffError("%u stray bytes at offset %u" % (end - pos, pos))
        cid, size = struct.unpack_from(">4sL", data, pos)
        if size > end - pos - 8:
            raise IffError("chunk '%s' at offset %u claims %u bytes, only %u left"
                           % (chunk_id(cid), pos, size, end - pos - 8))
        yield cid, pos + 8, size
        # Chunks are padded to an even length.
        pos += 8 + size + (size & 1)


class IffAnalyzer:
    def __init__(self, verbose):
        self.verbose = verbose
        self.problems = 0

    def report(self, depth, text):
        print("  " * depth + text)

    def problem(self, depth, text):
        self.problems += 1
        self.report(depth, "**" + text)

    def analyze_file(self, filename):
        with open(filename, "rb") as f:
            data = f.read()
        print("%s: %u bytes" % (filename, len(data)))
        self.problems = 0
        try:
            if len(data) < 12:
                raise IffError("file too short for an IFF header")
            if data[:4] not in CONTAINERS[:3]:
                raise IffError("not an IFF file, starts with %r" % data[:4])
            chunks = list(iter_chunks(data, 0, len(data)))
            self.walk(data, chunks, 0, {})
        except IffError as e:
            self.problem(0, str(e))
        return self.problems == 0

    def walk(self, data, chunks, depth, props):
        for cid, offset, size in chunks:
            if cid in CONTAINERS:
                if size < 4:
                    self.problem(depth, "%s of %u bytes has no type" % (chunk_id(cid), size))
                    continue
                ftype = data[offset:offset + 4]
                self.report(depth, "%s %s %u" % (chunk_id(cid), chunk_id(ftype), size))
                inner = list(iter_chunks(data, offset + 4, offset + size))
                # Properties seen so far apply to nested FORMs (ANIM frames, PROP).
                self.walk(data, inner, depth + 1, dict(props, form=ftype))
            else:
                self.report(depth, "%s %u" % (chunk_id(cid), size))
                self.chunk(data[offset:offset + size], cid, depth + 1, props)

    def chunk(self, body, cid, depth, props):
        if cid in TEXT_CHUNKS:
            text = body.rstrip(b"\0").decode("latin-1")
            self.report(depth, "Text: %r" % text)
        elif cid == b"BMHD":
            if len(body) < 20:
                self.problem(depth, "BMHD has %u bytes, needs 20" % len(body))
                return
            values = struct.unpack(">HHhhBBBBHBBhh", body[:20])
            bmhd = {}
            for name, value in zip(BMHD_FIELDS, values):
                if name is not None:
                    bmhd[name] = value
                    self.report(depth, "%-16s: %s" % (name, value))
            props["bmhd"] = bmhd
        elif cid == b"CAMG":
            if len(body) < 4:
                self.problem(depth, "CAMG has %u bytes, needs 4" % len(body))
                return
            camg = struct.unpack(">L", body[:4])[0]
            names = [n for bit, n in CAMG_FLAGS if camg & bit]
            self.report(depth, "View modes: 0x%08x %s" % (camg, " ".join(names)))
        elif cid == b"CMAP":
            self.report(depth, "%u colors" % (len(body) // 3))
            if len(body) % 3:
                self.problem(depth, "CMAP size %u is not a multiple of 3" % len(body))
        elif cid == b"DPI ":
            if len(body) >= 4:
                self.report(depth, "DPI: %u x %u" % struct.unpack(">HH", body[:4]))
        elif cid == b"BODY":
            self.analyze_body(body, props, depth)

    def analyze_body(self, body, props, depth):
        bmhd = props.get("bmhd")
        form = props.get("form")
        if bmhd is None:
            self.problem(depth, "BODY without a preceding BMHD")
            return
        if form == b"ILBM":
            planes = bmhd["Depth"] + (1 if bmhd["Masking"] == 1 else 0)
            row_bytes = 2 * ((bmhd["Width"] + 15) // 16)
        elif form == b"PBM ":
            planes = 1
            row_bytes = bmhd["Width"] + (bmhd["Width"] & 1)
        else:
            self.report(depth, "Body of FORM %s not analyzed" % chunk_id(form or b"????"))
            return
        compression = bmhd["Compression"]
        if compression not in (0, 1):
            self.report(depth, "Compression %u not analyzed" % compression)
            return

        expected = bmhd["Height"] * planes * row_bytes
        if compression == 0:
            self.report(depth, "Uncompressed: %u bytes needed, %u present"
                        % (expected, len(body)))
            if len(body) < expected:
                self.problem(depth, "BODY is %u bytes short" % (expected - len(body)))
            elif len(body) > expected:
                self.report(depth, "%u extra bytes" % (len(body) - expected))
            return

        i = 0
        for y in range(bmhd["Height"]):
            for plane in range(planes):
                filled = 0
                while filled < row_bytes:
                    if i >= len(body):
                        self.problem(depth, "BODY ends in row %u, plane %u" % (y, plane))
                        return
                    n = body[i]
                    if n > 127:
                        n -= 256
                    at = i
                    i += 1
                    if n >= 0:
                        count = n + 1
                        if i + count > len(body):
                            self.problem(depth, "literal run at %u reads past the end" % at)
                            return
                        i += count
                        what = "copy(%d)" % count
                    elif n != -128:
                        count = 1 - n
                        if i >= len(body):
                            self.problem(depth, "repeat run at %u has no data byte" % at)
                            return
                        what = "repeat(0x%02x, %d)" % (body[i], count)
                        i += 1
                    else:
                        count = 0
                        what = "no-op"
                    if self.verbose:
                        self.report(depth, "%u (row %u, plane %u, x %u): %d -> %s"
                                    % (at, y, plane, filled, n, what))
                    filled += count
                if filled > row_bytes:
                    self.problem(depth, "row %u, plane %u: run overflows the row by %u bytes"
                                 % (y, plane, filled - row_bytes))
        self.report(depth, "ByteRun1: consumed %u of %u bytes" % (i, len(body)))
        if i < len(body):
            extra = body[i:]
            self.report(depth, "%u extra bytes: %s" % (len(extra),
                        " ".join("%02x" % b for b in extra[:32])
                        + (" ..." if len(extra) > 32 else "")))


def main():
    parser = argparse.ArgumentParser(description="List the chunks of IFF files.")
    parser.add_argument("-v", "--verbose", action="store_true",
                        help="list every ByteRun1 run")
    parser.add_argument("files", nargs="+", metavar="FILE")
    args = parser.parse_args()

    analyzer = IffAnalyzer(args.verbose)
    ok = True
    for filename in args.files:
        try:
            ok = analyzer.analyze_file(filename) and ok
        except OSError as e:
            print("%s: %s" % (filename, e.strerror), file=sys.stderr)
            ok = False
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
