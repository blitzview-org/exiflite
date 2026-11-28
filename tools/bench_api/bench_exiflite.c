/* tools/bench_api/bench_exiflite.c -- the in-process benchmark of exiflite:
 * one handle for the tags, exiflite_read_file per file (bench_api.h). */
#define _POSIX_C_SOURCE 199309L
#include "bench_api.h"

#include <exiflite.h>

static const exiflite_tagid kTags[] = {
    EXIFLITE_DateTimeOriginal, EXIFLITE_OffsetTimeOriginal, EXIFLITE_XMP_Subject,
    EXIFLITE_IPTC_Keywords, EXIFLITE_Orientation, EXIFLITE_ImageWidth, EXIFLITE_ImageHeight,
    EXIFLITE_ThumbnailOffset, EXIFLITE_ThumbnailLength,
};

static volatile size_t g_sink;

static int read_one(void* ctx, const char* path, FILE* dump)
{
    exiflite*            h = (exiflite*)ctx;
    int                  rc = exiflite_read_file(h, path);
    const exiflite_info* r = exiflite_result(h);
    int                  t;
    size_t               k, sum = 0;

    if (rc < 0)
        return 1;
    for (t = 0; t < r->ntags; ++t) {
        const exiflite_tag* tg = &r->tags[t];
        for (k = 0; k < tg->count; ++k)
            sum += tg->value[k].len;
        if (dump && tg->count) {
            char   buf[4096];
            size_t len = 0;
            for (k = 0; k < tg->count && len + tg->value[k].len + 2 < sizeof buf; ++k) {
                if (k) { memcpy(buf + len, ", ", 2); len += 2; }
                memcpy(buf + len, tg->value[k].s, tg->value[k].len);
                len += tg->value[k].len;
            }
            bench_dump(dump, path, tg->name, buf, len);
        }
    }
    g_sink += sum;
    return 0;
}

int main(int argc, char** argv)
{
    bench_ops ops;
    ops.tool = "exiflite";
    ops.version = exiflite_version();
    ops.ctx = exiflite_new((int)(sizeof kTags / sizeof kTags[0]), kTags, 0);
    ops.read = read_one;
    if (!ops.ctx)
        return 1;
    return bench_main(argc, argv, &ops);
}
