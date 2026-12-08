/*
 * Unit tests for ilbm_decode(). Test files are built in memory.
 *
 * Usage: test-decode [SEED-DIR]
 * With SEED-DIR (an existing directory), every test file is also written
 * there, as a seed corpus for fuzz-ilbm.
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 as published by
 * the Free Software Foundation. See the file COPYING.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ilbm-private.h"

static int         failures;
static const char *seed_dir;
static unsigned    seed_count;
static char        last_error[256];

#define CHECK(cond) \
  check_ ((cond) != 0, __FILE__, __LINE__, #cond)
#define CHECK_BYTES(actual, expected, n) \
  check_bytes_ ((actual), (expected), (n), __FILE__, __LINE__, #actual)

static void
check_ (int         ok,
        const char *file,
        int         line,
        const char *text)
{
  if (! ok)
    {
      fprintf (stderr, "%s:%d: check failed: %s\n", file, line, text);
      failures++;
    }
}

static void
check_bytes_ (const uint8_t *actual,
              const uint8_t *expected,
              size_t         n,
              const char    *file,
              int            line,
              const char    *text)
{
  if (! actual)
    {
      fprintf (stderr, "%s:%d: check failed: %s is NULL\n", file, line, text);
      failures++;
      return;
    }
  for (size_t i = 0; i < n; i++)
    {
      if (actual[i] != expected[i])
        {
          fprintf (stderr, "%s:%d: check failed: %s[%zu] is 0x%02X, expected 0x%02X\n",
                   file, line, text, i, actual[i], expected[i]);
          failures++;
          return;
        }
    }
}

/**** Building files ****/

typedef struct
{
  uint8_t *data;
  size_t   size;
  size_t   capacity;
} Buf;

static void *
xmalloc (size_t n)
{
  void *p = calloc (n ? n : 1, 1);

  if (! p)
    {
      fprintf (stderr, "out of memory\n");
      exit (2);
    }
  return p;
}

static void
buf_put (Buf        *b,
         const void *data,
         size_t      n)
{
  if (b->size + n > b->capacity)
    {
      size_t   capacity = b->capacity ? b->capacity : 256;
      uint8_t *p;

      while (capacity < b->size + n)
        capacity *= 2;
      p = realloc (b->data, capacity);
      if (! p)
        {
          fprintf (stderr, "out of memory\n");
          exit (2);
        }
      b->data     = p;
      b->capacity = capacity;
    }
  if (n > 0)
    memcpy (b->data + b->size, data, n);
  b->size += n;
}

static void
buf_free (Buf *b)
{
  free (b->data);
  memset (b, 0, sizeof *b);
}

static void
buf_u8 (Buf      *b,
        unsigned  v)
{
  uint8_t c = (uint8_t) v;

  buf_put (b, &c, 1);
}

static void
buf_be16 (Buf      *b,
          unsigned  v)
{
  buf_u8 (b, v >> 8);
  buf_u8 (b, v);
}

static void
buf_be32 (Buf      *b,
          uint32_t  v)
{
  buf_be16 (b, v >> 16);
  buf_be16 (b, v & 0xFFFF);
}

static void
write_be32 (uint8_t  *p,
            uint32_t  v)
{
  p[0] = (uint8_t) (v >> 24);
  p[1] = (uint8_t) (v >> 16);
  p[2] = (uint8_t) (v >> 8);
  p[3] = (uint8_t) v;
}

/* Starts a chunk; returns its offset for chunk_end(). */
static size_t
chunk_begin (Buf      *b,
             uint32_t  id)
{
  size_t start = b->size;

  buf_be32 (b, id);
  buf_be32 (b, 0);
  return start;
}

static void
chunk_end (Buf    *b,
           size_t  start)
{
  size_t len = b->size - start - 8;

  write_be32 (b->data + start + 4, (uint32_t) len);
  if (len & 1)
    buf_u8 (b, 0);
}

static void
chunk (Buf        *b,
       uint32_t    id,
       const void *data,
       size_t      n)
{
  size_t start = chunk_begin (b, id);

  buf_put (b, data, n);
  chunk_end (b, start);
}

/* FORM, CAT or LIST header with its type; close with chunk_end(). */
static size_t
group_begin (Buf      *b,
             uint32_t  id,
             uint32_t  type)
{
  size_t start = chunk_begin (b, id);

  buf_be32 (b, type);
  return start;
}

typedef struct
{
  uint32_t       form_type;
  unsigned       width;
  unsigned       height;
  unsigned       planes;
  unsigned       masking;
  unsigned       compression;
  unsigned       transparent;
  unsigned       flags;       /* BMHD flags byte. */
  unsigned       x_aspect;
  unsigned       y_aspect;
  const uint8_t *cmap;        /* NULL: no CMAP chunk. */
  size_t         cmap_bytes;
  int            has_camg;
  uint32_t       camg;
  const uint8_t *extra;       /* Complete chunks inserted after CAMG. */
  size_t         extra_size;
  const uint8_t *body;        /* NULL: no BODY/ABIT chunk. */
  size_t         body_size;
  int            no_bmhd;
} Spec;

static Spec
spec_init (uint32_t form_type,
           unsigned width,
           unsigned height,
           unsigned planes)
{
  Spec s;

  memset (&s, 0, sizeof s);
  s.form_type = form_type;
  s.width     = width;
  s.height    = height;
  s.planes    = planes;
  s.x_aspect  = 10;
  s.y_aspect  = 11;
  return s;
}

static void
build_form (Buf        *b,
            const Spec *s)
{
  size_t form = group_begin (b, ILBM_ID_FORM, s->form_type);

  if (! s->no_bmhd)
    {
      size_t bmhd = chunk_begin (b, ILBM_ID_BMHD);

      buf_be16 (b, s->width);
      buf_be16 (b, s->height);
      buf_be16 (b, 0);
      buf_be16 (b, 0);
      buf_u8 (b, s->planes);
      buf_u8 (b, s->masking);
      buf_u8 (b, s->compression);
      buf_u8 (b, s->flags);
      buf_be16 (b, s->transparent);
      buf_u8 (b, s->x_aspect);
      buf_u8 (b, s->y_aspect);
      buf_be16 (b, s->width);
      buf_be16 (b, s->height);
      chunk_end (b, bmhd);
    }
  if (s->cmap)
    chunk (b, ILBM_ID_CMAP, s->cmap, s->cmap_bytes);
  if (s->has_camg)
    {
      uint8_t v[4];

      write_be32 (v, s->camg);
      chunk (b, ILBM_ID_CAMG, v, 4);
    }
  if (s->extra)
    buf_put (b, s->extra, s->extra_size);
  if (s->body)
    chunk (b, s->form_type == ILBM_ID_ACBM ? ILBM_ID_ABIT : ILBM_ID_BODY,
           s->body, s->body_size);
  chunk_end (b, form);
}

/* Interleaved ILBM rows (acbm = 0) or ACBM plane after plane (acbm = 1).
 * mask: NULL, or one 0/1 value per pixel, stored after the planes. */
static uint8_t *
pack_planar (const uint32_t *values,
             const uint8_t  *mask,
             unsigned        width,
             unsigned        height,
             unsigned        planes,
             int             acbm,
             size_t         *size)
{
  const size_t   rb = ((size_t) width + 15) / 16 * 2;
  const unsigned np = planes + (mask ? 1 : 0);
  uint8_t       *out;

  *size = rb * np * height;
  out   = xmalloc (*size);
  for (unsigned y = 0; y < height; y++)
    for (unsigned x = 0; x < width; x++)
      for (unsigned k = 0; k < np; k++)
        {
          const size_t i   = (size_t) y * width + x;
          unsigned     bit = k < planes ? (values[i] >> k) & 1 : mask[i];
          size_t       off = acbm ? ((size_t) k * height + y) * rb
                                  : ((size_t) y * np + k) * rb;

          if (bit)
            out[off + x / 8] |= (uint8_t) (0x80 >> (x % 8));
        }
  return out;
}

static uint8_t *
pack_byterun1 (const uint8_t *data,
               size_t         n,
               size_t        *size)
{
  uint8_t *out = xmalloc (ilbm_byterun1_bound (n));

  *size = ilbm_byterun1_pack (out, data, n);
  return out;
}

/* A palette whose entries all have nonzero low nibbles somewhere (not 12-bit). */
static void
make_palette (uint8_t  *palette,
              unsigned  count)
{
  for (unsigned i = 0; i < count; i++)
    {
      palette[i * 3 + 0] = (uint8_t) (i * 8 + 1);
      palette[i * 3 + 1] = (uint8_t) (255 - i * 3);
      palette[i * 3 + 2] = (uint8_t) (i * 5 + 3);
    }
}

static void
dump_seed (const Buf *b)
{
  char  path[1024];
  FILE *f;

  if (! seed_dir)
    return;
  snprintf (path, sizeof path, "%s/seed-%04u.iff", seed_dir, seed_count++);
  f = fopen (path, "wb");
  if (! f)
    {
      fprintf (stderr, "cannot write %s\n", path);
      failures++;
      return;
    }
  if (fwrite (b->data, 1, b->size, f) != b->size)
    failures++;
  if (fclose (f) != 0)
    failures++;
}

static IlbmStatus
decode (const Buf *b,
        IlbmImage *image)
{
  dump_seed (b);
  last_error[0] = '\0';
  return ilbm_decode (b->data, b->size, image, last_error, sizeof last_error);
}

static IlbmStatus
decode_spec (const Spec *s,
             IlbmImage  *image)
{
  Buf        b = { 0 };
  IlbmStatus status;

  build_form (&b, s);
  status = decode (&b, image);
  buf_free (&b);
  return status;
}

