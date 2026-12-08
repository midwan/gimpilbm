/*
 * GIMP 3 plug-in for Amiga IFF images: loads ILBM, PBM, ACBM, RGBN and RGB8,
 * exports ILBM (palette, EHB, HAM6, HAM8, 24-bit), PBM, RGBN and RGB8.
 *
 * The file format work is done by the codec in ilbm.h; this file only moves
 * pixels and metadata between it and GIMP.
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 as published by
 * the Free Software Foundation. See the file COPYING.
 */

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include <libgimp/gimp.h>
/* gimpspinscale.h (GIMP 3.0 and 3.2) declares a const-qualified return type,
 * which -Wextra reports for every file that includes it. */
#ifdef __GNUC__
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wignored-qualifiers"
#endif
#include <libgimp/gimpui.h>
#ifdef __GNUC__
#pragma GCC diagnostic pop
#endif

#include "ilbm.h"

#define LOAD_PROC       "file-ilbm-load"
#define LOAD_THUMB_PROC "file-ilbm-load-thumb"
#define EXPORT_PROC     "file-ilbm-export"
#define PLUG_IN_BINARY  "file-ilbm"

#define AUTHORS   "Johannes Teveßen, Emil Brink, Dimitris Panokostas"
#define COPYRIGHT AUTHORS
#define DATE      "1998-2026"

#ifndef PLUGIN_VERSION
#error "PLUGIN_VERSION must be defined by the build system"
#endif
#define VERSION_NOTE " Plug-in version " PLUGIN_VERSION "."

/* Persistent image parasite holding the CAMG view modes, big-endian. */
#define CAMG_PARASITE "ilbm-camg"

/* Values of the "transparency" choice. */
enum
{
  TRANSPARENCY_MASK,
  TRANSPARENCY_COLOR,
  TRANSPARENCY_NONE
};

struct _FileIlbm
{
  GimpPlugIn parent_instance;
};

#define FILE_ILBM_TYPE (file_ilbm_get_type ())
G_DECLARE_FINAL_TYPE (FileIlbm, file_ilbm, FILE, ILBM, GimpPlugIn)

static GList                  *file_ilbm_query_procedures (GimpPlugIn            *plug_in);
static GimpProcedure          *file_ilbm_create_procedure (GimpPlugIn            *plug_in,
                                                           const gchar           *name);
static gboolean                file_ilbm_set_i18n         (GimpPlugIn            *plug_in,
                                                           const gchar           *procedure_name,
                                                           gchar                **gettext_domain,
                                                           gchar                **catalog_dir);

static GimpValueArray         *ilbm_load                  (GimpProcedure         *procedure,
                                                           GimpRunMode            run_mode,
                                                           GFile                 *file,
                                                           GimpMetadata          *metadata,
                                                           GimpMetadataLoadFlags *flags,
                                                           GimpProcedureConfig   *config,
                                                           gpointer               run_data);
static GimpValueArray         *ilbm_load_thumb            (GimpProcedure         *procedure,
                                                           GFile                 *file,
                                                           gint                   size,
                                                           GimpProcedureConfig   *config,
                                                           gpointer               run_data);
static GimpValueArray         *ilbm_export                (GimpProcedure         *procedure,
                                                           GimpRunMode            run_mode,
                                                           GimpImage             *image,
                                                           GFile                 *file,
                                                           GimpExportOptions     *options,
                                                           GimpMetadata          *metadata,
                                                           GimpProcedureConfig   *config,
                                                           gpointer               run_data);
static GimpExportCapabilities  ilbm_export_capabilities   (GimpProcedure         *procedure,
                                                           GimpProcedureConfig   *config,
                                                           GimpExportOptions     *options,
                                                           gpointer               data);

static GimpImage              *load_image                 (GFile                 *file,
                                                           gboolean               is_thumbnail,
                                                           GError               **error);
static gboolean                export_image               (GFile                 *file,
                                                           GimpImage             *image,
                                                           GimpDrawable          *drawable,
                                                           GimpProcedureConfig   *config,
                                                           GError               **error);
static gboolean                export_dialog              (GimpImage             *image,
                                                           GimpProcedure         *procedure,
                                                           GimpProcedureConfig   *config);


G_DEFINE_TYPE (FileIlbm, file_ilbm, GIMP_TYPE_PLUG_IN)

GIMP_MAIN (FILE_ILBM_TYPE)


static void
file_ilbm_class_init (FileIlbmClass *klass)
{
  GimpPlugInClass *plug_in_class = GIMP_PLUG_IN_CLASS (klass);

  plug_in_class->query_procedures = file_ilbm_query_procedures;
  plug_in_class->create_procedure = file_ilbm_create_procedure;
  plug_in_class->set_i18n         = file_ilbm_set_i18n;
}

