/*
 * ilbm-tool: converts between IFF images and PAM files with the codec, so
 * that its output can be compared with other decoders such as FFmpeg.
 *
 *   ilbm-tool decode in.iff out.pam
 *   ilbm-tool encode [options] in.pam out.iff
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 as published by
 * the Free Software Foundation. See the file COPYING.
 */

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ilbm.h"

static void
usage (void)
{
  fputs ("usage: ilbm-tool decode in.iff out.pam\n"
         "       ilbm-tool encode [--format auto|ham6|ham8|pbm|rgbn|rgb8]\n"
         "                        [--no-compress] [--no-ehb]\n"
         "                        [--mask none|plane|color] [--threshold N]\n"
         "                        [--transparent-index N] [--indexed]\n"
         "                        [--comment TEXT] [--dpi N]\n"
         "                        in.pam out.iff\n", stderr);
}

static int
read_file (const char  *path,
           uint8_t    **data,
           size_t      *size)
{
  FILE    *f = fopen (path, "rb");
  uint8_t *buf = NULL;
  size_t   len = 0;
  size_t   cap = 0;

  if (!f)
    {
      fprintf (stderr, "ilbm-tool: cannot open %s\n", path);
      return 0;
    }
  for (;;)
    {
      size_t n;

      if (len == cap)
        {
          uint8_t *grown;

          cap   = cap ? cap * 2 : 65536;
          grown = realloc (buf, cap);
          if (!grown)
            {
              fprintf (stderr, "ilbm-tool: out of memory\n");
              free (buf);
              fclose (f);
              return 0;
            }
          buf = grown;
        }
      n = fread (buf + len, 1, cap - len, f);
      len += n;
      if (n == 0)
        break;
    }
  if (ferror (f))
    {
      fprintf (stderr, "ilbm-tool: cannot read %s\n", path);
      free (buf);
      fclose (f);
      return 0;
    }
  fclose (f);
  *data = buf;
  *size = len;
  return 1;
}

static int
write_file (const char    *path,
            const uint8_t *header,
            size_t         header_size,
            const uint8_t *data,
            size_t         size)
{
  FILE *f = fopen (path, "wb");
  int   ok;

  if (!f)
    {
      fprintf (stderr, "ilbm-tool: cannot create %s\n", path);
      return 0;
    }
  ok = fwrite (header, 1, header_size, f) == header_size &&
       (size == 0 || fwrite (data, 1, size, f) == size);
  if (fclose (f) != 0)
    ok = 0;
  if (!ok)
    fprintf (stderr, "ilbm-tool: cannot write %s\n", path);
  return ok;
}

static char *
form_name (uint32_t id,
           char    *name)
{
  for (int i = 0; i < 4; i++)
    {
      const char c = (char) (id >> (24 - 8 * i));

      name[i] = isprint ((unsigned char) c) ? c : '?';
    }
  name[4] = '\0';
  return name;
}

static int
decode (const char *in,
        const char *out)
{
  IlbmImage  image;
  uint8_t   *data;
  size_t     size;
  char       error[256] = "";
  char       name[5];
  char       header[128];
  uint8_t   *rgba;
  size_t     count;
  size_t     bpp;
  unsigned   depth;
  IlbmStatus status;
  int        ok;

  if (!read_file (in, &data, &size))
    return 1;
  ilbm_image_init (&image);
  status = ilbm_decode (data, size, &image, error, sizeof error);
  free (data);
  if (status != ILBM_OK)
    {
      fprintf (stderr, "ilbm-tool: %s: %s: %s\n", in, ilbm_status_string (status), error);
      return 1;
    }

  printf ("form=%s planes=%u color=%s palette=%u ham=%u ehb=%d masking=%u warnings=0x%x\n",
          form_name (image.form_type, name), image.planes,
          image.color == ILBM_COLOR_INDEXED ? "indexed" : "rgb",
          image.palette_size, image.ham, image.ehb ? 1 : 0, image.masking,
          image.warnings);

  depth = image.has_alpha ? 4 : 3;
  bpp   = ilbm_bytes_per_pixel (&image);
  count = (size_t) image.width * image.height;
  rgba  = malloc (count * depth);
  if (!rgba)
    {
      fprintf (stderr, "ilbm-tool: out of memory\n");
      ilbm_image_clear (&image);
      return 1;
    }
  for (size_t i = 0; i < count; i++)
    {
      const uint8_t *p = image.pixels + i * bpp;
      const uint8_t *c = image.color == ILBM_COLOR_INDEXED ? image.palette + p[0] * 3 : p;

      memcpy (rgba + i * depth, c, 3);
      if (image.has_alpha)
        rgba[i * depth + 3] = p[bpp - 1];
    }
  snprintf (header, sizeof header,
            "P7\nWIDTH %u\nHEIGHT %u\nDEPTH %u\nMAXVAL 255\nTUPLTYPE %s\nENDHDR\n",
            (unsigned) image.width, (unsigned) image.height, depth,
            image.has_alpha ? "RGB_ALPHA" : "RGB");
  ok = write_file (out, (const uint8_t *) header, strlen (header), rgba, count * depth);
  free (rgba);
  ilbm_image_clear (&image);
  return ok ? 0 : 1;
}