#define CHECK_CLEARED(image) \
  do \
    { \
      CHECK ((image).pixels == NULL); \
      CHECK ((image).comment == NULL); \
      CHECK ((image).width == 0 && (image).height == 0); \
      CHECK ((image).warnings == 0); \
    } \
  while (0)

/**** Indexed ****/

static void
test_indexed_basic (void)
{
  static const unsigned plane_counts[] = { 1, 4, 8 };
  static const unsigned widths[]       = { 17, 33, 16 };

  for (size_t p = 0; p < sizeof plane_counts / sizeof *plane_counts; p++)
    for (size_t wi = 0; wi < sizeof widths / sizeof *widths; wi++)
      for (unsigned compression = 0; compression <= 1; compression++)
        {
          const unsigned planes = plane_counts[p];
          const unsigned w      = widths[wi];
          const unsigned h      = 3;
          const unsigned n      = 1u << planes;
          uint32_t       values[33 * 3];
          uint8_t        expected[33 * 3];
          uint8_t        palette[256 * 3];
          uint8_t       *raw;
          uint8_t       *packed = NULL;
          size_t         raw_size;
          size_t         packed_size;
          Spec           s = spec_init (ILBM_ID_ILBM, w, h, planes);
          IlbmImage      image;

          for (unsigned i = 0; i < w * h; i++)
            {
              values[i]   = (i * 7 + i / w * 3) % n;
              expected[i] = (uint8_t) values[i];
            }
          make_palette (palette, n);
          raw = pack_planar (values, NULL, w, h, planes, 0, &raw_size);

          s.cmap        = palette;
          s.cmap_bytes  = (size_t) n * 3;
          s.compression = compression;
          s.body        = raw;
          s.body_size   = raw_size;
          if (compression)
            {
              packed      = pack_byterun1 (raw, raw_size, &packed_size);
              s.body      = packed;
              s.body_size = packed_size;
            }

          CHECK (decode_spec (&s, &image) == ILBM_OK);
          CHECK (image.width == w && image.height == h);
          CHECK (image.color == ILBM_COLOR_INDEXED);
          CHECK (! image.has_alpha);
          CHECK (image.palette_size == n);
          CHECK_BYTES (image.palette, palette, (size_t) n * 3);
          CHECK_BYTES (image.pixels, expected, (size_t) w * h);
          CHECK (image.warnings == 0);
          CHECK (image.form_type == ILBM_ID_ILBM);
          CHECK (image.planes == planes);
          CHECK (image.compression == compression);
          CHECK (image.ham == 0 && image.ehb == 0);
          CHECK (image.x_aspect == 10 && image.y_aspect == 11);
          CHECK (! image.has_camg);
          ilbm_image_clear (&image);
          free (raw);
          free (packed);
        }
}

static void
test_runs_cross_rows (void)
{
  /* 1 plane, 16x2: one run of 4 bytes fills both rows. */
  static const uint8_t body[] = { 0xFD, 0xFF };
  static const uint8_t cmap[] = { 0, 0, 0, 255, 255, 255 };
  uint8_t              expected[32];
  Spec                 s = spec_init (ILBM_ID_ILBM, 16, 2, 1);
  IlbmImage            image;

  memset (expected, 1, sizeof expected);
  s.compression = 1;
  s.cmap        = cmap;
  s.cmap_bytes  = sizeof cmap;
  s.body        = body;
  s.body_size   = sizeof body;
  CHECK (decode_spec (&s, &image) == ILBM_OK);
  CHECK (image.warnings == 0);
  CHECK_BYTES (image.pixels, expected, sizeof expected);
  ilbm_image_clear (&image);
}

static void
test_mask_plane (void)
{
  const unsigned w = 17, h = 2;
  uint32_t       values[17 * 2];
  uint8_t        mask[17 * 2];
  uint8_t        expected[17 * 2 * 2];
  uint8_t        palette[16 * 3];
  size_t         size;
  uint8_t       *raw;
  Spec           s = spec_init (ILBM_ID_ILBM, w, h, 4);
  IlbmImage      image;

  make_palette (palette, 16);
  for (unsigned i = 0; i < w * h; i++)
    {
      values[i]           = (i * 5) & 15;
      mask[i]             = (i % 3) != 0;
      expected[i * 2]     = (uint8_t) values[i];
      expected[i * 2 + 1] = mask[i] ? 255 : 0;
    }
  raw = pack_planar (values, mask, w, h, 4, 0, &size);
  s.masking    = ILBM_MASKING_HAS_MASK;
  s.cmap       = palette;
  s.cmap_bytes = sizeof palette;
  s.body       = raw;
  s.body_size  = size;
  CHECK (decode_spec (&s, &image) == ILBM_OK);
  CHECK (image.color == ILBM_COLOR_INDEXED);
  CHECK (image.has_alpha);
  CHECK (ilbm_bytes_per_pixel (&image) == 2);
  CHECK (image.masking == ILBM_MASKING_HAS_MASK);
  CHECK_BYTES (image.pixels, expected, sizeof expected);
  CHECK (image.warnings == 0);
  ilbm_image_clear (&image);

  /* Same with ByteRun1. */
  {
    size_t   packed_size;
    uint8_t *packed = pack_byterun1 (raw, size, &packed_size);

    s.compression = 1;
    s.body        = packed;
    s.body_size   = packed_size;
    CHECK (decode_spec (&s, &image) == ILBM_OK);
    CHECK (image.has_alpha);
    CHECK_BYTES (image.pixels, expected, sizeof expected);
    ilbm_image_clear (&image);
    free (packed);
  }

  /* An all-opaque mask gives no alpha. */
  memset (mask, 1, sizeof mask);
  free (raw);
  raw = pack_planar (values, mask, w, h, 4, 0, &size);
  s.compression = 0;
  s.body        = raw;
  s.body_size   = size;
  CHECK (decode_spec (&s, &image) == ILBM_OK);
  CHECK (! image.has_alpha);
  for (unsigned i = 0; i < w * h; i++)
    expected[i] = (uint8_t) values[i];
  CHECK_BYTES (image.pixels, expected, (size_t) w * h);
  ilbm_image_clear (&image);
  free (raw);
}

static void
test_transparent_color (void)
{
  const unsigned w = 9, h = 2;
  uint32_t       values[9 * 2];
  uint8_t        expected[9 * 2 * 2];
  uint8_t        palette[4 * 3];
  size_t         size;
  uint8_t       *raw;
  Spec           s = spec_init (ILBM_ID_ILBM, w, h, 2);
  IlbmImage      image;

  make_palette (palette, 4);
  for (unsigned i = 0; i < w * h; i++)
    {
      values[i]           = i % 4;
      expected[i * 2]     = (uint8_t) values[i];
      expected[i * 2 + 1] = values[i] == 3 ? 0 : 255;
    }
  raw = pack_planar (values, NULL, w, h, 2, 0, &size);
  s.masking     = ILBM_MASKING_TRANSPARENT_COLOR;
  s.transparent = 3;
  s.cmap        = palette;
  s.cmap_bytes  = sizeof palette;
  s.body        = raw;
  s.body_size   = size;
  CHECK (decode_spec (&s, &image) == ILBM_OK);
  CHECK (image.has_alpha);
  CHECK (image.transparent_color == 3);
  CHECK (image.palette_size == 4);
  CHECK_BYTES (image.pixels, expected, sizeof expected);
  CHECK (image.warnings == 0);
  ilbm_image_clear (&image);

  /* No pixel uses the transparent color: no alpha. */
  for (unsigned i = 0; i < w * h; i++)
    {
      values[i]   = i % 3;
      expected[i] = (uint8_t) values[i];
    }
  free (raw);
  raw = pack_planar (values, NULL, w, h, 2, 0, &size);
  s.body      = raw;
  s.body_size = size;
  CHECK (decode_spec (&s, &image) == ILBM_OK);
  CHECK (! image.has_alpha);
  CHECK_BYTES (image.pixels, expected, (size_t) w * h);
  ilbm_image_clear (&image);

  /* Lasso: no alpha, a warning. */
  s.masking = ILBM_MASKING_LASSO;
  CHECK (decode_spec (&s, &image) == ILBM_OK);
  CHECK (! image.has_alpha);
  CHECK (image.warnings == ILBM_WARNING_MASK_IGNORED);
  CHECK_BYTES (image.pixels, expected, (size_t) w * h);
  ilbm_image_clear (&image);
  free (raw);
}

/**** EHB and HAM ****/

static void
check_ehb (int            line,
           const uint8_t *cmap,
           size_t         cmap_bytes,
           int            has_camg,
           uint32_t       camg,
           unsigned       flags,
           const uint8_t *expected_palette)
{
  const unsigned w = 64, h = 1;
  uint32_t       values[64];
  uint8_t        expected[64];
  size_t         size;
  uint8_t       *raw;
  Spec           s = spec_init (ILBM_ID_ILBM, w, h, 6);
  IlbmImage      image;
  int            before = failures;

  for (unsigned i = 0; i < 64; i++)
    {
      values[i]   = 63 - i;
      expected[i] = (uint8_t) (63 - i);
    }
  raw = pack_planar (values, NULL, w, h, 6, 0, &size);
  s.cmap       = cmap;
  s.cmap_bytes = cmap_bytes;
  s.has_camg   = has_camg;
  s.camg       = camg;
  s.flags      = flags;
  s.body       = raw;
  s.body_size  = size;
  CHECK (decode_spec (&s, &image) == ILBM_OK);
  CHECK (image.color == ILBM_COLOR_INDEXED);
  CHECK (image.ehb == 1);
  CHECK (image.ham == 0);
  CHECK (image.palette_size == 64);
  CHECK_BYTES (image.palette, expected_palette, 64 * 3);
  CHECK_BYTES (image.pixels, expected, sizeof expected);
  CHECK (image.warnings == 0);
  ilbm_image_clear (&image);
  free (raw);
  if (failures != before)
    fprintf (stderr, "  (from check_ehb called at line %d)\n", line);
}

