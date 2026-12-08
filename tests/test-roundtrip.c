/*
 * Round trips through ilbm_encode() and ilbm_decode().
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 as published by
 * the Free Software Foundation. See the file COPYING.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ilbm.h"

static int failures = 0;

#define CHECK(cond, ...)                                        \
  do                                                            \
    {                                                           \
      if (! (cond))                                             \
        {                                                       \
          fprintf (stderr, "%s:%d: check failed: %s: ",         \
                   __FILE__, __LINE__, #cond);                  \
          fprintf (stderr, __VA_ARGS__);                        \
          fputc ('\n', stderr);                                 \
          failures++;                                           \
        }                                                       \
    }                                                           \
  while (0)

static uint32_t rng_state = 0x12345678u;

static uint32_t
rng (void)
{
  /* xorshift32: deterministic across platforms. */
  rng_state ^= rng_state << 13;
  rng_state ^= rng_state >> 17;
  rng_state ^= rng_state << 5;
  return rng_state;
}

static const uint32_t widths[] = { 1, 7, 15, 16, 17, 33, 320 };
#define N_WIDTHS (sizeof widths / sizeof widths[0])

static void
image_alloc (IlbmImage *image,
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
  image->pixels    = malloc ((size_t) width * height * ilbm_bytes_per_pixel (image));
  if (! image->pixels)
    {
      fputs ("out of memory\n", stderr);
      exit (2);
    }
}

/* Random palette; entries get a non-zero low nibble so that the 12-bit
 * palette rule of the decoder does not apply. */
static void
random_palette (IlbmImage *image,
                unsigned   size)
{
  image->palette_size = size;
  for (unsigned i = 0; i < size * 3; i++)
    image->palette[i] = (uint8_t) (rng () | 1);
}

static void
random_indices (IlbmImage *image,
                unsigned   first,
                int        binary_alpha)
{
  const size_t bpp = ilbm_bytes_per_pixel (image);
  const size_t n   = (size_t) image->width * image->height;

  for (size_t i = 0; i < n; i++)
    {
      image->pixels[i * bpp] = (uint8_t) (first + rng () % (image->palette_size - first));
      if (image->has_alpha)
        image->pixels[i * bpp + 1] = binary_alpha ? ((rng () & 1) ? 255 : 0)
                                                  : (uint8_t) rng ();
    }
}

static int
encode_decode (const IlbmImage         *in,
               const IlbmEncodeOptions *options,
               IlbmImage               *out,
               const char              *what)
{
  uint8_t   *data = NULL;
  size_t     size = 0;
  char       error[256] = "";
  IlbmStatus status;

  status = ilbm_encode (in, options, &data, &size, error, sizeof error);
  CHECK (status == ILBM_OK, "%s: encode: %s (%s)", what, ilbm_status_string (status), error);
  if (status != ILBM_OK)
    return 0;

  status = ilbm_decode (data, size, out, error, sizeof error);
  free (data);
  CHECK (status == ILBM_OK, "%s: decode: %s (%s)", what, ilbm_status_string (status), error);
  if (status != ILBM_OK)
    return 0;

  CHECK (out->width == in->width && out->height == in->height,
         "%s: size %ux%u, expected %ux%u", what,
         (unsigned) out->width, (unsigned) out->height,
         (unsigned) in->width, (unsigned) in->height);
  CHECK (out->warnings == 0, "%s: warnings 0x%x", what, out->warnings);
  return out->width == in->width && out->height == in->height;
}

static void
check_same_palette (const IlbmImage *a,
                    const IlbmImage *b,
                    const char      *what)
{
  CHECK (a->palette_size == b->palette_size, "%s: palette size %u, expected %u",
         what, b->palette_size, a->palette_size);
  if (a->palette_size == b->palette_size)
    CHECK (memcmp (a->palette, b->palette, a->palette_size * 3) == 0,
           "%s: palette differs", what);
}