static void
file_ilbm_init (FileIlbm *ilbm G_GNUC_UNUSED)
{
}

static GList *
file_ilbm_query_procedures (GimpPlugIn *plug_in G_GNUC_UNUSED)
{
  GList *list = NULL;

  list = g_list_append (list, g_strdup (LOAD_THUMB_PROC));
  list = g_list_append (list, g_strdup (LOAD_PROC));
  list = g_list_append (list, g_strdup (EXPORT_PROC));

  return list;
}

/* The plug-in is not translated. */
static gboolean
file_ilbm_set_i18n (GimpPlugIn   *plug_in G_GNUC_UNUSED,
                    const gchar  *procedure_name G_GNUC_UNUSED,
                    gchar       **gettext_domain G_GNUC_UNUSED,
                    gchar       **catalog_dir G_GNUC_UNUSED)
{
  return FALSE;
}

static GimpProcedure *
file_ilbm_create_procedure (GimpPlugIn  *plug_in,
                            const gchar *name)
{
  GimpProcedure *procedure = NULL;

  if (! strcmp (name, LOAD_PROC))
    {
      procedure = gimp_load_procedure_new (plug_in, name,
                                           GIMP_PDB_PROC_TYPE_PLUGIN,
                                           ilbm_load, NULL, NULL);

      gimp_procedure_set_menu_label (procedure, "Amiga IFF ILBM image");
      gimp_procedure_set_documentation (procedure,
                                        "Loads Amiga IFF images",
                                        "Loads planar ILBM images with up to "
                                        "8 planes, Extra Half-Brite, HAM6 and "
                                        "HAM8, DeluxePaint PBM, ACBM, and "
                                        "RGBN, RGB8 and 24-bit true-color "
                                        "images. Of an animation or a "
                                        "collection, only the first image is "
                                        "loaded." VERSION_NOTE,
                                        name);
      gimp_procedure_set_attribution (procedure, AUTHORS, COPYRIGHT, DATE);

      gimp_file_procedure_set_mime_types (GIMP_FILE_PROCEDURE (procedure),
                                          "image/x-ilbm");
      gimp_file_procedure_set_extensions (GIMP_FILE_PROCEDURE (procedure),
                                          "iff,ilbm,lbm,acbm,ham,ham6,ham8,"
                                          "ehb,pbm,bbm");
      gimp_file_procedure_set_magics (GIMP_FILE_PROCEDURE (procedure),
                                      "0,string,FORM");
      /* Lower values win: take precedence over GIMP's own IFF loader. */
      gimp_file_procedure_set_priority (GIMP_FILE_PROCEDURE (procedure), -1);

      gimp_load_procedure_set_thumbnail_loader (GIMP_LOAD_PROCEDURE (procedure),
                                                LOAD_THUMB_PROC);
    }
  else if (! strcmp (name, LOAD_THUMB_PROC))
    {
      procedure = gimp_thumbnail_procedure_new (plug_in, name,
                                                GIMP_PDB_PROC_TYPE_PLUGIN,
                                                ilbm_load_thumb, NULL, NULL);

      gimp_procedure_set_documentation (procedure,
                                        "Loads an Amiga IFF image as a "
                                        "thumbnail",
                                        "Plug-in version " PLUGIN_VERSION ".",
                                        name);
      gimp_procedure_set_attribution (procedure, AUTHORS, COPYRIGHT, DATE);
    }
  else if (! strcmp (name, EXPORT_PROC))
    {
      procedure = gimp_export_procedure_new (plug_in, name,
                                             GIMP_PDB_PROC_TYPE_PLUGIN,
                                             FALSE, ilbm_export, NULL, NULL);

      gimp_procedure_set_image_types (procedure, "*");

      gimp_procedure_set_menu_label (procedure, "Amiga IFF ILBM image");
      gimp_procedure_set_documentation (procedure,
                                        "Exports Amiga IFF images",
                                        "Writes planar ILBM with a palette "
                                        "(including Extra Half-Brite), HAM6, "
                                        "HAM8 or 24 planes, DeluxePaint PBM, "
                                        "or RGBN and RGB8 true color."
                                        VERSION_NOTE,
                                        name);
      gimp_procedure_set_attribution (procedure, AUTHORS, COPYRIGHT, DATE);

      gimp_file_procedure_set_format_name (GIMP_FILE_PROCEDURE (procedure),
                                           "IFF ILBM");
      gimp_file_procedure_set_mime_types (GIMP_FILE_PROCEDURE (procedure),
                                          "image/x-ilbm");
      gimp_file_procedure_set_extensions (GIMP_FILE_PROCEDURE (procedure),
                                          "iff,ilbm,lbm");

      gimp_export_procedure_set_capabilities (GIMP_EXPORT_PROCEDURE (procedure),
                                              0, ilbm_export_capabilities,
                                              NULL, NULL);

      gimp_procedure_add_choice_argument (procedure, "format",
                                          "_Format",
                                          "File variant to write: palette or "
                                          "24-bit ILBM, HAM6, HAM8, chunky PBM, "
                                          "or RGBN or RGB8 true color.",
                                          gimp_choice_new_with_values ("auto", ILBM_FORMAT_AUTO, "Standard (palette or 24-bit)", NULL,
                                                                       "ham6", ILBM_FORMAT_HAM6, "HAM6 (4096 colors)",           NULL,
                                                                       "ham8", ILBM_FORMAT_HAM8, "HAM8 (262144 colors)",         NULL,
                                                                       "pbm",  ILBM_FORMAT_PBM,  "PBM (DeluxePaint PC, chunky)", NULL,
                                                                       "rgbn", ILBM_FORMAT_RGBN, "RGBN (4 bits per channel)",    NULL,
                                                                       "rgb8", ILBM_FORMAT_RGB8, "RGB8 (8 bits per channel)",    NULL,
                                                                       NULL),
                                          "auto",
                                          G_PARAM_READWRITE);

      gimp_procedure_add_boolean_argument (procedure, "compression",
                                           "Co_mpress (ByteRun1)",
                                           "Compress the image data of ILBM "
                                           "and PBM files with ByteRun1.",
                                           TRUE,
                                           G_PARAM_READWRITE);

      gimp_procedure_add_boolean_argument (procedure, "ehb",
                                           "Detect Extra Half-_Brite palettes",
                                           "Write palettes of 33 to 64 colors "
                                           "whose upper half is the lower half "
                                           "at half brightness as 6-plane "
                                           "Extra Half-Brite images.",
                                           TRUE,
                                           G_PARAM_READWRITE);

      gimp_procedure_add_choice_argument (procedure, "transparency",
                                          "_Transparency",
                                          "How transparent pixels are stored: "
                                          "in a mask plane, as one transparent "
                                          "palette index, or not at all.",
                                          gimp_choice_new_with_values ("mask",  TRANSPARENCY_MASK,  "Mask plane",              NULL,
                                                                       "color", TRANSPARENCY_COLOR, "Transparent color index", NULL,
                                                                       "none",  TRANSPARENCY_NONE,  "None",                    NULL,
                                                                       NULL),
                                          "mask",
                                          G_PARAM_READWRITE);

      gimp_procedure_add_double_argument (procedure, "alpha-threshold",
                                          "_Alpha threshold",
                                          "Pixels with at least this opacity "
                                          "are written opaque, the others "
                                          "transparent.",
                                          0.0, 1.0, 0.5,
                                          G_PARAM_READWRITE);

      gimp_procedure_add_int_argument (procedure, "transparent-index",
                                       "Transparent _index",
                                       "Palette index written for transparent "
                                       "pixels when transparency is \"color\".",
                                       0, 255, 0,
                                       G_PARAM_READWRITE);

      gimp_export_procedure_set_support_comment (GIMP_EXPORT_PROCEDURE (procedure),
                                                 TRUE);
    }

  return procedure;
}