/**** PAM/PPM input ****/

/* Reads a decimal number after whitespace and comments. */
static int
pnm_number (const uint8_t *data,
            size_t         size,
            size_t        *pos,
            unsigned long *value)
{
  for (;;)
    {
      while (*pos < size && isspace (data[*pos]))
        (*pos)++;
      if (*pos < size && data[*pos] == '#')
        {
          while (*pos < size && data[*pos] != '\n')
            (*pos)++;
          continue;
        }
      break;
    }
  if (*pos >= size || !isdigit (data[*pos]))
    return 0;
  *value = 0;
  while (*pos < size && isdigit (data[*pos]))
    {
      if (*value > 1000000)
        return 0;
      *value = *value * 10 + (unsigned long) (data[*pos] - '0');
      (*pos)++;
    }
  return 1;
}

/* Parses a PAM or binary PPM; *pixels points into data. */
static int
parse_pnm (const uint8_t  *data,
           size_t          size,
           unsigned long  *width,
           unsigned long  *height,
           unsigned long  *depth,
           const uint8_t **pixels)
{
  unsigned long maxval = 0;
  size_t        pos    = 2;

  *width = *height = *depth = 0;
  if (size < 3 || data[0] != 'P')
    return 0;

  if (data[1] == '6')
    {
      if (!pnm_number (data, size, &pos, width) ||
          !pnm_number (data, size, &pos, height) ||
          !pnm_number (data, size, &pos, &maxval) ||
          pos >= size || !isspace (data[pos]))
        return 0;
      pos++;
      *depth = 3;
    }
  else if (data[1] == '7')
    {
      for (;;)
        {
          char          key[16];
          size_t        n = 0;
          unsigned long value;

          while (pos < size && isspace (data[pos]))
            pos++;
          if (pos < size && data[pos] == '#')
            {
              while (pos < size && data[pos] != '\n')
                pos++;
              continue;
            }
          while (pos < size && !isspace (data[pos]) && n < sizeof key - 1)
            key[n++] = (char) data[pos++];
          key[n] = '\0';
          if (strcmp (key, "ENDHDR") == 0)
            {
              if (pos >= size || data[pos] != '\n')
                return 0;
              pos++;
              break;
            }
          if (strcmp (key, "TUPLTYPE") == 0)
            {
              while (pos < size && data[pos] != '\n')
                pos++;
              continue;
            }
          if (!pnm_number (data, size, &pos, &value))
            return 0;
          if (strcmp (key, "WIDTH") == 0)
            *width = value;
          else if (strcmp (key, "HEIGHT") == 0)
            *height = value;
          else if (strcmp (key, "DEPTH") == 0)
            *depth = value;
          else if (strcmp (key, "MAXVAL") == 0)
            maxval = value;
          else
            return 0;
        }
    }
  else
    return 0;

  if (maxval != 255 || (*depth != 3 && *depth != 4) || *width == 0 || *height == 0 ||
      *width > 65535 || *height > 65535)
    return 0;
  if ((size - pos) / *depth / *width < *height)
    return 0;
  *pixels = data + pos;
  return 1;
}

static int
parse_unsigned (const char *text,
                unsigned    max,
                unsigned   *value)
{
  char         *end;
  unsigned long v = strtoul (text, &end, 10);

  if (end == text || *end || v > max)
    return 0;
  *value = (unsigned) v;
  return 1;
}