static void
test_ehb (void)
{
  uint8_t cmap[64 * 3];
  uint8_t expected[64 * 3];

  make_palette (cmap, 32);
  memcpy (expected, cmap, 32 * 3);
  for (unsigned i = 0; i < 32 * 3; i++)
    expected[32 * 3 + i] = cmap[i] >> 1;

  /* 32 entries with CAMG. */
  check_ehb (__LINE__, cmap, 32 * 3, 1, ILBM_CAMG_EHB, 0, expected);
  /* 64 entries: the file's upper half is ignored, still 64 colors (#6). */
  memset (cmap + 32 * 3, 0x12, 32 * 3);
  check_ehb (__LINE__, cmap, 64 * 3, 1, ILBM_CAMG_EHB, 0, expected);
  /* No CAMG, 32 entries: guessed. */
  check_ehb (__LINE__, cmap, 32 * 3, 0, 0, 0, expected);
  /* 20 entries with CAMG: missing ones are black. */
  memset (expected + 20 * 3, 0, 12 * 3);
  memset (expected + 52 * 3, 0, 12 * 3);
  check_ehb (__LINE__, cmap, 20 * 3, 1, ILBM_CAMG_EHB, 0, expected);

  /* 12-bit CMAP: 0xF0 expands to 0xFF, whose half is 0x77. */
  for (unsigned i = 0; i < 32; i++)
    {
      cmap[i * 3 + 0] = (uint8_t) ((i & 15) << 4);
      cmap[i * 3 + 1] = 0xF0;
      cmap[i * 3 + 2] = (uint8_t) ((i >> 1) << 4);
    }
  for (unsigned i = 0; i < 32 * 3; i++)
    {
      uint8_t v = (uint8_t) (cmap[i] | cmap[i] >> 4);

      expected[i]          = v;
      expected[32 * 3 + i] = (uint8_t) (((v >> 4) >> 1) * 0x11);
    }
  CHECK (expected[15 * 3] == 0xFF && expected[15 * 3 + 1] == 0xFF);
  CHECK (expected[47 * 3] == 0x77 && expected[47 * 3 + 1] == 0x77);
  CHECK (expected[33 * 3] == 0x00 && expected[34 * 3] == 0x11);
  check_ehb (__LINE__, cmap, 32 * 3, 1, ILBM_CAMG_EHB, 0, expected);

  /* The same CMAP with BMHD CMAPOK: 8-bit values, halves are c >> 1. */
  memcpy (expected, cmap, 32 * 3);
  for (unsigned i = 0; i < 32 * 3; i++)
    expected[32 * 3 + i] = cmap[i] >> 1;
  CHECK (expected[47 * 3 + 1] == 0x78);
  check_ehb (__LINE__, cmap, 32 * 3, 1, ILBM_CAMG_EHB, ILBM_BMHD_FLAG_CMAPOK, expected);
}

static void
test_camg_zero_prevents_guess (void)
{
  uint32_t  values[8];
  uint8_t   expected[8];
  uint8_t   cmap[32 * 3];
  size_t    size;
  uint8_t  *raw;
  Spec      s = spec_init (ILBM_ID_ILBM, 8, 1, 6);
  IlbmImage image;

  for (unsigned i = 0; i < 8; i++)
    {
      values[i]   = i * 2;
      expected[i] = (uint8_t) (i * 2);
    }
  make_palette (cmap, 32);
  raw = pack_planar (values, NULL, 8, 1, 6, 0, &size);
  s.body      = raw;
  s.body_size = size;
  s.has_camg  = 1;
  s.camg      = 0;

  /* 32 entries would be EHB. */
  s.cmap       = cmap;
  s.cmap_bytes = 32 * 3;
  CHECK (decode_spec (&s, &image) == ILBM_OK);
  CHECK (image.color == ILBM_COLOR_INDEXED);
  CHECK (image.ehb == 0);
  CHECK (image.palette_size == 32);
  CHECK (image.has_camg && image.camg == 0);
  CHECK_BYTES (image.palette, cmap, 32 * 3);
  CHECK_BYTES (image.pixels, expected, 8);
  CHECK (image.warnings == 0);
  ilbm_image_clear (&image);

  /* 16 entries would be HAM6. */
  s.cmap_bytes = 16 * 3;
  CHECK (decode_spec (&s, &image) == ILBM_OK);
  CHECK (image.color == ILBM_COLOR_INDEXED);
  CHECK (image.ham == 0);
  CHECK (image.palette_size == 16);
  CHECK_BYTES (image.pixels, expected, 8);
  CHECK (image.warnings == 0);
  ilbm_image_clear (&image);
  free (raw);
}

static void
build_ham6_palette (uint8_t *cmap)
{
  make_palette (cmap, 16);
  cmap[0] = 0x10;
  cmap[1] = 0x20;
  cmap[2] = 0x30;
  cmap[15] = 0xAB;
  cmap[16] = 0xCD;
  cmap[17] = 0xEF;
}

static void
test_ham6 (void)
{
  static const uint32_t values[12] = {
    0x05, 0x1A, 0x23, 0x3F, 0x00, 0x11,
    0x21, 0x3E, 0x05, 0x10, 0x2F, 0x30
  };
  static const uint8_t  expected[12 * 3] = {
    0xAB, 0xCD, 0xEF,  0xAB, 0xCD, 0xAA,  0x33, 0xCD, 0xAA,
    0x33, 0xFF, 0xAA,  0x10, 0x20, 0x30,  0x10, 0x20, 0x11,
    0x11, 0x20, 0x30,  0x11, 0xEE, 0x30,  0xAB, 0xCD, 0xEF,
    0xAB, 0xCD, 0x00,  0xFF, 0xCD, 0x00,  0xFF, 0x00, 0x00
  };
  uint8_t   cmap[16 * 3];
  uint8_t   expected_alpha[12 * 4];
  size_t    size;
  uint8_t  *raw;
  Spec      s = spec_init (ILBM_ID_ILBM, 6, 2, 6);
  IlbmImage image;

  build_ham6_palette (cmap);
  raw = pack_planar (values, NULL, 6, 2, 6, 0, &size);
  s.cmap       = cmap;
  s.cmap_bytes = sizeof cmap;
  s.has_camg   = 1;
  s.camg       = ILBM_CAMG_HAM;
  s.body       = raw;
  s.body_size  = size;
  CHECK (decode_spec (&s, &image) == ILBM_OK);
  CHECK (image.color == ILBM_COLOR_RGB);
  CHECK (image.ham == 6);
  CHECK (! image.has_alpha);
  CHECK (image.palette_size == 0);
  CHECK_BYTES (image.pixels, expected, sizeof expected);
  CHECK (image.warnings == 0);
  ilbm_image_clear (&image);

  /* Without CAMG, a 16-entry CMAP with 6 planes is HAM6. */
  s.has_camg = 0;
  CHECK (decode_spec (&s, &image) == ILBM_OK);
  CHECK (image.color == ILBM_COLOR_RGB);
  CHECK (image.ham == 6);
  CHECK_BYTES (image.pixels, expected, sizeof expected);
  ilbm_image_clear (&image);

  /* Transparent color compares the raw HAM value. */
  s.has_camg    = 1;
  s.masking     = ILBM_MASKING_TRANSPARENT_COLOR;
  s.transparent = 0x3F;
  for (unsigned i = 0; i < 12; i++)
    {
      memcpy (expected_alpha + i * 4, expected + i * 3, 3);
      expected_alpha[i * 4 + 3] = i == 3 ? 0 : 255;
    }
  CHECK (decode_spec (&s, &image) == ILBM_OK);
  CHECK (image.color == ILBM_COLOR_RGB);
  CHECK (image.has_alpha);
  CHECK_BYTES (image.pixels, expected_alpha, sizeof expected_alpha);
  ilbm_image_clear (&image);
  free (raw);

  /* No CMAP: gray ramp base palette. */
  {
    static const uint32_t gray_values[3]   = { 0x0F, 0x05, 0x20 };
    static const uint8_t  gray_expected[9] = { 0xFF, 0xFF, 0xFF, 0x55, 0x55, 0x55,
                                               0x00, 0x55, 0x55 };
    Spec g = spec_init (ILBM_ID_ILBM, 3, 1, 6);

    raw = pack_planar (gray_values, NULL, 3, 1, 6, 0, &size);
    g.has_camg  = 1;
    g.camg      = ILBM_CAMG_HAM;
    g.body      = raw;
    g.body_size = size;
    CHECK (decode_spec (&g, &image) == ILBM_OK);
    CHECK (image.color == ILBM_COLOR_RGB);
    CHECK (image.warnings == ILBM_WARNING_NO_PALETTE);
    CHECK_BYTES (image.pixels, gray_expected, sizeof gray_expected);
    ilbm_image_clear (&image);
    free (raw);
  }
}

