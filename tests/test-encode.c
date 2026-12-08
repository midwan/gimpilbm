/*
 * Unit tests for the ILBM encoder: checks the bytes ilbm_encode() writes.
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 as published by
 * the Free Software Foundation. See the file COPYING.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ilbm-private.h"
#include "ilbm-ham.h"

static int failures;

#define CHECK(cond)                                                     \
  do                                                                    \
    {                                                                   \
      if (!(cond))                                                      \
        {                                                               \
          fprintf (stderr, "%s:%d: check failed: %s\n",                 \
                   __FILE__, __LINE__, #cond);                          \
          failures++;                                                   \
        }                                                               \
    }                                                                   \
  while (0)

#define CHECK_EQ(a, b)                                                  \
  do                                                                    \
    {                                                                   \
      const long long check_a = (long long) (a);                        \
      const long long check_b = (long long) (b);                        \
                                                                        \
      if (check_a != check_b)                                           \
        {                                                               \
          fprintf (stderr, "%s:%d: %s == %s failed: %lld != %lld\n",    \
                   __FILE__, __LINE__, #a, #b, check_a, check_b);       \
          failures++;                                                   \
        }                                                               \
    }                                                                   \
  while (0)

#define CHECK_MEM(a, b, n)                                              \
  do                                                                    \
    {                                                                   \
      if (memcmp ((a), (b), (n)) != 0)                                  \
        {                                                               \
          fprintf (stderr, "%s:%d: %s and %s differ\n",                 \
                   __FILE__, __LINE__, #a, #b);                         \
          failures++;                                                   \
        }                                                               \
    }                                                                   \
  while (0)

/**** Parsing the output ****/

typedef struct
{
  uint32_t       id;
  uint32_t       size;
  const uint8_t *data;
} Chunk;

typedef struct
{
  uint8_t *file;
  size_t   file_size;
  uint32_t type;
  Chunk    chunks[16];
  int      count;
} Parsed;

/* Checks the FORM layout and lists its chunks. Returns 0 on bad layout. */
static int
parse_file (uint8_t *file,
            size_t   size,
            Parsed  *p)
{
  size_t pos = 12;

  memset (p, 0, sizeof *p);
  p->file      = file;
  p->file_size = size;
  if (size < 12 || ilbm_read_be32 (file) != ILBM_ID_FORM)
    return 0;
  if (ilbm_read_be32 (file + 4) != size - 8)
    return 0;
  if (size & 1)
    return 0;
  p->type = ilbm_read_be32 (file + 8);
  while (pos < size)
    {
      Chunk *c;

      if (size - pos < 8 || p->count == 16)
        return 0;
      c = &p->chunks[p->count++];
      c->id   = ilbm_read_be32 (file + pos);
      c->size = ilbm_read_be32 (file + pos + 4);
      c->data = file + pos + 8;
      pos += 8;
      if (c->size > size - pos)
        return 0;
      pos += c->size;
      if (c->size & 1)
        {
          if (pos >= size || file[pos] != 0)
            return 0;
          pos++;
        }
    }
  return 1;
}

static const Chunk *
find_chunk (const Parsed *p,
            uint32_t      id)
{
  for (int i = 0; i < p->count; i++)
    {
      if (p->chunks[i].id == id)
        return &p->chunks[i];
    }
  return NULL;
}

/* Encodes and parses; returns the status. p->file must be freed. */
static IlbmStatus
encode (const IlbmImage         *image,
        const IlbmEncodeOptions *options,
        Parsed                  *p)
{
  uint8_t   *out  = NULL;
  size_t     size = 0;
  char       error[256] = "";
  IlbmStatus status;

  memset (p, 0, sizeof *p);
  status = ilbm_encode (image, options, &out, &size, error, sizeof error);
  if (status != ILBM_OK)
    {
      CHECK (out == NULL);
      CHECK (error[0] != '\0');
      return status;
    }
  if (!parse_file (out, size, p))
    {
      fprintf (stderr, "bad IFF layout\n");
      failures++;
    }
  p->file = out;
  return status;
}

static void
parsed_free (Parsed *p)
{
  free (p->file);
  p->file = NULL;
}

static unsigned
bmhd_u8 (const Parsed *p,
         size_t        offset)
{
  const Chunk *c = find_chunk (p, ILBM_ID_BMHD);

  return c ? c->data[offset] : 0xFFFF;
}

static unsigned
bmhd_u16 (const Parsed *p,
          size_t        offset)
{
  const Chunk *c = find_chunk (p, ILBM_ID_BMHD);

  return c ? ilbm_read_be16 (c->data + offset) : 0xFFFFFF;
}

#define BMHD_PLANES(p)      bmhd_u8 (p, 8)
#define BMHD_MASKING(p)     bmhd_u8 (p, 9)
#define BMHD_COMPRESSION(p) bmhd_u8 (p, 10)
#define BMHD_TRANSPARENT(p) bmhd_u16 (p, 12)
#define BMHD_FLAGS(p)       bmhd_u8 (p, 11)

static uint32_t
camg_value (const Parsed *p)
{
  const Chunk *c = find_chunk (p, ILBM_ID_CAMG);

  if (!c || c->size != 4)
    return 0xDEADBEEF;
  return ilbm_read_be32 (c->data);
}

static unsigned
cmap_entries (const Parsed *p)
{
  const Chunk *c = find_chunk (p, ILBM_ID_CMAP);

  return c ? c->size / 3 : 0;
}

/*
 * Reads a planar body into one value per pixel (bit n = plane n).
 * Returns 0 if the body does not hold exactly the expected data.
 */
static int
read_planar (const Parsed *p,
             uint32_t      width,
             uint32_t      height,
             unsigned      planes,
             uint32_t     *values)
{
  const Chunk *body      = find_chunk (p, ILBM_ID_BODY);
  const size_t row_bytes = ilbm_row_bytes (width);
  const int    packed    = BMHD_COMPRESSION (p) == 1;
  uint8_t      row[64];
  size_t       pos       = 0;

  if (!body || row_bytes > sizeof row)
    return 0;
  memset (values, 0, (size_t) width * height * sizeof *values);
  for (uint32_t y = 0; y < height; y++)
    {
      for (unsigned plane = 0; plane < planes; plane++)
        {
          if (packed)
            {
              size_t   produced = 0;
              unsigned warnings = 0;

              pos += ilbm_byterun1_unpack (body->data + pos, body->size - pos,
                                           row, row_bytes, &produced, &warnings);
              if (produced != row_bytes || warnings)
                return 0;
            }
          else
            {
              if (body->size - pos < row_bytes)
                return 0;
              memcpy (row, body->data + pos, row_bytes);
              pos += row_bytes;
            }
          for (uint32_t x = 0; x < width; x++)
            {
              if (row[x >> 3] & (0x80 >> (x & 7)))
                values[y * width + x] |= (uint32_t) 1 << plane;
            }
          /* Pad bits are zero. */
          for (uint32_t x = width; x < row_bytes * 8; x++)
            {
              if (row[x >> 3] & (0x80 >> (x & 7)))
                return 0;
            }
        }
    }
  return pos == body->size;
}

/**** Building images ****/