static GimpValueArray *
ilbm_load (GimpProcedure         *procedure,
           GimpRunMode            run_mode G_GNUC_UNUSED,
           GFile                 *file,
           GimpMetadata          *metadata G_GNUC_UNUSED,
           GimpMetadataLoadFlags *flags G_GNUC_UNUSED,
           GimpProcedureConfig   *config G_GNUC_UNUSED,
           gpointer               run_data G_GNUC_UNUSED)
{
  GimpValueArray *return_vals;
  GimpImage      *image;
  GError         *error = NULL;

  gegl_init (NULL, NULL);

  image = load_image (file, FALSE, &error);

  if (! image)
    return gimp_procedure_new_return_values (procedure,
                                             GIMP_PDB_EXECUTION_ERROR,
                                             error);

  return_vals = gimp_procedure_new_return_values (procedure,
                                                  GIMP_PDB_SUCCESS,
                                                  NULL);

  GIMP_VALUES_SET_IMAGE (return_vals, 1, image);

  return return_vals;
}

static GimpValueArray *
ilbm_load_thumb (GimpProcedure       *procedure,
                 GFile               *file,
                 gint                 size G_GNUC_UNUSED,
                 GimpProcedureConfig *config G_GNUC_UNUSED,
                 gpointer             run_data G_GNUC_UNUSED)
{
  GimpValueArray *return_vals;
  GimpImage      *image;
  GError         *error = NULL;

  gegl_init (NULL, NULL);

  image = load_image (file, TRUE, &error);

  if (! image)
    return gimp_procedure_new_return_values (procedure,
                                             GIMP_PDB_EXECUTION_ERROR,
                                             error);

  return_vals = gimp_procedure_new_return_values (procedure,
                                                  GIMP_PDB_SUCCESS,
                                                  NULL);

  GIMP_VALUES_SET_IMAGE (return_vals, 1, image);
  GIMP_VALUES_SET_INT   (return_vals, 2, gimp_image_get_width  (image));
  GIMP_VALUES_SET_INT   (return_vals, 3, gimp_image_get_height (image));

  gimp_value_array_truncate (return_vals, 4);

  return return_vals;
}