/* Indexed images of every palette size, with and without compression. */
static void
test_indexed (void)
{
  static const unsigned sizes[] = { 1, 2, 3, 4, 5, 16, 17, 31, 32, 100, 128, 129, 255, 256 };

  for (size_t s = 0; s < sizeof sizes / sizeof sizes[0]; s++)
    for (size_t w = 0; w < N_WIDTHS; w++)
      for (int compress = 0; compress <= 1; compress++)
        {
          IlbmImage         in, out;
          IlbmEncodeOptions options;
          char              what[96];

          snprintf (what, sizeof what, "indexed %u colors, width %u, compress %d",
                    sizes[s], (unsigned) widths[w], compress);
          image_alloc (&in, widths[w], 9, ILBM_COLOR_INDEXED, 0);
          random_palette (&in, sizes[s]);
          random_indices (&in, 0, 0);

          ilbm_encode_options_init (&options);
          options.compress = compress;
          ilbm_image_init (&out);
          if (encode_decode (&in, &options, &out, what))
            {
              CHECK (out.color == ILBM_COLOR_INDEXED && ! out.has_alpha,
                     "%s: wrong pixel type", what);
              check_same_palette (&in, &out, what);
              CHECK (memcmp (in.pixels, out.pixels, (size_t) in.width * in.height) == 0,
                     "%s: pixels differ", what);
              CHECK (out.compression == (unsigned) compress, "%s: compression %u",
                     what, out.compression);
              CHECK (! out.ham && ! out.ehb, "%s: decoded as HAM/EHB", what);
            }
          ilbm_image_clear (&in);
          ilbm_image_clear (&out);
        }
}

/* A palette whose bytes all have zero low nibbles looks like a 12-bit
 * Amiga palette; the CMAPOK flag keeps it from being expanded on reload. */
static void
test_zero_nibble_palette (void)
{
  static const uint8_t palette[] = { 0x00, 0x00, 0x00, 0x80, 0x40, 0x20, 0xF0, 0xF0, 0xF0 };
  IlbmImage         in, out;
  IlbmEncodeOptions options;

  for (int format = 0; format <= 1; format++)
    {
      const char *what = format ? "zero-nibble palette, PBM" : "zero-nibble palette";

      image_alloc (&in, 9, 3, ILBM_COLOR_INDEXED, 0);
      in.palette_size = 3;
      memcpy (in.palette, palette, sizeof palette);
      random_indices (&in, 0, 0);

      ilbm_encode_options_init (&options);
      options.format = format ? ILBM_FORMAT_PBM : ILBM_FORMAT_AUTO;
      ilbm_image_init (&out);
      if (encode_decode (&in, &options, &out, what))
        {
          check_same_palette (&in, &out, what);
          CHECK (memcmp (in.pixels, out.pixels, 27) == 0, "%s: pixels differ", what);
        }
      ilbm_image_clear (&in);
      ilbm_image_clear (&out);
    }
}

/* A gray palette in arbitrary order stays indexed and keeps its order
 * (unwind/gimpilbm#7). */
static void
test_gray_palette_order (void)
{
  IlbmImage         in, out;
  IlbmEncodeOptions options;

  image_alloc (&in, 40, 4, ILBM_COLOR_INDEXED, 0);
  in.palette_size = 23;
  for (unsigned i = 0; i < in.palette_size; i++)
    {
      const uint8_t v = (uint8_t) (0xAA - i * 7);
      in.palette[i * 3 + 0] = in.palette[i * 3 + 1] = in.palette[i * 3 + 2] = v;
    }
  random_indices (&in, 0, 0);

  ilbm_encode_options_init (&options);
  ilbm_image_init (&out);
  if (encode_decode (&in, &options, &out, "gray palette"))
    {
      CHECK (out.color == ILBM_COLOR_INDEXED, "gray palette: not indexed");
      check_same_palette (&in, &out, "gray palette");
      CHECK (memcmp (in.pixels, out.pixels, (size_t) in.width * in.height) == 0,
             "gray palette: pixels differ");
    }
  ilbm_image_clear (&in);
  ilbm_image_clear (&out);
}