static void
make_image (IlbmImage *image,
            uint32_t   width,
            uint32_t   height,
            IlbmColor  color,
            int        has_alpha)
{
  ilbm_image_init (image);
  image->width     = width;
  image->height    = height;
  image->color     = color;
  image->has_alpha = has_alpha;
  image->pixels    = calloc ((size_t) width * height, ilbm_bytes_per_pixel (image));
  if (!image->pixels)
    {
      fprintf (stderr, "out of memory\n");
      exit (2);
    }
}

static void
set_gray_palette (IlbmImage *image,
                  unsigned   count)
{
  image->palette_size = count;
  for (unsigned i = 0; i < count; i++)
    {
      image->palette[i * 3 + 0] = (uint8_t) (i * 3 + 1);
      image->palette[i * 3 + 1] = (uint8_t) (i * 5 + 2);
      image->palette[i * 3 + 2] = (uint8_t) (i * 7 + 3);
    }
}

static IlbmEncodeOptions
default_options (void)
{
  IlbmEncodeOptions options;

  ilbm_encode_options_init (&options);
  return options;
}

/**** Tests ****/

static void
test_options_init (void)
{
  IlbmEncodeOptions o;

  memset (&o, 0xAA, sizeof o);
  ilbm_encode_options_init (&o);
  CHECK_EQ (o.format, ILBM_FORMAT_AUTO);
  CHECK_EQ (o.compress, 1);
  CHECK_EQ (o.detect_ehb, 1);
  CHECK_EQ (o.mask, ILBM_MASK_PLANE);
  CHECK_EQ (o.alpha_threshold, 128);
  CHECK_EQ (o.transparent_index, 0);
}

/* A 4x2 image with 4 colors: the plane layout is known. */
static void
test_known_planes (void)
{
  static const uint8_t pixels[] = { 0, 1, 2, 3, 3, 2, 1, 0 };
  static const uint8_t raw_body[] = { 0x50, 0x00, 0x30, 0x00, 0xA0, 0x00, 0xC0, 0x00 };
  static const uint8_t packed_body[] = { 0x01, 0x50, 0x00, 0x01, 0x30, 0x00,
                                         0x01, 0xA0, 0x00, 0x01, 0xC0, 0x00 };
  IlbmImage         image;
  IlbmEncodeOptions o = default_options ();
  Parsed            p;
  const Chunk      *c;

  make_image (&image, 4, 2, ILBM_COLOR_INDEXED, 0);
  memcpy (image.pixels, pixels, sizeof pixels);
  set_gray_palette (&image, 4);

  o.compress = 0;
  CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
  CHECK_EQ (p.type, ILBM_ID_ILBM);
  CHECK_EQ (p.count, 4);
  CHECK_EQ (p.chunks[0].id, ILBM_ID_BMHD);
  CHECK_EQ (p.chunks[1].id, ILBM_ID_CMAP);
  CHECK_EQ (p.chunks[2].id, ILBM_ID_CAMG);
  CHECK_EQ (p.chunks[3].id, ILBM_ID_BODY);

  c = find_chunk (&p, ILBM_ID_BMHD);
  CHECK (c != NULL);
  if (c)
    {
      static const uint8_t bmhd[20] = { 0, 4, 0, 2, 0, 0, 0, 0, 2, 0, 0, 0x80,
                                        0, 0, 1, 1, 0, 4, 0, 2 };

      CHECK_EQ (c->size, 20);
      CHECK_MEM (c->data, bmhd, 20);
    }
  c = find_chunk (&p, ILBM_ID_CMAP);
  CHECK (c && c->size == 12);
  if (c)
    CHECK_MEM (c->data, image.palette, 12);
  CHECK_EQ (camg_value (&p), 0);
  c = find_chunk (&p, ILBM_ID_BODY);
  CHECK (c && c->size == sizeof raw_body);
  if (c && c->size == sizeof raw_body)
    CHECK_MEM (c->data, raw_body, sizeof raw_body);
  CHECK (find_chunk (&p, ILBM_ID_DPI) == NULL);
  CHECK (find_chunk (&p, ILBM_ID_ANNO) == NULL);
  parsed_free (&p);

  o.compress = 1;
  CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
  CHECK_EQ (BMHD_COMPRESSION (&p), 1);
  c = find_chunk (&p, ILBM_ID_BODY);
  CHECK (c && c->size == sizeof packed_body);
  if (c && c->size == sizeof packed_body)
    CHECK_MEM (c->data, packed_body, sizeof packed_body);
  parsed_free (&p);

  ilbm_image_clear (&image);
}

/* A larger image: packed and raw bodies give the same pixels. */
static void
test_compression (void)
{
  IlbmImage         image;
  IlbmEncodeOptions o = default_options ();
  Parsed            raw, packed;
  uint32_t          values[45 * 7];

  make_image (&image, 45, 7, ILBM_COLOR_INDEXED, 0);
  set_gray_palette (&image, 23);
  for (size_t i = 0; i < 45 * 7; i++)
    image.pixels[i] = (uint8_t) (i < 100 ? 5 : (i * 7) % 23);

  o.compress = 0;
  CHECK_EQ (encode (&image, &o, &raw), ILBM_OK);
  o.compress = 1;
  CHECK_EQ (encode (&image, &o, &packed), ILBM_OK);
  CHECK_EQ (BMHD_PLANES (&raw), 5);
  CHECK_EQ (BMHD_COMPRESSION (&raw), 0);
  CHECK_EQ (BMHD_COMPRESSION (&packed), 1);
  CHECK_EQ (find_chunk (&raw, ILBM_ID_BODY)->size, ilbm_row_bytes (45) * 5 * 7);
  CHECK (find_chunk (&packed, ILBM_ID_BODY)->size < find_chunk (&raw, ILBM_ID_BODY)->size);

  CHECK (read_planar (&raw, 45, 7, 5, values));
  for (size_t i = 0; i < 45 * 7; i++)
    CHECK_EQ (values[i], image.pixels[i]);
  CHECK (read_planar (&packed, 45, 7, 5, values));
  for (size_t i = 0; i < 45 * 7; i++)
    CHECK_EQ (values[i], image.pixels[i]);
  parsed_free (&raw);
  parsed_free (&packed);
  ilbm_image_clear (&image);
}

