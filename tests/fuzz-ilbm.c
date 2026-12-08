/*
 * libFuzzer target for ilbm_decode().
 *
 * Build: clang -g -O1 -fsanitize=fuzzer,address,undefined -Isrc
 *          src/ilbm-common.c src/ilbm-read.c tests/fuzz-ilbm.c
 * Seeds: test-decode SEED-DIR writes the unit test files.
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 as published by
 * the Free Software Foundation. See the file COPYING.
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "ilbm-private.h"

int LLVMFuzzerTestOneInput (const uint8_t *data,
                            size_t         size);

/* Images up to ILBM_MAX_PIXELS are valid and get fully allocated even when
 * the body is missing, which would make most runs slow or hit the fuzzer's
 * memory limit. Inputs with any BMHD declaring more than this many pixels
 * (but not so many that the decoder refuses them) are skipped. */
#define FUZZ_MAX_PIXELS ((uint64_t) 1 << 20)

static int
too_large_for_fuzzing (const uint8_t *data,
                       size_t         size)
{
  for (size_t i = 0; i + 12 <= size; i++)
    {
      if (ilbm_read_be32 (data + i) == ILBM_ID_BMHD)
        {
          const uint64_t pixels = (uint64_t) ilbm_read_be16 (data + i + 8) *
                                  ilbm_read_be16 (data + i + 10);

          if (pixels > FUZZ_MAX_PIXELS && pixels <= ILBM_MAX_PIXELS)
            return 1;
        }
    }
  return 0;
}

int
LLVMFuzzerTestOneInput (const uint8_t *data,
                        size_t         size)
{
  IlbmImage image;
  char      error[256];

  if (too_large_for_fuzzing (data, size))
    return 0;

  if (ilbm_decode (data, size, &image, error, sizeof error) == ILBM_OK)
    {
      const size_t     bpp         = ilbm_bytes_per_pixel (&image);
      const size_t     bytes       = (size_t) image.width * image.height * bpp;
      int              transparent = 0;
      volatile uint8_t last;

      /* ASan checks that the buffer holds every pixel. */
      last = image.pixels[bytes - 1];
      (void) last;

      for (size_t i = 0; i < bytes; i += bpp)
        {
          /* Every index is inside the palette. */
          if (image.color == ILBM_COLOR_INDEXED && image.pixels[i] >= image.palette_size)
            __builtin_trap ();
          if (image.has_alpha && image.pixels[i + bpp - 1] < 255)
            transparent = 1;
        }
      /* Alpha is only kept when some pixel is transparent. */
      if (image.has_alpha && ! transparent)
        __builtin_trap ();
      if (image.palette_size > 256 || (image.comment && strlen (image.comment) > size))
        __builtin_trap ();
    }
  else if (image.pixels || image.comment || image.width)
    {
      __builtin_trap ();
    }
  ilbm_image_clear (&image);
  return 0;
}