static void
test_ham8 (void)
{
  static const uint32_t values[10] = {
    0xBF, 0xD0, 0x41, 0x07, 0x80,
    0xFF, 0x60, 0x00, 0x95, 0x07
  };
  static const uint8_t  expected[10 * 3] = {
    0xFF, 0x22, 0x31,  0xFF, 0x42, 0x31,  0xFF, 0x42, 0x05,
    0x81, 0x42, 0xC3,  0x01, 0x42, 0xC3,
    0x13, 0xFE, 0x31,  0x13, 0xFE, 0x81,  0x13, 0x22, 0x31,
    0x57, 0x22, 0x31,  0x81, 0x42, 0xC3
  };
  uint8_t   cmap[64 * 3];
  size_t    size;
  uint8_t  *raw;
  Spec      s = spec_init (ILBM_ID_ILBM, 5, 2, 8);
  IlbmImage image;

  make_palette (cmap, 64);
  cmap[0]  = 0x13;
  cmap[1]  = 0x22;
  cmap[2]  = 0x31;
  cmap[21] = 0x81;
  cmap[22] = 0x42;
  cmap[23] = 0xC3;
  raw = pack_planar (values, NULL, 5, 2, 8, 0, &size);
  s.cmap       = cmap;
  s.cmap_bytes = sizeof cmap;
  s.has_camg   = 1;
  s.camg       = ILBM_CAMG_HAM | ILBM_CAMG_HIRES;
  s.body       = raw;
  s.body_size  = size;
  CHECK (decode_spec (&s, &image) == ILBM_OK);
  CHECK (image.color == ILBM_COLOR_RGB);
  CHECK (image.ham == 8);
  CHECK (! image.has_alpha);
  CHECK (image.camg == (ILBM_CAMG_HAM | ILBM_CAMG_HIRES));
  CHECK_BYTES (image.pixels, expected, sizeof expected);
  CHECK (image.warnings == 0);
  ilbm_image_clear (&image);

  /* HAM8 as PBM: the same values, chunky. */
  {
    uint8_t chunky[6 * 2];

    for (unsigned y = 0; y < 2; y++)
      {
        for (unsigned x = 0; x < 5; x++)
          chunky[y * 6 + x] = (uint8_t) values[y * 5 + x];
        chunky[y * 6 + 5] = 0xEE;
      }
    s.form_type = ILBM_ID_PBM;
    s.body      = chunky;
    s.body_size = sizeof chunky;
    CHECK (decode_spec (&s, &image) == ILBM_OK);
    CHECK (image.color == ILBM_COLOR_RGB);
    CHECK (image.ham == 8);
    CHECK_BYTES (image.pixels, expected, sizeof expected);
    CHECK (image.warnings == 0);
    ilbm_image_clear (&image);
  }
  free (raw);
}

/**** Deep ****/

static void
test_deep (void)
{
  static const uint32_t rgb[6] = {
    0x000000, 0xFFFFFF, 0x123456, 0x0000FF, 0x00FF00, 0xFF0000
  };
  static const uint8_t  expected24[18] = {
    0x00, 0x00, 0x00,  0xFF, 0xFF, 0xFF,  0x56, 0x34, 0x12,
    0xFF, 0x00, 0x00,  0x00, 0xFF, 0x00,  0x00, 0x00, 0xFF
  };
  uint32_t  values[6];
  uint8_t   expected[6 * 4];
  size_t    size;
  uint8_t  *raw;
  Spec      s = spec_init (ILBM_ID_ILBM, 3, 2, 24);
  IlbmImage image;

  raw = pack_planar (rgb, NULL, 3, 2, 24, 0, &size);
  s.body      = raw;
  s.body_size = size;
  CHECK (decode_spec (&s, &image) == ILBM_OK);
  CHECK (image.color == ILBM_COLOR_RGB);
  CHECK (! image.has_alpha);
  CHECK (image.planes == 24);
  CHECK_BYTES (image.pixels, expected24, sizeof expected24);
  CHECK (image.warnings == 0);
  ilbm_image_clear (&image);

  /* ByteRun1, and transparent color does not apply. */
  {
    size_t   packed_size;
    uint8_t *packed = pack_byterun1 (raw, size, &packed_size);

    s.compression = 1;
    s.masking     = ILBM_MASKING_TRANSPARENT_COLOR;
    s.body        = packed;
    s.body_size   = packed_size;
    CHECK (decode_spec (&s, &image) == ILBM_OK);
    CHECK (! image.has_alpha);
    CHECK (image.warnings == ILBM_WARNING_MASK_IGNORED);
    CHECK_BYTES (image.pixels, expected24, sizeof expected24);
    ilbm_image_clear (&image);
    free (packed);
  }
  free (raw);

  /* 32 planes: alpha from planes 24..31. */
  for (unsigned i = 0; i < 6; i++)
    {
      values[i] = rgb[i] | (uint32_t) (i * 50) << 24;
      memcpy (expected + i * 4, expected24 + i * 3, 3);
      expected[i * 4 + 3] = (uint8_t) (i * 50);
    }
  raw = pack_planar (values, NULL, 3, 2, 32, 0, &size);
  s             = spec_init (ILBM_ID_ILBM, 3, 2, 32);
  s.body        = raw;
  s.body_size   = size;
  CHECK (decode_spec (&s, &image) == ILBM_OK);
  CHECK (image.color == ILBM_COLOR_RGB);
  CHECK (image.has_alpha);
  CHECK_BYTES (image.pixels, expected, sizeof expected);
  CHECK (image.warnings == 0);
  ilbm_image_clear (&image);
  free (raw);

  /* 32 planes, all opaque: no alpha. */
  for (unsigned i = 0; i < 6; i++)
    values[i] = rgb[i] | 0xFF000000u;
  raw = pack_planar (values, NULL, 3, 2, 32, 0, &size);
  s.body      = raw;
  s.body_size = size;
  CHECK (decode_spec (&s, &image) == ILBM_OK);
  CHECK (! image.has_alpha);
  CHECK_BYTES (image.pixels, expected24, sizeof expected24);
  ilbm_image_clear (&image);
  free (raw);

  /* 12 planes: 4 bits per channel, scaled by 17. */
  {
    static const uint32_t v12[3]       = { 0xF00, 0x0F1, 0x5A3 };
    static const uint8_t  expected12[9] = { 0x00, 0x00, 0xFF,  0x11, 0xFF, 0x00,
                                            0x33, 0xAA, 0x55 };

    raw = pack_planar (v12, NULL, 3, 1, 12, 0, &size);
    s           = spec_init (ILBM_ID_ILBM, 3, 1, 12);
    s.body      = raw;
    s.body_size = size;
    CHECK (decode_spec (&s, &image) == ILBM_OK);
    CHECK (image.color == ILBM_COLOR_RGB);
    CHECK_BYTES (image.pixels, expected12, sizeof expected12);
    ilbm_image_clear (&image);
    free (raw);
  }

  /* 15 planes: 5 bits per channel, rounded. */
  {
    static const uint32_t v15[2]       = { 31 | 16 << 5 | 1 << 10, 0 };
    static const uint8_t  expected15[6] = { 255, 132, 8, 0, 0, 0 };

    raw = pack_planar (v15, NULL, 2, 1, 15, 0, &size);
    s           = spec_init (ILBM_ID_ILBM, 2, 1, 15);
    s.body      = raw;
    s.body_size = size;
    CHECK (decode_spec (&s, &image) == ILBM_OK);
    CHECK_BYTES (image.pixels, expected15, sizeof expected15);
    ilbm_image_clear (&image);
    free (raw);
  }

  /* 24 planes with a mask plane. */
  {
    static const uint8_t mask[6]       = { 1, 0, 1, 1, 1, 0 };
    uint8_t              expected_m[24];

    for (unsigned i = 0; i < 6; i++)
      {
        memcpy (expected_m + i * 4, expected24 + i * 3, 3);
        expected_m[i * 4 + 3] = mask[i] ? 255 : 0;
      }
    raw = pack_planar (rgb, mask, 3, 2, 24, 0, &size);
    s           = spec_init (ILBM_ID_ILBM, 3, 2, 24);
    s.masking   = ILBM_MASKING_HAS_MASK;
    s.body      = raw;
    s.body_size = size;
    CHECK (decode_spec (&s, &image) == ILBM_OK);
    CHECK (image.has_alpha);
    CHECK_BYTES (image.pixels, expected_m, sizeof expected_m);
    ilbm_image_clear (&image);
    free (raw);
  }
}

/**** PBM, ACBM ****/

