/*
 * IFF image codec: ILBM, PBM, ACBM, RGBN and RGB8.
 *
 * This part of the plug-in does not depend on GIMP or GLib, so that it can be
 * tested and fuzzed on its own.
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 as published by
 * the Free Software Foundation. See the file COPYING.
 */

#ifndef ILBM_H
#define ILBM_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ILBM_MAKE_ID(a, b, c, d) \
  (((uint32_t) (a) << 24) | ((uint32_t) (b) << 16) | ((uint32_t) (c) << 8) | (uint32_t) (d))

/* Container IDs. */
#define ILBM_ID_FORM ILBM_MAKE_ID ('F', 'O', 'R', 'M')
#define ILBM_ID_LIST ILBM_MAKE_ID ('L', 'I', 'S', 'T')
#define ILBM_ID_CAT  ILBM_MAKE_ID ('C', 'A', 'T', ' ')
#define ILBM_ID_PROP ILBM_MAKE_ID ('P', 'R', 'O', 'P')

/* FORM types. */
#define ILBM_ID_ILBM ILBM_MAKE_ID ('I', 'L', 'B', 'M')
#define ILBM_ID_PBM  ILBM_MAKE_ID ('P', 'B', 'M', ' ')
#define ILBM_ID_ACBM ILBM_MAKE_ID ('A', 'C', 'B', 'M')
#define ILBM_ID_RGBN ILBM_MAKE_ID ('R', 'G', 'B', 'N')
#define ILBM_ID_RGB8 ILBM_MAKE_ID ('R', 'G', 'B', '8')
#define ILBM_ID_ANIM ILBM_MAKE_ID ('A', 'N', 'I', 'M')

/* Property and data chunks. */
#define ILBM_ID_BMHD ILBM_MAKE_ID ('B', 'M', 'H', 'D')
#define ILBM_ID_CMAP ILBM_MAKE_ID ('C', 'M', 'A', 'P')
#define ILBM_ID_CAMG ILBM_MAKE_ID ('C', 'A', 'M', 'G')
#define ILBM_ID_DPI  ILBM_MAKE_ID ('D', 'P', 'I', ' ')
#define ILBM_ID_DEST ILBM_MAKE_ID ('D', 'E', 'S', 'T')
#define ILBM_ID_ANNO ILBM_MAKE_ID ('A', 'N', 'N', 'O')
#define ILBM_ID_BODY ILBM_MAKE_ID ('B', 'O', 'D', 'Y')
#define ILBM_ID_ABIT ILBM_MAKE_ID ('A', 'B', 'I', 'T')
#define ILBM_ID_VDAT ILBM_MAKE_ID ('V', 'D', 'A', 'T')

/* BMHD masking values. */
#define ILBM_MASKING_NONE              0
#define ILBM_MASKING_HAS_MASK          1
#define ILBM_MASKING_TRANSPARENT_COLOR 2
#define ILBM_MASKING_LASSO             3

/* BMHD compression values. */
#define ILBM_COMPRESSION_NONE     0
#define ILBM_COMPRESSION_BYTERUN1 1
#define ILBM_COMPRESSION_VDAT     2 /* Atari ST DeluxePaint, column-wise. */
#define ILBM_COMPRESSION_RGBN     4 /* Run-length scheme of RGBN and RGB8. */

/* CAMG view mode bits. */
#define ILBM_CAMG_LACE  0x00000004u
#define ILBM_CAMG_EHB   0x00000080u
#define ILBM_CAMG_HAM   0x00000800u
#define ILBM_CAMG_HIRES 0x00008000u

/* BMHD flags (the byte after compression). CMAPOK says the CMAP holds full
 * 8-bit values, so a CMAP whose low nibbles are all zero is not 12-bit. */
#define ILBM_BMHD_FLAG_CMAPOK 0x80

/* Images with more pixels than this are refused, to bound memory use. */
#define ILBM_MAX_PIXELS ((uint64_t) 1 << 28)

