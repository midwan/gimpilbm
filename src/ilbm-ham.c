/*
 * Hold-And-Modify encoding: base palette selection by median cut and greedy
 * row encoding.
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 as published by
 * the Free Software Foundation. See the file COPYING.
 */

#include <stdlib.h>
#include <string.h>

#include "ilbm-private.h"
#include "ilbm-ham.h"

/* Weights of the squared component errors: green counts most. */
#define WEIGHT_R 3
#define WEIGHT_G 4
#define WEIGHT_B 2

static const unsigned channel_weight[3] = { WEIGHT_R, WEIGHT_G, WEIGHT_B };

/* One histogram bin: all counted pixels that share a quantized color. */
typedef struct
{
  uint32_t key;
  uint32_t count;
  uint64_t sum[3];
  uint8_t  mean[3];
} HamEntry;

/* A median cut box: entries[start..end). */
typedef struct
{
  size_t   start;
  size_t   end;
  double   error;   /* Weighted sum of squared distances to the mean. */
  unsigned channel; /* Channel with the largest weighted variance. */
} HamBox;

static uint8_t
quantize4 (uint8_t v)
{
  return (uint8_t) ((v * 15 + 127) / 255);
}

static uint32_t
bin_key (const uint8_t *rgb,
         unsigned       bits)
{
  if (bits == 4)
    return ((uint32_t) quantize4 (rgb[0]) << 8) |
           ((uint32_t) quantize4 (rgb[1]) << 4) |
           (uint32_t) quantize4 (rgb[2]);
  return ((uint32_t) (rgb[0] >> 2) << 12) |
         ((uint32_t) (rgb[1] >> 2) << 6) |
         (uint32_t) (rgb[2] >> 2);
}

static int
pixel_counted (const IlbmImage *image,
               size_t           index,
               int              use_alpha,
               uint8_t          alpha_threshold)
{
  size_t bpp;

  if (!use_alpha || !image->has_alpha)
    return 1;
  bpp = ilbm_bytes_per_pixel (image);
  return image->pixels[index * bpp + bpp - 1] >= alpha_threshold;
}

#define DEFINE_COMPARE(name, ch)                                \
  static int                                                    \
  name (const void *a,                                          \
        const void *b)                                          \
  {                                                             \
    const HamEntry *ea = a;                                     \
    const HamEntry *eb = b;                                     \
                                                                \
    if (ea->mean[ch] != eb->mean[ch])                           \
      return ea->mean[ch] < eb->mean[ch] ? -1 : 1;              \
    if (ea->key != eb->key)                                     \
      return ea->key < eb->key ? -1 : 1;                        \
    return 0;                                                   \
  }

DEFINE_COMPARE (compare_r, 0)
DEFINE_COMPARE (compare_g, 1)
DEFINE_COMPARE (compare_b, 2)

static void
box_measure (HamBox         *box,
             const HamEntry *entries)
{
  double n = 0;
  double s[3] = { 0, 0, 0 };
  double q[3] = { 0, 0, 0 };
  double best = -1;

  for (size_t i = box->start; i < box->end; i++)
    {
      const double w = entries[i].count;

      n += w;
      for (unsigned c = 0; c < 3; c++)
        {
          const double v = entries[i].mean[c];

          s[c] += w * v;
          q[c] += w * v * v;
        }
    }

  box->error   = 0;
  box->channel = 0;
  for (unsigned c = 0; c < 3; c++)
    {
      double var = (q[c] - s[c] * s[c] / n) * channel_weight[c];

      if (var < 0)
        var = 0;
      box->error += var;
      if (var > best)
        {
          best = var;
          box->channel = c;
        }
    }
}