static void
test_pbm (void)
{
  const unsigned w = 5, h = 3;
  uint8_t        body[6 * 3];
  uint8_t        expected[5 * 3];
  uint8_t        cmap[8 * 3];
  Spec           s = spec_init (ILBM_ID_PBM, w, h, 8);
  IlbmImage      image;

  make_palette (cmap, 8);
  memset (body, 0x99, sizeof body);
  for (unsigned y = 0; y < h; y++)
    for (unsigned x = 0; x < w; x++)
      {
        body[y * 6 + x]     = (uint8_t) ((x * 3 + y) & 7);
        expected[y * w + x] = body[y * 6 + x];
      }
  s.cmap       = cmap;
  s.cmap_bytes = sizeof cmap;
  s.body       = body;
  s.body_size  = sizeof body;
  CHECK (decode_spec (&s, &image) == ILBM_OK);
  CHECK (image.form_type == ILBM_ID_PBM);
  CHECK (image.color == ILBM_COLOR_INDEXED);
  CHECK (image.palette_size == 8);
  CHECK_BYTES (image.palette, cmap, sizeof cmap);
  CHECK_BYTES (image.pixels, expected, sizeof expected);
  CHECK (image.warnings == 0);
  ilbm_image_clear (&image);

  /* ByteRun1; a mask plane is ignored with a warning. */
  {
    size_t   packed_size;
    uint8_t *packed = pack_byterun1 (body, sizeof body, &packed_size);

    s.compression = 1;
    s.masking     = ILBM_MASKING_HAS_MASK;
    s.body        = packed;
    s.body_size   = packed_size;
    CHECK (decode_spec (&s, &image) == ILBM_OK);
    CHECK (! image.has_alpha);
    CHECK (image.warnings == ILBM_WARNING_MASK_IGNORED);
    CHECK_BYTES (image.pixels, expected, sizeof expected);
    ilbm_image_clear (&image);
    free (packed);
  }

  /* Transparent color works on PBM. */
  s.compression = 0;
  s.masking     = ILBM_MASKING_TRANSPARENT_COLOR;
  s.transparent = 0;
  s.body        = body;
  s.body_size   = sizeof body;
  CHECK (decode_spec (&s, &image) == ILBM_OK);
  CHECK (image.has_alpha);
  CHECK (image.pixels && image.pixels[0] == 0 && image.pixels[1] == 0);
  CHECK (image.pixels && image.pixels[2] == 3 && image.pixels[3] == 255);
  ilbm_image_clear (&image);

  /* Compression 2 is not defined for PBM. */
  s.compression = 2;
  CHECK (decode_spec (&s, &image) == ILBM_ERROR_UNSUPPORTED);
  CHECK (strstr (last_error, "2") != NULL);
  CHECK_CLEARED (image);
}

static void
test_acbm (void)
{
  const unsigned w = 17, h = 3;
  uint32_t       values[17 * 3];
  uint8_t        expected[17 * 3];
  uint8_t        cmap[8 * 3];
  size_t         size;
  uint8_t       *raw;
  Spec           s = spec_init (ILBM_ID_ACBM, w, h, 3);
  IlbmImage      image;

  make_palette (cmap, 8);
  for (unsigned i = 0; i < w * h; i++)
    {
      values[i]   = (i * 3 + i / 5) & 7;
      expected[i] = (uint8_t) values[i];
    }
  raw = pack_planar (values, NULL, w, h, 3, 1, &size);
  s.cmap       = cmap;
  s.cmap_bytes = sizeof cmap;
  s.body       = raw;
  s.body_size  = size;
  CHECK (decode_spec (&s, &image) == ILBM_OK);
  CHECK (image.form_type == ILBM_ID_ACBM);
  CHECK (image.color == ILBM_COLOR_INDEXED);
  CHECK (image.palette_size == 8);
  CHECK_BYTES (image.pixels, expected, sizeof expected);
  CHECK (image.warnings == 0);
  ilbm_image_clear (&image);

  /* A mask is ignored with a warning. */
  s.masking = ILBM_MASKING_HAS_MASK;
  CHECK (decode_spec (&s, &image) == ILBM_OK);
  CHECK (! image.has_alpha);
  CHECK (image.warnings == ILBM_WARNING_MASK_IGNORED);
  CHECK_BYTES (image.pixels, expected, sizeof expected);
  ilbm_image_clear (&image);
  free (raw);
}

/**** RGBN, RGB8 ****/

static void
test_rgbn (void)
{
  static const uint8_t expected[6 * 4] = {
    0xFF, 0x00, 0x00, 0xFF,  0xFF, 0x00, 0x00, 0xFF,  0x00, 0xFF, 0x00, 0xFF,
    0x00, 0xFF, 0x00, 0xFF,  0x00, 0xFF, 0x00, 0xFF,  0x00, 0x00, 0xFF, 0x00
  };
  Buf       body = { 0 };
  Spec      s    = spec_init (ILBM_ID_RGBN, 3, 2, 13);
  IlbmImage image;

  s.compression = ILBM_COMPRESSION_RGBN;
  buf_be16 (&body, 0xF000 | 2);
  buf_be16 (&body, 0x0F00 | 0);
  buf_u8 (&body, 3);
  buf_be16 (&body, 0x00F0 | 0x8 | 0);
  buf_u8 (&body, 0);
  buf_be16 (&body, 1);
  s.body      = body.data;
  s.body_size = body.size;
  CHECK (decode_spec (&s, &image) == ILBM_OK);
  CHECK (image.form_type == ILBM_ID_RGBN);
  CHECK (image.color == ILBM_COLOR_RGB);
  CHECK (image.has_alpha);
  CHECK_BYTES (image.pixels, expected, sizeof expected);
  CHECK (image.warnings == 0);
  ilbm_image_clear (&image);
  buf_free (&body);

  /* Word count 0 = 65536 overruns the image; no genlock: no alpha. */
  buf_be16 (&body, 0x1230);
  buf_u8 (&body, 0);
  buf_be16 (&body, 0);
  s.body      = body.data;
  s.body_size = body.size;
  CHECK (decode_spec (&s, &image) == ILBM_OK);
  CHECK (! image.has_alpha);
  CHECK (image.warnings == ILBM_WARNING_BAD_COMPRESSION);
  if (image.pixels)
    {
      for (unsigned i = 0; i < 6; i++)
        CHECK (image.pixels[i * 3] == 0x11 && image.pixels[i * 3 + 1] == 0x22 &&
               image.pixels[i * 3 + 2] == 0x33);
    }
  ilbm_image_clear (&image);
  buf_free (&body);

  /* Data ends early. */
  buf_be16 (&body, 0xFFF2);
  s.body      = body.data;
  s.body_size = body.size;
  CHECK (decode_spec (&s, &image) == ILBM_OK);
  CHECK (image.warnings == ILBM_WARNING_TRUNCATED);
  CHECK (! image.has_alpha);
  CHECK (image.pixels && image.pixels[3] == 0xFF && image.pixels[6] == 0);
  ilbm_image_clear (&image);
  buf_free (&body);
}

static void
test_rgb8 (void)
{
  static const uint8_t expected[8 * 4] = {
    0x12, 0x34, 0x56, 0xFF,  0x12, 0x34, 0x56, 0xFF,
    0x12, 0x34, 0x56, 0xFF,  0x12, 0x34, 0x56, 0xFF,
    0x12, 0x34, 0x56, 0xFF,  0xAB, 0xCD, 0xEF, 0x00,
    0xAB, 0xCD, 0xEF, 0x00,  0xAB, 0xCD, 0xEF, 0x00
  };
  Buf       body = { 0 };
  Spec      s    = spec_init (ILBM_ID_RGB8, 4, 2, 25);
  IlbmImage image;

  s.compression = ILBM_COMPRESSION_RGBN;
  buf_be32 (&body, 0x12345600u | 5);
  buf_be32 (&body, 0xABCDEF00u | 0x80);
  buf_u8 (&body, 3);
  s.body      = body.data;
  s.body_size = body.size;
  CHECK (decode_spec (&s, &image) == ILBM_OK);
  CHECK (image.form_type == ILBM_ID_RGB8);
  CHECK (image.color == ILBM_COLOR_RGB);
  CHECK (image.has_alpha);
  CHECK_BYTES (image.pixels, expected, sizeof expected);
  CHECK (image.warnings == 0);
  ilbm_image_clear (&image);
  buf_free (&body);

  /* Word count. */
  buf_be32 (&body, 0x01020300u);
  buf_u8 (&body, 0);
  buf_be16 (&body, 8);
  s.body      = body.data;
  s.body_size = body.size;
  CHECK (decode_spec (&s, &image) == ILBM_OK);
  CHECK (! image.has_alpha);
  CHECK (image.warnings == 0);
  CHECK (image.pixels && image.pixels[21] == 1 && image.pixels[22] == 2 &&
         image.pixels[23] == 3);
  ilbm_image_clear (&image);
  buf_free (&body);
}

/**** DEST, VDAT ****/

static void
test_dest (void)
{
  /* 2 stored planes into depth 4: bits 0 and 2 from the planes, bits 1
   * and 3 set by planeOnOff. */
  static const uint8_t dest[8] = { 4, 0, 0x00, 0x05, 0x00, 0x0A, 0x00, 0x0F };
  static const uint8_t map[4]  = { 0x0A, 0x0B, 0x0E, 0x0F };
  uint32_t             values[8];
  uint8_t              expected[8];
  uint8_t              cmap[16 * 3];
  Buf                  extra = { 0 };
  size_t               size;
  uint8_t             *raw;
  Spec                 s = spec_init (ILBM_ID_ILBM, 8, 1, 2);
  IlbmImage            image;

  make_palette (cmap, 16);
  for (unsigned i = 0; i < 8; i++)
    {
      values[i]   = i & 3;
      expected[i] = map[i & 3];
    }
  chunk (&extra, ILBM_ID_DEST, dest, sizeof dest);
  raw = pack_planar (values, NULL, 8, 1, 2, 0, &size);
  s.cmap       = cmap;
  s.cmap_bytes = sizeof cmap;
  s.extra      = extra.data;
  s.extra_size = extra.size;
  s.body       = raw;
  s.body_size  = size;
  CHECK (decode_spec (&s, &image) == ILBM_OK);
  CHECK (image.color == ILBM_COLOR_INDEXED);
  CHECK (image.planes == 2);
  CHECK (image.palette_size == 16);
  CHECK_BYTES (image.palette, cmap, sizeof cmap);
  CHECK_BYTES (image.pixels, expected, sizeof expected);
  CHECK (image.warnings == 0);
  ilbm_image_clear (&image);
  free (raw);
  buf_free (&extra);
}