/* Reports the decoder's warnings in one message. */
static void
report_warnings (GFile    *file,
                 unsigned  warnings)
{
  static const struct
  {
    unsigned     bit;
    const gchar *text;
  }
  descriptions[] =
  {
    { ILBM_WARNING_TRUNCATED,
      "The image data ends early; the missing pixels were filled with color 0." },
    { ILBM_WARNING_BAD_COMPRESSION,
      "The compressed image data is damaged; some pixels may be wrong." },
    { ILBM_WARNING_PALETTE_EXTENDED,
      "Some pixels use colors beyond the palette; these colors were added as black." },
    { ILBM_WARNING_NO_PALETTE,
      "The file has no palette; a gray ramp was used." },
    { ILBM_WARNING_MASK_IGNORED,
      "The transparency information does not apply to this kind of image and was ignored." },
    { ILBM_WARNING_EXTRA_IMAGES,
      "The file holds more than one image; only the first one was loaded." }
  };
  GString *text;
  gsize    i;

  if (! warnings)
    return;

  text = g_string_new (NULL);
  g_string_printf (text, "Problems found in '%s':",
                   gimp_file_get_utf8_name (file));

  for (i = 0; i < G_N_ELEMENTS (descriptions); i++)
    if (warnings & descriptions[i].bit)
      g_string_append_printf (text, "\n%s", descriptions[i].text);

  g_message ("%s", text->str);
  g_string_free (text, TRUE);
}

/* Attaches the ANNO text as the image comment, converted to UTF-8. */
static void
attach_comment (GimpImage  *image,
                const char *comment)
{
  GimpParasite *parasite;
  gchar        *utf8;

  if (! comment || ! *comment)
    return;

  if (g_utf8_validate (comment, -1, NULL))
    utf8 = g_strdup (comment);
  else
    utf8 = g_convert (comment, -1, "UTF-8", "ISO-8859-1", NULL, NULL, NULL);

  if (! utf8)
    return;

  parasite = gimp_parasite_new ("gimp-comment", GIMP_PARASITE_PERSISTENT,
                                strlen (utf8) + 1, utf8);
  gimp_image_attach_parasite (image, parasite);
  gimp_parasite_free (parasite);
  g_free (utf8);
}

static void
attach_camg (GimpImage *image,
             guint32    camg)
{
  GimpParasite *parasite;
  guint8        data[4];

  data[0] = (guint8) (camg >> 24);
  data[1] = (guint8) (camg >> 16);
  data[2] = (guint8) (camg >> 8);
  data[3] = (guint8) camg;

  parasite = gimp_parasite_new (CAMG_PARASITE, GIMP_PARASITE_PERSISTENT,
                                sizeof data, data);
  gimp_image_attach_parasite (image, parasite);
  gimp_parasite_free (parasite);
}

/* DPI when the file has it, else the BMHD pixel aspect applied the way
 * GIMP's file-iff does it. */
static void
set_resolution (GimpImage       *image,
                const IlbmImage *ilbm)
{
  if (ilbm->x_dpi && ilbm->y_dpi)
    {
      gimp_image_set_resolution (image, ilbm->x_dpi, ilbm->y_dpi);
    }
  else if (ilbm->x_aspect != ilbm->y_aspect &&
           ilbm->x_aspect > 0               &&
           ilbm->y_aspect > 0)
    {
      gdouble xres;
      gdouble yres;
      gdouble ratio = (gdouble) ilbm->x_aspect / ilbm->y_aspect;

      gimp_image_get_resolution (image, &xres, &yres);

      if (ratio < 1.0)
        xres = yres / ratio;
      else
        yres = xres * ratio;

      gimp_image_set_resolution (image, xres, yres);
    }
}

