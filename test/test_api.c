/* Unit tests of the C API on JPEG files built in memory.
 *
 *   exiflite_test            the built-in cases
 *   exiflite_test DIR        additionally reads every .jpg in DIR through
 *                            exiflite_read_file and checks that each call
 *                            returns a final state (robustness only; the
 *                            values are checked against ExifTool by the
 *                            golden tests)
 */
#include "exiflite.h"

#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_failures = 0;

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++g_failures;                                                      \
        }                                                                      \
    } while (0)

/* ---------------------------------------------------------------------------
 * A growing byte buffer and a small JPEG writer
 */

typedef struct buf {
    unsigned char* p;
    size_t         len, cap;
} buf;

static void put(buf* b, const void* s, size_t n)
{
    if (b->len + n > b->cap) {
        b->cap = (b->len + n) * 2;
        b->p = (unsigned char*)realloc(b->p, b->cap);
        if (!b->p) {
            fprintf(stderr, "out of memory\n");
            exit(2);
        }
    }
    memcpy(b->p + b->len, s, n);
    b->len += n;
}
static void put8(buf* b, unsigned v) { unsigned char c = (unsigned char)v; put(b, &c, 1); }
static void put16be(buf* b, unsigned v) { put8(b, v >> 8); put8(b, v); }
static void put16le(buf* b, unsigned v) { put8(b, v); put8(b, v >> 8); }
static void put32le(buf* b, unsigned long v)
{
    put8(b, (unsigned)v); put8(b, (unsigned)(v >> 8));
    put8(b, (unsigned)(v >> 16)); put8(b, (unsigned)(v >> 24));
}
static void putstr(buf* b, const char* s) { put(b, s, strlen(s)); }

static void ifd_entry(buf* b, unsigned tag, unsigned type, unsigned long cnt, unsigned long val)
{
    put16le(b, tag);
    put16le(b, type);
    put32le(b, cnt);
    if (type == 3 && cnt == 1) {
        put16le(b, (unsigned)val);
        put16le(b, 0);
    } else {
        put32le(b, val);
    }
}

/* The TIFF block of an Exif segment: IFD0 (Orientation, ExifOffset),
 * ExifIFD (DateTimeOriginal, OffsetTimeOriginal), IFD1 (a tiny JPEG
 * thumbnail). Layout (offsets from the TIFF header):
 *   8    IFD0, 2 entries          (8 + 2 + 24 + 4 = 38)
 *   38   ExifIFD, 2 entries       (38 + 2 + 24 + 4 = 68)
 *   68   IFD1, 3 entries          (68 + 2 + 36 + 4 = 110)
 *   110  DateTimeOriginal, 20 bytes
 *   130  OffsetTimeOriginal, 7 bytes, 1 pad
 *   138  thumbnail, 8 bytes */
static void exif_block(buf* b, unsigned orientation)
{
    static const unsigned char thumb[8] = { 0xFF, 0xD8, 0xFF, 0xDB, 0, 0, 0xFF, 0xD9 };
    putstr(b, "II");
    put16le(b, 42);
    put32le(b, 8);
    /* IFD0 */
    put16le(b, 2);
    ifd_entry(b, 0x0112, 3, 1, orientation);
    ifd_entry(b, 0x8769, 4, 1, 38);
    put32le(b, 68);                                    /* -> IFD1 */
    /* ExifIFD */
    put16le(b, 2);
    ifd_entry(b, 0x9003, 2, 20, 110);
    ifd_entry(b, 0x9011, 2, 7, 130);
    put32le(b, 0);
    /* IFD1 */
    put16le(b, 3);
    ifd_entry(b, 0x0103, 3, 1, 6);
    ifd_entry(b, 0x0201, 4, 1, 138);
    ifd_entry(b, 0x0202, 4, 1, sizeof thumb);
    put32le(b, 0);
    put(b, "2025:05:03 14:22:07", 20);
    put(b, "+01:00", 7);
    put8(b, 0);
    put(b, thumb, sizeof thumb);
}

static void segment(buf* b, unsigned marker, const buf* payload)
{
    put8(b, 0xFF);
    put8(b, marker);
    put16be(b, (unsigned)payload->len + 2);
    put(b, payload->p, payload->len);
}

typedef struct jpeg_opts {
    int      exif;
    unsigned orientation;
    int      xmp;
    size_t   padding;      /* bytes of unknown APP4 blocks before the SOF */
    int      truncate_at;  /* > 0: cut the file there */
} jpeg_opts;