/* Mask plane: indices survive, alpha becomes 0/255 by the threshold. */
static void
test_indexed_mask_plane (void)
{
  for (size_t w = 0; w < N_WIDTHS; w++)
    {
      IlbmImage         in, out;
      IlbmEncodeOptions options;
      char              what[64];

      snprintf (what, sizeof what, "indexed mask plane, width %u", (unsigned) widths[w]);
      image_alloc (&in, widths[w], 5, ILBM_COLOR_INDEXED, 1);
      random_palette (&in, 12);
      random_indices (&in, 0, 0);
      /* Make sure one pixel is transparent, so the alpha channel is kept. */
      in.pixels[1] = 0;

      ilbm_encode_options_init (&options);
      options.mask            = ILBM_MASK_PLANE;
      options.alpha_threshold = 100;
      ilbm_image_init (&out);
      if (encode_decode (&in, &options, &out, what))
        {
          CHECK (out.color == ILBM_COLOR_INDEXED && out.has_alpha, "%s: no alpha", what);
          CHECK (out.masking == ILBM_MASKING_HAS_MASK, "%s: masking %u", what, out.masking);
          check_same_palette (&in, &out, what);
          for (size_t i = 0; out.has_alpha && i < (size_t) in.width * in.height; i++)
            {
              const uint8_t alpha = in.pixels[i * 2 + 1] >= 100 ? 255 : 0;

              if (out.pixels[i * 2] != in.pixels[i * 2] || out.pixels[i * 2 + 1] != alpha)
                {
                  CHECK (0, "%s: pixel %zu is %u/%u, expected %u/%u", what, i,
                         out.pixels[i * 2], out.pixels[i * 2 + 1], in.pixels[i * 2], alpha);
                  break;
                }
            }
        }
      ilbm_image_clear (&in);
      ilbm_image_clear (&out);
    }
}

/* Transparent colour: transparent pixels come back as the masked index. */
static void
test_indexed_transparent_color (void)
{
  for (int compress = 0; compress <= 1; compress++)
    {
      IlbmImage         in, out;
      IlbmEncodeOptions options;

      image_alloc (&in, 29, 6, ILBM_COLOR_INDEXED, 1);
      random_palette (&in, 7);
      /* Opaque pixels never use index 3, the transparent one. */
      for (size_t i = 0; i < (size_t) in.width * in.height; i++)
        {
          uint8_t index = (uint8_t) (rng () % 6);

          in.pixels[i * 2]     = index >= 3 ? index + 1 : index;
          in.pixels[i * 2 + 1] = (i % 5 == 0) ? 0 : 255;
        }

      ilbm_encode_options_init (&options);
      options.mask              = ILBM_MASK_COLOR;
      options.transparent_index = 3;
      options.compress          = compress;
      ilbm_image_init (&out);
      if (encode_decode (&in, &options, &out, "transparent colour"))
        {
          CHECK (out.has_alpha && out.masking == ILBM_MASKING_TRANSPARENT_COLOR &&
                 out.transparent_color == 3,
                 "transparent colour: alpha %d masking %u colour %u",
                 out.has_alpha, out.masking, out.transparent_color);
          check_same_palette (&in, &out, "transparent colour");
          for (size_t i = 0; out.has_alpha && i < (size_t) in.width * in.height; i++)
            {
              const int     clear = in.pixels[i * 2 + 1] == 0;
              const uint8_t index = clear ? 3 : in.pixels[i * 2];

              if (out.pixels[i * 2] != index || out.pixels[i * 2 + 1] != (clear ? 0 : 255))
                {
                  CHECK (0, "transparent colour: pixel %zu is %u/%u", i,
                         out.pixels[i * 2], out.pixels[i * 2 + 1]);
                  break;
                }
            }
        }
      ilbm_image_clear (&in);
      ilbm_image_clear (&out);
    }

  /* A transparent index beyond the palette pads the palette with black. */
  {
    IlbmImage         in, out;
    IlbmEncodeOptions options;

    image_alloc (&in, 8, 2, ILBM_COLOR_INDEXED, 1);
    random_palette (&in, 4);
    for (size_t i = 0; i < 16; i++)
      {
        in.pixels[i * 2]     = (uint8_t) (i % 4);
        in.pixels[i * 2 + 1] = i == 5 ? 0 : 255;
      }
    ilbm_encode_options_init (&options);
    options.mask              = ILBM_MASK_COLOR;
    options.transparent_index = 9;
    ilbm_image_init (&out);
    if (encode_decode (&in, &options, &out, "transparent index past palette"))
      {
        CHECK (out.palette_size == 10, "padded palette has %u entries", out.palette_size);
        CHECK (memcmp (out.palette, in.palette, 12) == 0, "padded palette lost colours");
        CHECK (out.palette[27] == 0 && out.palette[28] == 0 && out.palette[29] == 0,
               "padding is not black");
        CHECK (out.has_alpha && out.pixels[10] == 9 && out.pixels[11] == 0,
               "transparent pixel not mapped to index 9");
      }
    ilbm_image_clear (&in);
    ilbm_image_clear (&out);
  }
}