static GimpImage *
load_image (GFile     *file,
            gboolean   is_thumbnail,
            GError   **error)
{
  IlbmImage      ilbm;
  IlbmStatus     status;
  gchar         *contents = NULL;
  gsize          length   = 0;
  char           message[256];
  GimpImage     *image;
  GimpLayer     *layer;
  GimpImageType  type;
  GeglBuffer    *buffer;
  const Babl    *format;

  if (! is_thumbnail)
    gimp_progress_init_printf ("Opening '%s'",
                               gimp_file_get_utf8_name (file));

  if (! g_file_load_contents (file, NULL, &contents, &length, NULL, error))
    return NULL;

  if (! is_thumbnail)
    gimp_progress_update (0.25);

  message[0] = '\0';
  ilbm_image_init (&ilbm);
  status = ilbm_decode ((const uint8_t *) contents, length, &ilbm,
                        message, sizeof message);
  g_free (contents);

  if (status != ILBM_OK)
    {
      g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_FAILED,
                   "Could not open '%s': %s",
                   gimp_file_get_utf8_name (file),
                   message[0] ? message : ilbm_status_string (status));
      return NULL;
    }

  if (! is_thumbnail)
    gimp_progress_update (0.5);

  if (ilbm.color == ILBM_COLOR_INDEXED)
    {
      image = gimp_image_new (ilbm.width, ilbm.height, GIMP_INDEXED);
      gimp_palette_set_colormap (gimp_image_get_palette (image),
                                 babl_format ("R'G'B' u8"),
                                 ilbm.palette, (gsize) ilbm.palette_size * 3);
      type = ilbm.has_alpha ? GIMP_INDEXEDA_IMAGE : GIMP_INDEXED_IMAGE;
    }
  else
    {
      image = gimp_image_new (ilbm.width, ilbm.height, GIMP_RGB);
      type = ilbm.has_alpha ? GIMP_RGBA_IMAGE : GIMP_RGB_IMAGE;
    }

  layer = gimp_layer_new (image, "Background", ilbm.width, ilbm.height, type,
                          100.0, gimp_image_get_default_new_layer_mode (image));
  gimp_image_insert_layer (image, layer, NULL, 0);

  if (ilbm.color == ILBM_COLOR_INDEXED)
    format = gimp_drawable_get_format (GIMP_DRAWABLE (layer));
  else
    format = babl_format (ilbm.has_alpha ? "R'G'B'A u8" : "R'G'B' u8");

  buffer = gimp_drawable_get_buffer (GIMP_DRAWABLE (layer));
  gegl_buffer_set (buffer, GEGL_RECTANGLE (0, 0, ilbm.width, ilbm.height), 0,
                   format, ilbm.pixels, GEGL_AUTO_ROWSTRIDE);
  g_object_unref (buffer);

  set_resolution (image, &ilbm);
  attach_comment (image, ilbm.comment);
  if (ilbm.has_camg)
    attach_camg (image, ilbm.camg);

  if (! is_thumbnail)
    {
      report_warnings (file, ilbm.warnings);
      gimp_progress_update (1.0);
    }

  ilbm_image_clear (&ilbm);

  return image;
}

static GimpValueArray *
ilbm_export (GimpProcedure        *procedure,
             GimpRunMode           run_mode,
             GimpImage            *image,
             GFile                *file,
             GimpExportOptions    *options,
             GimpMetadata         *metadata G_GNUC_UNUSED,
             GimpProcedureConfig  *config,
             gpointer              run_data G_GNUC_UNUSED)
{
  GimpPDBStatusType  status = GIMP_PDB_SUCCESS;
  GimpExportReturn   export = GIMP_EXPORT_IGNORE;
  GList             *drawables;
  GError            *error  = NULL;

  gegl_init (NULL, NULL);

  if (run_mode == GIMP_RUN_INTERACTIVE)
    {
      gimp_ui_init (PLUG_IN_BINARY);

      if (! export_dialog (image, procedure, config))
        return gimp_procedure_new_return_values (procedure,
                                                 GIMP_PDB_CANCEL,
                                                 NULL);
    }

  export    = gimp_export_options_get_image (options, &image);
  drawables = gimp_image_list_layers (image);

  if (g_list_length (drawables) != 1)
    {
      g_set_error (&error, G_FILE_ERROR, G_FILE_ERROR_FAILED,
                   "Could not export '%s': the image must have exactly one "
                   "layer.",
                   gimp_file_get_utf8_name (file));
      status = GIMP_PDB_EXECUTION_ERROR;
    }
  else if (! export_image (file, image, drawables->data, config, &error))
    {
      status = GIMP_PDB_EXECUTION_ERROR;
    }

  if (export == GIMP_EXPORT_EXPORT)
    gimp_image_delete (image);

  g_list_free (drawables);

  return gimp_procedure_new_return_values (procedure, status, error);
}

