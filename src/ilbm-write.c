/*
 * IFF image encoder: planar ILBM (indexed, EHB, HAM6/HAM8, 24-bit), PBM,
 * RGBN and RGB8.
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 as published by
 * the Free Software Foundation. See the file COPYING.
 */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "ilbm-private.h"
#include "ilbm-ham.h"

/* A growable output buffer. Once status is not ILBM_OK, writes do nothing. */
typedef struct
{
  uint8_t   *data;
  size_t     size;
  size_t     capacity;
  IlbmStatus status;
} Writer;

/* What to write, worked out from the image and the options. */
typedef struct
{
  uint32_t form_type;
  unsigned planes;          /* BMHD nPlanes; the mask plane is not counted. */
  unsigned masking;         /* BMHD masking. */
  unsigned compression;     /* BMHD compression. */
  unsigned transparent;     /* BMHD transparentColor. */
  int      mask_plane;      /* Mask plane (planar) or genlock bit (RGBN/RGB8). */
  int      color_key;       /* Transparent pixels become the transparent index. */
  int      ehb;
  unsigned ham;             /* HAM planes, or 0. */
  int      write_camg;
  uint32_t camg;
  unsigned cmap_size;       /* CMAP entries; 0 for no CMAP. */
  int      cmap_12bit;      /* CMAP written as 12-bit values (no CMAPOK flag). */
  uint8_t  cmap[256 * 3];
  uint8_t  ham_palette[64 * 3];
} Plan;

/**** Output buffer ****/

static int
writer_reserve (Writer *w,
                size_t  extra)
{
  size_t   need;
  size_t   capacity;
  uint8_t *data;

  if (w->status != ILBM_OK)
    return 0;
  if (extra > SIZE_MAX - w->size)
    {
      w->status = ILBM_ERROR_TOO_LARGE;
      return 0;
    }
  need = w->size + extra;
  if (need <= w->capacity)
    return 1;

  capacity = w->capacity ? w->capacity : 4096;
  while (capacity < need)
    {
      if (capacity > SIZE_MAX / 2)
        {
          capacity = need;
          break;
        }
      capacity *= 2;
    }
  data = realloc (w->data, capacity);
  if (!data)
    {
      w->status = ILBM_ERROR_NOMEM;
      return 0;
    }
  w->data     = data;
  w->capacity = capacity;
  return 1;
}

static void
put_bytes (Writer        *w,
           const void    *bytes,
           size_t         n)
{
  if (n == 0 || !writer_reserve (w, n))
    return;
  memcpy (w->data + w->size, bytes, n);
  w->size += n;
}

static void
put_u8 (Writer  *w,
        unsigned v)
{
  uint8_t b = (uint8_t) v;

  put_bytes (w, &b, 1);
}

static void
put_be16 (Writer  *w,
          unsigned v)
{
  uint8_t b[2] = { (uint8_t) (v >> 8), (uint8_t) v };

  put_bytes (w, b, 2);
}

static void
put_be32 (Writer   *w,
          uint32_t  v)
{
  uint8_t b[4] = { (uint8_t) (v >> 24), (uint8_t) (v >> 16),
                   (uint8_t) (v >> 8), (uint8_t) v };

  put_bytes (w, b, 4);
}

static void
patch_be32 (Writer   *w,
            size_t    offset,
            uint32_t  v)
{
  w->data[offset + 0] = (uint8_t) (v >> 24);
  w->data[offset + 1] = (uint8_t) (v >> 16);
  w->data[offset + 2] = (uint8_t) (v >> 8);
  w->data[offset + 3] = (uint8_t) v;
}

/* Writes the chunk header and returns the offset of its data. */
static size_t
chunk_begin (Writer   *w,
             uint32_t  id)
{
  put_be32 (w, id);
  put_be32 (w, 0);
  return w->size;
}