/* Extra Half-Brite palettes are written as 6 planes and come back with 64
 * entries (unwind/gimpilbm#6). */
static void
test_ehb (void)
{
  for (int twelve_bit = 0; twelve_bit <= 1; twelve_bit++)
    for (unsigned size = 33; size <= 64; size += 31)
      {
        IlbmImage         in, out;
        IlbmEncodeOptions options;
        char              what[64];

        snprintf (what, sizeof what, "EHB %u colours, 12-bit %d", size, twelve_bit);
        image_alloc (&in, 50, 7, ILBM_COLOR_INDEXED, 0);
        in.palette_size = size;
        for (unsigned i = 0; i < 32 * 3; i++)
          {
            in.palette[i] = (uint8_t) rng ();
            if (twelve_bit)
              in.palette[i] = (uint8_t) ((in.palette[i] >> 4) * 0x11);
          }
        for (unsigned i = 32 * 3; i < 64 * 3; i++)
          in.palette[i] = twelve_bit ? (uint8_t) (((in.palette[i - 96] >> 4) >> 1) * 0x11)
                                     : (uint8_t) (in.palette[i - 96] >> 1);
        random_indices (&in, 0, 0);

        ilbm_encode_options_init (&options);
        ilbm_image_init (&out);
        if (encode_decode (&in, &options, &out, what))
          {
            CHECK (out.ehb && out.planes == 6 && out.palette_size == 64,
                   "%s: ehb %d planes %u palette %u", what, out.ehb, out.planes,
                   out.palette_size);
            CHECK (memcmp (in.palette, out.palette, size * 3) == 0, "%s: palette differs", what);
            CHECK (memcmp (in.pixels, out.pixels, (size_t) in.width * in.height) == 0,
                   "%s: pixels differ", what);
          }
        ilbm_image_clear (&out);

        /* With detection off the full palette is written instead. */
        options.detect_ehb = 0;
        if (encode_decode (&in, &options, &out, what))
          {
            CHECK (! out.ehb && out.palette_size == size, "%s, detection off: ehb %d size %u",
                   what, out.ehb, out.palette_size);
            CHECK (memcmp (in.pixels, out.pixels, (size_t) in.width * in.height) == 0,
                   "%s, detection off: pixels differ", what);
          }
        ilbm_image_clear (&in);
        ilbm_image_clear (&out);
      }
}

static void
random_rgb (IlbmImage *image)
{
  const size_t n = (size_t) image->width * image->height * ilbm_bytes_per_pixel (image);

  for (size_t i = 0; i < n; i++)
    image->pixels[i] = (uint8_t) rng ();
}

