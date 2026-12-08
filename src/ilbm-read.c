/*
 * IFF image decoder: ILBM, PBM, ACBM, RGBN and RGB8.
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 as published by
 * the Free Software Foundation. See the file COPYING.
 */

#include <stdlib.h>
#include <string.h>

#include "ilbm-private.h"

/* Nesting limit for FORM ANIM, CAT and LIST. */
#define MAX_DEPTH 8

/**** Chunks ****/

typedef struct
{
  const uint8_t *data;
  size_t         size;
  size_t         pos;
} ChunkIter;

typedef struct
{
  const uint8_t *data;
  size_t         size;
  int            present;
} Chunk;

static void
chunk_iter_init (ChunkIter     *it,
                 const uint8_t *data,
                 size_t         size)
{
  it->data = data;
  it->size = size;
  it->pos  = 0;
}

/* Returns 0 at the end. A size running past the end is clamped. */
static int
chunk_next (ChunkIter      *it,
            uint32_t       *id,
            const uint8_t **body,
            size_t         *body_size)
{
  size_t avail;
  size_t len;

  if (it->pos > it->size || it->size - it->pos < 8)
    return 0;

  *id   = ilbm_read_be32 (it->data + it->pos);
  len   = ilbm_read_be32 (it->data + it->pos + 4);
  avail = it->size - it->pos - 8;
  if (len > avail)
    len = avail;

  *body      = it->data + it->pos + 8;
  *body_size = len;
  it->pos   += 8 + len + (len & 1);
  return 1;
}

static void
chunk_take_first (Chunk         *chunk,
                  const uint8_t *body,
                  size_t         size)
{
  if (! chunk->present)
    {
      chunk->data    = body;
      chunk->size    = size;
      chunk->present = 1;
    }
}

/**** Finding the image FORM ****/

/* PROP chunks of the enclosing LISTs, outermost first. */
#define MAX_PROPS 16

typedef struct
{
  uint32_t       type;
  const uint8_t *data;      /* Contents after the PROP type. */
  size_t         size;
} Prop;

typedef struct
{
  Prop prop[MAX_PROPS];
  int  count;
} Props;

typedef struct
{
  uint32_t       form_type;
  const uint8_t *form;      /* Contents after the FORM type. */
  size_t         form_size;
  Props          props;     /* Properties in scope of the FORM. */
  int            found;
  int            extra;
} Search;

static int
is_image_type (uint32_t type)
{
  return type == ILBM_ID_ILBM || type == ILBM_ID_PBM || type == ILBM_ID_ACBM ||
         type == ILBM_ID_RGBN || type == ILBM_ID_RGB8;
}

static void
search_chunks (const uint8_t *data,
               size_t         size,
               int            depth,
               int            in_anim,
               int            in_list,
               const Props   *outer,
               Search        *s)
{
  ChunkIter      it;
  uint32_t       id;
  const uint8_t *body;
  size_t         len;
  Props          scope = *outer;

  chunk_iter_init (&it, data, size);
  while (! s->extra && chunk_next (&it, &id, &body, &len))
    {
      uint32_t type;

      /* Anything after the first frame of an animation is more images. */
      if (s->found && in_anim)
        {
          s->extra = 1;
          break;
        }
      if (len < 4)
        continue;

      type = ilbm_read_be32 (body);
      if (id == ILBM_ID_FORM)
        {
          if (is_image_type (type))
            {
              if (s->found)
                {
                  s->extra = 1;
                }
              else
                {
                  s->found     = 1;
                  s->form_type = type;
                  s->form      = body + 4;
                  s->form_size = len - 4;
                  s->props     = scope;
                }
            }
          else if (type == ILBM_ID_ANIM && depth < MAX_DEPTH)
            {
              search_chunks (body + 4, len - 4, depth + 1, 1, 0, &scope, s);
            }
        }
      else if (id == ILBM_ID_PROP && in_list && ! s->found && scope.count < MAX_PROPS)
        {
          scope.prop[scope.count].type = type;
          scope.prop[scope.count].data = body + 4;
          scope.prop[scope.count].size = len - 4;
          scope.count++;
        }
      else if ((id == ILBM_ID_LIST || id == ILBM_ID_CAT) && depth < MAX_DEPTH)
        {
          search_chunks (body + 4, len - 4, depth + 1, 0, id == ILBM_ID_LIST,
                         &scope, s);
        }
    }
}

/**** Decoder state ****/

typedef enum
{
  MODE_INDEXED,
  MODE_EHB,
  MODE_HAM,
  MODE_DEEP
} Mode;

typedef enum
{
  ALPHA_NONE,
  ALPHA_MASK,  /* Mask plane, bit 1 = opaque. */
  ALPHA_COLOR, /* Pixel value == transparentColor. */
  ALPHA_PLANES /* 32 planes: alpha in planes 24..31. */
} AlphaSource;