/* Fills in the size of the chunk whose data starts at `start` and pads it. */
static void
chunk_end (Writer *w,
           size_t  start)
{
  size_t size;

  if (w->status != ILBM_OK)
    return;
  size = w->size - start;
  if (size > UINT32_MAX)
    {
      w->status = ILBM_ERROR_TOO_LARGE;
      return;
    }
  patch_be32 (w, start - 4, (uint32_t) size);
  if (size & 1)
    put_u8 (w, 0);
}

/* Appends n bytes raw or ByteRun1-packed. */
static void
put_row (Writer        *w,
         const uint8_t *row,
         size_t         n,
         int            compress)
{
  if (!compress)
    {
      put_bytes (w, row, n);
      return;
    }
  if (!writer_reserve (w, ilbm_byterun1_bound (n)))
    return;
  w->size += ilbm_byterun1_pack (w->data + w->size, row, n);
}

/*
 * Appends a PBM row of width bytes (row has room for one more), padded to an
 * even length with a copy of the last pixel. Some readers, FFmpeg among them,
 * unpack exactly width bytes per row, so the pad byte never starts a
 * ByteRun1 code of its own.
 */
static void
put_pbm_row (Writer   *w,
             uint8_t  *row,
             uint32_t  width,
             int       compress)
{
  const size_t n = (size_t) width + (width & 1);
  uint8_t     *dst;
  size_t       packed;
  size_t       pos  = 0;
  size_t       in   = 0;
  size_t       last = 0;

  row[n - 1] = row[width - 1];
  if (!compress || n == width)
    {
      put_row (w, row, n, compress);
      return;
    }
  if (!writer_reserve (w, ilbm_byterun1_bound (n)))
    return;
  dst    = w->data + w->size;
  packed = ilbm_byterun1_pack (dst, row, n);

  /* Find the row offset where the last code starts. */
  while (pos < packed)
    {
      const int8_t code = (int8_t) dst[pos];

      last = in;
      if (code >= 0)
        {
          in  += (size_t) code + 1;
          pos += (size_t) code + 2;
        }
      else
        {
          in  += (size_t) (1 - code);
          pos += 2;
        }
    }
  if (last == width)
    {
      /* Pack all but the last pixel, then a run of 2 for it and the pad. */
      packed = width > 1 ? ilbm_byterun1_pack (dst, row, width - 1) : 0;
      dst[packed++] = 0xFF;
      dst[packed++] = row[width - 1];
    }
  w->size += packed;
}

/**** Pixels ****/

static int
pixel_opaque (const IlbmImage *image,
              const uint8_t   *pixel,
              size_t           bpp,
              uint8_t          threshold)
{
  return !image->has_alpha || pixel[bpp - 1] >= threshold;
}

/*
 * Writes one row of planar data: `planes` bit planes taken from bit 0 up of
 * values, each ilbm_row_bytes (width) bytes, leftmost pixel in the MSB.
 */
static void
put_planar_row (Writer         *w,
                const uint32_t *values,
                uint32_t        width,
                unsigned        planes,
                int             compress,
                uint8_t        *scratch)
{
  const size_t row_bytes = ilbm_row_bytes (width);

  for (unsigned p = 0; p < planes; p++)
    {
      memset (scratch, 0, row_bytes);
      for (uint32_t x = 0; x < width; x++)
        {
          if ((values[x] >> p) & 1)
            scratch[x >> 3] |= (uint8_t) (0x80 >> (x & 7));
        }
      put_row (w, scratch, row_bytes, compress);
    }
}

/* Writes one RGBN/RGB8 run: item holds the pixel bits, the count is added. */
static void
put_run (Writer   *w,
         uint32_t  item,
         size_t    count,
         int       rgb8)
{
  const unsigned max_inline = rgb8 ? 127 : 7;

  while (count > 0)
    {
      size_t n = count > 65535 ? 65535 : count;

      if (n <= max_inline)
        {
          if (rgb8)
            put_be32 (w, item | (uint32_t) n);
          else
            put_be16 (w, item | (unsigned) n);
        }
      else
        {
          if (rgb8)
            put_be32 (w, item);
          else
            put_be16 (w, item);
          if (n <= 255)
            put_u8 (w, (unsigned) n);
          else
            {
              put_u8 (w, 0);
              put_be16 (w, (unsigned) n);
            }
        }
      count -= n;
    }
}