/* Odd chunks are padded; DPI, ANNO and aspect. */
static void
test_metadata (void)
{
  IlbmImage         image;
  IlbmEncodeOptions o = default_options ();
  Parsed            p;
  const Chunk      *c;

  make_image (&image, 3, 1, ILBM_COLOR_INDEXED, 0);
  set_gray_palette (&image, 3);
  image.comment  = malloc (4);
  memcpy (image.comment, "abc", 4);
  image.x_dpi    = 72;
  image.y_dpi    = 300;
  image.x_aspect = 10;
  image.y_aspect = 11;

  CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
  CHECK_EQ (p.count, 6);
  CHECK_EQ (p.chunks[0].id, ILBM_ID_BMHD);
  CHECK_EQ (p.chunks[1].id, ILBM_ID_CMAP);
  CHECK_EQ (p.chunks[2].id, ILBM_ID_CAMG);
  CHECK_EQ (p.chunks[3].id, ILBM_ID_DPI);
  CHECK_EQ (p.chunks[4].id, ILBM_ID_ANNO);
  CHECK_EQ (p.chunks[5].id, ILBM_ID_BODY);
  /* CMAP of 3 entries: 9 bytes plus a pad byte that the size leaves out. */
  c = find_chunk (&p, ILBM_ID_CMAP);
  CHECK (c && c->size == 9 && c->data[9] == 0);
  c = find_chunk (&p, ILBM_ID_ANNO);
  CHECK (c && c->size == 3 && memcmp (c->data, "abc", 3) == 0 && c->data[3] == 0);
  c = find_chunk (&p, ILBM_ID_DPI);
  CHECK (c && c->size == 4 && ilbm_read_be16 (c->data) == 72 &&
         ilbm_read_be16 (c->data + 2) == 300);
  CHECK_EQ (bmhd_u8 (&p, 14), 10);
  CHECK_EQ (bmhd_u8 (&p, 15), 11);
  /* FORM size counts the pad bytes. */
  CHECK_EQ (ilbm_read_be32 (p.file + 4), p.file_size - 8);
  parsed_free (&p);

  /* One DPI value missing, empty comment, one aspect value missing. */
  image.y_dpi      = 0;
  image.comment[0] = '\0';
  image.y_aspect   = 0;
  CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
  CHECK (find_chunk (&p, ILBM_ID_DPI) == NULL);
  CHECK (find_chunk (&p, ILBM_ID_ANNO) == NULL);
  CHECK_EQ (bmhd_u8 (&p, 14), 1);
  CHECK_EQ (bmhd_u8 (&p, 15), 1);
  parsed_free (&p);

  ilbm_image_clear (&image);
}

static void
test_plane_counts (void)
{
  static const unsigned sizes[]  = { 1, 2, 3, 4, 5, 17, 32, 33, 65, 128, 129, 256 };
  static const unsigned planes[] = { 1, 1, 2, 2, 3, 5,  5,  6,  7,  7,   8,   8 };

  for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++)
    {
      IlbmImage         image;
      IlbmEncodeOptions o = default_options ();
      Parsed            p;

      make_image (&image, 5, 2, ILBM_COLOR_INDEXED, 0);
      set_gray_palette (&image, sizes[i]);
      image.pixels[9] = (uint8_t) (sizes[i] - 1);
      CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
      CHECK_EQ (BMHD_PLANES (&p), planes[i]);
      CHECK_EQ (cmap_entries (&p), sizes[i]);
      CHECK_EQ (BMHD_FLAGS (&p), ILBM_BMHD_FLAG_CMAPOK);
      CHECK_EQ (camg_value (&p), 0);
      parsed_free (&p);
      ilbm_image_clear (&image);
    }
}

static void
make_ehb_palette (IlbmImage *image,
                  unsigned   count,
                  int        twelve_bit)
{
  image->palette_size = count;
  for (unsigned i = 0; i < 32 * 3; i++)
    image->palette[i] = twelve_bit ? (uint8_t) (((i * 7) & 15) * 0x11)
                                   : (uint8_t) (i * 37 + 11);
  for (unsigned i = 32 * 3; i < count * 3; i++)
    image->palette[i] = ilbm_ehb_half (image->palette[i - 32 * 3], twelve_bit);
}

static void
test_ehb (void)
{
  IlbmImage         image;
  IlbmEncodeOptions o = default_options ();
  Parsed            p;
  const Chunk      *c;
  uint32_t          values[8 * 8];

  make_image (&image, 8, 8, ILBM_COLOR_INDEXED, 0);
  for (unsigned i = 0; i < 64; i++)
    image.pixels[i] = (uint8_t) i;

  /* c >> 1 rule, 64 entries. */
  make_ehb_palette (&image, 64, 0);
  CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
  CHECK_EQ (BMHD_PLANES (&p), 6);
  CHECK_EQ (cmap_entries (&p), 32);
  c = find_chunk (&p, ILBM_ID_CMAP);
  if (c)
    CHECK_MEM (c->data, image.palette, 96);
  CHECK_EQ (camg_value (&p), ILBM_CAMG_EHB);
  CHECK_EQ (BMHD_FLAGS (&p), ILBM_BMHD_FLAG_CMAPOK);
  CHECK (read_planar (&p, 8, 8, 6, values));
  for (unsigned i = 0; i < 64; i++)
    CHECK_EQ (values[i], i);
  parsed_free (&p);

  /* Detection off: a 64-color palette. */
  o.detect_ehb = 0;
  CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
  CHECK_EQ (BMHD_PLANES (&p), 6);
  CHECK_EQ (cmap_entries (&p), 64);
  CHECK_EQ (camg_value (&p), 0);
  CHECK_EQ (BMHD_FLAGS (&p), ILBM_BMHD_FLAG_CMAPOK);
  parsed_free (&p);
  o.detect_ehb = 1;

  /* 12-bit rule: CMAP in 12-bit register form. */
  make_ehb_palette (&image, 64, 1);
  CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
  CHECK_EQ (BMHD_PLANES (&p), 6);
  CHECK_EQ (cmap_entries (&p), 32);
  CHECK_EQ (camg_value (&p), ILBM_CAMG_EHB);
  CHECK_EQ (BMHD_FLAGS (&p), 0);
  c = find_chunk (&p, ILBM_ID_CMAP);
  if (c)
    {
      uint8_t cmap[96];

      memcpy (cmap, c->data, 96);
      CHECK (ilbm_palette_is_12bit (cmap, 32));
      ilbm_palette_expand_12bit (cmap, 32);
      CHECK_MEM (cmap, image.palette, 96);
    }
  parsed_free (&p);

  /* 12-bit halves, but a base entry with unequal nibbles: no EHB. */
  make_ehb_palette (&image, 64, 1);
  image.palette[5] = 0xF0;
  image.palette[32 * 3 + 5] = ilbm_ehb_half (0xF0, 1);
  CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
  CHECK_EQ (cmap_entries (&p), 64);
  CHECK_EQ (camg_value (&p), 0);
  parsed_free (&p);

  /* 40 entries; pixels only up to 39. */
  for (unsigned i = 0; i < 64; i++)
    image.pixels[i] = (uint8_t) (i % 40);
  make_ehb_palette (&image, 40, 0);
  CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
  CHECK_EQ (BMHD_PLANES (&p), 6);
  CHECK_EQ (cmap_entries (&p), 32);
  CHECK_EQ (camg_value (&p), ILBM_CAMG_EHB);
  parsed_free (&p);

  /* One wrong upper entry: no EHB. */
  image.palette[35 * 3 + 1] ^= 1;
  CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
  CHECK_EQ (BMHD_PLANES (&p), 6);
  CHECK_EQ (cmap_entries (&p), 40);
  CHECK_EQ (camg_value (&p), 0);
  parsed_free (&p);

  /* 32 entries are not EHB. */
  for (unsigned i = 0; i < 64; i++)
    image.pixels[i] = (uint8_t) (i % 32);
  make_ehb_palette (&image, 32, 0);
  CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
  CHECK_EQ (BMHD_PLANES (&p), 5);
  CHECK_EQ (camg_value (&p), 0);
  parsed_free (&p);

  /* 65 entries are not EHB either. */
  make_ehb_palette (&image, 64, 0);
  image.palette_size = 65;
  CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
  CHECK_EQ (BMHD_PLANES (&p), 7);
  CHECK_EQ (cmap_entries (&p), 65);
  CHECK_EQ (camg_value (&p), 0);
  parsed_free (&p);

  /* has_camg: EHB bit added, foreign HAM bit removed. */
  make_ehb_palette (&image, 64, 0);
  image.has_camg = 1;
  image.camg     = ILBM_CAMG_HAM | ILBM_CAMG_LACE;
  CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
  CHECK_EQ (camg_value (&p), ILBM_CAMG_EHB | ILBM_CAMG_LACE);
  parsed_free (&p);

  ilbm_image_clear (&image);
}