static void
box_split (HamBox   *box,
           HamBox   *other,
           HamEntry *entries)
{
  static int (*const compare[3]) (const void *, const void *) =
    { compare_r, compare_g, compare_b };
  uint64_t total = 0;
  uint64_t sum   = 0;
  size_t   split;

  qsort (entries + box->start, box->end - box->start, sizeof *entries,
         compare[box->channel]);

  for (size_t i = box->start; i < box->end; i++)
    total += entries[i].count;

  /* Split after the entry that reaches half of the weight. */
  split = box->start;
  while (split < box->end)
    {
      sum += entries[split].count;
      split++;
      if (sum * 2 >= total)
        break;
    }
  if (split >= box->end)
    split = box->end - 1;

  other->start = split;
  other->end   = box->end;
  box->end     = split;
  box_measure (box, entries);
  box_measure (other, entries);
}

IlbmStatus
ilbm_ham_choose_palette (const IlbmImage *image,
                         unsigned         planes,
                         int              use_alpha,
                         uint8_t          alpha_threshold,
                         uint8_t         *palette)
{
  const unsigned bits     = ilbm_ham_data_bits (planes);
  const unsigned colors   = 1u << bits;
  const size_t   nbins    = (size_t) 1 << (bits * 3);
  const size_t   npixels  = (size_t) image->width * image->height;
  HamBox         boxes[64];
  unsigned       nboxes   = 1;
  uint32_t      *slots;
  HamEntry      *entries;
  size_t         nentries = 0;
  size_t         counted  = 0;

  memset (palette, 0, (size_t) colors * 3);

  slots = calloc (nbins, sizeof *slots);
  if (!slots)
    return ILBM_ERROR_NOMEM;

  for (size_t i = 0; i < npixels; i++)
    {
      if (pixel_counted (image, i, use_alpha, alpha_threshold))
        {
          slots[bin_key (ilbm_pixel_rgb (image, i), bits)]++;
          counted++;
        }
    }
  if (counted == 0)
    {
      /* Every pixel is transparent: use them all. */
      use_alpha = 0;
      for (size_t i = 0; i < npixels; i++)
        slots[bin_key (ilbm_pixel_rgb (image, i), bits)]++;
    }

  for (size_t k = 0; k < nbins; k++)
    {
      if (slots[k])
        nentries++;
    }
  entries = calloc (nentries, sizeof *entries);
  if (!entries)
    {
      free (slots);
      return ILBM_ERROR_NOMEM;
    }

  /* Replace each count by the index of its entry. */
  nentries = 0;
  for (size_t k = 0; k < nbins; k++)
    {
      if (slots[k])
        {
          entries[nentries].key   = (uint32_t) k;
          entries[nentries].count = slots[k];
          slots[k] = (uint32_t) nentries++;
        }
    }

  for (size_t i = 0; i < npixels; i++)
    {
      if (pixel_counted (image, i, use_alpha, alpha_threshold))
        {
          const uint8_t *rgb = ilbm_pixel_rgb (image, i);
          HamEntry      *e   = &entries[slots[bin_key (rgb, bits)]];

          for (unsigned c = 0; c < 3; c++)
            e->sum[c] += rgb[c];
        }
    }
  free (slots);

  for (size_t i = 0; i < nentries; i++)
    {
      for (unsigned c = 0; c < 3; c++)
        entries[i].mean[c] = (uint8_t) ((entries[i].sum[c] + entries[i].count / 2) /
                                        entries[i].count);
    }

  boxes[0].start = 0;
  boxes[0].end   = nentries;
  box_measure (&boxes[0], entries);

  while (nboxes < colors)
    {
      unsigned best = nboxes;

      for (unsigned b = 0; b < nboxes; b++)
        {
          if (boxes[b].end - boxes[b].start < 2 || boxes[b].error <= 0)
            continue;
          if (best == nboxes || boxes[b].error > boxes[best].error)
            best = b;
        }
      if (best == nboxes)
        break;
      box_split (&boxes[best], &boxes[nboxes], entries);
      nboxes++;
    }

  for (unsigned b = 0; b < nboxes; b++)
    {
      uint64_t n      = 0;
      uint64_t sum[3] = { 0, 0, 0 };

      for (size_t i = boxes[b].start; i < boxes[b].end; i++)
        {
          n += entries[i].count;
          for (unsigned c = 0; c < 3; c++)
            sum[c] += entries[i].sum[c];
        }
      for (unsigned c = 0; c < 3; c++)
        {
          uint8_t v = (uint8_t) ((sum[c] + n / 2) / n);

          if (bits == 4)
            v = (uint8_t) (quantize4 (v) * 0x11);
          palette[b * 3 + c] = v;
        }
    }
  free (entries);

  if (bits == 6 && ilbm_palette_is_12bit (palette, colors))
    ilbm_palette_expand_12bit (palette, colors);

  return ILBM_OK;
}