typedef struct
{
  IlbmImage  *image;
  uint32_t    width;
  uint32_t    height;
  size_t      bpp;

  Mode        mode;
  unsigned    planes;          /* Effective planes (after DEST). */
  AlphaSource alpha;
  unsigned    transparent;
  int         any_transparent;
  unsigned    max_index;

  uint8_t     ham_palette[64 * 3];
  uint8_t    *ham_row;

  unsigned    deep_bits;       /* Bits per channel of deep RGB. */
  uint8_t     deep_scale[256];

  int         use_dest;
  uint8_t     dest_lut[256];

  int         cmap_ok;         /* BMHD CMAPOK: the CMAP is never 12-bit. */
} Decoder;

static int
mul_size (size_t  a,
          size_t  b,
          size_t *result)
{
  if (a != 0 && b > SIZE_MAX / a)
    return 0;
  *result = a * b;
  return 1;
}

static int
append_comment (IlbmImage     *image,
                size_t        *length,
                const uint8_t *text,
                size_t         size)
{
  const uint8_t *nul;
  size_t         n;
  size_t         sep;
  char          *comment;

  if (size == 0)
    return 1;
  nul = memchr (text, 0, size);
  n   = nul ? (size_t) (nul - text) : size;
  if (n == 0)
    return 1;

  sep     = image->comment ? 1 : 0;
  comment = realloc (image->comment, *length + sep + n + 1);
  if (! comment)
    return 0;
  if (sep)
    comment[(*length)++] = '\n';
  memcpy (comment + *length, text, n);
  *length += n;
  comment[*length] = '\0';
  image->comment = comment;
  return 1;
}

static void
gray_ramp (uint8_t  *palette,
           unsigned  count)
{
  for (unsigned i = 0; i < count; i++)
    {
      uint8_t v = (uint8_t) (i * 255 / (count - 1));

      palette[i * 3 + 0] = v;
      palette[i * 3 + 1] = v;
      palette[i * 3 + 2] = v;
    }
}

static IlbmStatus
alloc_pixels (Decoder *d)
{
  IlbmImage *image = d->image;
  size_t     count;
  size_t     total;

  d->bpp = ilbm_bytes_per_pixel (image);
  if (! mul_size (d->width, d->height, &count) ||
      ! mul_size (count, d->bpp, &total))
    return ILBM_ERROR_TOO_LARGE;
  image->pixels = calloc (total, 1);
  return image->pixels ? ILBM_OK : ILBM_ERROR_NOMEM;
}

/* Removes the alpha byte from every pixel when no pixel is transparent. */
static void
finish_alpha (Decoder *d)
{
  IlbmImage *image = d->image;
  size_t     count;
  size_t     keep;
  uint8_t   *shrunk;

  if (! image->has_alpha || d->any_transparent)
    return;

  count = (size_t) d->width * d->height;
  keep  = d->bpp - 1;
  for (size_t i = 0; i < count; i++)
    {
      for (size_t c = 0; c < keep; c++)
        image->pixels[i * keep + c] = image->pixels[i * d->bpp + c];
    }
  image->has_alpha = 0;
  d->bpp           = keep;

  shrunk = realloc (image->pixels, count * keep);
  if (shrunk)
    image->pixels = shrunk;
}

/**** Palettes and modes ****/

static Mode
select_mode (unsigned     planes,
             const Chunk *camg,
             unsigned     cmap_count)
{
  if (camg->present && camg->size >= 4)
    {
      uint32_t modes = ilbm_read_be32 (camg->data);

      if ((modes & ILBM_CAMG_HAM) && planes >= 5 && planes <= 8)
        return MODE_HAM;
      if ((modes & ILBM_CAMG_EHB) && planes == 6)
        return MODE_EHB;
      return MODE_INDEXED;
    }

  if (planes == 6)
    {
      if (cmap_count >= 1 && cmap_count <= 16)
        return MODE_HAM;
      if (cmap_count >= 17 && cmap_count <= 32)
        return MODE_EHB;
    }
  return MODE_INDEXED;
}