static const char kXmp[] =
    "<?xpacket begin='\xef\xbb\xbf' id='W5M0MpCehiHzreSzNTczkc9d'?>\n"
    "<x:xmpmeta xmlns:x='adobe:ns:meta/'>\n"
    " <rdf:RDF xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>\n"
    "  <rdf:Description rdf:about='' xmlns:dc='http://purl.org/dc/elements/1.1/'>\n"
    "   <dc:subject>\n"
    "    <rdf:Bag>\n"
    "     <rdf:li>Strand</rdf:li>\n"
    "     <rdf:li>Familie &amp; Freunde</rdf:li>\n"
    "    </rdf:Bag>\n"
    "   </dc:subject>\n"
    "  </rdf:Description>\n"
    " </rdf:RDF>\n"
    "</x:xmpmeta>\n"
    "<?xpacket end='w'?>";

static buf make_jpeg(const jpeg_opts* o)
{
    buf j = { 0, 0, 0 }, s;
    put8(&j, 0xFF);
    put8(&j, 0xD8);
    if (o->exif) {
        memset(&s, 0, sizeof s);
        put(&s, "Exif\0\0", 6);
        exif_block(&s, o->orientation);
        segment(&j, 0xE1, &s);
        free(s.p);
    }
    if (o->xmp) {
        memset(&s, 0, sizeof s);
        put(&s, "http://ns.adobe.com/xap/1.0/\0", 29);
        putstr(&s, kXmp);
        segment(&j, 0xE1, &s);
        free(s.p);
    }
    {
        size_t left = o->padding;
        while (left > 0) {
            size_t n = left > 60000 ? 60000 : left, i;
            memset(&s, 0, sizeof s);
            putstr(&s, "VEND");
            for (i = 4; i < n; ++i)
                put8(&s, (unsigned)(i & 0x7F));
            segment(&j, 0xE4, &s);
            free(s.p);
            left -= n;
        }
    }
    /* SOF0: 8 bit, 3000 x 4000 (height x width), 3 components */
    memset(&s, 0, sizeof s);
    put8(&s, 8);
    put16be(&s, 3000);
    put16be(&s, 4000);
    put8(&s, 3);
    put8(&s, 1); put8(&s, 0x22); put8(&s, 0);
    put8(&s, 2); put8(&s, 0x11); put8(&s, 1);
    put8(&s, 3); put8(&s, 0x11); put8(&s, 1);
    segment(&j, 0xC0, &s);
    free(s.p);
    /* SOS and a bit of entropy-coded data */
    memset(&s, 0, sizeof s);
    put8(&s, 3);
    put8(&s, 1); put8(&s, 0);
    put8(&s, 2); put8(&s, 0x11);
    put8(&s, 3); put8(&s, 0x11);
    put8(&s, 0); put8(&s, 63); put8(&s, 0);
    segment(&j, 0xDA, &s);
    free(s.p);
    putstr(&j, "\x12\x34\x56\x78");
    put8(&j, 0xFF);
    put8(&j, 0xD9);
    if (o->truncate_at > 0 && (size_t)o->truncate_at < j.len)
        j.len = (size_t)o->truncate_at;
    return j;
}

/* ---------------------------------------------------------------------------
 * Helpers
 */

static const exiflite_tag* slot(const exiflite_info* r, int i)
{
    return i < r->ntags ? &r->tags[i] : NULL;
}

static int value_is(const exiflite_tag* t, size_t k, const char* s)
{
    return t && k < t->count && t->value[k].len == strlen(s) && memcmp(t->value[k].s, s, strlen(s)) == 0;
}

static int num_is(const exiflite_tag* t, size_t k, const char* s)
{
    return t && k < t->count && t->num[k].len == strlen(s) && memcmp(t->num[k].s, s, strlen(s)) == 0;
}

/* Reads `data` with the begin/feed loop, in pieces of at most `piece`
 * bytes per feed, with or without telling the size. */
static int read_pieces(exiflite* h, const unsigned char* data, size_t len, size_t piece,
                       int tell_size)
{
    exiflite_need need;
    int           rc = exiflite_begin(h, tell_size ? (int64_t)len : EXIFLITE_SIZE_UNKNOWN, &need);
    while (rc == EXIFLITE_NEED) {
        size_t avail = need.offset < (int64_t)len ? len - (size_t)need.offset : 0;
        size_t n = need.len < avail ? need.len : avail;
        if (n > piece)
            n = piece;
        memcpy(need.buf, data + need.offset, n);
        rc = exiflite_feed(h, n, &need);
    }
    return rc;
}