typedef enum
{
  ILBM_OK = 0,
  ILBM_ERROR_NOMEM,       /* Out of memory. */
  ILBM_ERROR_FORMAT,      /* Not an IFF file, or no image FORM in it. */
  ILBM_ERROR_UNSUPPORTED, /* A valid file using a feature this codec lacks. */
  ILBM_ERROR_CORRUPT,     /* Required data missing or inconsistent. */
  ILBM_ERROR_TOO_LARGE,   /* Dimensions above ILBM_MAX_PIXELS or 65535. */
  ILBM_ERROR_ARGUMENT     /* Invalid encoder input or options. */
} IlbmStatus;

/* Non-fatal conditions found while decoding, ORed into IlbmImage.warnings. */
enum
{
  ILBM_WARNING_TRUNCATED         = 1u << 0, /* Image data ended early; missing pixels are 0. */
  ILBM_WARNING_BAD_COMPRESSION   = 1u << 1, /* Compressed data overran a row or the image. */
  ILBM_WARNING_PALETTE_EXTENDED  = 1u << 2, /* Pixels used colors beyond CMAP; black added. */
  ILBM_WARNING_NO_PALETTE        = 1u << 3, /* No CMAP; a gray ramp was used. */
  ILBM_WARNING_MASK_IGNORED      = 1u << 4, /* Masking not applicable (lasso, PBM, ACBM...). */
  ILBM_WARNING_EXTRA_IMAGES      = 1u << 5  /* ANIM/CAT/LIST: only the first image was read. */
};

typedef enum
{
  ILBM_COLOR_INDEXED, /* 1 byte per pixel: palette index. */
  ILBM_COLOR_RGB      /* 3 bytes per pixel: R, G, B. */
} IlbmColor;

/*
 * A decoded image, or the input to the encoder.
 *
 * Pixels are stored top row first, without row padding. Each pixel has
 * ilbm_bytes_per_pixel() bytes: the index or R, G, B, followed by an alpha
 * byte (0 = transparent, 255 = opaque) when has_alpha is set.
 */
typedef struct
{
  uint32_t  width;
  uint32_t  height;
  IlbmColor color;
  int       has_alpha;
  uint8_t  *pixels;               /* malloc()ed, freed by ilbm_image_clear(). */

  uint8_t   palette[256 * 3];     /* R, G, B per entry. */
  unsigned  palette_size;         /* Entries in use. Indexed images: every pixel
                                   * index is below palette_size. */

  /* Metadata. The decoder fills these in; the encoder writes them. */
  uint8_t   x_aspect;             /* BMHD pixel aspect, 0 if unknown. */
  uint8_t   y_aspect;
  uint16_t  x_dpi;                /* DPI chunk, 0 if absent. */
  uint16_t  y_dpi;
  uint32_t  camg;                 /* CAMG view modes, valid if has_camg. */
  int       has_camg;
  char     *comment;              /* ANNO text, NUL-terminated, in the file's
                                   * 8-bit encoding (normally ISO 8859-1);
                                   * malloc()ed or NULL. */

  /* Description of the source file; filled in by the decoder only. */
  uint32_t  form_type;            /* ILBM_ID_ILBM, _PBM, _ACBM, _RGBN, _RGB8. */
  unsigned  planes;               /* BMHD nPlanes. */
  unsigned  compression;          /* BMHD compression. */
  unsigned  masking;              /* BMHD masking. */
  unsigned  transparent_color;    /* BMHD transparentColor. */
  unsigned  ham;                  /* Number of planes if HAM, else 0. */
  int       ehb;                  /* Extra Half-Brite. */
  unsigned  warnings;             /* ILBM_WARNING_* bits. */
} IlbmImage;

/* Sets every field to zero/NULL. */
void        ilbm_image_init           (IlbmImage       *image);

/* Frees pixels and comment and re-initializes the image. */
void        ilbm_image_clear          (IlbmImage       *image);