static GimpExportCapabilities
ilbm_export_capabilities (GimpProcedure       *procedure G_GNUC_UNUSED,
                          GimpProcedureConfig *config,
                          GimpExportOptions   *options G_GNUC_UNUSED,
                          gpointer             data G_GNUC_UNUSED)
{
  /* PBM is chunky 8-bit only: let GIMP convert to indexed. */
  if (gimp_procedure_config_get_choice_id (config, "format") == ILBM_FORMAT_PBM)
    return GIMP_EXPORT_CAN_HANDLE_INDEXED | GIMP_EXPORT_CAN_HANDLE_ALPHA;

  return (GIMP_EXPORT_CAN_HANDLE_RGB     |
          GIMP_EXPORT_CAN_HANDLE_GRAY    |
          GIMP_EXPORT_CAN_HANDLE_INDEXED |
          GIMP_EXPORT_CAN_HANDLE_ALPHA);
}

/* Allocates width * height * bpp bytes with malloc(), as the codec frees
 * them with free(). */
static uint8_t *
alloc_pixels (gint     width,
              gint     height,
              gsize    bpp,
              GError **error)
{
  gsize    n_pixels;
  gsize    n_bytes;
  uint8_t *pixels = NULL;

  if (g_size_checked_mul (&n_pixels, (gsize) width, (gsize) height) &&
      g_size_checked_mul (&n_bytes, n_pixels, bpp))
    pixels = malloc (n_bytes);

  if (! pixels)
    g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_NOMEM,
                 "Not enough memory for a %d x %d image.", width, height);

  return pixels;
}

/* Fills in the pixels and palette of ilbm from the drawable. */
static gboolean
read_drawable (GimpImage     *image,
               GimpDrawable  *drawable,
               IlbmImage     *ilbm,
               GError       **error)
{
  GeglBuffer *buffer;
  const Babl *format;
  gint        width     = gimp_drawable_get_width  (drawable);
  gint        height    = gimp_drawable_get_height (drawable);
  gboolean    has_alpha = gimp_drawable_has_alpha (drawable);
  gboolean    is_gray   = gimp_drawable_is_gray (drawable);
  gsize       bpp;

  ilbm->width     = (uint32_t) width;
  ilbm->height    = (uint32_t) height;
  ilbm->has_alpha = has_alpha;

  if (gimp_drawable_is_indexed (drawable))
    {
      guint8 *colormap;
      gint    n_colors = 0;
      gsize   n_bytes  = 0;

      colormap = gimp_palette_get_colormap (gimp_image_get_palette (image),
                                            babl_format ("R'G'B' u8"),
                                            &n_colors, &n_bytes);
      if (n_colors < 1 || n_colors > 256 || n_bytes != (gsize) n_colors * 3)
        {
          g_free (colormap);
          g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_FAILED,
                       "The image has no usable color map.");
          return FALSE;
        }

      memcpy (ilbm->palette, colormap, n_bytes);
      ilbm->palette_size = (unsigned) n_colors;
      g_free (colormap);

      ilbm->color = ILBM_COLOR_INDEXED;
      format = gimp_drawable_get_format (drawable);
    }
  else if (is_gray)
    {
      ilbm->color = ILBM_COLOR_INDEXED;
      format = babl_format (has_alpha ? "Y'A u8" : "Y' u8");
    }
  else
    {
      ilbm->color = ILBM_COLOR_RGB;
      format = babl_format (has_alpha ? "R'G'B'A u8" : "R'G'B' u8");
    }

  bpp = ilbm_bytes_per_pixel (ilbm);
  ilbm->pixels = alloc_pixels (width, height, bpp, error);
  if (! ilbm->pixels)
    return FALSE;

  buffer = gimp_drawable_get_buffer (drawable);
  gegl_buffer_get (buffer, GEGL_RECTANGLE (0, 0, width, height), 1.0,
                   format, ilbm->pixels,
                   GEGL_AUTO_ROWSTRIDE, GEGL_ABYSS_NONE);
  g_object_unref (buffer);

  if (is_gray)
    {
      /* Palette of the gray levels in use, ascending; pixels become indices. */
      gboolean used[256] = { FALSE };
      guint8   index[256];
      gsize    n_pixels    = (gsize) width * (gsize) height;
      unsigned n_colors    = 0;
      gsize    i;
      gint     level;

      for (i = 0; i < n_pixels; i++)
        used[ilbm->pixels[i * bpp]] = TRUE;

      for (level = 0; level < 256; level++)
        if (used[level])
          {
            index[level] = (guint8) n_colors;
            memset (ilbm->palette + n_colors * 3, level, 3);
            n_colors++;
          }

      for (i = 0; i < n_pixels; i++)
        ilbm->pixels[i * bpp] = index[ilbm->pixels[i * bpp]];

      ilbm->palette_size = n_colors;
    }

  return TRUE;
}