static void
test_vdat (void)
{
  /* 20x3, 2 planes: 2 columns of 16 pixels per plane. */
  static const uint8_t plane0[] = {
    0x00, 0x05, 0x03, 0xFE, 0x00,             /* count 5; cmds 3, -2, 0 */
    0xFF, 0xFF,                               /* cmd 3: repeat */
    0x80, 0x00, 0x40, 0x00,                   /* cmd -2: 2 literals */
    0x00, 0x01, 0x30, 0x00                    /* cmd 0: 1 literal */
  };
  static const uint8_t plane1[] = {
    0x00, 0x03, 0x01,                         /* count 3; cmd 1 */
    0x00, 0x06, 0xAA, 0xAA                    /* repeat 6 times */
  };
  static const uint8_t raw[] = {
    0xFF, 0xFF, 0x80, 0x00, 0xAA, 0xAA, 0xAA, 0xAA,
    0xFF, 0xFF, 0x40, 0x00, 0xAA, 0xAA, 0xAA, 0xAA,
    0xFF, 0xFF, 0x30, 0x00, 0xAA, 0xAA, 0xAA, 0xAA
  };
  uint8_t   cmap[4 * 3];
  Buf       body = { 0 };
  Spec      s    = spec_init (ILBM_ID_ILBM, 20, 3, 2);
  IlbmImage vdat_image;
  IlbmImage raw_image;

  make_palette (cmap, 4);
  chunk (&body, ILBM_ID_VDAT, plane0, sizeof plane0);
  chunk (&body, ILBM_ID_VDAT, plane1, sizeof plane1);
  s.cmap        = cmap;
  s.cmap_bytes  = sizeof cmap;
  s.compression = ILBM_COMPRESSION_VDAT;
  s.body        = body.data;
  s.body_size   = body.size;
  CHECK (decode_spec (&s, &vdat_image) == ILBM_OK);
  CHECK (vdat_image.warnings == 0);
  CHECK (vdat_image.compression == ILBM_COMPRESSION_VDAT);

  s.compression = 0;
  s.body        = raw;
  s.body_size   = sizeof raw;
  CHECK (decode_spec (&s, &raw_image) == ILBM_OK);
  CHECK_BYTES (vdat_image.pixels, raw_image.pixels, 20 * 3);
  if (vdat_image.pixels)
    {
      CHECK (vdat_image.pixels[0] == 3);
      CHECK (vdat_image.pixels[1] == 1);
      CHECK (vdat_image.pixels[16] == 3);
      CHECK (vdat_image.pixels[17] == 0);
      CHECK (vdat_image.pixels[20 + 17] == 1);
      CHECK (vdat_image.pixels[40 + 18] == 3);
      CHECK (vdat_image.pixels[40 + 19] == 1);
    }
  ilbm_image_clear (&vdat_image);
  ilbm_image_clear (&raw_image);

  /* Only one plane's VDAT: truncated. */
  buf_free (&body);
  chunk (&body, ILBM_ID_VDAT, plane0, sizeof plane0);
  s.compression = ILBM_COMPRESSION_VDAT;
  s.body        = body.data;
  s.body_size   = body.size;
  CHECK (decode_spec (&s, &vdat_image) == ILBM_OK);
  CHECK (vdat_image.warnings == ILBM_WARNING_TRUNCATED);
  CHECK (vdat_image.pixels && vdat_image.pixels[0] == 1);
  ilbm_image_clear (&vdat_image);

  /* A repeat running past the plane. */
  buf_free (&body);
  {
    static const uint8_t over[] = { 0x00, 0x03, 0x07, 0x12, 0x34 };

    chunk (&body, ILBM_ID_VDAT, over, sizeof over);
    chunk (&body, ILBM_ID_VDAT, plane1, sizeof plane1);
  }
  s.body      = body.data;
  s.body_size = body.size;
  CHECK (decode_spec (&s, &vdat_image) == ILBM_OK);
  CHECK (vdat_image.warnings == ILBM_WARNING_BAD_COMPRESSION);
  ilbm_image_clear (&vdat_image);
  buf_free (&body);
}

/**** Containers ****/

static void
build_small (Buf *b)
{
  static const uint8_t body[] = { 0xA5, 0x00, 0x5A, 0x00 };
  static const uint8_t cmap[] = { 0x01, 0x02, 0x03, 0xF1, 0xF2, 0xF3 };
  Spec                 s      = spec_init (ILBM_ID_ILBM, 8, 2, 1);

  s.cmap       = cmap;
  s.cmap_bytes = sizeof cmap;
  s.body       = body;
  s.body_size  = sizeof body;
  build_form (b, &s);
}

static void
check_small (int              line,
             IlbmStatus       status,
             const IlbmImage *image,
             unsigned         warnings)
{
  static const uint8_t expected[16] = { 1, 0, 1, 0, 0, 1, 0, 1,
                                        0, 1, 0, 1, 1, 0, 1, 0 };
  int                  before       = failures;

  CHECK (status == ILBM_OK);
  CHECK (image->width == 8 && image->height == 2);
  CHECK (image->palette_size == 2);
  CHECK_BYTES (image->pixels, expected, sizeof expected);
  CHECK (image->warnings == warnings);
  if (failures != before)
    fprintf (stderr, "  (from check_small called at line %d)\n", line);
}

static void
test_containers (void)
{
  Buf       b = { 0 };
  IlbmImage image;
  size_t    outer;
  size_t    inner;

  /* FORM ANIM: first frame, then a delta frame. */
  outer = group_begin (&b, ILBM_ID_FORM, ILBM_ID_ANIM);
  build_small (&b);
  inner = group_begin (&b, ILBM_ID_FORM, ILBM_ID_ILBM);
  chunk (&b, ILBM_MAKE_ID ('D', 'L', 'T', 'A'), "\0\0\0\0", 4);
  chunk_end (&b, inner);
  chunk_end (&b, outer);
  check_small (__LINE__, decode (&b, &image), &image, ILBM_WARNING_EXTRA_IMAGES);
  ilbm_image_clear (&image);
  buf_free (&b);

  /* FORM ANIM with a single frame. */
  outer = group_begin (&b, ILBM_ID_FORM, ILBM_ID_ANIM);
  build_small (&b);
  chunk_end (&b, outer);
  check_small (__LINE__, decode (&b, &image), &image, 0);
  ilbm_image_clear (&image);
  buf_free (&b);

  /* CAT with two images, the first after a non-image FORM. */
  outer = group_begin (&b, ILBM_ID_CAT, ILBM_ID_ILBM);
  inner = group_begin (&b, ILBM_ID_FORM, ILBM_MAKE_ID ('8', 'S', 'V', 'X'));
  chunk (&b, ILBM_MAKE_ID ('V', 'H', 'D', 'R'), "abc", 3);
  chunk_end (&b, inner);
  build_small (&b);
  build_small (&b);
  chunk_end (&b, outer);
  check_small (__LINE__, decode (&b, &image), &image, ILBM_WARNING_EXTRA_IMAGES);
  ilbm_image_clear (&image);
  buf_free (&b);

  /* LIST with a PROP and one image. */
  outer = group_begin (&b, ILBM_ID_LIST, ILBM_ID_ILBM);
  inner = group_begin (&b, ILBM_ID_PROP, ILBM_ID_ILBM);
  chunk (&b, ILBM_ID_CMAP, "\xFF\xFF\xFF", 3);
  chunk_end (&b, inner);
  build_small (&b);
  chunk_end (&b, outer);
  check_small (__LINE__, decode (&b, &image), &image, 0);
  ilbm_image_clear (&image);
  buf_free (&b);

  /* LIST whose PROP supplies BMHD and CMAP; the FORM has only a BODY.
   * A PROP for another FORM type is ignored, an inner LIST's PROP wins. */
  {
    static const uint8_t body[]  = { 0xA5, 0x00, 0x5A, 0x00 };
    static const uint8_t bmhd[]  = { 0, 8, 0, 2, 0, 0, 0, 0, 1, 0, 0, 0,
                                     0, 0, 10, 11, 0, 8, 0, 2 };
    static const uint8_t outer_cmap[] = { 0xFF, 0x01, 0x01, 0x01, 0xFF, 0x01 };
    static const uint8_t inner_cmap[] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66 };
    Spec                 s = spec_init (ILBM_ID_ILBM, 8, 2, 1);
    size_t               prop;
    size_t               list;

    s.no_bmhd   = 1;
    s.body      = body;
    s.body_size = sizeof body;

    outer = group_begin (&b, ILBM_ID_LIST, ILBM_ID_ILBM);
    prop  = group_begin (&b, ILBM_ID_PROP, ILBM_ID_PBM);
    chunk (&b, ILBM_ID_CMAP, "\x00\x00\x00\x00\x00\x00", 6);
    chunk_end (&b, prop);
    prop = group_begin (&b, ILBM_ID_PROP, ILBM_ID_ILBM);
    chunk (&b, ILBM_ID_BMHD, bmhd, sizeof bmhd);
    chunk (&b, ILBM_ID_CMAP, outer_cmap, sizeof outer_cmap);
    chunk_end (&b, prop);
    build_form (&b, &s);
    chunk_end (&b, outer);
    check_small (__LINE__, decode (&b, &image), &image, 0);
    CHECK_BYTES (image.palette, outer_cmap, sizeof outer_cmap);
    ilbm_image_clear (&image);
    buf_free (&b);

    outer = group_begin (&b, ILBM_ID_LIST, ILBM_ID_ILBM);
    prop  = group_begin (&b, ILBM_ID_PROP, ILBM_ID_ILBM);
    chunk (&b, ILBM_ID_BMHD, bmhd, sizeof bmhd);
    chunk (&b, ILBM_ID_CMAP, outer_cmap, sizeof outer_cmap);
    chunk_end (&b, prop);
    list = group_begin (&b, ILBM_ID_LIST, ILBM_ID_ILBM);
    prop = group_begin (&b, ILBM_ID_PROP, ILBM_ID_ILBM);
    chunk (&b, ILBM_ID_CMAP, inner_cmap, sizeof inner_cmap);
    chunk_end (&b, prop);
    build_form (&b, &s);
    chunk_end (&b, list);
    chunk_end (&b, outer);
    check_small (__LINE__, decode (&b, &image), &image, 0);
    CHECK_BYTES (image.palette, inner_cmap, sizeof inner_cmap);
    ilbm_image_clear (&image);
    buf_free (&b);
  }

  /* CAT holding a FORM ANIM followed by another image. */
  outer = group_begin (&b, ILBM_ID_CAT, ILBM_MAKE_ID (' ', ' ', ' ', ' '));
  inner = group_begin (&b, ILBM_ID_FORM, ILBM_ID_ANIM);
  build_small (&b);
  chunk_end (&b, inner);
  build_small (&b);
  chunk_end (&b, outer);
  check_small (__LINE__, decode (&b, &image), &image, ILBM_WARNING_EXTRA_IMAGES);
  ilbm_image_clear (&image);
  buf_free (&b);

  /* Nesting deeper than the limit hides the image. */
  {
    size_t starts[12];

    for (unsigned i = 0; i < 12; i++)
      starts[i] = group_begin (&b, ILBM_ID_CAT, ILBM_ID_ILBM);
    build_small (&b);
    for (unsigned i = 12; i-- > 0;)
      chunk_end (&b, starts[i]);
    CHECK (decode (&b, &image) == ILBM_ERROR_FORMAT);
    CHECK_CLEARED (image);
    buf_free (&b);
  }
}