/* ---------------------------------------------------------------------------
 * Cases
 */

enum { S_DATE, S_OFFSET, S_SUBJECT, S_KEYWORDS, S_ORIENT, S_WIDTH, S_HEIGHT, S_TOFF, S_TLEN, S_COUNT };
static const exiflite_tagid kTags[S_COUNT] = {
    EXIFLITE_DateTimeOriginal, EXIFLITE_OffsetTimeOriginal, EXIFLITE_XMP_Subject,
    EXIFLITE_IPTC_Keywords, EXIFLITE_Orientation, EXIFLITE_ImageWidth, EXIFLITE_ImageHeight,
    EXIFLITE_ThumbnailOffset, EXIFLITE_ThumbnailLength,
};

static void check_full_result(const exiflite_info* r, int with_xmp)
{
    CHECK(r->state == EXIFLITE_COMPLETE);
    CHECK(r->format && strcmp(r->format, "JPEG") == 0);
    CHECK(r->ntags == S_COUNT);
    CHECK(value_is(slot(r, S_DATE), 0, "2025:05:03 14:22:07"));
    CHECK(strcmp(slot(r, S_DATE)->group[0], "EXIF") == 0);
    CHECK(strcmp(slot(r, S_DATE)->group[1], "ExifIFD") == 0);
    CHECK(value_is(slot(r, S_OFFSET), 0, "+01:00"));
    CHECK(value_is(slot(r, S_ORIENT), 0, "Rotate 90 CW"));
    CHECK(num_is(slot(r, S_ORIENT), 0, "6"));
    CHECK(value_is(slot(r, S_WIDTH), 0, "4000"));
    CHECK(value_is(slot(r, S_HEIGHT), 0, "3000"));
    CHECK(value_is(slot(r, S_TOFF), 0, "150"));       /* 2 + 4 + 6 + 138 */
    CHECK(value_is(slot(r, S_TLEN), 0, "8"));
    CHECK(slot(r, S_KEYWORDS)->count == 0 && slot(r, S_KEYWORDS)->exact);
    if (with_xmp) {
        const exiflite_tag* s = slot(r, S_SUBJECT);
        CHECK(s->count == 2 && s->is_list);
        CHECK(value_is(s, 0, "Strand"));
        CHECK(value_is(s, 1, "Familie & Freunde"));
        CHECK(strcmp(s->group[1], "XMP-dc") == 0);
    } else {
        CHECK(slot(r, S_SUBJECT)->count == 0 && slot(r, S_SUBJECT)->exact);
    }
}

static void test_complete(void)
{
    jpeg_opts o = { 1, 6, 1, 0, 0 };
    buf       j = make_jpeg(&o);
    exiflite* h = exiflite_new(S_COUNT, kTags, 0);
    int       rc;

    CHECK(h != NULL);
    rc = exiflite_read_mem(h, j.p, j.len);
    CHECK(rc == EXIFLITE_COMPLETE);
    check_full_result(exiflite_result(h), 1);

    /* the same bytes fed in tiny pieces, with and without the size */
    rc = read_pieces(h, j.p, j.len, 7, 1);
    CHECK(rc == EXIFLITE_COMPLETE);
    check_full_result(exiflite_result(h), 1);
    rc = read_pieces(h, j.p, j.len, 7, 0);
    CHECK(rc == EXIFLITE_COMPLETE);
    check_full_result(exiflite_result(h), 1);

    /* reuse for a file without XMP */
    free(j.p);
    o.xmp = 0;
    j = make_jpeg(&o);
    rc = exiflite_read_mem(h, j.p, j.len);
    CHECK(rc == EXIFLITE_COMPLETE);
    check_full_result(exiflite_result(h), 0);

    exiflite_free(h);
    free(j.p);
}