static void
test_rgb24 (void)
{
  for (size_t w = 0; w < N_WIDTHS; w++)
    for (int alpha = 0; alpha <= 1; alpha++)
      {
        IlbmImage         in, out;
        IlbmEncodeOptions options;
        char              what[64];

        snprintf (what, sizeof what, "24-bit, width %u, alpha %d", (unsigned) widths[w], alpha);
        image_alloc (&in, widths[w], 6, ILBM_COLOR_RGB, alpha);
        random_rgb (&in);
        if (alpha)
          in.pixels[3] = 0;

        ilbm_encode_options_init (&options);
        ilbm_image_init (&out);
        if (encode_decode (&in, &options, &out, what))
          {
            const size_t bpp = ilbm_bytes_per_pixel (&in);

            CHECK (out.color == ILBM_COLOR_RGB && out.has_alpha == alpha && out.planes == 24,
                   "%s: color %d alpha %d planes %u", what, out.color, out.has_alpha,
                   out.planes);
            for (size_t i = 0; out.has_alpha == alpha && i < (size_t) in.width * in.height; i++)
              {
                const uint8_t *a = in.pixels + i * bpp;
                const uint8_t *b = out.pixels + i * bpp;

                if (memcmp (a, b, 3) != 0 || (alpha && b[3] != (a[3] >= 128 ? 255 : 0)))
                  {
                    CHECK (0, "%s: pixel %zu differs", what, i);
                    break;
                  }
              }
          }
        ilbm_image_clear (&in);
        ilbm_image_clear (&out);
      }
}

static void
test_pbm (void)
{
  for (size_t w = 0; w < N_WIDTHS; w++)
    for (int compress = 0; compress <= 1; compress++)
      {
        IlbmImage         in, out;
        IlbmEncodeOptions options;
        char              what[64];

        snprintf (what, sizeof what, "PBM, width %u, compress %d", (unsigned) widths[w], compress);
        image_alloc (&in, widths[w], 5, ILBM_COLOR_INDEXED, 0);
        random_palette (&in, 200);
        random_indices (&in, 0, 0);

        ilbm_encode_options_init (&options);
        options.format   = ILBM_FORMAT_PBM;
        options.compress = compress;
        ilbm_image_init (&out);
        if (encode_decode (&in, &options, &out, what))
          {
            CHECK (out.form_type == ILBM_ID_PBM, "%s: not a PBM", what);
            check_same_palette (&in, &out, what);
            CHECK (memcmp (in.pixels, out.pixels, (size_t) in.width * in.height) == 0,
                   "%s: pixels differ", what);
          }
        ilbm_image_clear (&in);
        ilbm_image_clear (&out);
      }
}

static void
test_rgbn_rgb8 (void)
{
  for (int rgb8 = 0; rgb8 <= 1; rgb8++)
    for (int alpha = 0; alpha <= 1; alpha++)
      {
        IlbmImage         in, out;
        IlbmEncodeOptions options;
        char              what[64];

        snprintf (what, sizeof what, "%s, alpha %d", rgb8 ? "RGB8" : "RGBN", alpha);
        image_alloc (&in, 300, 7, ILBM_COLOR_RGB, alpha);
        /* Long runs, short runs and single pixels. */
        for (size_t i = 0; i < (size_t) in.width * in.height; i++)
          {
            uint8_t *p = in.pixels + i * ilbm_bytes_per_pixel (&in);
            uint32_t v = (i % 300 < 200) ? 0x406080u : (i % 3 == 0 ? rng () : 0x102030u);

            p[0] = (uint8_t) (v >> 16);
            p[1] = (uint8_t) (v >> 8);
            p[2] = (uint8_t) v;
            if (alpha)
              p[3] = (i % 7 == 0) ? 0 : 255;
          }

        ilbm_encode_options_init (&options);
        options.format = rgb8 ? ILBM_FORMAT_RGB8 : ILBM_FORMAT_RGBN;
        ilbm_image_init (&out);
        if (encode_decode (&in, &options, &out, what))
          {
            const size_t bpp = ilbm_bytes_per_pixel (&in);

            CHECK (out.form_type == (rgb8 ? ILBM_ID_RGB8 : ILBM_ID_RGBN), "%s: form type", what);
            CHECK (out.color == ILBM_COLOR_RGB && out.has_alpha == alpha,
                   "%s: color %d alpha %d", what, out.color, out.has_alpha);
            for (size_t i = 0; out.has_alpha == alpha && i < (size_t) in.width * in.height; i++)
              {
                const uint8_t *a = in.pixels + i * bpp;
                const uint8_t *b = out.pixels + i * bpp;
                int            ok = 1;

                for (int c = 0; c < 3; c++)
                  {
                    const uint8_t expect = rgb8 ? a[c] : (uint8_t) (((a[c] * 15 + 127) / 255) * 17);
                    ok = ok && b[c] == expect;
                  }
                if (alpha)
                  ok = ok && b[3] == a[3];
                if (! ok)
                  {
                    CHECK (0, "%s: pixel %zu differs", what, i);
                    break;
                  }
              }
          }
        ilbm_image_clear (&in);
        ilbm_image_clear (&out);
      }
}