/* Sets up the mode and the palette of a source with up to 8 planes. */
static void
setup_palette (Decoder     *d,
               const Chunk *cmap_chunk,
               const Chunk *camg)
{
  IlbmImage *image = d->image;
  uint8_t    cmap[256 * 3];
  unsigned   cmap_count = 0;
  int        twelve_bit = 0;

  if (cmap_chunk->present)
    {
      size_t entries = cmap_chunk->size / 3;

      cmap_count = entries > 256 ? 256 : (unsigned) entries;
      memcpy (cmap, cmap_chunk->data, (size_t) cmap_count * 3);
      if (! d->cmap_ok && ilbm_palette_is_12bit (cmap, cmap_count))
        {
          ilbm_palette_expand_12bit (cmap, cmap_count);
          twelve_bit = 1;
        }
    }

  d->mode = select_mode (d->planes, camg, cmap_count);

  switch (d->mode)
    {
    case MODE_HAM:
      {
        unsigned n = 1u << ilbm_ham_data_bits (d->planes);

        memset (d->ham_palette, 0, sizeof d->ham_palette);
        if (cmap_count > 0)
          {
            memcpy (d->ham_palette, cmap, (size_t) (cmap_count < n ? cmap_count : n) * 3);
          }
        else
          {
            gray_ramp (d->ham_palette, n);
            image->warnings |= ILBM_WARNING_NO_PALETTE;
          }
        image->color = ILBM_COLOR_RGB;
        image->ham   = d->planes;
      }
      break;

    case MODE_EHB:
      memset (image->palette, 0, sizeof image->palette);
      if (cmap_count > 0)
        {
          memcpy (image->palette, cmap, (size_t) (cmap_count < 32 ? cmap_count : 32) * 3);
        }
      else
        {
          gray_ramp (image->palette, 32);
          image->warnings |= ILBM_WARNING_NO_PALETTE;
        }
      for (unsigned i = 0; i < 32 * 3; i++)
        image->palette[32 * 3 + i] = ilbm_ehb_half (image->palette[i], twelve_bit);
      image->palette_size = 64;
      image->color        = ILBM_COLOR_INDEXED;
      image->ehb          = 1;
      break;

    case MODE_INDEXED:
    case MODE_DEEP:
      {
        unsigned n = 1u << d->planes;

        if (cmap_count > 0)
          {
            image->palette_size = cmap_count < n ? cmap_count : n;
            memcpy (image->palette, cmap, (size_t) image->palette_size * 3);
          }
        else
          {
            gray_ramp (image->palette, n);
            image->palette_size = n;
            image->warnings    |= ILBM_WARNING_NO_PALETTE;
          }
        image->color = ILBM_COLOR_INDEXED;
      }
      break;
    }
}

/* Extends the palette with black up to the largest index used. */
static void
finish_palette (Decoder *d)
{
  IlbmImage *image = d->image;

  if (image->color != ILBM_COLOR_INDEXED || d->max_index < image->palette_size)
    return;
  memset (image->palette + image->palette_size * 3, 0,
          (size_t) (d->max_index + 1 - image->palette_size) * 3);
  image->palette_size = d->max_index + 1;
  image->warnings    |= ILBM_WARNING_PALETTE_EXTENDED;
}

/* DEST: destination bit b comes from the next stored plane if planePick
 * bit b is set, otherwise from planeOnOff bit b. */
static void
build_dest_lut (Decoder       *d,
                const uint8_t *dest,
                unsigned       stored)
{
  const unsigned depth  = dest[0];
  const unsigned pick   = ilbm_read_be16 (dest + 2);
  const unsigned on_off = ilbm_read_be16 (dest + 4);

  memset (d->dest_lut, 0, sizeof d->dest_lut);
  for (unsigned s = 0; s < (1u << stored); s++)
    {
      unsigned next = 0;
      unsigned v    = 0;

      for (unsigned b = 0; b < depth; b++)
        {
          if ((pick >> b) & 1)
            {
              if (next < stored && ((s >> next) & 1))
                v |= 1u << b;
              next++;
            }
          else if ((on_off >> b) & 1)
            {
              v |= 1u << b;
            }
        }
      d->dest_lut[s] = (uint8_t) v;
    }
  d->use_dest = 1;
  d->planes   = depth;
}

/**** Rows ****/

static inline unsigned
row_bit (const uint8_t *row,
         uint32_t       x)
{
  return (row[x >> 3] >> (7 - (x & 7))) & 1;
}

/* Gathers `planes` plane rows, plane_stride bytes apart, into pixel values. */
static void
gather_row (const uint8_t *row,
            size_t         plane_stride,
            unsigned       planes,
            uint32_t       width,
            uint32_t      *values)
{
  memset (values, 0, (size_t) width * sizeof *values);
  for (unsigned k = 0; k < planes; k++)
    {
      const uint8_t  *src = row + k * plane_stride;
      const uint32_t  bit = (uint32_t) 1 << k;

      for (uint32_t x = 0; x < width; x++)
        {
          if (row_bit (src, x))
            values[x] |= bit;
        }
    }
}

static void
emit_alpha (Decoder        *d,
            uint8_t        *out,
            const uint32_t *values,
            const uint8_t  *mask_row)
{
  if (d->alpha == ALPHA_NONE)
    return;

  for (uint32_t x = 0; x < d->width; x++)
    {
      uint8_t *a = out + x * d->bpp + d->bpp - 1;

      switch (d->alpha)
        {
        case ALPHA_NONE:
          break;
        case ALPHA_MASK:
          *a = row_bit (mask_row, x) ? 255 : 0;
          break;
        case ALPHA_COLOR:
          *a = values[x] == d->transparent ? 0 : 255;
          break;
        case ALPHA_PLANES:
          *a = (uint8_t) (values[x] >> 24);
          if (mask_row && ! row_bit (mask_row, x))
            *a = 0;
          break;
        }
      if (*a < 255)
        d->any_transparent = 1;
    }
}