static void
test_camg (void)
{
  static const struct
  {
    uint32_t width, height, camg;
  } cases[] = {
    { 399, 329, 0 },
    { 400, 329, ILBM_CAMG_HIRES },
    { 399, 330, ILBM_CAMG_LACE },
    { 640, 512, ILBM_CAMG_HIRES | ILBM_CAMG_LACE },
  };

  for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++)
    {
      IlbmImage         image;
      IlbmEncodeOptions o = default_options ();
      Parsed            p;

      make_image (&image, cases[i].width, cases[i].height, ILBM_COLOR_INDEXED, 0);
      set_gray_palette (&image, 2);
      CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
      CHECK_EQ (camg_value (&p), cases[i].camg);
      parsed_free (&p);

      /* has_camg replaces the guess, even with value 0. */
      image.has_camg = 1;
      image.camg     = 0;
      CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
      CHECK_EQ (camg_value (&p), 0);
      parsed_free (&p);

      image.camg = ILBM_CAMG_HAM | ILBM_CAMG_EHB | 0x1000;
      CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
      CHECK_EQ (camg_value (&p), 0x1000);
      parsed_free (&p);

      /* HAM6: HAM bit set, EHB removed. */
      image.camg = ILBM_CAMG_EHB | ILBM_CAMG_HIRES;
      o.format   = ILBM_FORMAT_HAM6;
      CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
      CHECK_EQ (camg_value (&p), ILBM_CAMG_HAM | ILBM_CAMG_HIRES);
      parsed_free (&p);

      image.has_camg = 0;
      o.format       = ILBM_FORMAT_HAM8;
      CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
      CHECK_EQ (camg_value (&p), ILBM_CAMG_HAM | cases[i].camg);
      parsed_free (&p);

      /* No CAMG without a CMAP. */
      o.format = ILBM_FORMAT_PBM;
      CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
      CHECK (find_chunk (&p, ILBM_ID_CAMG) == NULL);
      parsed_free (&p);
      o.format = ILBM_FORMAT_RGBN;
      CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
      CHECK (find_chunk (&p, ILBM_ID_CAMG) == NULL);
      CHECK (find_chunk (&p, ILBM_ID_CMAP) == NULL);
      parsed_free (&p);

      ilbm_image_clear (&image);
    }
}

/* Indexed image with alpha: 5x1, pixels 1 2 3 1 0, second and fifth transparent. */
static void
make_alpha_image (IlbmImage *image)
{
  static const uint8_t pixels[] = { 1, 255, 2, 10, 3, 128, 1, 200, 0, 127 };

  make_image (image, 5, 1, ILBM_COLOR_INDEXED, 1);
  memcpy (image->pixels, pixels, sizeof pixels);
  set_gray_palette (image, 4);
}

static void
test_indexed_masks (void)
{
  IlbmImage         image;
  IlbmEncodeOptions o = default_options ();
  Parsed            p;
  uint32_t          values[5];
  const Chunk      *c;

  make_alpha_image (&image);

  /* Mask plane: bit 2 is the mask. */
  CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
  CHECK_EQ (BMHD_PLANES (&p), 2);
  CHECK_EQ (BMHD_MASKING (&p), ILBM_MASKING_HAS_MASK);
  CHECK_EQ (BMHD_TRANSPARENT (&p), 0);
  CHECK (read_planar (&p, 5, 1, 3, values));
  CHECK_EQ (values[0], 1 | 4);
  CHECK_EQ (values[1], 2);
  CHECK_EQ (values[2], 3 | 4);
  CHECK_EQ (values[3], 1 | 4);
  CHECK_EQ (values[4], 0);
  parsed_free (&p);

  /* Threshold decides. */
  o.alpha_threshold = 11;
  CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
  CHECK (read_planar (&p, 5, 1, 3, values));
  CHECK_EQ (values[1], 2);
  CHECK_EQ (values[4], 0 | 4);
  parsed_free (&p);
  o.alpha_threshold = 128;

  /* No mask. */
  o.mask = ILBM_MASK_NONE;
  CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
  CHECK_EQ (BMHD_MASKING (&p), 0);
  CHECK (read_planar (&p, 5, 1, 2, values));
  CHECK_EQ (values[1], 2);
  parsed_free (&p);

  /* Transparent color within the palette. */
  o.mask              = ILBM_MASK_COLOR;
  o.transparent_index = 3;
  CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
  CHECK_EQ (BMHD_PLANES (&p), 2);
  CHECK_EQ (BMHD_MASKING (&p), ILBM_MASKING_TRANSPARENT_COLOR);
  CHECK_EQ (BMHD_TRANSPARENT (&p), 3);
  CHECK_EQ (cmap_entries (&p), 4);
  CHECK (read_planar (&p, 5, 1, 2, values));
  CHECK_EQ (values[0], 1);
  CHECK_EQ (values[1], 3);
  CHECK_EQ (values[2], 3);
  CHECK_EQ (values[3], 1);
  CHECK_EQ (values[4], 3);
  parsed_free (&p);

  /* Transparent index past the palette: padded with black. */
  o.transparent_index = 9;
  CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
  CHECK_EQ (BMHD_PLANES (&p), 4);
  CHECK_EQ (BMHD_TRANSPARENT (&p), 9);
  CHECK_EQ (cmap_entries (&p), 10);
  c = find_chunk (&p, ILBM_ID_CMAP);
  if (c && c->size == 30)
    {
      static const uint8_t black[18];

      CHECK_MEM (c->data, image.palette, 12);
      CHECK_MEM (c->data + 12, black, 18);
    }
  CHECK (read_planar (&p, 5, 1, 4, values));
  CHECK_EQ (values[1], 9);
  CHECK_EQ (values[4], 9);
  CHECK_EQ (values[2], 3);
  parsed_free (&p);
  /* The caller's palette is untouched. */
  CHECK_EQ (image.palette_size, 4);

  /* Without alpha, the color is still masked. */
  image.has_alpha = 0;
  image.pixels[0] = 1; image.pixels[1] = 2; image.pixels[2] = 3;
  image.pixels[3] = 1; image.pixels[4] = 0;
  o.transparent_index = 2;
  CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
  CHECK_EQ (BMHD_MASKING (&p), ILBM_MASKING_TRANSPARENT_COLOR);
  CHECK_EQ (BMHD_TRANSPARENT (&p), 2);
  CHECK (read_planar (&p, 5, 1, 2, values));
  CHECK_EQ (values[0], 1);
  CHECK_EQ (values[1], 2);
  CHECK_EQ (values[2], 3);
  parsed_free (&p);

  /* Mask plane without alpha: nothing. */
  o.mask = ILBM_MASK_PLANE;
  CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
  CHECK_EQ (BMHD_MASKING (&p), 0);
  CHECK (read_planar (&p, 5, 1, 2, values));
  parsed_free (&p);

  ilbm_image_clear (&image);
}