/* Reduces yres:xres to the closest pair of integers in 1..255, which is
 * the BMHD pixel aspect x:y. */
static void
set_aspect (IlbmImage *ilbm,
            gdouble    xres,
            gdouble    yres)
{
  gdouble ratio      = yres / xres;
  gdouble best_error = G_MAXDOUBLE;
  gint    denominator;

  ilbm->x_aspect = 1;
  ilbm->y_aspect = 1;

  for (denominator = 1; denominator <= 255; denominator++)
    {
      gdouble scaled = ratio * denominator;
      gdouble numerator;
      gdouble err;

      /* Rounded and clamped to 1..255 before the conversion to int. */
      if (scaled >= 255.0)
        numerator = 255.0;
      else
        numerator = MAX ((gint) (scaled + 0.5), 1);
      err = ABS (numerator / denominator - ratio);

      /* The smallest pair wins ties. */
      if (err < best_error - 1e-9)
        {
          best_error     = err;
          ilbm->x_aspect = (uint8_t) numerator;
          ilbm->y_aspect = (uint8_t) denominator;
        }
    }
}

static uint16_t
dpi_value (gdouble res)
{
  /* Rounded and clamped without libm, which the plug-in does not link. */
  if (! (res >= 1.0))
    return 1;
  if (res >= 65535.0)
    return 65535;

  return (uint16_t) (res + 0.5);
}

/* Converts the UTF-8 comment to ISO 8859-1 in malloc()ed memory. */
static char *
latin1_comment (const gchar *comment)
{
  gchar *latin1;
  char  *result = NULL;

  if (! comment || ! *comment)
    return NULL;

  latin1 = g_convert_with_fallback (comment, -1, "ISO-8859-1", "UTF-8", "?",
                                    NULL, NULL, NULL);
  if (latin1)
    {
      size_t size = strlen (latin1) + 1;

      result = malloc (size);
      if (result)
        memcpy (result, latin1, size);
      g_free (latin1);
    }

  return result;
}

static void
read_camg (GimpImage *image,
           IlbmImage *ilbm)
{
  GimpParasite *parasite = gimp_image_get_parasite (image, CAMG_PARASITE);
  const guint8 *data;
  guint32       size = 0;

  if (! parasite)
    return;

  data = gimp_parasite_get_data (parasite, &size);
  if (data && size == 4)
    {
      ilbm->camg = ((guint32) data[0] << 24) | ((guint32) data[1] << 16) |
                   ((guint32) data[2] << 8)  |  (guint32) data[3];
      ilbm->has_camg = TRUE;
    }

  gimp_parasite_free (parasite);
}