static uint8_t
quantize4 (uint8_t v)
{
  return (uint8_t) ((v * 15 + 127) / 255);
}

/**** Planning ****/

/*
 * Extra Half-Brite: entries 32 and up equal the half of entry i - 32.
 * Returns 0 for no EHB, 1 for the c >> 1 rule, 2 for the 12-bit rule, which
 * also needs every base entry to have equal nibbles.
 */
static int
detect_ehb (const uint8_t *palette,
            unsigned       count)
{
  for (int twelve_bit = 1; twelve_bit >= 0; twelve_bit--)
    {
      int ok = 1;

      for (unsigned i = 0; i < 32 * 3 && ok && twelve_bit; i++)
        {
          if (palette[i] != (palette[i] >> 4) * 0x11)
            ok = 0;
        }
      for (unsigned i = 32 * 3; i < count * 3 && ok; i++)
        {
          if (palette[i] != ilbm_ehb_half (palette[i - 32 * 3], twelve_bit))
            ok = 0;
        }
      if (ok)
        return twelve_bit ? 2 : 1;
    }
  return 0;
}

/* Return values of free_transparent_index() besides an index. */
#define NO_TRANSPARENT_PIXEL (-1)
#define NO_FREE_INDEX        (-2)

/*
 * The index that transparent pixels of a PBM get when a mask plane was asked
 * for: `preferred` if no opaque pixel uses it, else the first index no
 * opaque pixel uses (past the palette if need be). NO_TRANSPARENT_PIXEL when
 * no pixel needs one, NO_FREE_INDEX when opaque pixels use all 256.
 */
static int
free_transparent_index (const IlbmImage *image,
                        uint8_t          threshold,
                        unsigned         preferred)
{
  const size_t n = (size_t) image->width * image->height;
  uint8_t      used[256] = { 0 };
  int          transparent = 0;

  for (size_t i = 0; i < n; i++)
    {
      if (image->pixels[i * 2 + 1] >= threshold)
        used[image->pixels[i * 2]] = 1;
      else
        transparent = 1;
    }
  if (! transparent)
    return NO_TRANSPARENT_PIXEL;
  if (! used[preferred])
    return (int) preferred;
  for (unsigned i = 0; i < 256; i++)
    {
      if (! used[i])
        return (int) i;
    }
  return NO_FREE_INDEX;
}