/* HAM reproduces images whose colors all fit in the base palette. */
static void
test_ham_exact (void)
{
  for (int ham8 = 0; ham8 <= 1; ham8++)
    {
      const unsigned    colors = ham8 ? 64 : 16;
      IlbmImage         in, out;
      IlbmEncodeOptions options;
      uint8_t           pal[64 * 3];
      const char       *what = ham8 ? "HAM8 exact" : "HAM6 exact";

      for (unsigned i = 0; i < colors * 3; i++)
        pal[i] = ham8 ? (uint8_t) rng () : (uint8_t) ((rng () & 15) * 0x11);

      image_alloc (&in, 77, 9, ILBM_COLOR_RGB, 0);
      for (size_t i = 0; i < (size_t) in.width * in.height; i++)
        memcpy (in.pixels + i * 3, pal + (rng () % colors) * 3, 3);

      ilbm_encode_options_init (&options);
      options.format = ham8 ? ILBM_FORMAT_HAM8 : ILBM_FORMAT_HAM6;
      ilbm_image_init (&out);
      if (encode_decode (&in, &options, &out, what))
        {
          CHECK (out.ham == (ham8 ? 8u : 6u) && out.color == ILBM_COLOR_RGB,
                 "%s: ham %u", what, out.ham);
          CHECK (memcmp (in.pixels, out.pixels, (size_t) in.width * in.height * 3) == 0,
                 "%s: pixels differ", what);
        }
      ilbm_image_clear (&in);
      ilbm_image_clear (&out);
    }

  /* A HAM8 base palette whose values are all multiples of 16 is written
   * as it is, not widened like a 12-bit palette. */
  {
    IlbmImage         in, out;
    IlbmEncodeOptions options;

    image_alloc (&in, 1, 1, ILBM_COLOR_RGB, 0);
    memset (in.pixels, 240, 3);
    ilbm_encode_options_init (&options);
    options.format = ILBM_FORMAT_HAM8;
    ilbm_image_init (&out);
    if (encode_decode (&in, &options, &out, "HAM8 multiples of 16"))
      CHECK (out.pixels[0] == 240 && out.pixels[1] == 240 && out.pixels[2] == 240,
             "HAM8 multiples of 16: %u,%u,%u", out.pixels[0], out.pixels[1], out.pixels[2]);
    ilbm_image_clear (&in);
    ilbm_image_clear (&out);
  }
}