static uint32_t
color_error (unsigned r,
             unsigned g,
             unsigned b,
             const uint8_t *target)
{
  const int dr = (int) r - target[0];
  const int dg = (int) g - target[1];
  const int db = (int) b - target[2];

  return (uint32_t) (WEIGHT_R * dr * dr + WEIGHT_G * dg * dg + WEIGHT_B * db * db);
}

/* The modify data that brings `previous` closest to target. */
static unsigned
modify_data (uint8_t  previous,
             uint8_t  target,
             unsigned bits)
{
  unsigned low;
  unsigned data;

  if (bits == 4)
    return quantize4 (target);

  low = previous & 3;
  data = target > low ? (target - low + 2) >> 2 : 0;
  return data > 63 ? 63 : data;
}

void
ilbm_ham_encode_row (const uint8_t *rgb,
                     size_t         stride,
                     uint32_t       width,
                     unsigned       planes,
                     const uint8_t *palette,
                     uint8_t       *values,
                     uint8_t       *tracked)
{
  const unsigned bits   = ilbm_ham_data_bits (planes);
  const unsigned colors = 1u << bits;
  uint8_t        r      = palette[0];
  uint8_t        g      = palette[1];
  uint8_t        b      = palette[2];

  for (uint32_t x = 0; x < width; x++, rgb += stride)
    {
      uint32_t best_error;
      unsigned best_value = 0;
      uint8_t  nr = palette[0], ng = palette[1], nb = palette[2];
      unsigned data;
      uint8_t  v;
      uint32_t e;

      best_error = color_error (nr, ng, nb, rgb);
      for (unsigned i = 1; i < colors && best_error > 0; i++)
        {
          const uint8_t *p = palette + i * 3;

          e = color_error (p[0], p[1], p[2], rgb);
          if (e < best_error)
            {
              best_error = e;
              best_value = i;
              nr = p[0];
              ng = p[1];
              nb = p[2];
            }
        }

      /* Modify blue (control 1), red (2), green (3). */
      data = modify_data (b, rgb[2], bits);
      v = ilbm_ham_modify (b, data, bits);
      e = color_error (r, g, v, rgb);
      if (e < best_error)
        {
          best_error = e;
          best_value = (1u << bits) | data;
          nr = r;
          ng = g;
          nb = v;
        }

      data = modify_data (r, rgb[0], bits);
      v = ilbm_ham_modify (r, data, bits);
      e = color_error (v, g, b, rgb);
      if (e < best_error)
        {
          best_error = e;
          best_value = (2u << bits) | data;
          nr = v;
          ng = g;
          nb = b;
        }

      data = modify_data (g, rgb[1], bits);
      v = ilbm_ham_modify (g, data, bits);
      e = color_error (r, v, b, rgb);
      if (e < best_error)
        {
          best_value = (3u << bits) | data;
          nr = r;
          ng = v;
          nb = b;
        }

      values[x] = (uint8_t) best_value;
      r = nr;
      g = ng;
      b = nb;
      if (tracked)
        {
          tracked[0] = r;
          tracked[1] = g;
          tracked[2] = b;
          tracked += 3;
        }
    }
}