static IlbmStatus
make_plan (const IlbmImage         *image,
           const IlbmEncodeOptions *options,
           Plan                    *plan,
           char                    *error,
           size_t                   error_size)
{
  const int indexed      = image->color == ILBM_COLOR_INDEXED;
  IlbmFormat format      = options->format;
  IlbmMask   mask        = options->mask;
  unsigned   transparent = options->transparent_index;
  int        has_palette = format == ILBM_FORMAT_PBM ||
                           (format == ILBM_FORMAT_AUTO && indexed);

  memset (plan, 0, sizeof *plan);

  if (format == ILBM_FORMAT_PBM && !indexed)
    return ilbm_fail (error, error_size, ILBM_ERROR_ARGUMENT,
                      "PBM needs an indexed image");

  /* PBM has no mask plane: transparent pixels get a color key on an index
   * that no opaque pixel uses; without transparent pixels there is no mask. */
  if (mask == ILBM_MASK_PLANE && format == ILBM_FORMAT_PBM)
    {
      const int index = image->has_alpha
                        ? free_transparent_index (image, options->alpha_threshold,
                                                  transparent)
                        : NO_TRANSPARENT_PIXEL;

      if (index == NO_FREE_INDEX)
        return ilbm_fail (error, error_size, ILBM_ERROR_ARGUMENT,
                          "PBM has no mask plane, and all 256 colors are "
                          "used by opaque pixels, so none is free to mark "
                          "transparency");
      if (index == NO_TRANSPARENT_PIXEL)
        mask = ILBM_MASK_NONE;
      else
        {
          mask        = ILBM_MASK_COLOR;
          transparent = (unsigned) index;
        }
    }
  else if (mask == ILBM_MASK_COLOR && !has_palette)
    mask = ILBM_MASK_PLANE;

  plan->mask_plane = mask == ILBM_MASK_PLANE && image->has_alpha;
  plan->color_key  = mask == ILBM_MASK_COLOR;

  if (has_palette)
    {
      plan->cmap_size = image->palette_size;
      memcpy (plan->cmap, image->palette, (size_t) image->palette_size * 3);
      if (plan->color_key)
        {
          /* Pad with black up to the transparent index. */
          if (transparent >= plan->cmap_size)
            plan->cmap_size = transparent + 1;
          plan->masking     = ILBM_MASKING_TRANSPARENT_COLOR;
          plan->transparent = transparent;
        }
    }

  switch (format)
    {
    case ILBM_FORMAT_AUTO:
      plan->form_type   = ILBM_ID_ILBM;
      plan->compression = options->compress ? ILBM_COMPRESSION_BYTERUN1
                                            : ILBM_COMPRESSION_NONE;
      if (indexed)
        {
          int ehb = 0;

          if (options->detect_ehb && plan->cmap_size >= 33 && plan->cmap_size <= 64)
            ehb = detect_ehb (plan->cmap, plan->cmap_size);
          if (ehb)
            {
              plan->ehb       = 1;
              plan->planes    = 6;
              plan->cmap_size = 32;
              if (ehb == 2)
                {
                  /* Amiga 12-bit registers; readers expand 0xF0 to 0xFF
                   * and use the 12-bit halves. */
                  for (unsigned i = 0; i < 32 * 3; i++)
                    plan->cmap[i] &= 0xF0;
                  plan->cmap_12bit = 1;
                }
            }
          else
            {
              plan->planes = 1;
              while ((1u << plan->planes) < plan->cmap_size)
                plan->planes++;
            }
          plan->write_camg = 1;
        }
      else
        plan->planes = 24;
      break;

    case ILBM_FORMAT_HAM6:
    case ILBM_FORMAT_HAM8:
      {
        IlbmStatus status;

        plan->form_type   = ILBM_ID_ILBM;
        plan->compression = options->compress ? ILBM_COMPRESSION_BYTERUN1
                                              : ILBM_COMPRESSION_NONE;
        plan->planes      = format == ILBM_FORMAT_HAM6 ? 6 : 8;
        plan->ham         = plan->planes;
        plan->write_camg  = 1;
        status = ilbm_ham_choose_palette (image, plan->planes, plan->mask_plane,
                                          options->alpha_threshold,
                                          plan->ham_palette);
        if (status != ILBM_OK)
          return ilbm_fail (error, error_size, status, "Out of memory");
        plan->cmap_size = 1u << ilbm_ham_data_bits (plan->planes);
        memcpy (plan->cmap, plan->ham_palette, (size_t) plan->cmap_size * 3);
      }
      break;

    case ILBM_FORMAT_PBM:
      plan->form_type   = ILBM_ID_PBM;
      plan->compression = options->compress ? ILBM_COMPRESSION_BYTERUN1
                                            : ILBM_COMPRESSION_NONE;
      plan->planes      = 8;
      break;

    case ILBM_FORMAT_RGBN:
    case ILBM_FORMAT_RGB8:
      plan->form_type   = format == ILBM_FORMAT_RGBN ? ILBM_ID_RGBN : ILBM_ID_RGB8;
      plan->compression = ILBM_COMPRESSION_RGBN;
      plan->planes      = format == ILBM_FORMAT_RGBN ? 13 : 25;
      break;
    }

  if (plan->mask_plane && plan->compression != ILBM_COMPRESSION_RGBN)
    plan->masking = ILBM_MASKING_HAS_MASK;

  if (plan->write_camg)
    {
      if (image->has_camg)
        plan->camg = image->camg & ~(ILBM_CAMG_HAM | ILBM_CAMG_EHB);
      else
        {
          if (image->width >= 400)
            plan->camg |= ILBM_CAMG_HIRES;
          if (image->height >= 330)
            plan->camg |= ILBM_CAMG_LACE;
        }
      if (plan->ham)
        plan->camg |= ILBM_CAMG_HAM;
      if (plan->ehb)
        plan->camg |= ILBM_CAMG_EHB;
    }
  return ILBM_OK;
}