/* A smooth gradient needs many more colors than the base palette has. */
static void
test_ham_gradient (void)
{
  for (int ham8 = 0; ham8 <= 1; ham8++)
    {
      IlbmImage         in, out;
      IlbmEncodeOptions options;
      const char       *what = ham8 ? "HAM8 gradient" : "HAM6 gradient";

      image_alloc (&in, 256, 64, ILBM_COLOR_RGB, 1);
      for (uint32_t y = 0; y < in.height; y++)
        for (uint32_t x = 0; x < in.width; x++)
          {
            uint8_t *p = in.pixels + ((size_t) y * in.width + x) * 4;

            p[0] = (uint8_t) x;
            p[1] = (uint8_t) (y * 4);
            p[2] = (uint8_t) (255 - x);
            p[3] = (x < 8 && y < 8) ? 0 : 255;
          }

      ilbm_encode_options_init (&options);
      options.format = ham8 ? ILBM_FORMAT_HAM8 : ILBM_FORMAT_HAM6;
      ilbm_image_init (&out);
      if (encode_decode (&in, &options, &out, what))
        {
          uint64_t total = 0;
          int      worst = 0;

          CHECK (out.has_alpha && out.masking == ILBM_MASKING_HAS_MASK,
                 "%s: mask plane missing", what);
          for (size_t i = 0; out.has_alpha && i < (size_t) in.width * in.height; i++)
            {
              for (int c = 0; c < 3; c++)
                {
                  const int d = abs ((int) in.pixels[i * 4 + c] - (int) out.pixels[i * 4 + c]);

                  total += (uint64_t) d;
                  worst = d > worst ? d : worst;
                }
              if (out.pixels[i * 4 + 3] != in.pixels[i * 4 + 3])
                {
                  CHECK (0, "%s: alpha of pixel %zu differs", what, i);
                  break;
                }
            }
          {
            const double mean = (double) total / ((double) in.width * in.height * 3);

            printf ("%s: mean error %.2f, worst %d\n", what, mean, worst);
            CHECK (mean < (ham8 ? 1.5 : 6.0), "%s: mean error %.2f", what, mean);
          }
        }
      ilbm_image_clear (&in);
      ilbm_image_clear (&out);
    }
}

static void
test_metadata (void)
{
  IlbmImage         in, out;
  IlbmEncodeOptions options;

  image_alloc (&in, 20, 10, ILBM_COLOR_INDEXED, 0);
  random_palette (&in, 16);
  random_indices (&in, 0, 0);
  in.x_aspect = 10;
  in.y_aspect = 11;
  in.x_dpi    = 150;
  in.y_dpi    = 165;
  {
    static const char text[] = "Caf\xe9 au lait";

    in.comment = malloc (sizeof text);
    if (! in.comment)
      exit (2);
    memcpy (in.comment, text, sizeof text);
  }
  /* A CAMG taken from a HAM picture: exporting as palette ILBM must not
   * keep the HAM bit. */
  in.camg     = 0x00029004u | ILBM_CAMG_HAM;
  in.has_camg = 1;

  ilbm_encode_options_init (&options);
  ilbm_image_init (&out);
  if (encode_decode (&in, &options, &out, "metadata"))
    {
      CHECK (out.x_aspect == 10 && out.y_aspect == 11, "aspect %u:%u", out.x_aspect, out.y_aspect);
      CHECK (out.x_dpi == 150 && out.y_dpi == 165, "dpi %ux%u", out.x_dpi, out.y_dpi);
      CHECK (out.comment && strcmp (out.comment, in.comment) == 0, "comment '%s'",
             out.comment ? out.comment : "(null)");
      CHECK (out.has_camg && out.camg == 0x00029004u, "camg 0x%08x", (unsigned) out.camg);
      CHECK (! out.ham && out.color == ILBM_COLOR_INDEXED, "decoded as HAM");
      CHECK (memcmp (in.pixels, out.pixels, 200) == 0, "pixels differ");
    }
  ilbm_image_clear (&out);

  /* The same CAMG on a HAM6 export gets the HAM bit back. */
  options.format = ILBM_FORMAT_HAM6;
  in.camg &= ~ILBM_CAMG_HAM;
  if (encode_decode (&in, &options, &out, "metadata HAM6"))
    CHECK (out.has_camg && out.camg == (0x00029004u | ILBM_CAMG_HAM) && out.ham == 6,
           "HAM6 camg 0x%08x ham %u", (unsigned) out.camg, out.ham);
  ilbm_image_clear (&out);

  /* Without metadata: square pixels and no optional chunks. */
  free (in.comment);
  in.comment  = NULL;
  in.x_aspect = in.y_aspect = 0;
  in.x_dpi    = in.y_dpi = 0;
  in.has_camg = 0;
  options.format = ILBM_FORMAT_AUTO;
  if (encode_decode (&in, &options, &out, "no metadata"))
    {
      CHECK (out.x_aspect == 1 && out.y_aspect == 1, "aspect %u:%u", out.x_aspect, out.y_aspect);
      CHECK (out.x_dpi == 0 && out.y_dpi == 0, "dpi %ux%u", out.x_dpi, out.y_dpi);
      CHECK (out.comment == NULL, "unexpected comment");
      CHECK (out.has_camg && out.camg == 0, "camg 0x%08x", (unsigned) out.camg);
    }
  ilbm_image_clear (&in);
  ilbm_image_clear (&out);
}

