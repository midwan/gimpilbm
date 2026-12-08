/*
 * Helpers shared by the ILBM decoder and encoder. Not part of the public API.
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 as published by
 * the Free Software Foundation. See the file COPYING.
 */

#ifndef ILBM_PRIVATE_H
#define ILBM_PRIVATE_H

#include "ilbm.h"

#if defined(__GNUC__) || defined(__clang__)
#define ILBM_PRINTF(f, a) __attribute__ ((format (printf, f, a)))
#else
#define ILBM_PRINTF(f, a)
#endif

static inline uint16_t
ilbm_read_be16 (const uint8_t *p)
{
  return (uint16_t) ((p[0] << 8) | p[1]);
}

static inline uint32_t
ilbm_read_be32 (const uint8_t *p)
{
  return ((uint32_t) p[0] << 24) | ((uint32_t) p[1] << 16) |
         ((uint32_t) p[2] << 8) | (uint32_t) p[3];
}

/* Bytes in one plane row: the width rounded up to a multiple of 16 bits. */
size_t     ilbm_row_bytes            (uint32_t       width);

/* Writes a formatted message into error (when not NULL) and returns status. */
IlbmStatus ilbm_fail                 (char          *error,
                                      size_t         error_size,
                                      IlbmStatus     status,
                                      const char    *format,
                                      ...) ILBM_PRINTF (4, 5);

/*
 * ByteRun1 (PackBits).
 *
 * ilbm_byterun1_bound() is the largest packed size of n input bytes.
 * ilbm_byterun1_pack() packs n bytes (n > 0) into dst and returns the packed
 * size; it never emits the -128 no-op.
 *
 * ilbm_byterun1_unpack() reads src until dst_size bytes have been produced or
 * src ends, and returns the number of bytes consumed. *produced receives the
 * number of bytes written. A run that would overflow dst is cut short and
 * sets ILBM_WARNING_BAD_COMPRESSION in *warnings; -128 is skipped.
 */
size_t     ilbm_byterun1_bound       (size_t         n);
size_t     ilbm_byterun1_pack        (uint8_t       *dst,
                                      const uint8_t *src,
                                      size_t         n);
size_t     ilbm_byterun1_unpack      (const uint8_t *src,
                                      size_t         src_size,
                                      uint8_t       *dst,
                                      size_t         dst_size,
                                      size_t        *produced,
                                      unsigned      *warnings);

/*
 * Palettes.
 *
 * A CMAP whose entries all have a zero low nibble was written from 12-bit
 * Amiga color registers; ilbm_palette_expand_12bit() maps 0xF0 to 0xFF and so
 * on, so that white stays white.
 *
 * ilbm_ehb_half() is the Extra Half-Brite color for c: one bit less of the
 * 4-bit value for 12-bit palettes (0xFF -> 0x77), c >> 1 otherwise.
 */
int        ilbm_palette_is_12bit     (const uint8_t *palette,
                                      unsigned       count);
void       ilbm_palette_expand_12bit (uint8_t       *palette,
                                      unsigned       count);
uint8_t    ilbm_ehb_half             (uint8_t        c,
                                      int            twelve_bit);

/*
 * Hold-And-Modify.
 *
 * A HAM pixel value holds data_bits of data under two control bits:
 * 0 = palette entry `data`, 1 = modify blue, 2 = modify red, 3 = modify
 * green. Up to 6 planes use 4 data bits (HAM6; HAM5 has only the low control
 * bit), 7 and 8 planes use 6 data bits (HAM8). A 4-bit modify sets the
 * component to data * 0x11; a 6-bit modify replaces its upper 6 bits and
 * keeps the lower 2 bits of the previous value, as AGA hardware does.
 * Every row starts from palette entry 0, the background color.
 */
unsigned   ilbm_ham_data_bits        (unsigned       planes);
uint8_t    ilbm_ham_modify           (uint8_t        previous,
                                      unsigned       data,
                                      unsigned       data_bits);

/* Decodes one row of chunky HAM values into RGB triplets, `stride` bytes
 * apart (3, or 4 to leave room for alpha). palette must have
 * 1 << data_bits entries. */
void       ilbm_ham_decode_row       (const uint8_t *values,
                                      uint32_t       width,
                                      unsigned       planes,
                                      const uint8_t *palette,
                                      uint8_t       *rgb,
                                      size_t         stride);

#endif /* ILBM_PRIVATE_H */