/**** Bodies ****/

static IlbmStatus
write_body (Writer                  *w,
            const IlbmImage         *image,
            const IlbmEncodeOptions *options,
            const Plan              *plan)
{
  const uint32_t width     = image->width;
  const size_t   bpp       = ilbm_bytes_per_pixel (image);
  const uint8_t  threshold = options->alpha_threshold;
  const int      compress  = plan->compression == ILBM_COMPRESSION_BYTERUN1;
  uint32_t      *values;
  uint8_t       *scratch;
  uint8_t       *rgb_row   = NULL;

  values  = malloc ((size_t) width * sizeof *values);
  /* Plane row, PBM row (width + pad) or HAM values. */
  scratch = malloc ((size_t) width + 2);
  if (plan->ham && image->color == ILBM_COLOR_INDEXED)
    rgb_row = malloc ((size_t) width * 3);
  if (!values || !scratch || (plan->ham && image->color == ILBM_COLOR_INDEXED && !rgb_row))
    {
      free (values);
      free (scratch);
      free (rgb_row);
      return ILBM_ERROR_NOMEM;
    }

  for (uint32_t y = 0; y < image->height && w->status == ILBM_OK; y++)
    {
      const uint8_t *row = image->pixels + (size_t) y * width * bpp;

      if (plan->form_type == ILBM_ID_PBM)
        {
          for (uint32_t x = 0; x < width; x++)
            {
              const uint8_t *p = row + x * bpp;

              scratch[x] = plan->color_key && !pixel_opaque (image, p, bpp, threshold)
                             ? (uint8_t) plan->transparent : p[0];
            }
          put_pbm_row (w, scratch, width, compress);
        }
      else if (plan->form_type == ILBM_ID_RGBN || plan->form_type == ILBM_ID_RGB8)
        {
          const int rgb8 = plan->form_type == ILBM_ID_RGB8;
          uint32_t  x0   = 0;

          for (uint32_t x = 0; x < width; x++)
            {
              const uint8_t *c       = ilbm_pixel_rgb (image, (size_t) y * width + x);
              const unsigned genlock = plan->mask_plane &&
                                       !pixel_opaque (image, row + x * bpp, bpp, threshold);

              if (rgb8)
                values[x] = ((uint32_t) c[0] << 24) | ((uint32_t) c[1] << 16) |
                            ((uint32_t) c[2] << 8) | (genlock << 7);
              else
                values[x] = ((uint32_t) quantize4 (c[0]) << 12) |
                            ((uint32_t) quantize4 (c[1]) << 8) |
                            ((uint32_t) quantize4 (c[2]) << 4) | (genlock << 3);
            }
          /* Runs end at the end of the row. */
          for (uint32_t x = 1; x <= width; x++)
            {
              if (x == width || values[x] != values[x0])
                {
                  put_run (w, values[x0], x - x0, rgb8);
                  x0 = x;
                }
            }
        }
      else
        {
          unsigned planes = plan->planes;

          if (plan->ham)
            {
              const uint8_t *rgb    = row;
              size_t         stride = bpp;

              if (image->color == ILBM_COLOR_INDEXED)
                {
                  for (uint32_t x = 0; x < width; x++)
                    memcpy (rgb_row + x * 3, image->palette + (size_t) row[x * bpp] * 3, 3);
                  rgb    = rgb_row;
                  stride = 3;
                }
              ilbm_ham_encode_row (rgb, stride, width, plan->ham, plan->ham_palette,
                                   scratch, NULL);
              for (uint32_t x = 0; x < width; x++)
                values[x] = scratch[x];
            }
          else if (image->color == ILBM_COLOR_INDEXED)
            {
              for (uint32_t x = 0; x < width; x++)
                {
                  const uint8_t *p = row + x * bpp;

                  values[x] = plan->color_key && !pixel_opaque (image, p, bpp, threshold)
                                ? plan->transparent : p[0];
                }
            }
          else
            {
              for (uint32_t x = 0; x < width; x++)
                {
                  const uint8_t *p = row + x * bpp;

                  values[x] = (uint32_t) p[0] | ((uint32_t) p[1] << 8) |
                              ((uint32_t) p[2] << 16);
                }
            }

          if (plan->mask_plane)
            {
              for (uint32_t x = 0; x < width; x++)
                {
                  if (pixel_opaque (image, row + x * bpp, bpp, threshold))
                    values[x] |= (uint32_t) 1 << planes;
                }
              planes++;
            }
          put_planar_row (w, values, width, planes, compress, scratch);
        }
    }

  free (values);
  free (scratch);
  free (rgb_row);
  return w->status;
}