static void
test_truecolor (void)
{
  static const uint8_t pixels[] = { 0x01, 0x80, 0xFF, 0, 0, 0, 0xAA, 0x55, 0x0F };
  static const uint8_t alpha_pixels[] = { 0x01, 0x80, 0xFF, 255, 0, 0, 0, 0,
                                          0xAA, 0x55, 0x0F, 128 };
  IlbmImage         image;
  IlbmEncodeOptions o = default_options ();
  Parsed            p;
  uint32_t          values[3];

  make_image (&image, 3, 1, ILBM_COLOR_RGB, 0);
  memcpy (image.pixels, pixels, sizeof pixels);
  o.compress = 0;
  CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
  CHECK_EQ (p.count, 2);
  CHECK_EQ (BMHD_PLANES (&p), 24);
  CHECK_EQ (BMHD_FLAGS (&p), 0);
  CHECK_EQ (BMHD_MASKING (&p), 0);
  CHECK (find_chunk (&p, ILBM_ID_CMAP) == NULL);
  CHECK (find_chunk (&p, ILBM_ID_CAMG) == NULL);
  CHECK_EQ (find_chunk (&p, ILBM_ID_BODY)->size, 24 * 2);
  /* Plane R0 holds bit 0 of red: pixel 0 only. */
  CHECK_EQ (find_chunk (&p, ILBM_ID_BODY)->data[0], 0x80);
  CHECK (read_planar (&p, 3, 1, 24, values));
  CHECK_EQ (values[0], 0xFF8001);
  CHECK_EQ (values[1], 0);
  CHECK_EQ (values[2], 0x0F55AA);
  parsed_free (&p);
  ilbm_image_clear (&image);

  make_image (&image, 3, 1, ILBM_COLOR_RGB, 1);
  memcpy (image.pixels, alpha_pixels, sizeof alpha_pixels);
  for (int m = ILBM_MASK_PLANE; m <= ILBM_MASK_COLOR; m++)
    {
      o.mask     = (IlbmMask) m;
      o.compress = m == ILBM_MASK_COLOR;
      CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
      CHECK_EQ (BMHD_PLANES (&p), 24);
      CHECK_EQ (BMHD_MASKING (&p), ILBM_MASKING_HAS_MASK);
      CHECK_EQ (BMHD_TRANSPARENT (&p), 0);
      CHECK (read_planar (&p, 3, 1, 25, values));
      CHECK_EQ (values[0], 0x1FF8001);
      CHECK_EQ (values[1], 0);
      CHECK_EQ (values[2], 0x10F55AA);
      parsed_free (&p);
    }
  o.mask = ILBM_MASK_NONE;
  CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
  CHECK_EQ (BMHD_MASKING (&p), 0);
  CHECK (read_planar (&p, 3, 1, 24, values));
  parsed_free (&p);
  ilbm_image_clear (&image);
}

static void
test_pbm (void)
{
  static const uint8_t raw_body[] = { 7, 8, 9, 9, 7, 7, 7, 7 };
  static const uint8_t packed_body[] = { 3, 7, 8, 9, 9, 0xFD, 7 };
  IlbmImage         image;
  IlbmEncodeOptions o = default_options ();
  Parsed            p;
  const Chunk      *c;

  make_image (&image, 3, 2, ILBM_COLOR_INDEXED, 0);
  set_gray_palette (&image, 10);
  memcpy (image.pixels, "\7\10\11\7\7\7", 6);
  o.format   = ILBM_FORMAT_PBM;
  o.compress = 0;
  CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
  CHECK_EQ (p.type, ILBM_ID_PBM);
  CHECK_EQ (BMHD_FLAGS (&p), ILBM_BMHD_FLAG_CMAPOK);
  CHECK_EQ (BMHD_PLANES (&p), 8);
  CHECK_EQ (BMHD_COMPRESSION (&p), 0);
  CHECK_EQ (BMHD_MASKING (&p), 0);
  CHECK_EQ (cmap_entries (&p), 10);
  CHECK (find_chunk (&p, ILBM_ID_CAMG) == NULL);
  c = find_chunk (&p, ILBM_ID_BODY);
  CHECK (c && c->size == sizeof raw_body);
  if (c && c->size == sizeof raw_body)
    CHECK_MEM (c->data, raw_body, sizeof raw_body);
  parsed_free (&p);

  o.compress = 1;
  CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
  CHECK_EQ (BMHD_COMPRESSION (&p), 1);
  c = find_chunk (&p, ILBM_ID_BODY);
  CHECK (c && c->size == sizeof packed_body);
  if (c && c->size == sizeof packed_body)
    CHECK_MEM (c->data, packed_body, sizeof packed_body);
  parsed_free (&p);
  ilbm_image_clear (&image);

  /* The pad byte copies the last pixel and never starts a code: FFmpeg
   * unpacks only width bytes per row. */
  {
    static const uint8_t one[] = { 0xFF, 5 };
    static const uint8_t run[] = { 0x00, 1, 0x82, 2, 0xFF, 2 };

    make_image (&image, 1, 1, ILBM_COLOR_INDEXED, 0);
    set_gray_palette (&image, 10);
    image.pixels[0] = 5;
    CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
    c = find_chunk (&p, ILBM_ID_BODY);
    CHECK (c && c->size == sizeof one);
    if (c && c->size == sizeof one)
      CHECK_MEM (c->data, one, sizeof one);
    parsed_free (&p);
    ilbm_image_clear (&image);

    /* 1, then 128 x 2: the 128-byte run ends at the last pixel. */
    make_image (&image, 129, 1, ILBM_COLOR_INDEXED, 0);
    set_gray_palette (&image, 10);
    memset (image.pixels, 2, 129);
    image.pixels[0] = 1;
    CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
    c = find_chunk (&p, ILBM_ID_BODY);
    CHECK (c && c->size == sizeof run);
    if (c && c->size == sizeof run)
      CHECK_MEM (c->data, run, sizeof run);
    parsed_free (&p);
    ilbm_image_clear (&image);

    /* 3 x 3, then 128 different bytes: the literal ends at the last pixel. */
    make_image (&image, 131, 1, ILBM_COLOR_INDEXED, 0);
    set_gray_palette (&image, 10);
    for (uint32_t x = 0; x < 131; x++)
      image.pixels[x] = (uint8_t) (x < 3 ? 3 : 4 + (x & 1));
    CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
    c = find_chunk (&p, ILBM_ID_BODY);
    CHECK (c && c->size == 2 + 128 + 2);
    if (c && c->size == 2 + 128 + 2)
      {
        uint8_t  row[132];
        size_t   produced = 0;
        unsigned warnings = 0;

        CHECK_EQ (c->data[0], 0xFE);
        CHECK_EQ (c->data[2], 126);
        CHECK_EQ (c->data[130], 0xFF);
        CHECK_EQ (c->data[131], image.pixels[130]);
        CHECK_EQ (ilbm_byterun1_unpack (c->data, c->size, row, sizeof row,
                                        &produced, &warnings), c->size);
        CHECK_EQ (produced, 132);
        CHECK_MEM (row, image.pixels, 131);
        CHECK_EQ (row[131], image.pixels[130]);
      }
    parsed_free (&p);
    ilbm_image_clear (&image);
  }

  /* Mask plane falls back to the transparent color. */
  make_alpha_image (&image);
  o.compress          = 0;
  o.mask              = ILBM_MASK_PLANE;
  o.transparent_index = 2;
  CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
  CHECK_EQ (BMHD_MASKING (&p), ILBM_MASKING_TRANSPARENT_COLOR);
  CHECK_EQ (BMHD_TRANSPARENT (&p), 2);
  c = find_chunk (&p, ILBM_ID_BODY);
  CHECK (c && c->size == 6);
  if (c && c->size == 6)
    CHECK_MEM (c->data, "\1\2\3\1\2\2", 6);
  parsed_free (&p);

  /* Padding the palette up to the transparent index. */
  o.mask              = ILBM_MASK_COLOR;
  o.transparent_index = 200;
  CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
  CHECK_EQ (BMHD_PLANES (&p), 8);
  CHECK_EQ (cmap_entries (&p), 201);
  CHECK_EQ (BMHD_TRANSPARENT (&p), 200);
  parsed_free (&p);
  ilbm_image_clear (&image);
}