/* Writes one row of pixel values (palette indexes, HAM values or deep RGB). */
static void
emit_row (Decoder        *d,
          uint32_t        y,
          const uint32_t *values,
          const uint8_t  *mask_row)
{
  uint8_t *out = d->image->pixels + (size_t) y * d->width * d->bpp;

  switch (d->mode)
    {
    case MODE_HAM:
      {
        const uint32_t value_mask = (1u << d->planes) - 1;

        for (uint32_t x = 0; x < d->width; x++)
          d->ham_row[x] = (uint8_t) (values[x] & value_mask);
        ilbm_ham_decode_row (d->ham_row, d->width, d->planes, d->ham_palette,
                             out, d->bpp);
      }
      break;

    case MODE_INDEXED:
    case MODE_EHB:
      for (uint32_t x = 0; x < d->width; x++)
        {
          const uint32_t v = values[x];

          out[x * d->bpp] = (uint8_t) v;
          if (v > d->max_index)
            d->max_index = v;
        }
      break;

    case MODE_DEEP:
      {
        const unsigned n    = d->deep_bits;
        const uint32_t mask = (1u << n) - 1;

        for (uint32_t x = 0; x < d->width; x++)
          {
            const uint32_t v = values[x];
            uint8_t       *p = out + x * d->bpp;

            p[0] = d->deep_scale[v & mask];
            p[1] = d->deep_scale[(v >> n) & mask];
            p[2] = d->deep_scale[(v >> (2 * n)) & mask];
          }
      }
      break;
    }

  emit_alpha (d, out, values, mask_row);
}

/**** Bodies ****/

typedef struct
{
  uint8_t  *dst;
  size_t    row_stride;
  uint32_t  height;
  size_t    columns;
  size_t    column;
  uint32_t  row;
} VdatPlane;

/* Stores the next word of a plane, column-major. Returns 0 when it is full. */
static int
vdat_put (VdatPlane *p,
          unsigned   word)
{
  uint8_t *out;

  if (p->column >= p->columns)
    return 0;
  out    = p->dst + (size_t) p->row * p->row_stride + p->column * 2;
  out[0] = (uint8_t) (word >> 8);
  out[1] = (uint8_t) word;
  if (++p->row == p->height)
    {
      p->row = 0;
      p->column++;
    }
  return 1;
}

static void
vdat_decode_plane (const uint8_t *data,
                   size_t         size,
                   VdatPlane     *p,
                   unsigned      *warnings)
{
  size_t cmd_end;
  size_t pos;

  if (size < 2)
    {
      *warnings |= ILBM_WARNING_TRUNCATED;
      return;
    }
  cmd_end = ilbm_read_be16 (data);
  if (cmd_end < 2)
    {
      *warnings |= ILBM_WARNING_BAD_COMPRESSION;
      return;
    }
  if (cmd_end > size)
    {
      *warnings |= ILBM_WARNING_TRUNCATED;
      cmd_end = size;
    }

  pos = cmd_end;
  for (size_t i = 2; i < cmd_end; i++)
    {
      const int8_t cmd = (int8_t) data[i];
      size_t       count;
      int          literal;

      if (cmd == 0 || cmd == 1)
        {
          if (size - pos < 2)
            goto truncated;
          count   = ilbm_read_be16 (data + pos);
          pos    += 2;
          literal = cmd == 0;
        }
      else if (cmd < 0)
        {
          count   = (size_t) -cmd;
          literal = 1;
        }
      else
        {
          count   = (size_t) cmd;
          literal = 0;
        }

      if (literal)
        {
          for (; count > 0; count--)
            {
              if (size - pos < 2)
                goto truncated;
              if (! vdat_put (p, ilbm_read_be16 (data + pos)))
                goto overrun;
              pos += 2;
            }
        }
      else
        {
          unsigned word;

          if (size - pos < 2)
            goto truncated;
          word = ilbm_read_be16 (data + pos);
          pos += 2;
          for (; count > 0; count--)
            {
              if (! vdat_put (p, word))
                goto overrun;
            }
        }
    }
  if (p->column < p->columns)
    *warnings |= ILBM_WARNING_TRUNCATED;
  return;

truncated:
  *warnings |= ILBM_WARNING_TRUNCATED;
  return;

overrun:
  *warnings |= ILBM_WARNING_BAD_COMPRESSION;
}

