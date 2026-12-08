/*
 * Hold-And-Modify encoding: base palette selection and row encoding.
 * Used by the ILBM encoder. Not part of the public API.
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 as published by
 * the Free Software Foundation. See the file COPYING.
 */

#ifndef ILBM_HAM_H
#define ILBM_HAM_H

#include "ilbm.h"

/* R, G, B of pixel `index` (y * width + x) of an indexed or RGB image. */
static inline const uint8_t *
ilbm_pixel_rgb (const IlbmImage *image,
                size_t           index)
{
  const uint8_t *p = image->pixels + index * ilbm_bytes_per_pixel (image);

  if (image->color == ILBM_COLOR_INDEXED)
    return image->palette + (size_t) p[0] * 3;
  return p;
}

/*
 * Chooses the HAM base palette for `planes` (6 or 8) by median cut over the
 * pixels of image (indexed images through their palette). When use_alpha is
 * set, only pixels with alpha >= alpha_threshold are counted, unless there
 * are none. palette receives 1 << ilbm_ham_data_bits (planes) entries;
 * unused entries are black. HAM6 entries are 4-bit values times 0x11. A HAM8
 * palette never has all low nibbles zero unless 12-bit expansion leaves it
 * unchanged, so that decoders that expand 12-bit palettes see the same
 * colors. Returns ILBM_OK or ILBM_ERROR_NOMEM.
 */
IlbmStatus ilbm_ham_choose_palette (const IlbmImage *image,
                                    unsigned         planes,
                                    int              use_alpha,
                                    uint8_t          alpha_threshold,
                                    uint8_t         *palette);

/*
 * Encodes one row of RGB pixels, `stride` bytes apart, as HAM values for
 * `planes` planes. Each pixel takes whichever palette entry or single
 * component modify comes closest to it, starting from palette entry 0.
 * When tracked is not NULL it receives the decoded colors (3 bytes per
 * pixel); ilbm_ham_decode_row() on values gives the same colors.
 */
void       ilbm_ham_encode_row     (const uint8_t   *rgb,
                                    size_t           stride,
                                    uint32_t         width,
                                    unsigned         planes,
                                    const uint8_t   *palette,
                                    uint8_t         *values,
                                    uint8_t         *tracked);

#endif /* ILBM_HAM_H */