/* Returns the BODY of an RGBN/RGB8 encoding of image; p must be freed. */
static const Chunk *
encode_rgbx (IlbmImage  *image,
             IlbmFormat  format,
             IlbmMask    mask,
             Parsed     *p)
{
  IlbmEncodeOptions o = default_options ();

  o.format = format;
  o.mask   = mask;
  CHECK_EQ (encode (image, &o, p), ILBM_OK);
  CHECK_EQ (p->type, format == ILBM_FORMAT_RGBN ? ILBM_ID_RGBN : ILBM_ID_RGB8);
  CHECK_EQ (BMHD_PLANES (p), format == ILBM_FORMAT_RGBN ? 13 : 25);
  CHECK_EQ (BMHD_COMPRESSION (p), 4);
  CHECK_EQ (BMHD_FLAGS (p), 0);
  CHECK_EQ (BMHD_MASKING (p), 0);
  CHECK (find_chunk (p, ILBM_ID_CMAP) == NULL);
  CHECK (find_chunk (p, ILBM_ID_CAMG) == NULL);
  return find_chunk (p, ILBM_ID_BODY);
}

static void
test_rgbn_rgb8 (void)
{
  IlbmImage    image;
  Parsed       p;
  const Chunk *c;

  /* 10x2 of one color: one run per row, count 10 in an extra byte. */
  make_image (&image, 10, 2, ILBM_COLOR_RGB, 0);
  for (size_t i = 0; i < 20; i++)
    {
      image.pixels[i * 3 + 0] = 0x88;
      image.pixels[i * 3 + 1] = 0xFF;
      image.pixels[i * 3 + 2] = 0x07;
    }
  c = encode_rgbx (&image, ILBM_FORMAT_RGBN, ILBM_MASK_PLANE, &p);
  if (c)
    {
      /* r4 = (0x88 * 15 + 127) / 255 = 8, g4 = 15, b4 = 0. */
      static const uint8_t body[] = { 0x8F, 0x00, 10, 0x8F, 0x00, 10 };

      CHECK_EQ (c->size, sizeof body);
      if (c->size == sizeof body)
        CHECK_MEM (c->data, body, sizeof body);
    }
  parsed_free (&p);

  c = encode_rgbx (&image, ILBM_FORMAT_RGB8, ILBM_MASK_PLANE, &p);
  if (c)
    {
      static const uint8_t body[] = { 0x88, 0xFF, 0x07, 10, 0x88, 0xFF, 0x07, 10 };

      CHECK_EQ (c->size, sizeof body);
      if (c->size == sizeof body)
        CHECK_MEM (c->data, body, sizeof body);
    }
  parsed_free (&p);
  ilbm_image_clear (&image);

  /* Row 0: 7 x A, 1 x B. Row 1: 1 x B, 7 x A. The B run does not join. */
  make_image (&image, 8, 2, ILBM_COLOR_INDEXED, 0);
  image.palette_size = 2;
  memcpy (image.palette, "\x10\x20\x30\xF0\xF0\xF0", 6);
  image.pixels[7] = 1;
  image.pixels[8] = 1;
  c = encode_rgbx (&image, ILBM_FORMAT_RGBN, ILBM_MASK_PLANE, &p);
  if (c)
    {
      static const uint8_t body[] = { 0x12, 0x37, 0xEE, 0xE1, 0xEE, 0xE1, 0x12, 0x37 };

      CHECK_EQ (c->size, sizeof body);
      if (c->size == sizeof body)
        CHECK_MEM (c->data, body, sizeof body);
    }
  parsed_free (&p);
  c = encode_rgbx (&image, ILBM_FORMAT_RGB8, ILBM_MASK_PLANE, &p);
  if (c)
    {
      static const uint8_t body[] = { 0x10, 0x20, 0x30, 7, 0xF0, 0xF0, 0xF0, 1,
                                      0xF0, 0xF0, 0xF0, 1, 0x10, 0x20, 0x30, 7 };

      CHECK_EQ (c->size, sizeof body);
      if (c->size == sizeof body)
        CHECK_MEM (c->data, body, sizeof body);
    }
  parsed_free (&p);
  ilbm_image_clear (&image);

  /* Long runs: 128 (byte), 255 (byte), 256 and 65535 (word); RGB8 127 inline. */
  {
    static const uint32_t widths[] = { 127, 128, 255, 256, 65535 };

    for (size_t i = 0; i < sizeof widths / sizeof widths[0]; i++)
      {
        const uint32_t w = widths[i];

        make_image (&image, w, 1, ILBM_COLOR_RGB, 0);
        c = encode_rgbx (&image, ILBM_FORMAT_RGB8, ILBM_MASK_NONE, &p);
        if (c)
          {
            if (w <= 127)
              {
                CHECK_EQ (c->size, 4);
                CHECK_EQ (c->data[3], w);
              }
            else if (w <= 255)
              {
                CHECK_EQ (c->size, 5);
                CHECK_EQ (c->data[3], 0);
                CHECK_EQ (c->data[4], w);
                CHECK_EQ (c->data[5], 0); /* pad byte */
              }
            else
              {
                CHECK_EQ (c->size, 7);
                CHECK_EQ (c->data[3], 0);
                CHECK_EQ (c->data[4], 0);
                CHECK_EQ (ilbm_read_be16 (c->data + 5), w);
              }
          }
        parsed_free (&p);

        c = encode_rgbx (&image, ILBM_FORMAT_RGBN, ILBM_MASK_NONE, &p);
        if (c)
          {
            if (w <= 255)
              {
                CHECK_EQ (c->size, 3);
                CHECK_EQ (ilbm_read_be16 (c->data), 0);
                CHECK_EQ (c->data[2], w);
              }
            else
              {
                CHECK_EQ (c->size, 5);
                CHECK_EQ (ilbm_read_be16 (c->data), 0);
                CHECK_EQ (c->data[2], 0);
                CHECK_EQ (ilbm_read_be16 (c->data + 3), w);
              }
          }
        parsed_free (&p);
        ilbm_image_clear (&image);
      }
  }

  /* Genlock bit for transparent pixels; mask color acts as mask plane. */
  make_image (&image, 3, 1, ILBM_COLOR_RGB, 1);
  memcpy (image.pixels, "\xFF\x00\x00\xFF\xFF\x00\x00\x00\xFF\x00\x00\x00", 12);
  for (int m = ILBM_MASK_NONE; m <= ILBM_MASK_COLOR; m++)
    {
      c = encode_rgbx (&image, ILBM_FORMAT_RGBN, (IlbmMask) m, &p);
      if (c)
        {
          static const uint8_t none[] = { 0xF0, 0x03 };
          static const uint8_t masked[] = { 0xF0, 0x01, 0xF0, 0x0A };
          const uint8_t       *body = m == ILBM_MASK_NONE ? none : masked;
          const size_t         size = m == ILBM_MASK_NONE ? sizeof none : sizeof masked;

          CHECK_EQ (c->size, size);
          if (c->size == size)
            CHECK_MEM (c->data, body, size);
        }
      parsed_free (&p);

      c = encode_rgbx (&image, ILBM_FORMAT_RGB8, (IlbmMask) m, &p);
      if (c)
        {
          static const uint8_t none[] = { 0xFF, 0, 0, 0x03 };
          static const uint8_t masked[] = { 0xFF, 0, 0, 0x01, 0xFF, 0, 0, 0x82 };
          const uint8_t       *body = m == ILBM_MASK_NONE ? none : masked;
          const size_t         size = m == ILBM_MASK_NONE ? sizeof none : sizeof masked;

          CHECK_EQ (c->size, size);
          if (c->size == size)
            CHECK_MEM (c->data, body, size);
        }
      parsed_free (&p);
    }
  ilbm_image_clear (&image);
}