/* PBM has no mask plane; with the default mask setting, transparent pixels
 * must get an index that no opaque pixel uses. */
static void
test_pbm_mask_fallback (void)
{
  IlbmImage         in, out;
  IlbmEncodeOptions options;

  image_alloc (&in, 2, 1, ILBM_COLOR_INDEXED, 1);
  random_palette (&in, 2);
  in.pixels[0] = 0;   /* opaque index 0 */
  in.pixels[1] = 255;
  in.pixels[2] = 1;   /* transparent */
  in.pixels[3] = 0;

  ilbm_encode_options_init (&options);
  options.format = ILBM_FORMAT_PBM;
  ilbm_image_init (&out);
  if (encode_decode (&in, &options, &out, "PBM mask fallback"))
    {
      CHECK (out.has_alpha && out.masking == ILBM_MASKING_TRANSPARENT_COLOR &&
             out.transparent_color == 1,
             "PBM mask fallback: alpha %d masking %u colour %u",
             out.has_alpha, out.masking, out.transparent_color);
      CHECK (out.has_alpha && out.pixels[0] == 0 && out.pixels[1] == 255 &&
             out.pixels[3] == 0,
             "PBM mask fallback: opaque pixel lost");
    }
  ilbm_image_clear (&in);
  ilbm_image_clear (&out);

  /* All 256 indices used by opaque pixels: nothing left to mark. */
  {
    uint8_t   *data = NULL;
    size_t     size = 0;
    IlbmStatus status;

    image_alloc (&in, 257, 1, ILBM_COLOR_INDEXED, 1);
    random_palette (&in, 256);
    for (unsigned i = 0; i < 257; i++)
      {
        in.pixels[i * 2]     = (uint8_t) i;
        in.pixels[i * 2 + 1] = i == 256 ? 0 : 255;
      }
    status = ilbm_encode (&in, &options, &data, &size, NULL, 0);
    CHECK (status == ILBM_ERROR_ARGUMENT, "PBM, 256 opaque colours: status %d", status);
    free (data);
    ilbm_image_clear (&in);
  }

  /* The same colours with nothing transparent need no mask at all. */
  image_alloc (&in, 256, 1, ILBM_COLOR_INDEXED, 1);
  random_palette (&in, 256);
  for (unsigned i = 0; i < 256; i++)
    {
      in.pixels[i * 2]     = (uint8_t) i;
      in.pixels[i * 2 + 1] = 255;
    }
  if (encode_decode (&in, &options, &out, "PBM, 256 opaque colours, no transparency"))
    {
      CHECK (out.masking == ILBM_MASKING_NONE && ! out.has_alpha,
             "PBM without transparency: masking %u", out.masking);
      for (unsigned i = 0; i < 256; i++)
        {
          if (out.pixels[i] != i)
            {
              CHECK (0, "PBM without transparency: pixel %u is %u", i, out.pixels[i]);
              break;
            }
        }
    }
  ilbm_image_clear (&in);
  ilbm_image_clear (&out);
}

int
main (void)
{
  test_indexed ();
  test_gray_palette_order ();
  test_zero_nibble_palette ();
  test_indexed_mask_plane ();
  test_indexed_transparent_color ();
  test_ehb ();
  test_rgb24 ();
  test_pbm ();
  test_pbm_mask_fallback ();
  test_rgbn_rgb8 ();
  test_ham_exact ();
  test_ham_gradient ();
  test_metadata ();

  if (failures)
    {
      fprintf (stderr, "%d check(s) failed\n", failures);
      return 1;
    }
  puts ("all round trips passed");
  return 0;
}