/* BODY with one VDAT chunk per plane, into interleaved ILBM rows. */
static void
vdat_decode (const uint8_t *body,
             size_t         body_size,
             uint8_t       *dst,
             unsigned       planes,
             size_t         row_bytes,
             size_t         row_stride,
             uint32_t       height,
             unsigned      *warnings)
{
  ChunkIter      it;
  uint32_t       id;
  const uint8_t *data;
  size_t         len;
  unsigned       plane = 0;

  chunk_iter_init (&it, body, body_size);
  while (plane < planes && chunk_next (&it, &id, &data, &len))
    {
      VdatPlane p;

      if (id != ILBM_ID_VDAT)
        continue;
      p.dst        = dst + plane * row_bytes;
      p.row_stride = row_stride;
      p.height     = height;
      p.columns    = row_bytes / 2;
      p.column     = 0;
      p.row        = 0;
      vdat_decode_plane (data, len, &p, warnings);
      plane++;
    }
  if (plane < planes)
    *warnings |= ILBM_WARNING_TRUNCATED;
}

/*
 * Makes `total` bytes of uncompressed body available in *out, either
 * pointing into the input or in a buffer stored in *owned.
 */
static IlbmStatus
load_body (const Chunk     *body,
           unsigned         compression,
           size_t           total,
           const uint8_t  **out,
           uint8_t        **owned,
           unsigned        *warnings)
{
  size_t produced;

  if (compression == ILBM_COMPRESSION_NONE && body->size >= total)
    {
      *out = body->data;
      return ILBM_OK;
    }

  *owned = calloc (total, 1);
  if (! *owned)
    return ILBM_ERROR_NOMEM;
  *out = *owned;

  if (compression == ILBM_COMPRESSION_NONE)
    {
      memcpy (*owned, body->data, body->size);
      *warnings |= ILBM_WARNING_TRUNCATED;
    }
  else
    {
      ilbm_byterun1_unpack (body->data, body->size, *owned, total,
                            &produced, warnings);
      if (produced < total)
        *warnings |= ILBM_WARNING_TRUNCATED;
    }
  return ILBM_OK;
}

/**** Formats ****/

typedef struct
{
  uint32_t form_type;
  Chunk    bmhd;
  Chunk    cmap;
  Chunk    camg;
  Chunk    dpi;
  Chunk    dest;
  Chunk    body;
  unsigned planes;
  unsigned masking;
  unsigned compression;
} Form;

static IlbmStatus
decode_rgbn (Decoder    *d,
             const Form *form)
{
  IlbmImage     *image = d->image;
  const int      rgb8  = form->form_type == ILBM_ID_RGB8;
  const size_t   item  = rgb8 ? 4 : 2;
  const uint8_t *src   = form->body.data;
  const size_t   size  = form->body.size;
  const size_t   total = (size_t) d->width * d->height;
  size_t         pos   = 0;
  size_t         i     = 0;
  IlbmStatus     status;

  image->color     = ILBM_COLOR_RGB;
  image->has_alpha = 1;
  status = alloc_pixels (d);
  if (status != ILBM_OK)
    return status;

  while (i < total && size - pos >= item)
    {
      uint8_t  r, g, b, a;
      size_t   count;
      uint8_t *out;

      if (rgb8)
        {
          const uint32_t v = ilbm_read_be32 (src + pos);

          r     = (uint8_t) (v >> 24);
          g     = (uint8_t) (v >> 16);
          b     = (uint8_t) (v >> 8);
          a     = (v & 0x80) ? 0 : 255;
          count = v & 0x7F;
        }
      else
        {
          const unsigned v = ilbm_read_be16 (src + pos);

          r     = (uint8_t) ((v >> 12) * 17);
          g     = (uint8_t) (((v >> 8) & 15) * 17);
          b     = (uint8_t) (((v >> 4) & 15) * 17);
          a     = (v & 0x08) ? 0 : 255;
          count = v & 0x07;
        }
      pos += item;

      if (count == 0)
        {
          if (pos >= size)
            break;
          count = src[pos++];
          if (count == 0)
            {
              if (size - pos < 2)
                break;
              count = ilbm_read_be16 (src + pos);
              pos  += 2;
              if (count == 0)
                count = 65536;
            }
        }
      if (count > total - i)
        {
          count = total - i;
          image->warnings |= ILBM_WARNING_BAD_COMPRESSION;
        }
      if (a == 0)
        d->any_transparent = 1;

      out = image->pixels + i * 4;
      for (size_t n = 0; n < count; n++, out += 4)
        {
          out[0] = r;
          out[1] = g;
          out[2] = b;
          out[3] = a;
        }
      i += count;
    }
  if (i < total)
    image->warnings |= ILBM_WARNING_TRUNCATED;
  return ILBM_OK;
}