static void
test_errors (void)
{
  IlbmImage         image;
  IlbmEncodeOptions o = default_options ();
  Parsed            p;
  uint8_t          *pixels;
  uint8_t          *out = (uint8_t *) &o;
  size_t            size = 1;

  make_image (&image, 4, 4, ILBM_COLOR_INDEXED, 0);
  set_gray_palette (&image, 2);
  pixels = image.pixels;

  image.width = 0;
  CHECK_EQ (encode (&image, &o, &p), ILBM_ERROR_ARGUMENT);
  image.width  = 4;
  image.height = 0;
  CHECK_EQ (encode (&image, &o, &p), ILBM_ERROR_ARGUMENT);
  image.height = 65536;
  CHECK_EQ (encode (&image, &o, &p), ILBM_ERROR_TOO_LARGE);
  image.height = 4;
  image.width  = 65536;
  CHECK_EQ (encode (&image, &o, &p), ILBM_ERROR_TOO_LARGE);
  image.width  = 4;

  image.pixels = NULL;
  CHECK_EQ (encode (&image, &o, &p), ILBM_ERROR_ARGUMENT);
  image.pixels = pixels;

  image.palette_size = 0;
  CHECK_EQ (encode (&image, &o, &p), ILBM_ERROR_ARGUMENT);
  image.palette_size = 257;
  CHECK_EQ (encode (&image, &o, &p), ILBM_ERROR_ARGUMENT);
  image.palette_size = 2;
  pixels[15] = 2;
  CHECK_EQ (encode (&image, &o, &p), ILBM_ERROR_ARGUMENT);
  pixels[15] = 1;

  o.transparent_index = 256;
  CHECK_EQ (encode (&image, &o, &p), ILBM_ERROR_ARGUMENT);
  o.mask = ILBM_MASK_NONE;
  CHECK_EQ (encode (&image, &o, &p), ILBM_ERROR_ARGUMENT);
  o = default_options ();

  CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
  parsed_free (&p);

  /* The output pointers are cleared on failure. */
  image.width = 0;
  CHECK_EQ (ilbm_encode (&image, &o, &out, &size, NULL, 0), ILBM_ERROR_ARGUMENT);
  CHECK (out == NULL);
  CHECK_EQ (size, 0);
  image.width = 4;
  ilbm_image_clear (&image);

  /* PBM needs an indexed image; RGB palette size is not checked. */
  make_image (&image, 2, 2, ILBM_COLOR_RGB, 0);
  o.format = ILBM_FORMAT_PBM;
  {
    char       error[64] = "";
    IlbmStatus status    = ilbm_encode (&image, &o, &out, &size, error, sizeof error);

    CHECK_EQ (status, ILBM_ERROR_ARGUMENT);
    CHECK (strstr (error, "PBM") != NULL);
  }
  o.format = ILBM_FORMAT_AUTO;
  CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
  parsed_free (&p);
  ilbm_image_clear (&image);

  /* The largest dimension is accepted. */
  make_image (&image, 65535, 1, ILBM_COLOR_INDEXED, 0);
  set_gray_palette (&image, 1);
  CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
  CHECK_EQ (bmhd_u16 (&p, 0), 65535);
  parsed_free (&p);
  ilbm_image_clear (&image);
}

/* Decodes a HAM BODY + CMAP with ilbm_ham_decode_row into rgb (3 per pixel). */
static int
decode_ham (const Parsed *p,
            uint32_t      width,
            uint32_t      height,
            unsigned      planes,
            unsigned      stored_planes,
            uint8_t      *rgb)
{
  const Chunk *cmap = find_chunk (p, ILBM_ID_CMAP);
  uint32_t    *values;
  uint8_t     *row;
  int          ok;

  if (!cmap || cmap->size != 3u << ilbm_ham_data_bits (planes))
    return 0;
  values = malloc ((size_t) width * height * sizeof *values);
  row    = malloc (width);
  ok     = values && row && read_planar (p, width, height, stored_planes, values);
  for (uint32_t y = 0; ok && y < height; y++)
    {
      for (uint32_t x = 0; x < width; x++)
        row[x] = (uint8_t) (values[y * width + x] & ((1u << planes) - 1));
      ilbm_ham_decode_row (row, width, planes, cmap->data,
                           rgb + (size_t) y * width * 3, 3);
    }
  free (values);
  free (row);
  return ok;
}

static void
fill_gradient (IlbmImage *image)
{
  const size_t bpp = ilbm_bytes_per_pixel (image);

  for (uint32_t y = 0; y < image->height; y++)
    {
      for (uint32_t x = 0; x < image->width; x++)
        {
          uint8_t *px = image->pixels + ((size_t) y * image->width + x) * bpp;

          px[0] = (uint8_t) (x * 255 / image->width);
          px[1] = (uint8_t) (y * 255 / image->height);
          px[2] = (uint8_t) ((x * 7 + y * 13) & 0xFF);
          if (image->has_alpha)
            px[3] = (uint8_t) ((x + y) % 3 ? 255 : 0);
        }
    }
}