size_t      ilbm_bytes_per_pixel      (const IlbmImage *image);

const char *ilbm_status_string        (IlbmStatus       status);

/*
 * Decodes the first image in an IFF file held in memory.
 *
 * Accepts FORM ILBM, PBM, ACBM, RGBN and RGB8 at the top level, or the first
 * such FORM nested inside FORM ANIM, CAT or LIST. BMHD, CMAP, CAMG, DPI and
 * DEST chunks the FORM lacks are taken from the PROPs of its LISTs. On
 * success *image owns the pixels; on failure *image is left cleared and, if
 * error is not NULL, a human-readable reason is written into it.
 *
 * Indexed sources (up to 8 planes, EHB, PBM, ACBM) give ILBM_COLOR_INDEXED;
 * HAM and true-color sources give ILBM_COLOR_RGB.
 */
IlbmStatus  ilbm_decode               (const uint8_t   *data,
                                       size_t           size,
                                       IlbmImage       *image,
                                       char            *error,
                                       size_t           error_size);

typedef enum
{
  ILBM_FORMAT_AUTO, /* Indexed: planar ILBM with CMAP (EHB when detected).
                     * RGB: 24-plane ILBM. */
  ILBM_FORMAT_HAM6, /* RGB or indexed input, 16 base colors. */
  ILBM_FORMAT_HAM8, /* RGB or indexed input, 64 base colors. */
  ILBM_FORMAT_PBM,  /* Chunky 8-bit; indexed input only. */
  ILBM_FORMAT_RGBN, /* 4 bits per channel, run-length coded. */
  ILBM_FORMAT_RGB8  /* 8 bits per channel, run-length coded. */
} IlbmFormat;

typedef enum
{
  ILBM_MASK_NONE,  /* Alpha is ignored. */
  ILBM_MASK_PLANE, /* Mask plane (ILBM), genlock bit (RGBN/RGB8);
                    * PBM uses ILBM_MASK_COLOR when some pixel is
                    * transparent, on transparent_index if no opaque pixel
                    * uses it, else on the first index none uses
                    * (ILBM_ERROR_ARGUMENT if opaque pixels use all 256). */
  ILBM_MASK_COLOR  /* Indexed formats: transparentColor. Transparent pixels
                    * are written as transparent_index, and the BMHD masks
                    * that index even when the image has no alpha. Formats
                    * without a palette fall back to ILBM_MASK_PLANE. */
} IlbmMask;

typedef struct
{
  IlbmFormat format;
  int        compress;          /* ByteRun1 for ILBM and PBM bodies. */
  int        detect_ehb;        /* AUTO: write 33-64 color palettes whose upper
                                 * half is the lower half at half brightness
                                 * as 6-plane EHB. */
  IlbmMask   mask;
  uint8_t    alpha_threshold;   /* Alpha >= threshold is opaque. */
  unsigned   transparent_index; /* For ILBM_MASK_COLOR; below 256. */
} IlbmEncodeOptions;

/* AUTO, compressed, EHB detection on, mask plane, threshold 128, index 0. */
void        ilbm_encode_options_init  (IlbmEncodeOptions *options);

/*
 * Encodes an image as a complete IFF file.
 *
 * Writes BMHD, CMAP (palette formats), CAMG (planar palette formats: the
 * image's camg if has_camg, else HIRES/LACE guessed from the size; HAM and
 * EHB bits always follow the format), DPI (when both values are set),
 * ANNO (when comment is not empty) and the body. Aspect 0:0 is written as 1:1.
 *
 * On success *out is a malloc()ed buffer of *out_size bytes.
 */
IlbmStatus  ilbm_encode               (const IlbmImage         *image,
                                       const IlbmEncodeOptions *options,
                                       uint8_t                **out,
                                       size_t                  *out_size,
                                       char                    *error,
                                       size_t                   error_size);

#ifdef __cplusplus
}
#endif

#endif /* ILBM_H */
