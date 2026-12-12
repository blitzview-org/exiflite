/*------------------------------------------------------------------------------
 * File:         tools/bench_api/bench_api.h
 *
 * Description:  The driver shared by the in-process benchmark programs
 *               (tools/bench_api.sh, doc/benchmark.md): each program reads
 *               the tags of a list of files with one library, the driver
 *               times it.
 *
 *                 PROG LISTFILE CASE SECONDS   time CASE: one warm-up round
 *                                              over the files, then rounds
 *                                              until SECONDS have passed (at
 *                                              least 5); prints one line
 *                                              tool, case, files, rounds,
 *                                              median and minimum seconds
 *                                              per file, version (TSV)
 *                 PROG -check LISTFILE         read every file once and
 *                                              print "file<TAB>tag<TAB>value"
 *                                              for each tag found (list
 *                                              items joined with ", ")
 *
 *               LISTFILE holds one path per line. A program fills a
 *               bench_ops and calls bench_main; its read function reads one
 *               file and, when dump is not NULL, prints the tags through
 *               bench_dump. Every library is asked for the same tags
 *               (BENCH_TAGS) and does what a caller would do with the
 *               answer: look at every value.
 *------------------------------------------------------------------------------
 */
#ifndef BENCH_API_H
#define BENCH_API_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The tags of the CLI benchmark, in exiftool's request form. */
static const char* const BENCH_TAGS[] = {
    "DateTimeOriginal", "OffsetTimeOriginal", "XMP:Subject", "IPTC:Keywords", "Orientation",
    "ImageWidth", "ImageHeight", "ThumbnailOffset", "ThumbnailLength",
};
#define BENCH_NTAGS ((int)(sizeof BENCH_TAGS / sizeof BENCH_TAGS[0]))

typedef struct bench_ops {
    const char* tool;       /* name in the report: exiflite, lexiftool, exiv2, libexif */
    const char* version;
    void*       ctx;
    /* reads one file; 0 on success */
    int (*read)(void* ctx, const char* path, FILE* dump);
} bench_ops;

/* One line of the -check output. */
static void bench_dump(FILE* dump, const char* path, const char* tag, const char* value, size_t len)
{
    const char* base = strrchr(path, '/');
    fprintf(dump, "%s\t%s\t", base ? base + 1 : path, tag);
    fwrite(value, 1, len, dump);
    fputc('\n', dump);
}

static double bench_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static int bench_cmp(const void* a, const void* b)
{
    double x = *(const double*)a, y = *(const double*)b;
    return x < y ? -1 : x > y;
}

static char** bench_list(const char* listfile, int* n)
{
    FILE*  f = fopen(listfile, "r");
    char   line[4096];
    char** files = NULL;
    int    cap = 0;
    *n = 0;
    if (!f) {
        perror(listfile);
        exit(1);
    }
    while (fgets(line, sizeof line, f)) {
        size_t len = strcspn(line, "\r\n");
        if (len == 0)
            continue;
        line[len] = 0;
        if (*n == cap) {
            cap = cap ? cap * 2 : 64;
            files = (char**)realloc(files, (size_t)cap * sizeof *files);
        }
        files[*n] = (char*)malloc(len + 1);
        memcpy(files[(*n)++], line, len + 1);
    }
    fclose(f);
    return files;
}

static int bench_main(int argc, char** argv, const bench_ops* ops)
{
    int     n, i, rounds = 0, cap = 0;
    char**  files;
    double* t = NULL;
    double  limit, start, total = 0;

    if (argc == 3 && strcmp(argv[1], "-check") == 0) {
        files = bench_list(argv[2], &n);
        for (i = 0; i < n; ++i)
            if (ops->read(ops->ctx, files[i], stdout) != 0)
                fprintf(stderr, "%s: cannot read %s\n", ops->tool, files[i]);
        return 0;
    }
    if (argc != 4) {
        fprintf(stderr, "usage: %s LISTFILE CASE SECONDS | -check LISTFILE\n", argv[0]);
        return 2;
    }
    files = bench_list(argv[1], &n);
    limit = atof(argv[3]);
    if (n == 0)
        return 1;
    for (i = 0; i < n; ++i)                         /* warm-up */
        if (ops->read(ops->ctx, files[i], NULL) != 0) {
            fprintf(stderr, "%s: cannot read %s\n", ops->tool, files[i]);
            return 1;
        }
    while (rounds < 5 || (total < limit && rounds < 100000)) {
        double r;
        start = bench_now();
        for (i = 0; i < n; ++i)
            ops->read(ops->ctx, files[i], NULL);
        r = bench_now() - start;
        if (rounds == cap) {
            cap = cap ? cap * 2 : 64;
            t = (double*)realloc(t, (size_t)cap * sizeof *t);
        }
        t[rounds++] = r;
        total += r;
    }
    qsort(t, (size_t)rounds, sizeof *t, bench_cmp);
    printf("%s\t%s\t%d\t%d\t%.9g\t%.9g\t%s\n", ops->tool, argv[2], n, rounds,
           (rounds % 2 ? t[rounds / 2] : (t[rounds / 2 - 1] + t[rounds / 2]) / 2) / n,
           t[0] / n, ops->version);
    return 0;
}

#endif