static void
test_ham (void)
{
  for (unsigned planes = 6; planes <= 8; planes += 2)
    {
      const IlbmFormat format = planes == 6 ? ILBM_FORMAT_HAM6 : ILBM_FORMAT_HAM8;
      IlbmImage         image;
      IlbmEncodeOptions o = default_options ();
      Parsed            p;
      uint8_t           decoded[37 * 9 * 3];
      uint8_t           tracked[37 * 3];
      uint8_t           values[37];
      long long         error = 0;

      /* Invariant: the decoder gives exactly the colors the encoder tracked. */
      make_image (&image, 37, 9, ILBM_COLOR_RGB, 1);
      fill_gradient (&image);
      o.format = format;
      CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
      CHECK_EQ (BMHD_PLANES (&p), planes);
      CHECK_EQ (BMHD_MASKING (&p), ILBM_MASKING_HAS_MASK);
      CHECK_EQ (camg_value (&p), ILBM_CAMG_HAM);
      CHECK_EQ (cmap_entries (&p), planes == 6 ? 16 : 64);
      CHECK_EQ (BMHD_FLAGS (&p), ILBM_BMHD_FLAG_CMAPOK);
      CHECK (decode_ham (&p, 37, 9, planes, planes + 1, decoded));
      for (uint32_t y = 0; y < 9; y++)
        {
          const uint8_t *cmap = find_chunk (&p, ILBM_ID_CMAP)->data;

          ilbm_ham_encode_row (image.pixels + y * 37 * 4, 4, 37, planes, cmap,
                               values, tracked);
          CHECK_MEM (decoded + y * 37 * 3, tracked, sizeof tracked);
          for (uint32_t x = 0; x < 37 * 3; x++)
            {
              const int d = (int) tracked[x] - image.pixels[y * 37 * 4 + x / 3 * 4 + x % 3];

              error += d * d;
            }
        }
      /* Red and blue change at every pixel and HAM fixes one component per
       * pixel; mean squared error per component stays small. */
      if (error / (37 * 9 * 3) >= (planes == 6 ? 64 : 32))
        {
          fprintf (stderr, "%s:%d: HAM%u mean squared error %lld too large\n",
                   __FILE__, __LINE__, planes, error / (37 * 9 * 3));
          failures++;
        }
      {
        uint32_t mask_values[37 * 9];

        CHECK (read_planar (&p, 37, 9, planes + 1, mask_values));
        for (uint32_t i = 0; i < 37 * 9; i++)
          CHECK_EQ (mask_values[i] >> planes, image.pixels[i * 4 + 3] >= 128);
      }
      parsed_free (&p);

      /* HAM6 base palette entries are 4-bit values. */
      o.compress = 0;
      o.mask     = ILBM_MASK_COLOR;
      CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
      CHECK_EQ (BMHD_MASKING (&p), ILBM_MASKING_HAS_MASK);
      if (planes == 6)
        {
          const Chunk *c = find_chunk (&p, ILBM_ID_CMAP);

          for (unsigned i = 0; c && i < c->size; i++)
            CHECK_EQ (c->data[i] % 0x11, 0);
        }
      else
        CHECK (!ilbm_palette_is_12bit (find_chunk (&p, ILBM_ID_CMAP)->data, 64));
      parsed_free (&p);
      ilbm_image_clear (&image);
    }

  /* 16 colors with 4 bits per channel round-trip exactly through HAM6, and
   * 64 colors with distinct upper 6 bits through HAM8. Indexed input. */
  for (unsigned planes = 6; planes <= 8; planes += 2)
    {
      const unsigned    colors = planes == 6 ? 16 : 64;
      IlbmImage         image;
      IlbmEncodeOptions o = default_options ();
      Parsed            p;
      uint8_t           decoded[33 * 5 * 3];

      make_image (&image, 33, 5, ILBM_COLOR_INDEXED, 0);
      image.palette_size = colors;
      for (unsigned i = 0; i < colors; i++)
        {
          if (planes == 6)
            {
              image.palette[i * 3 + 0] = (uint8_t) (((i * 5) & 15) * 0x11);
              image.palette[i * 3 + 1] = (uint8_t) (((i * 11 + 3) & 15) * 0x11);
              image.palette[i * 3 + 2] = (uint8_t) ((15 - i) * 0x11);
            }
          else
            {
              image.palette[i * 3 + 0] = (uint8_t) (i * 4 + 1);
              image.palette[i * 3 + 1] = (uint8_t) (255 - i * 4);
              image.palette[i * 3 + 2] = (uint8_t) ((i * 37) & 0xFF);
            }
        }
      for (size_t i = 0; i < 33 * 5; i++)
        image.pixels[i] = (uint8_t) ((i * 7 + i / 33) % colors);
      o.format = planes == 6 ? ILBM_FORMAT_HAM6 : ILBM_FORMAT_HAM8;
      CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
      CHECK_EQ (BMHD_MASKING (&p), 0);
      CHECK (decode_ham (&p, 33, 5, planes, planes, decoded));
      for (size_t i = 0; i < 33 * 5; i++)
        CHECK_MEM (decoded + i * 3, image.palette + image.pixels[i] * 3, 3);
      parsed_free (&p);
      ilbm_image_clear (&image);
    }
}

/* A palette that looks like 12-bit registers is written as is, flagged. */
static void
test_cmap_flag (void)
{
  static const uint8_t palette[9] = { 0x00, 0x00, 0x00, 0x80, 0x40, 0x20,
                                      0xF0, 0xF0, 0xF0 };
  IlbmImage         image;
  IlbmEncodeOptions o = default_options ();
  Parsed            p;
  const Chunk      *c;

  make_image (&image, 3, 1, ILBM_COLOR_INDEXED, 0);
  memcpy (image.palette, palette, sizeof palette);
  image.palette_size = 3;
  image.pixels[1] = 1;
  image.pixels[2] = 2;
  for (int f = ILBM_FORMAT_AUTO; f <= ILBM_FORMAT_RGB8; f++)
    {
      o.format = (IlbmFormat) f;
      CHECK_EQ (encode (&image, &o, &p), ILBM_OK);
      if (f == ILBM_FORMAT_AUTO || f == ILBM_FORMAT_PBM)
        {
          c = find_chunk (&p, ILBM_ID_CMAP);
          CHECK (c && c->size == 9);
          if (c && c->size == 9)
            CHECK_MEM (c->data, palette, 9);
        }
      CHECK_EQ (BMHD_FLAGS (&p), f == ILBM_FORMAT_RGBN || f == ILBM_FORMAT_RGB8
                                   ? 0 : ILBM_BMHD_FLAG_CMAPOK);
      parsed_free (&p);
    }
  ilbm_image_clear (&image);
}

int
main (void)
{
  test_options_init ();
  test_known_planes ();
  test_compression ();
  test_metadata ();
  test_plane_counts ();
  test_ehb ();
  test_camg ();
  test_indexed_masks ();
  test_truecolor ();
  test_pbm ();
  test_rgbn_rgb8 ();
  test_errors ();
  test_cmap_flag ();
  test_ham ();

  if (failures)
    {
      fprintf (stderr, "%d check(s) failed\n", failures);
      return 1;
    }
  printf ("test-encode: all checks passed\n");
  return 0;
}