static gboolean
export_image (GFile                *file,
              GimpImage            *image,
              GimpDrawable         *drawable,
              GimpProcedureConfig  *config,
              GError              **error)
{
  IlbmImage          ilbm;
  IlbmEncodeOptions  options;
  IlbmStatus         status;
  uint8_t           *out      = NULL;
  size_t             out_size = 0;
  char               message[256];
  gboolean           compression;
  gboolean           ehb;
  gboolean           include_comment;
  gchar             *comment  = NULL;
  gdouble            threshold;
  gint               transparent_index;
  gdouble            xres;
  gdouble            yres;
  gboolean           success  = FALSE;

  g_object_get (config,
                "compression",       &compression,
                "ehb",               &ehb,
                "alpha-threshold",   &threshold,
                "transparent-index", &transparent_index,
                "include-comment",   &include_comment,
                "gimp-comment",      &comment,
                NULL);

  ilbm_encode_options_init (&options);
  options.format            = gimp_procedure_config_get_choice_id (config, "format");
  options.compress          = compression;
  options.detect_ehb        = ehb;
  options.alpha_threshold   = (uint8_t) (CLAMP (threshold, 0.0, 1.0) * 255.0 + 0.5);
  options.transparent_index = (unsigned) transparent_index;

  switch (gimp_procedure_config_get_choice_id (config, "transparency"))
    {
    case TRANSPARENCY_COLOR:
      options.mask = ILBM_MASK_COLOR;
      break;
    case TRANSPARENCY_NONE:
      options.mask = ILBM_MASK_NONE;
      break;
    default:
      options.mask = ILBM_MASK_PLANE;
      break;
    }

  gimp_progress_init_printf ("Exporting '%s'",
                             gimp_file_get_utf8_name (file));

  ilbm_image_init (&ilbm);

  if (! read_drawable (image, drawable, &ilbm, error))
    goto out;

  gimp_image_get_resolution (image, &xres, &yres);
  ilbm.x_dpi = dpi_value (xres);
  ilbm.y_dpi = dpi_value (yres);
  if (xres > 0.0 && yres > 0.0)
    set_aspect (&ilbm, xres, yres);

  if (include_comment)
    ilbm.comment = latin1_comment (comment);

  read_camg (image, &ilbm);

  gimp_progress_update (0.5);

  message[0] = '\0';
  status = ilbm_encode (&ilbm, &options, &out, &out_size,
                        message, sizeof message);
  if (status != ILBM_OK)
    {
      g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_FAILED,
                   "Could not export '%s': %s",
                   gimp_file_get_utf8_name (file),
                   message[0] ? message : ilbm_status_string (status));
      goto out;
    }

  if (! g_file_replace_contents (file, (const char *) out, out_size,
                                 NULL, FALSE, G_FILE_CREATE_NONE,
                                 NULL, NULL, error))
    goto out;

  gimp_progress_update (1.0);
  success = TRUE;

 out:
  free (out);
  ilbm_image_clear (&ilbm);
  g_free (comment);

  return success;
}

/* A value array of the given strings, for
 * gimp_procedure_dialog_set_sensitive_if_in(), which takes ownership. */
static GimpValueArray *
string_values (const gchar *first,
               ...)
{
  GimpValueArray *values = gimp_value_array_new (1);
  const gchar    *value;
  va_list         args;

  va_start (args, first);
  for (value = first; value; value = va_arg (args, const gchar *))
    {
      GValue v = G_VALUE_INIT;

      g_value_init (&v, G_TYPE_STRING);
      g_value_set_string (&v, value);
      gimp_value_array_append (values, &v);
      g_value_unset (&v);
    }
  va_end (args);

  return values;
}

static gboolean
export_dialog (GimpImage           *image,
               GimpProcedure       *procedure,
               GimpProcedureConfig *config)
{
  GimpProcedureDialog *dialog;
  gboolean             run;

  dialog = GIMP_PROCEDURE_DIALOG (
             gimp_export_procedure_dialog_new (GIMP_EXPORT_PROCEDURE (procedure),
                                               config, image));

  /* GIMP 3.2 shows choices with up to three values as radio buttons by
   * default and 3.0 as a combo box; ask for the combo box in both. */
  gimp_procedure_dialog_get_widget (dialog, "transparency", GTK_TYPE_COMBO_BOX);
  gimp_procedure_dialog_fill_box (dialog, "transparency-box",
                                  "transparency", "alpha-threshold",
                                  "transparent-index", NULL);
  gimp_procedure_dialog_fill_frame (dialog, "transparency-frame",
                                    NULL, FALSE, "transparency-box");

  /* The widgets must exist before their sensitivity is bound. */
  gimp_procedure_dialog_get_widget (dialog, "compression", G_TYPE_NONE);
  gimp_procedure_dialog_get_widget (dialog, "ehb", G_TYPE_NONE);

  gimp_procedure_dialog_set_sensitive_if_in (dialog, "alpha-threshold",
                                             NULL, "transparency",
                                             string_values ("none", NULL),
                                             FALSE);
  gimp_procedure_dialog_set_sensitive_if_in (dialog, "transparent-index",
                                             NULL, "transparency",
                                             string_values ("color", NULL),
                                             TRUE);
  /* ByteRun1 applies to ILBM and PBM bodies; RGBN and RGB8 have their own
   * run-length coding. */
  gimp_procedure_dialog_set_sensitive_if_in (dialog, "compression",
                                             NULL, "format",
                                             string_values ("rgbn", "rgb8", NULL),
                                             FALSE);
  /* Extra Half-Brite is only written by the standard format. */
  gimp_procedure_dialog_set_sensitive_if_in (dialog, "ehb",
                                             NULL, "format",
                                             string_values ("auto", NULL),
                                             TRUE);

  gimp_procedure_dialog_fill (dialog,
                              "format", "compression", "ehb",
                              "transparency-frame",
                              NULL);

  run = gimp_procedure_dialog_run (dialog);

  gtk_widget_destroy (GTK_WIDGET (dialog));

  return run;
}