/* Allocates the per-row pixel values, plus the HAM value row in HAM mode. */
static IlbmStatus
alloc_row_buffers (Decoder   *d,
                   uint32_t **values)
{
  *values = malloc ((size_t) d->width * sizeof **values);
  if (d->mode == MODE_HAM)
    d->ham_row = malloc (d->width);
  if (! *values || (d->mode == MODE_HAM && ! d->ham_row))
    return ILBM_ERROR_NOMEM;
  return ILBM_OK;
}

static IlbmStatus
decode_pbm (Decoder    *d,
            const Form *form,
            char       *error,
            size_t      error_size)
{
  IlbmImage     *image  = d->image;
  const size_t   stride = (size_t) d->width + (d->width & 1);
  const uint8_t *rows   = NULL;
  uint8_t       *owned  = NULL;
  uint32_t      *values = NULL;
  size_t         total;
  IlbmStatus     status;

  if (form->planes < 1 || form->planes > 8)
    return ilbm_fail (error, error_size, ILBM_ERROR_UNSUPPORTED,
                      "Unsupported number of planes %u in a PBM image", form->planes);
  if (form->compression > ILBM_COMPRESSION_BYTERUN1)
    return ilbm_fail (error, error_size, ILBM_ERROR_UNSUPPORTED,
                      "Unsupported compression type %u", form->compression);
  if (! mul_size (stride, d->height, &total))
    return ILBM_ERROR_TOO_LARGE;

  if (d->alpha == ALPHA_MASK)
    {
      d->alpha = ALPHA_NONE;
      image->warnings |= ILBM_WARNING_MASK_IGNORED;
    }
  d->planes = form->planes;
  setup_palette (d, &form->cmap, &form->camg);

  image->has_alpha = d->alpha != ALPHA_NONE;
  status = alloc_pixels (d);
  if (status == ILBM_OK)
    status = load_body (&form->body, form->compression, total, &rows, &owned,
                        &image->warnings);
  if (status == ILBM_OK)
    status = alloc_row_buffers (d, &values);
  if (status == ILBM_OK)
    {
      for (uint32_t y = 0; y < d->height; y++)
        {
          const uint8_t *row = rows + (size_t) y * stride;

          for (uint32_t x = 0; x < d->width; x++)
            values[x] = row[x];
          emit_row (d, y, values, NULL);
        }
    }

  free (d->ham_row);
  d->ham_row = NULL;
  free (values);
  free (owned);
  return status;
}

static IlbmStatus
decode_planar (Decoder    *d,
               const Form *form,
               char       *error,
               size_t      error_size)
{
  IlbmImage     *image     = d->image;
  const int      acbm      = form->form_type == ILBM_ID_ACBM;
  const size_t   row_bytes = ilbm_row_bytes (d->width);
  const unsigned stored    = form->planes;
  int            has_mask  = 0;
  size_t         plane_stride;
  size_t         row_stride;
  size_t         total;
  const uint8_t *planar = NULL;
  uint8_t       *owned  = NULL;
  uint32_t      *values = NULL;
  IlbmStatus     status = ILBM_OK;

  if (stored >= 1 && stored <= 8)
    {
      d->mode = MODE_INDEXED;
    }
  else if (stored == 12 || stored == 15 || stored == 18 || stored == 21 ||
           stored == 24 || stored == 32)
    {
      d->mode = MODE_DEEP;
    }
  else
    {
      return ilbm_fail (error, error_size, ILBM_ERROR_UNSUPPORTED,
                        "Unsupported number of planes %u", stored);
    }

  if (! acbm && form->compression > ILBM_COMPRESSION_VDAT)
    return ilbm_fail (error, error_size, ILBM_ERROR_UNSUPPORTED,
                      "Unsupported compression type %u", form->compression);

  if (acbm && d->alpha == ALPHA_MASK)
    {
      d->alpha = ALPHA_NONE;
      image->warnings |= ILBM_WARNING_MASK_IGNORED;
    }
  has_mask = d->alpha == ALPHA_MASK;

  if (d->mode == MODE_DEEP)
    {
      const unsigned n    = stored == 32 ? 8 : stored / 3;
      const unsigned maxv = (1u << n) - 1;

      d->deep_bits = n;
      for (unsigned c = 0; c <= maxv; c++)
        d->deep_scale[c] = (uint8_t) ((c * 255 + maxv / 2) / maxv);

      if (d->alpha == ALPHA_COLOR)
        {
          d->alpha = ALPHA_NONE;
          image->warnings |= ILBM_WARNING_MASK_IGNORED;
        }
      if (stored == 32)
        d->alpha = ALPHA_PLANES;
      image->color = ILBM_COLOR_RGB;
    }
  else
    {
      d->planes = stored;
      if (form->dest.present && form->dest.size >= 8 &&
          form->dest.data[0] >= 1 && form->dest.data[0] <= 8)
        build_dest_lut (d, form->dest.data, stored);
      setup_palette (d, &form->cmap, &form->camg);
    }

  if (acbm)
    {
      row_stride = row_bytes;
      if (! mul_size (row_bytes, d->height, &plane_stride) ||
          ! mul_size (plane_stride, stored, &total))
        return ILBM_ERROR_TOO_LARGE;
    }
  else
    {
      plane_stride = row_bytes;
      if (! mul_size (row_bytes, stored + (has_mask ? 1 : 0), &row_stride) ||
          ! mul_size (row_stride, d->height, &total))
        return ILBM_ERROR_TOO_LARGE;
    }

  image->has_alpha = d->alpha != ALPHA_NONE;
  status = alloc_pixels (d);
  if (status != ILBM_OK)
    return status;

  if (acbm)
    {
      status = load_body (&form->body, ILBM_COMPRESSION_NONE, total, &planar,
                          &owned, &image->warnings);
    }
  else if (form->compression == ILBM_COMPRESSION_VDAT)
    {
      owned = calloc (total, 1);
      if (! owned)
        {
          status = ILBM_ERROR_NOMEM;
        }
      else
        {
          planar = owned;
          vdat_decode (form->body.data, form->body.size, owned,
                       stored + (has_mask ? 1 : 0), row_bytes, row_stride,
                       d->height, &image->warnings);
        }
    }
  else
    {
      status = load_body (&form->body, form->compression, total, &planar,
                          &owned, &image->warnings);
    }

  if (status == ILBM_OK)
    status = alloc_row_buffers (d, &values);

  if (status == ILBM_OK)
    {
      for (uint32_t y = 0; y < d->height; y++)
        {
          const uint8_t *row      = planar + (size_t) y * row_stride;
          const uint8_t *mask_row = has_mask ? row + stored * plane_stride : NULL;

          gather_row (row, plane_stride, stored, d->width, values);
          if (d->use_dest)
            {
              for (uint32_t x = 0; x < d->width; x++)
                values[x] = d->dest_lut[values[x]];
            }
          emit_row (d, y, values, mask_row);
        }
    }

  free (d->ham_row);
  d->ham_row = NULL;
  free (values);
  free (owned);
  return status;
}