/**** Public API ****/

void
ilbm_encode_options_init (IlbmEncodeOptions *options)
{
  memset (options, 0, sizeof *options);
  options->format            = ILBM_FORMAT_AUTO;
  options->compress          = 1;
  options->detect_ehb        = 1;
  options->mask              = ILBM_MASK_PLANE;
  options->alpha_threshold   = 128;
  options->transparent_index = 0;
}

static IlbmStatus
check_input (const IlbmImage         *image,
             const IlbmEncodeOptions *options,
             char                    *error,
             size_t                   error_size)
{
  if (image->width == 0 || image->height == 0)
    return ilbm_fail (error, error_size, ILBM_ERROR_ARGUMENT,
                      "Image has no pixels (%ux%u)",
                      (unsigned) image->width, (unsigned) image->height);
  if (image->width > 65535 || image->height > 65535 ||
      (uint64_t) image->width * image->height > ILBM_MAX_PIXELS)
    return ilbm_fail (error, error_size, ILBM_ERROR_TOO_LARGE,
                      "Image of %ux%u pixels is too large for IFF",
                      (unsigned) image->width, (unsigned) image->height);
  if (!image->pixels)
    return ilbm_fail (error, error_size, ILBM_ERROR_ARGUMENT, "Image has no pixel data");
  if (image->color != ILBM_COLOR_INDEXED && image->color != ILBM_COLOR_RGB)
    return ilbm_fail (error, error_size, ILBM_ERROR_ARGUMENT, "Unknown color type");
  if ((unsigned) options->format > ILBM_FORMAT_RGB8)
    return ilbm_fail (error, error_size, ILBM_ERROR_ARGUMENT, "Unknown output format");
  if ((unsigned) options->mask > ILBM_MASK_COLOR)
    return ilbm_fail (error, error_size, ILBM_ERROR_ARGUMENT, "Unknown mask type");
  if (options->transparent_index >= 256)
    return ilbm_fail (error, error_size, ILBM_ERROR_ARGUMENT,
                      "Transparent index %u is above 255", options->transparent_index);

  if (image->color == ILBM_COLOR_INDEXED)
    {
      const size_t bpp   = ilbm_bytes_per_pixel (image);
      const size_t count = (size_t) image->width * image->height;

      if (image->palette_size < 1 || image->palette_size > 256)
        return ilbm_fail (error, error_size, ILBM_ERROR_ARGUMENT,
                          "Palette size %u is not between 1 and 256", image->palette_size);
      for (size_t i = 0; i < count; i++)
        {
          if (image->pixels[i * bpp] >= image->palette_size)
            return ilbm_fail (error, error_size, ILBM_ERROR_ARGUMENT,
                              "Pixel index %u is outside the palette of %u colors",
                              image->pixels[i * bpp], image->palette_size);
        }
    }
  return ILBM_OK;
}

