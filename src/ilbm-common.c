/*
 * Helpers shared by the ILBM decoder and encoder.
 *
 * ByteRun1 packing follows the public-domain packer.c by Jerry Morrison and
 * Steve Shaw, Electronic Arts (1985).
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 as published by
 * the Free Software Foundation. See the file COPYING.
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ilbm-private.h"

void
ilbm_image_init (IlbmImage *image)
{
  memset (image, 0, sizeof *image);
}

void
ilbm_image_clear (IlbmImage *image)
{
  free (image->pixels);
  free (image->comment);
  ilbm_image_init (image);
}

size_t
ilbm_bytes_per_pixel (const IlbmImage *image)
{
  return (image->color == ILBM_COLOR_RGB ? 3 : 1) + (image->has_alpha ? 1 : 0);
}

const char *
ilbm_status_string (IlbmStatus status)
{
  switch (status)
    {
    case ILBM_OK:                return "Success";
    case ILBM_ERROR_NOMEM:       return "Out of memory";
    case ILBM_ERROR_FORMAT:      return "Not an IFF image file";
    case ILBM_ERROR_UNSUPPORTED: return "Unsupported IFF image variant";
    case ILBM_ERROR_CORRUPT:     return "Corrupt IFF image file";
    case ILBM_ERROR_TOO_LARGE:   return "Image too large";
    case ILBM_ERROR_ARGUMENT:    return "Invalid argument";
    }
  return "Unknown error";
}

size_t
ilbm_row_bytes (uint32_t width)
{
  return (((size_t) width + 15) / 16) * 2;
}

IlbmStatus
ilbm_fail (char       *error,
           size_t      error_size,
           IlbmStatus  status,
           const char *format,
           ...)
{
  if (error && error_size > 0)
    {
      va_list args;

      va_start (args, format);
      vsnprintf (error, error_size, format, args);
      va_end (args);
    }
  return status;
}

/**** ByteRun1 ****/

#define BYTERUN1_MAX_RUN     128
#define BYTERUN1_MAX_LITERAL 128

size_t
ilbm_byterun1_bound (size_t n)
{
  return n + (n + BYTERUN1_MAX_LITERAL - 1) / BYTERUN1_MAX_LITERAL;
}

size_t
ilbm_byterun1_pack (uint8_t       *dst,
                    const uint8_t *src,
                    size_t         n)
{
  uint8_t *out = dst;
  size_t   i   = 0;

  while (i < n)
    {
      size_t run = 1;

      while (i + run < n && run < BYTERUN1_MAX_RUN && src[i + run] == src[i])
        run++;

      if (run >= 3 || (run == 2 && i + run == n))
        {
          *out++ = (uint8_t) (257 - run); /* -(run - 1) */
          *out++ = src[i];
          i += run;
        }
      else
        {
          /* Literal: stop before a run of 3 that pays for itself. */
          size_t start = i;
          size_t len   = 0;

          while (i < n && len < BYTERUN1_MAX_LITERAL)
            {
              if (i + 2 < n && src[i] == src[i + 1] && src[i] == src[i + 2])
                break;
              i++;
              len++;
            }
          *out++ = (uint8_t) (len - 1);
          memcpy (out, src + start, len);
          out += len;
        }
    }
  return (size_t) (out - dst);
}

size_t
ilbm_byterun1_unpack (const uint8_t *src,
                      size_t         src_size,
                      uint8_t       *dst,
                      size_t         dst_size,
                      size_t        *produced,
                      unsigned      *warnings)
{
  size_t in  = 0;
  size_t out = 0;

  while (out < dst_size && in < src_size)
    {
      int8_t n = (int8_t) src[in++];

      if (n >= 0)
        {
          size_t count = (size_t) n + 1;
          size_t avail = src_size - in;
          size_t room  = dst_size - out;
          size_t copy  = count;

          if (copy > avail)
            copy = avail;
          if (copy > room)
            {
              copy = room;
              *warnings |= ILBM_WARNING_BAD_COMPRESSION;
            }
          memcpy (dst + out, src + in, copy);
          out += copy;
          /* Skip the literal bytes that did not fit. */
          in += count > avail ? avail : count;
        }
      else if (n != -128)
        {
          size_t count = (size_t) (1 - n);
          size_t room  = dst_size - out;

          if (in >= src_size)
            break;
          if (count > room)
            {
              count = room;
              *warnings |= ILBM_WARNING_BAD_COMPRESSION;
            }
          memset (dst + out, src[in++], count);
          out += count;
        }
    }
  *produced = out;
  return in;
}

/**** Palettes ****/

int
ilbm_palette_is_12bit (const uint8_t *palette,
                       unsigned       count)
{
  if (count == 0)
    return 0;
  for (unsigned i = 0; i < count * 3; i++)
    {
      if (palette[i] & 0x0F)
        return 0;
    }
  return 1;
}

void
ilbm_palette_expand_12bit (uint8_t  *palette,
                           unsigned  count)
{
  for (unsigned i = 0; i < count * 3; i++)
    palette[i] |= palette[i] >> 4;
}

uint8_t
ilbm_ehb_half (uint8_t c,
               int     twelve_bit)
{
  if (twelve_bit)
    return (uint8_t) (((c >> 4) >> 1) * 0x11);
  return (uint8_t) (c >> 1);
}

/**** HAM ****/

unsigned
ilbm_ham_data_bits (unsigned planes)
{
  return planes > 6 ? 6 : 4;
}

uint8_t
ilbm_ham_modify (uint8_t  previous,
                 unsigned data,
                 unsigned data_bits)
{
  if (data_bits == 4)
    return (uint8_t) (data * 0x11);
  return (uint8_t) ((data << 2) | (previous & 3));
}

void
ilbm_ham_decode_row (const uint8_t *values,
                     uint32_t       width,
                     unsigned       planes,
                     const uint8_t *palette,
                     uint8_t       *rgb,
                     size_t         stride)
{
  const unsigned bits = ilbm_ham_data_bits (planes);
  const unsigned mask = (1u << bits) - 1;
  uint8_t        r    = palette[0];
  uint8_t        g    = palette[1];
  uint8_t        b    = palette[2];

  for (uint32_t x = 0; x < width; x++)
    {
      const unsigned data = values[x] & mask;

      switch ((values[x] >> bits) & 3)
        {
        case 0:
          r = palette[data * 3 + 0];
          g = palette[data * 3 + 1];
          b = palette[data * 3 + 2];
          break;
        case 1:
          b = ilbm_ham_modify (b, data, bits);
          break;
        case 2:
          r = ilbm_ham_modify (r, data, bits);
          break;
        case 3:
          g = ilbm_ham_modify (g, data, bits);
          break;
        }
      rgb[0] = r;
      rgb[1] = g;
      rgb[2] = b;
      rgb += stride;
    }
}