static void test_needs(void)
{
    /* 200 KB of vendor blocks before the SOF: several needs, read
     * sequentially (each need continues the held bytes) */
    jpeg_opts            o = { 1, 1, 0, 200000, 0 };
    buf                  j = make_jpeg(&o);
    exiflite*            h = exiflite_new(S_COUNT, kTags, 0);
    exiflite_need        need;
    int64_t              end = 0;
    int                  rc, sequential = 1;
    const exiflite_diag* d;

    rc = exiflite_begin(h, (int64_t)j.len, &need);
    while (rc == EXIFLITE_NEED) {
        if (need.offset != end)
            sequential = 0;
        memcpy(need.buf, j.p + need.offset, need.len);
        end = need.offset + (int64_t)need.len;
        rc = exiflite_feed(h, need.len, &need);
    }
    CHECK(rc == EXIFLITE_COMPLETE);
    CHECK(sequential);
    d = exiflite_diag_info(h);
    CHECK(d->needs >= 2);
    CHECK(d->frame_offset > 200000);
    CHECK(value_is(slot(exiflite_result(h), S_ORIENT), 0, "Horizontal (normal)"));
    CHECK(value_is(slot(exiflite_result(h), S_WIDTH), 0, "4000"));
    exiflite_free(h);
    free(j.p);
}

static void test_truncated(void)
{
    jpeg_opts o = { 1, 6, 1, 0, 60 };   /* cut inside the Exif segment */
    buf       j = make_jpeg(&o);
    exiflite* h = exiflite_new(S_COUNT, kTags, 0);
    int       rc = exiflite_read_mem(h, j.p, j.len);
    CHECK(rc == EXIFLITE_INCOMPLETE);
    CHECK(exiflite_result(h)->reason != NULL);
    /* with an unknown size the end comes as a feed of 0 bytes */
    rc = read_pieces(h, j.p, j.len, 1u << 20, 0);
    CHECK(rc == EXIFLITE_INCOMPLETE);
    exiflite_free(h);
    free(j.p);
}

static void test_unsupported(void)
{
    static const unsigned char  png[16] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
    static const exiflite_tagid req[2] = { EXIFLITE_Orientation, EXIFLITE_ImageWidth };
    jpeg_opts                   o = { 1, 3, 0, 0, 0 };
    buf                         j = make_jpeg(&o);
    exiflite*                   h = exiflite_new(2, req, 0);
    const exiflite_info*        r;

    CHECK(exiflite_read_mem(h, png, sizeof png) == EXIFLITE_UNSUPPORTED);
    CHECK(exiflite_read_mem(h, j.p, j.len) == EXIFLITE_COMPLETE);
    r = exiflite_result(h);
    CHECK(value_is(slot(r, 0), 0, "Rotate 180") && slot(r, 0)->exact);
    CHECK(strcmp(slot(r, 0)->group[1], "IFD0") == 0);
    CHECK(value_is(slot(r, 1), 0, "4000") && strcmp(slot(r, 1)->group[0], "File") == 0);
    CHECK(exiflite_read_mem(h, NULL, 0) == EXIFLITE_UNSUPPORTED);
    exiflite_free(h);
    free(j.p);
}

static void test_tag_strings(void)
{
    int i;
    CHECK(strcmp(exiflite_tag_string(EXIFLITE_DateTimeOriginal), "DateTimeOriginal") == 0);
    CHECK(strcmp(exiflite_tag_string(EXIFLITE_XMP_Subject), "XMP:Subject") == 0);
    CHECK(strcmp(exiflite_tag_string(EXIFLITE_IPTC_Keywords), "IPTC:Keywords") == 0);
    CHECK(exiflite_tag_string(EXIFLITE_TAGID_COUNT) == NULL);
    CHECK(exiflite_tag_string((exiflite_tagid)-1) == NULL);
    /* every id has its text, and the slot's name is the text's tag name */
    for (i = 0; i < (int)EXIFLITE_TAGID_COUNT; ++i) {
        exiflite_tagid       t = (exiflite_tagid)i;
        exiflite*            h = exiflite_new(1, &t, 0);
        const char*          text = exiflite_tag_string(t);
        const char*          colon = text ? strchr(text, ':') : NULL;
        const exiflite_info* r;
        CHECK(h != NULL && text != NULL);
        if (!h || !text)
            continue;
        exiflite_read_mem(h, NULL, 0);
        r = exiflite_result(h);
        CHECK(r->ntags == 1 && strcmp(r->tags[0].name, colon ? colon + 1 : text) == 0);
        exiflite_free(h);
    }
}