/**** Palettes ****/

static void
test_palettes (void)
{
  uint32_t  values[8];
  uint8_t   expected[8];
  size_t    size;
  uint8_t  *raw;
  Spec      s = spec_init (ILBM_ID_ILBM, 8, 1, 2);
  IlbmImage image;

  for (unsigned i = 0; i < 8; i++)
    {
      values[i]   = (i * 3) & 3;
      expected[i] = (uint8_t) values[i];
    }
  raw = pack_planar (values, NULL, 8, 1, 2, 0, &size);
  s.body      = raw;
  s.body_size = size;

  /* A gray CMAP in an unusual order stays indexed and in order (#7). */
  {
    static const uint8_t gray[12] = { 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00,
                                      0x55, 0x55, 0x55, 0xAA, 0xAA, 0xAA };

    s.cmap       = gray;
    s.cmap_bytes = sizeof gray;
    CHECK (decode_spec (&s, &image) == ILBM_OK);
    CHECK (image.color == ILBM_COLOR_INDEXED);
    CHECK (image.palette_size == 4);
    CHECK_BYTES (image.palette, gray, sizeof gray);
    CHECK_BYTES (image.pixels, expected, sizeof expected);
    CHECK (image.warnings == 0);
    ilbm_image_clear (&image);
  }

  /* No CMAP: gray ramp. */
  {
    static const uint8_t ramp[12] = { 0, 0, 0, 85, 85, 85, 170, 170, 170,
                                      255, 255, 255 };

    s.cmap = NULL;
    CHECK (decode_spec (&s, &image) == ILBM_OK);
    CHECK (image.color == ILBM_COLOR_INDEXED);
    CHECK (image.palette_size == 4);
    CHECK_BYTES (image.palette, ramp, sizeof ramp);
    CHECK_BYTES (image.pixels, expected, sizeof expected);
    CHECK (image.warnings == ILBM_WARNING_NO_PALETTE);
    ilbm_image_clear (&image);
  }

  /* 12-bit CMAP, and a CMAP size that is not a multiple of 3. */
  {
    static const uint8_t cmap12[10] = { 0x00, 0x00, 0x00, 0xF0, 0x80, 0x10,
                                        0x20, 0x30, 0x40, 0x99 };
    static const uint8_t expanded[9] = { 0x00, 0x00, 0x00, 0xFF, 0x88, 0x11,
                                         0x22, 0x33, 0x44 };
    uint8_t              want[12];

    s.cmap       = cmap12;
    s.cmap_bytes = sizeof cmap12;
    CHECK (decode_spec (&s, &image) == ILBM_OK);
    CHECK (image.palette_size == 4);
    memcpy (want, expanded, 9);
    memset (want + 9, 0, 3);
    CHECK_BYTES (image.palette, want, sizeof want);
    CHECK (image.warnings == ILBM_WARNING_PALETTE_EXTENDED);
    CHECK_BYTES (image.pixels, expected, sizeof expected);
    ilbm_image_clear (&image);
  }

  /* BMHD CMAPOK: a CMAP with zero low nibbles is used as it is. */
  {
    static const uint8_t cmap[9]      = { 0x00, 0x00, 0x00, 0x80, 0x40, 0x20,
                                          0xF0, 0xF0, 0xF0 };
    static const uint8_t as_is[12]    = { 0x00, 0x00, 0x00, 0x80, 0x40, 0x20,
                                          0xF0, 0xF0, 0xF0, 0x00, 0x00, 0x00 };
    static const uint8_t expanded[12] = { 0x00, 0x00, 0x00, 0x88, 0x44, 0x22,
                                          0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00 };

    s.cmap       = cmap;
    s.cmap_bytes = sizeof cmap;
    s.flags      = ILBM_BMHD_FLAG_CMAPOK;
    CHECK (decode_spec (&s, &image) == ILBM_OK);
    CHECK (image.palette_size == 4);
    CHECK_BYTES (image.palette, as_is, sizeof as_is);
    CHECK_BYTES (image.pixels, expected, sizeof expected);
    CHECK (image.warnings == ILBM_WARNING_PALETTE_EXTENDED);
    ilbm_image_clear (&image);

    s.flags = 0;
    CHECK (decode_spec (&s, &image) == ILBM_OK);
    CHECK (image.palette_size == 4);
    CHECK_BYTES (image.palette, expanded, sizeof expanded);
    CHECK_BYTES (image.pixels, expected, sizeof expected);
    ilbm_image_clear (&image);
  }
  free (raw);

  /* Indexes beyond the CMAP extend the palette with black. */
  {
    static const uint8_t cmap[6] = { 0x11, 0x12, 0x13, 0x21, 0x22, 0x23 };
    uint8_t              want[6 * 3];

    for (unsigned i = 0; i < 8; i++)
      {
        values[i]   = i % 6;
        expected[i] = (uint8_t) (i % 6);
      }
    raw = pack_planar (values, NULL, 8, 1, 3, 0, &size);
    s            = spec_init (ILBM_ID_ILBM, 8, 1, 3);
    s.cmap       = cmap;
    s.cmap_bytes = sizeof cmap;
    s.body       = raw;
    s.body_size  = size;
    memset (want, 0, sizeof want);
    memcpy (want, cmap, sizeof cmap);
    CHECK (decode_spec (&s, &image) == ILBM_OK);
    CHECK (image.palette_size == 6);
    CHECK_BYTES (image.palette, want, sizeof want);
    CHECK_BYTES (image.pixels, expected, sizeof expected);
    CHECK (image.warnings == ILBM_WARNING_PALETTE_EXTENDED);
    ilbm_image_clear (&image);
    free (raw);
  }
}

/**** Metadata ****/

static void
test_metadata (void)
{
  static const uint8_t dpi[4] = { 0x00, 0x48, 0x01, 0x2C };
  Buf                  extra  = { 0 };
  Buf                  b      = { 0 };
  IlbmImage            image;
  size_t               form;
  uint8_t              body[4] = { 0xA5, 0x00, 0x5A, 0x00 };
  Spec                 s       = spec_init (ILBM_ID_ILBM, 8, 2, 1);

  chunk (&extra, ILBM_ID_ANNO, "Hello\0\0", 7);
  chunk (&extra, ILBM_ID_DPI, dpi, sizeof dpi);
  chunk (&extra, ILBM_ID_ANNO, "", 0);
  chunk (&extra, ILBM_ID_ANNO, "World", 5);
  s.has_camg   = 1;
  s.camg       = ILBM_CAMG_LACE | ILBM_CAMG_HIRES;
  s.extra      = extra.data;
  s.extra_size = extra.size;
  s.body       = body;
  s.body_size  = sizeof body;
  s.x_aspect   = 20;
  s.y_aspect   = 22;
  CHECK (decode_spec (&s, &image) == ILBM_OK);
  CHECK (image.comment && strcmp (image.comment, "Hello\nWorld") == 0);
  CHECK (image.x_dpi == 72 && image.y_dpi == 300);
  CHECK (image.x_aspect == 20 && image.y_aspect == 22);
  CHECK (image.has_camg && image.camg == (ILBM_CAMG_LACE | ILBM_CAMG_HIRES));
  CHECK (image.warnings == ILBM_WARNING_NO_PALETTE);
  ilbm_image_clear (&image);
  buf_free (&extra);

  /* BODY before BMHD, a second BMHD ignored. */
  form = group_begin (&b, ILBM_ID_FORM, ILBM_ID_ILBM);
  chunk (&b, ILBM_ID_BODY, body, sizeof body);
  {
    static const uint8_t bmhd1[20] = { 0, 8, 0, 2, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 1, 0, 8, 0, 2 };
    static const uint8_t bmhd2[20] = { 0, 9, 0, 9, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0, 1, 1, 0, 9, 0, 9 };

    chunk (&b, ILBM_ID_BMHD, bmhd1, sizeof bmhd1);
    chunk (&b, ILBM_ID_BMHD, bmhd2, sizeof bmhd2);
  }
  chunk_end (&b, form);
  CHECK (decode (&b, &image) == ILBM_OK);
  CHECK (image.width == 8 && image.height == 2 && image.planes == 1);
  CHECK (image.comment == NULL);
  CHECK (image.pixels && image.pixels[0] == 1 && image.pixels[1] == 0);
  ilbm_image_clear (&image);
  buf_free (&b);
}