static int
encode (int    argc,
        char **argv)
{
  IlbmEncodeOptions options;
  IlbmImage         image;
  int               indexed = 0;
  const char       *comment = NULL;
  unsigned          dpi     = 0;
  const char       *in, *out;
  uint8_t          *data;
  size_t            size;
  unsigned long     width, height, depth;
  const uint8_t    *src;
  uint8_t          *file      = NULL;
  size_t            file_size = 0;
  char              error[256] = "";
  IlbmStatus        status;
  size_t            count;
  int               i;
  int               ok;

  ilbm_encode_options_init (&options);
  for (i = 0; i < argc && strncmp (argv[i], "--", 2) == 0; i++)
    {
      const char *arg   = argv[i];
      const char *value = i + 1 < argc ? argv[i + 1] : NULL;
      unsigned    n;

      if (strcmp (arg, "--no-compress") == 0)
        options.compress = 0;
      else if (strcmp (arg, "--no-ehb") == 0)
        options.detect_ehb = 0;
      else if (strcmp (arg, "--indexed") == 0)
        indexed = 1;
      else if (!value)
        {
          usage ();
          return 2;
        }
      else
        {
          i++;
          if (strcmp (arg, "--format") == 0)
            {
              static const char *const names[] = { "auto", "ham6", "ham8", "pbm", "rgbn", "rgb8" };

              n = 0;
              while (n < 6 && strcmp (value, names[n]) != 0)
                n++;
              if (n == 6)
                {
                  usage ();
                  return 2;
                }
              options.format = (IlbmFormat) n;
            }
          else if (strcmp (arg, "--mask") == 0)
            {
              if (strcmp (value, "none") == 0)
                options.mask = ILBM_MASK_NONE;
              else if (strcmp (value, "plane") == 0)
                options.mask = ILBM_MASK_PLANE;
              else if (strcmp (value, "color") == 0)
                options.mask = ILBM_MASK_COLOR;
              else
                {
                  usage ();
                  return 2;
                }
            }
          else if (strcmp (arg, "--threshold") == 0 && parse_unsigned (value, 255, &n))
            options.alpha_threshold = (uint8_t) n;
          else if (strcmp (arg, "--transparent-index") == 0 && parse_unsigned (value, 255, &n))
            options.transparent_index = n;
          else if (strcmp (arg, "--dpi") == 0 && parse_unsigned (value, 65535, &n))
            dpi = n;
          else if (strcmp (arg, "--comment") == 0)
            comment = value;
          else
            {
              usage ();
              return 2;
            }
        }
    }
  if (argc - i != 2)
    {
      usage ();
      return 2;
    }
  in  = argv[i];
  out = argv[i + 1];

  if (!read_file (in, &data, &size))
    return 1;
  if (!parse_pnm (data, size, &width, &height, &depth, &src))
    {
      fprintf (stderr, "ilbm-tool: %s: not an 8-bit RGB or RGB_ALPHA PAM/PPM file\n", in);
      free (data);
      return 1;
    }

  ilbm_image_init (&image);
  image.width     = (uint32_t) width;
  image.height    = (uint32_t) height;
  image.has_alpha = depth == 4;
  image.color     = indexed ? ILBM_COLOR_INDEXED : ILBM_COLOR_RGB;
  image.x_dpi     = (uint16_t) dpi;
  image.y_dpi     = (uint16_t) dpi;
  count           = (size_t) width * height;
  image.pixels    = malloc (count * ilbm_bytes_per_pixel (&image));
  if (!image.pixels)
    {
      fprintf (stderr, "ilbm-tool: out of memory\n");
      free (data);
      return 1;
    }
  if (comment && *comment)
    {
      image.comment = malloc (strlen (comment) + 1);
      if (!image.comment)
        {
          fprintf (stderr, "ilbm-tool: out of memory\n");
          ilbm_image_clear (&image);
          free (data);
          return 1;
        }
      strcpy (image.comment, comment);
    }

  if (indexed)
    {
      const size_t bpp = ilbm_bytes_per_pixel (&image);

      /* Palette of the unique colors in first-seen order. */
      for (size_t p = 0; p < count; p++)
        {
          const uint8_t *c = src + p * depth;
          unsigned       k = 0;

          while (k < image.palette_size && memcmp (image.palette + k * 3, c, 3) != 0)
            k++;
          if (k == image.palette_size)
            {
              if (k == 256)
                {
                  fprintf (stderr, "ilbm-tool: %s has more than 256 colors\n", in);
                  ilbm_image_clear (&image);
                  free (data);
                  return 1;
                }
              memcpy (image.palette + k * 3, c, 3);
              image.palette_size++;
            }
          image.pixels[p * bpp] = (uint8_t) k;
          if (image.has_alpha)
            image.pixels[p * bpp + 1] = c[3];
        }
    }
  else
    memcpy (image.pixels, src, count * depth);
  free (data);

  status = ilbm_encode (&image, &options, &file, &file_size, error, sizeof error);
  ilbm_image_clear (&image);
  if (status != ILBM_OK)
    {
      fprintf (stderr, "ilbm-tool: %s: %s\n", ilbm_status_string (status), error);
      return 1;
    }
  ok = write_file (out, file, file_size, NULL, 0);
  free (file);
  return ok ? 0 : 1;
}

int
main (int    argc,
      char **argv)
{
  if (argc == 4 && strcmp (argv[1], "decode") == 0)
    return decode (argv[2], argv[3]);
  if (argc >= 4 && strcmp (argv[1], "encode") == 0)
    return encode (argc - 2, argv + 2);
  usage ();
  return 2;
}