static void test_xmp_packet(void)
{
    static const exiflite_tagid req[2] = { EXIFLITE_XMP_Subject, EXIFLITE_Orientation };
    exiflite*                   h = exiflite_new(2, req, 0);
    const exiflite_info*     r;

    CHECK(exiflite_read_mem(h, kXmp, strlen(kXmp)) == EXIFLITE_INCOMPLETE);
    r = exiflite_result(h);
    CHECK(r->format && strcmp(r->format, "XMP") == 0);
    CHECK(slot(r, 0)->count == 2 && slot(r, 0)->exact);
    CHECK(value_is(slot(r, 0), 1, "Familie & Freunde"));
    CHECK(!slot(r, 1)->exact);
    exiflite_free(h);
}

static void test_all_and_binary(void)
{
    jpeg_opts            o = { 1, 6, 1, 0, 0 };
    buf                  j = make_jpeg(&o);
    exiflite*            h = exiflite_new(0, NULL, EXIFLITE_BINARY);
    const exiflite_info* r;
    int                  i, found_thumb = 0;

    exiflite_read_mem(h, j.p, j.len);
    r = exiflite_result(h);
    CHECK(r->ntags >= 9);
    for (i = 0; i < r->ntags; ++i)
        if (strcmp(r->tags[i].name, "ThumbnailImage") == 0) {
            found_thumb = 1;
            CHECK(r->tags[i].binary && r->tags[i].value[0].len == 8);
            CHECK((unsigned char)r->tags[i].value[0].s[0] == 0xFF);
        }
    CHECK(found_thumb);
    exiflite_free(h);
    free(j.p);
}

static void test_args(void)
{
    static const exiflite_tagid bad[1] = { EXIFLITE_TAGID_COUNT };
    exiflite_need            need;
    exiflite*                h;
    CHECK(exiflite_new(-1, NULL, 0) == NULL);
    CHECK(exiflite_new(1, bad, 0) == NULL);
    h = exiflite_new(0, NULL, 0);
    CHECK(exiflite_feed(h, 0, &need) == EXIFLITE_E_ARG);     /* no begin */
    CHECK(exiflite_begin(h, 100, &need) == EXIFLITE_NEED);
    CHECK(need.offset == 0 && need.len == 100);
    CHECK(exiflite_feed(h, 101, &need) == EXIFLITE_E_ARG);   /* more than asked */
    CHECK(exiflite_read_file(h, "/nonexistent/exiflite-test.jpg") == EXIFLITE_E_IO);
    CHECK(exiflite_result(h)->state == EXIFLITE_UNSUPPORTED);
    CHECK(exiflite_version_number() == EXIFLITE_VERSION_NUMBER);
    exiflite_free(h);
    exiflite_free(NULL);
}

/* ---------------------------------------------------------------------------
 * Robustness over a directory of real files
 */

#if defined(_WIN32)
static int scan_dir(const char* dir) { (void)dir; return 0; }
#else
#  include <dirent.h>
static int scan_dir(const char* dir)
{
    DIR*           d = opendir(dir);
    struct dirent* e;
    exiflite*      h = exiflite_new(S_COUNT, kTags, 0);
    int            n = 0, complete = 0;
    if (!d) {
        fprintf(stderr, "cannot open %s\n", dir);
        return 1;
    }
    while ((e = readdir(d)) != NULL) {
        char   path[4096];
        size_t l = strlen(e->d_name);
        int    rc;
        if (l < 4 || strcmp(e->d_name + l - 4, ".jpg") != 0)
            continue;
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        rc = exiflite_read_file(h, path);
        CHECK(rc == EXIFLITE_COMPLETE || rc == EXIFLITE_INCOMPLETE || rc == EXIFLITE_UNSUPPORTED);
        ++n;
        complete += rc == EXIFLITE_COMPLETE;
    }
    closedir(d);
    exiflite_free(h);
    printf("%d JPEG files, %d complete\n", n, complete);
    return 0;
}
#endif

int main(int argc, char** argv)
{
    /* the host's locale, as a program embedding exiflite would set it;
     * `make test-locales` runs this under C and a German locale */
    setlocale(LC_ALL, "");
    test_complete();
    test_needs();
    test_truncated();
    test_unsupported();
    test_tag_strings();
    test_xmp_packet();
    test_all_and_binary();
    test_args();
    if (argc > 1 && scan_dir(argv[1]))
        return 1;
    if (g_failures) {
        fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    printf("all checks passed\n");
    return 0;
}