static IlbmStatus
decode_form (const Search *s,
             IlbmImage    *image,
             char         *error,
             size_t        error_size)
{
  const uint32_t body_id = s->form_type == ILBM_ID_ACBM ? ILBM_ID_ABIT : ILBM_ID_BODY;
  Form           form;
  Decoder        d;
  ChunkIter      it;
  uint32_t       id;
  const uint8_t *data;
  size_t         len;
  size_t         comment_length = 0;
  const uint8_t *bmhd;
  IlbmStatus     status;

  memset (&form, 0, sizeof form);
  memset (&d, 0, sizeof d);
  form.form_type = s->form_type;
  d.image        = image;

  chunk_iter_init (&it, s->form, s->form_size);
  while (chunk_next (&it, &id, &data, &len))
    {
      if (id == ILBM_ID_BMHD)
        chunk_take_first (&form.bmhd, data, len);
      else if (id == ILBM_ID_CMAP)
        chunk_take_first (&form.cmap, data, len);
      else if (id == ILBM_ID_CAMG)
        chunk_take_first (&form.camg, data, len);
      else if (id == ILBM_ID_DPI)
        chunk_take_first (&form.dpi, data, len);
      else if (id == ILBM_ID_DEST)
        chunk_take_first (&form.dest, data, len);
      else if (id == body_id)
        chunk_take_first (&form.body, data, len);
      else if (id == ILBM_ID_ANNO && ! append_comment (image, &comment_length, data, len))
        return ilbm_fail (error, error_size, ILBM_ERROR_NOMEM, "Out of memory");
    }

  /* Properties the FORM lacks come from the PROPs of its LISTs; the
   * innermost and latest PROP wins. */
  for (int p = s->props.count - 1; p >= 0; p--)
    {
      if (s->props.prop[p].type != s->form_type)
        continue;
      chunk_iter_init (&it, s->props.prop[p].data, s->props.prop[p].size);
      while (chunk_next (&it, &id, &data, &len))
        {
          if (id == ILBM_ID_BMHD)
            chunk_take_first (&form.bmhd, data, len);
          else if (id == ILBM_ID_CMAP)
            chunk_take_first (&form.cmap, data, len);
          else if (id == ILBM_ID_CAMG)
            chunk_take_first (&form.camg, data, len);
          else if (id == ILBM_ID_DPI)
            chunk_take_first (&form.dpi, data, len);
          else if (id == ILBM_ID_DEST)
            chunk_take_first (&form.dest, data, len);
        }
    }

  if (! form.bmhd.present)
    return ilbm_fail (error, error_size, ILBM_ERROR_CORRUPT, "Missing BMHD chunk");
  if (form.bmhd.size < 20)
    return ilbm_fail (error, error_size, ILBM_ERROR_CORRUPT,
                      "BMHD chunk too short (%zu bytes)", form.bmhd.size);

  bmhd             = form.bmhd.data;
  d.width          = ilbm_read_be16 (bmhd);
  d.height         = ilbm_read_be16 (bmhd + 2);
  form.planes      = bmhd[8];
  form.masking     = bmhd[9];
  form.compression = bmhd[10];
  d.transparent    = ilbm_read_be16 (bmhd + 12);
  d.cmap_ok        = (bmhd[11] & ILBM_BMHD_FLAG_CMAPOK) != 0;

  if (d.width == 0 || d.height == 0)
    return ilbm_fail (error, error_size, ILBM_ERROR_CORRUPT,
                      "Invalid image size %ux%u", (unsigned) d.width, (unsigned) d.height);
  if ((uint64_t) d.width * d.height > ILBM_MAX_PIXELS)
    return ilbm_fail (error, error_size, ILBM_ERROR_TOO_LARGE,
                      "Image too large (%ux%u)", (unsigned) d.width, (unsigned) d.height);
  if (! form.body.present)
    return ilbm_fail (error, error_size, ILBM_ERROR_CORRUPT,
                      "Missing %s chunk (palette-only file?)",
                      body_id == ILBM_ID_ABIT ? "ABIT" : "BODY");

  image->width             = d.width;
  image->height            = d.height;
  image->x_aspect          = bmhd[14];
  image->y_aspect          = bmhd[15];
  image->form_type         = form.form_type;
  image->planes            = form.planes;
  image->compression       = form.compression;
  image->masking           = form.masking;
  image->transparent_color = d.transparent;
  if (form.dpi.present && form.dpi.size >= 4)
    {
      image->x_dpi = ilbm_read_be16 (form.dpi.data);
      image->y_dpi = ilbm_read_be16 (form.dpi.data + 2);
    }
  if (form.camg.present && form.camg.size >= 4)
    {
      image->camg     = ilbm_read_be32 (form.camg.data);
      image->has_camg = 1;
    }

  if (form.form_type == ILBM_ID_RGBN || form.form_type == ILBM_ID_RGB8)
    {
      status = decode_rgbn (&d, &form);
      goto done;
    }

  switch (form.masking)
    {
    case ILBM_MASKING_NONE:
      d.alpha = ALPHA_NONE;
      break;
    case ILBM_MASKING_HAS_MASK:
      d.alpha = ALPHA_MASK;
      break;
    case ILBM_MASKING_TRANSPARENT_COLOR:
      d.alpha = ALPHA_COLOR;
      break;
    default:
      d.alpha = ALPHA_NONE;
      image->warnings |= ILBM_WARNING_MASK_IGNORED;
      break;
    }

  if (form.form_type == ILBM_ID_PBM)
    status = decode_pbm (&d, &form, error, error_size);
  else
    status = decode_planar (&d, &form, error, error_size);

done:
  if (status == ILBM_ERROR_NOMEM)
    return ilbm_fail (error, error_size, status, "Out of memory");
  if (status == ILBM_ERROR_TOO_LARGE)
    return ilbm_fail (error, error_size, status, "Image too large");
  if (status != ILBM_OK)
    return status;

  finish_palette (&d);
  finish_alpha (&d);
  return ILBM_OK;
}

