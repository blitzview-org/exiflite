/* tools/bench_api/bench_libexif.c -- the in-process benchmark of libexif:
 * ExifLoader reads the file's EXIF block, exif_data_load_data parses it
 * (with EXIF_DATA_OPTION_FOLLOW_SPECIFICATION off, which would otherwise
 * add the mandatory tags a file lacks, with default values), then the
 * entries that correspond to the tags (bench_api.h). libexif reads EXIF
 * only: no XMP Subject, no IPTC Keywords, no image size from the JPEG
 * frame (its EXIF PixelXDimension/PixelYDimension instead).
 *
 * Built by tools/bench_api.sh with BENCH_LIBEXIF_VERSION set to the
 * version pkg-config reports (libexif has no version function). */
#define _POSIX_C_SOURCE 199309L
#include "bench_api.h"

#include <libexif/exif-data.h>
#include <libexif/exif-loader.h>

#ifndef BENCH_LIBEXIF_VERSION
#define BENCH_LIBEXIF_VERSION "?"
#endif

static volatile size_t g_sink;

static const struct {
    ExifIfd     ifd;
    ExifTag     tag;
    const char* name;
} kTags[] = {
    { EXIF_IFD_EXIF, EXIF_TAG_DATE_TIME_ORIGINAL, "DateTimeOriginal" },
    { EXIF_IFD_EXIF, (ExifTag)0x9011, "OffsetTimeOriginal" },
    { EXIF_IFD_0, EXIF_TAG_ORIENTATION, "Orientation" },
    { EXIF_IFD_EXIF, EXIF_TAG_PIXEL_X_DIMENSION, "PixelXDimension" },
    { EXIF_IFD_EXIF, EXIF_TAG_PIXEL_Y_DIMENSION, "PixelYDimension" },
    { EXIF_IFD_1, EXIF_TAG_JPEG_INTERCHANGE_FORMAT, "ThumbnailOffset" },
    { EXIF_IFD_1, EXIF_TAG_JPEG_INTERCHANGE_FORMAT_LENGTH, "ThumbnailLength" },
};

static int read_one(void* ctx, const char* path, FILE* dump)
{
    ExifLoader*          loader = exif_loader_new();
    const unsigned char* buf = NULL;
    unsigned int         size = 0;
    ExifData*            d;
    size_t               sum = 0, i;
    char                 value[1024];

    (void)ctx;
    if (!loader)
        return 1;
    exif_loader_write_file(loader, path);
    exif_loader_get_buf(loader, &buf, &size);
    if (!buf || !size) {
        exif_loader_unref(loader);
        return 0;   /* no EXIF in the file: read, nothing found */
    }
    d = exif_data_new();
    if (!d) {
        exif_loader_unref(loader);
        return 1;
    }
    exif_data_unset_option(d, EXIF_DATA_OPTION_FOLLOW_SPECIFICATION);
    exif_data_load_data(d, buf, size);
    for (i = 0; i < sizeof kTags / sizeof kTags[0]; ++i) {
        ExifEntry* e = exif_content_get_entry(d->ifd[kTags[i].ifd], kTags[i].tag);
        if (!e)
            continue;
        if (kTags[i].tag == EXIF_TAG_ORIENTATION && e->format == EXIF_FORMAT_SHORT && e->size >= 2)
            /* the number, as exiflite's -n value: libexif's text differs */
            snprintf(value, sizeof value, "%u",
                     (unsigned)exif_get_short(e->data, exif_data_get_byte_order(d)));
        else
            exif_entry_get_value(e, value, sizeof value);
        sum += strlen(value);
        if (dump)
            bench_dump(dump, path, kTags[i].name, value, strlen(value));
    }
    exif_data_unref(d);
    exif_loader_unref(loader);
    g_sink += sum;
    return 0;
}

int main(int argc, char** argv)
{
    bench_ops ops;
    ops.tool = "libexif";
    ops.version = BENCH_LIBEXIF_VERSION;
    ops.ctx = NULL;
    ops.read = read_one;
    return bench_main(argc, argv, &ops);
}