IlbmStatus
ilbm_encode (const IlbmImage         *image,
             const IlbmEncodeOptions *options,
             uint8_t                **out,
             size_t                  *out_size,
             char                    *error,
             size_t                   error_size)
{
  Writer     w = { NULL, 0, 0, ILBM_OK };
  Plan      *plan;
  IlbmStatus status;
  size_t     form;
  size_t     chunk;

  if (!image || !options || !out || !out_size)
    return ilbm_fail (error, error_size, ILBM_ERROR_ARGUMENT, "Missing argument");
  *out      = NULL;
  *out_size = 0;

  status = check_input (image, options, error, error_size);
  if (status != ILBM_OK)
    return status;

  plan = malloc (sizeof *plan);
  if (!plan)
    return ilbm_fail (error, error_size, ILBM_ERROR_NOMEM, "Out of memory");
  status = make_plan (image, options, plan, error, error_size);
  if (status != ILBM_OK)
    {
      free (plan);
      return status;
    }

  put_be32 (&w, ILBM_ID_FORM);
  put_be32 (&w, 0);
  form = w.size;
  put_be32 (&w, plan->form_type);

  chunk = chunk_begin (&w, ILBM_ID_BMHD);
  put_be16 (&w, image->width);
  put_be16 (&w, image->height);
  put_be16 (&w, 0);
  put_be16 (&w, 0);
  put_u8 (&w, plan->planes);
  put_u8 (&w, plan->masking);
  put_u8 (&w, plan->compression);
  /* Flags: the CMAP holds full 8-bit values unless written as 12-bit. */
  put_u8 (&w, plan->cmap_size && !plan->cmap_12bit ? ILBM_BMHD_FLAG_CMAPOK : 0);
  put_be16 (&w, plan->masking == ILBM_MASKING_TRANSPARENT_COLOR ? plan->transparent : 0);
  if (image->x_aspect && image->y_aspect)
    {
      put_u8 (&w, image->x_aspect);
      put_u8 (&w, image->y_aspect);
    }
  else
    {
      put_u8 (&w, 1);
      put_u8 (&w, 1);
    }
  put_be16 (&w, image->width);
  put_be16 (&w, image->height);
  chunk_end (&w, chunk);

  if (plan->cmap_size)
    {
      chunk = chunk_begin (&w, ILBM_ID_CMAP);
      put_bytes (&w, plan->cmap, (size_t) plan->cmap_size * 3);
      chunk_end (&w, chunk);
    }

  if (plan->write_camg)
    {
      chunk = chunk_begin (&w, ILBM_ID_CAMG);
      put_be32 (&w, plan->camg);
      chunk_end (&w, chunk);
    }

  if (image->x_dpi && image->y_dpi)
    {
      chunk = chunk_begin (&w, ILBM_ID_DPI);
      put_be16 (&w, image->x_dpi);
      put_be16 (&w, image->y_dpi);
      chunk_end (&w, chunk);
    }

  if (image->comment && image->comment[0])
    {
      chunk = chunk_begin (&w, ILBM_ID_ANNO);
      put_bytes (&w, image->comment, strlen (image->comment));
      chunk_end (&w, chunk);
    }

  chunk = chunk_begin (&w, ILBM_ID_BODY);
  if (w.status == ILBM_OK)
    w.status = write_body (&w, image, options, plan);
  chunk_end (&w, chunk);
  free (plan);

  /* The FORM size covers the pad bytes. */
  if (w.status == ILBM_OK)
    {
      if (w.size - form > UINT32_MAX)
        w.status = ILBM_ERROR_TOO_LARGE;
      else
        patch_be32 (&w, form - 4, (uint32_t) (w.size - form));
    }

  if (w.status != ILBM_OK)
    {
      free (w.data);
      if (w.status == ILBM_ERROR_NOMEM)
        return ilbm_fail (error, error_size, w.status, "Out of memory");
      return ilbm_fail (error, error_size, w.status, "Encoded image exceeds the IFF size limit");
    }

  *out      = w.data;
  *out_size = w.size;
  return ILBM_OK;
}