IlbmStatus
ilbm_decode (const uint8_t *data,
             size_t         size,
             IlbmImage     *image,
             char          *error,
             size_t         error_size)
{
  Search     s;
  uint32_t   id;
  size_t     top;
  IlbmStatus status;

  ilbm_image_init (image);

  if (! data || size < 12)
    return ilbm_fail (error, error_size, ILBM_ERROR_FORMAT, "File too short");

  id = ilbm_read_be32 (data);
  if (id != ILBM_ID_FORM && id != ILBM_ID_LIST && id != ILBM_ID_CAT)
    return ilbm_fail (error, error_size, ILBM_ERROR_FORMAT, "Not an IFF file");

  /* Only the first top-level chunk counts; trailing bytes are ignored. */
  top = ilbm_read_be32 (data + 4);
  top = top > size - 8 ? size : top + 8;

  memset (&s, 0, sizeof s);
  {
    const Props none = { 0 };

    search_chunks (data, top, 0, 0, 0, &none, &s);
  }
  if (! s.found)
    return ilbm_fail (error, error_size, ILBM_ERROR_FORMAT,
                      "No ILBM, PBM, ACBM, RGBN or RGB8 image found");

  status = decode_form (&s, image, error, error_size);
  if (status != ILBM_OK)
    {
      ilbm_image_clear (image);
      return status;
    }
  if (s.extra)
    image->warnings |= ILBM_WARNING_EXTRA_IMAGES;
  return ILBM_OK;
}