/**** Damaged and invalid files ****/

static size_t
find_id (const Buf *b,
         uint32_t   id)
{
  for (size_t i = 0; i + 4 <= b->size; i++)
    {
      if (ilbm_read_be32 (b->data + i) == id)
        return i;
    }
  return 0;
}

static void
test_truncated (void)
{
  static const uint8_t cmap[6] = { 0x01, 0x02, 0x03, 0xF1, 0xF2, 0xF3 };
  static const uint8_t body[3] = { 0xFF, 0xFF, 0x80 };
  uint8_t              expected[16 * 4];
  Spec                 s = spec_init (ILBM_ID_ILBM, 16, 4, 1);
  IlbmImage            image;

  memset (expected, 0, sizeof expected);
  memset (expected, 1, 17);
  s.cmap       = cmap;
  s.cmap_bytes = sizeof cmap;
  s.body       = body;
  s.body_size  = sizeof body;
  CHECK (decode_spec (&s, &image) == ILBM_OK);
  CHECK (image.warnings == ILBM_WARNING_TRUNCATED);
  CHECK_BYTES (image.pixels, expected, sizeof expected);
  ilbm_image_clear (&image);

  /* ByteRun1 ending early. */
  {
    static const uint8_t packed[] = { 0xFE, 0xFF };

    s.compression = 1;
    s.body        = packed;
    s.body_size   = sizeof packed;
    memset (expected, 0, sizeof expected);
    memset (expected, 1, 24);
    CHECK (decode_spec (&s, &image) == ILBM_OK);
    CHECK (image.warnings == ILBM_WARNING_TRUNCATED);
    CHECK_BYTES (image.pixels, expected, sizeof expected);
    ilbm_image_clear (&image);
  }

  /* ByteRun1 overrunning the image. */
  {
    static const uint8_t packed[] = { 0xF0, 0xFF };

    s.body      = packed;
    s.body_size = sizeof packed;
    memset (expected, 1, sizeof expected);
    CHECK (decode_spec (&s, &image) == ILBM_OK);
    CHECK (image.warnings == ILBM_WARNING_BAD_COMPRESSION);
    CHECK_BYTES (image.pixels, expected, sizeof expected);
    ilbm_image_clear (&image);
  }

  /* BODY and FORM sizes past the end of the file are clamped. */
  {
    Buf    b = { 0 };
    size_t at;

    build_small (&b);
    at = find_id (&b, ILBM_ID_BODY);
    CHECK (at != 0);
    write_be32 (b.data + at + 4, 1000);
    write_be32 (b.data + 4, 0xFFFFFFF0u);
    check_small (__LINE__, decode (&b, &image), &image, 0);
    ilbm_image_clear (&image);

    /* And with the last body byte cut off. */
    b.size--;
    CHECK (decode (&b, &image) == ILBM_OK);
    CHECK (image.warnings == ILBM_WARNING_TRUNCATED);
    ilbm_image_clear (&image);
    buf_free (&b);
  }
}

static void
check_error (int         line,
             const Buf  *b,
             IlbmStatus  expected,
             const char *message_part)
{
  IlbmImage image;
  int       before = failures;

  memset (&image, 0x5A, sizeof image);
  CHECK (decode (b, &image) == expected);
  CHECK_CLEARED (image);
  CHECK (last_error[0] != '\0');
  if (message_part)
    CHECK (strstr (last_error, message_part) != NULL);
  if (failures != before)
    fprintf (stderr, "  (from check_error called at line %d, message \"%s\")\n",
             line, last_error);
}

static void
test_errors (void)
{
  static const uint8_t body[4] = { 0, 0, 0, 0 };
  Buf                  b       = { 0 };
  Spec                 s;

  /* Missing BMHD. */
  s         = spec_init (ILBM_ID_ILBM, 8, 2, 1);
  s.no_bmhd = 1;
  s.body    = body;
  s.body_size = sizeof body;
  build_form (&b, &s);
  check_error (__LINE__, &b, ILBM_ERROR_CORRUPT, "BMHD");
  buf_free (&b);

  /* BMHD too short. */
  {
    size_t form = group_begin (&b, ILBM_ID_FORM, ILBM_ID_ILBM);

    chunk (&b, ILBM_ID_BMHD, "\0\x08\0\x02\0\0\0\0\x01\0\0\0\0\0\x01\x01\0\x08\0", 19);
    chunk (&b, ILBM_ID_BODY, body, sizeof body);
    chunk_end (&b, form);
    check_error (__LINE__, &b, ILBM_ERROR_CORRUPT, "BMHD");
    buf_free (&b);
  }

  /* Missing BODY: palette-only file. */
  s.no_bmhd = 0;
  s.body    = NULL;
  build_form (&b, &s);
  check_error (__LINE__, &b, ILBM_ERROR_CORRUPT, "palette");
  buf_free (&b);

  /* Zero width. */
  s       = spec_init (ILBM_ID_ILBM, 0, 2, 1);
  s.body  = body;
  s.body_size = sizeof body;
  build_form (&b, &s);
  check_error (__LINE__, &b, ILBM_ERROR_CORRUPT, NULL);
  buf_free (&b);

  /* 65535x65535 is refused before allocating. */
  s = spec_init (ILBM_ID_ILBM, 65535, 65535, 24);
  s.body      = body;
  s.body_size = sizeof body;
  build_form (&b, &s);
  check_error (__LINE__, &b, ILBM_ERROR_TOO_LARGE, NULL);
  buf_free (&b);

  /* Unsupported plane counts. */
  {
    static const unsigned bad[] = { 0, 9, 16, 33 };

    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++)
      {
        char number[16];

        s           = spec_init (ILBM_ID_ILBM, 8, 2, bad[i]);
        s.body      = body;
        s.body_size = sizeof body;
        build_form (&b, &s);
        snprintf (number, sizeof number, "%u", bad[i]);
        check_error (__LINE__, &b, ILBM_ERROR_UNSUPPORTED, number);
        buf_free (&b);
      }
    s           = spec_init (ILBM_ID_PBM, 8, 2, 12);
    s.body      = body;
    s.body_size = sizeof body;
    build_form (&b, &s);
    check_error (__LINE__, &b, ILBM_ERROR_UNSUPPORTED, "12");
    buf_free (&b);
  }

  /* Unsupported compression. */
  s             = spec_init (ILBM_ID_ILBM, 8, 2, 1);
  s.compression = 3;
  s.body        = body;
  s.body_size   = sizeof body;
  build_form (&b, &s);
  check_error (__LINE__, &b, ILBM_ERROR_UNSUPPORTED, "compression type 3");
  buf_free (&b);

  /* Not IFF, too short, no image. */
  {
    static const char short_form[] = "FORM\0\0\0\x04ILB";
    uint32_t          x            = 12345;

    for (unsigned i = 0; i < 64; i++)
      {
        x = x * 1103515245u + 12345u;
        buf_u8 (&b, x >> 24);
      }
    check_error (__LINE__, &b, ILBM_ERROR_FORMAT, NULL);
    buf_free (&b);

    buf_put (&b, short_form, sizeof short_form - 1);
    check_error (__LINE__, &b, ILBM_ERROR_FORMAT, NULL);
    buf_free (&b);

    {
      size_t form = group_begin (&b, ILBM_ID_FORM, ILBM_MAKE_ID ('8', 'S', 'V', 'X'));

      chunk (&b, ILBM_ID_BODY, body, sizeof body);
      chunk_end (&b, form);
    }
    check_error (__LINE__, &b, ILBM_ERROR_FORMAT, NULL);
    buf_free (&b);

    /* FORM ILBM followed by garbage instead of chunks. */
    {
      size_t form = group_begin (&b, ILBM_ID_FORM, ILBM_ID_ILBM);

      x = 999;
      for (unsigned i = 0; i < 100; i++)
        {
          x = x * 1103515245u + 12345u;
          buf_u8 (&b, x >> 24);
        }
      chunk_end (&b, form);
    }
    check_error (__LINE__, &b, ILBM_ERROR_CORRUPT, NULL);
    buf_free (&b);
  }

  /* NULL error buffer. */
  {
    IlbmImage image;

    CHECK (ilbm_decode ((const uint8_t *) "garbage", 7, &image, NULL, 0) == ILBM_ERROR_FORMAT);
    CHECK_CLEARED (image);
  }
}

int
main (int    argc,
      char **argv)
{
  if (argc > 1)
    seed_dir = argv[1];

  test_indexed_basic ();
  test_runs_cross_rows ();
  test_mask_plane ();
  test_transparent_color ();
  test_ehb ();
  test_camg_zero_prevents_guess ();
  test_ham6 ();
  test_ham8 ();
  test_deep ();
  test_pbm ();
  test_acbm ();
  test_rgbn ();
  test_rgb8 ();
  test_dest ();
  test_vdat ();
  test_containers ();
  test_palettes ();
  test_metadata ();
  test_truncated ();
  test_errors ();

  if (failures)
    {
      fprintf (stderr, "%d check(s) failed\n", failures);
      return 1;
    }
  printf ("All decoder tests passed\n");
  return 0;
}
