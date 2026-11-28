/* tools/bench_api/bench_lexiftool.c -- the in-process benchmark of lexiftool:
 * one session (C API), FastScan 1 and Duplicates 0 as for `exiftool -fast`,
 * lexiftool_image_info with the tags per file (bench_api.h). */
#define _POSIX_C_SOURCE 199309L
#include "bench_api.h"

#include <lexiftool.h>

static volatile size_t g_sink;

static int read_one(void* ctx, const char* path, FILE* dump)
{
    lexiftool_session* s = (lexiftool_session*)ctx;
    lexiftool_info     info;
    size_t             i, sum = 0;

    if (lexiftool_image_info(s, path, BENCH_TAGS, BENCH_NTAGS, 0, &info) != LEXIFTOOL_OK)
        return 1;
    for (i = 0; i < info.count; ++i) {
        const lexiftool_tag* tg = &info.tags[i];
        sum += tg->value_len;
        if (dump && tg->copy_num == 0 && strcmp(tg->group[0], "ExifTool") != 0)
            bench_dump(dump, path, tg->name, tg->value, tg->value_len);
    }
    lexiftool_info_free(&info);
    g_sink += sum;
    return 0;
}

int main(int argc, char** argv)
{
    bench_ops          ops;
    lexiftool_session* s = lexiftool_open(NULL);
    int                rc;
    if (!s || lexiftool_state(s) != LEXIFTOOL_OK) {
        fprintf(stderr, "lexiftool: %s\n", s ? lexiftool_last_error(s) : "out of memory");
        return 1;
    }
    lexiftool_set_option(s, "FastScan", "1");
    lexiftool_set_option(s, "Duplicates", "0");
    ops.tool = "lexiftool";
    ops.version = lexiftool_version();
    ops.ctx = s;
    ops.read = read_one;
    rc = bench_main(argc, argv, &ops);
    lexiftool_close(s);
    return rc;
}
