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
static void put32be(buf* b, unsigned long v) { put16be(b, (unsigned)(v >> 16)); put16be(b, (unsigned)v); }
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
    const char* xmp_packet; /* the XMP packet (NULL: kXmp) */
    const buf*  tiff;       /* the TIFF block of the Exif segment (NULL: exif_block) */
    const buf*  segments;   /* raw segments right after the SOI (NULL: none) */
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
    if (o->segments)
        put(&j, o->segments->p, o->segments->len);
    if (o->exif) {
        memset(&s, 0, sizeof s);
        put(&s, "Exif\0\0", 6);
        if (o->tiff)
            put(&s, o->tiff->p, o->tiff->len);
        else
            exif_block(&s, o->orientation);
        segment(&j, 0xE1, &s);
        free(s.p);
    }
    if (o->xmp) {
        memset(&s, 0, sizeof s);
        put(&s, "http://ns.adobe.com/xap/1.0/\0", 29);
        putstr(&s, o->xmp_packet ? o->xmp_packet : kXmp);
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
    jpeg_opts o = { 1, 6, 1, 0, 0, NULL, NULL, NULL };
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
    jpeg_opts            o = { 1, 1, 0, 200000, 0, NULL, NULL, NULL };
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
    jpeg_opts o = { 1, 6, 1, 0, 60, NULL, NULL, NULL };   /* cut inside the Exif segment */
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
    jpeg_opts                   o = { 1, 3, 0, 0, 0, NULL, NULL, NULL };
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

/* The date tags of a JPEG: certainly absent where nothing can hold them,
 * xmp:CreateDate read when EXIF has no CreateDate, a property ExifTool may
 * name CreateDate otherwise doubted. */
static void test_dates(void)
{
    static const exiflite_tagid req[5] = { EXIFLITE_DateTimeOriginal, EXIFLITE_CreateDate,
                                           EXIFLITE_MediaCreateDate, EXIFLITE_CreationDate,
                                           EXIFLITE_OffsetTimeOriginal };
    static const char xmp_create[] =
        "<x:xmpmeta xmlns:x='adobe:ns:meta/'><rdf:RDF"
        " xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
        "<rdf:Description rdf:about='' xmlns:xmp='http://ns.adobe.com/xap/1.0/'"
        " xmp:CreateDate='2024-06-01T10:20:30+02:00'/></rdf:RDF></x:xmpmeta>";
    static const char xmp_other[] =
        "<x:xmpmeta xmlns:x='adobe:ns:meta/'><rdf:RDF"
        " xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
        "<rdf:Description rdf:about='' xmlns:foo='http://example.com/foo/'>"
        "<foo:Create rdf:parseType='Resource'><foo:Date>2024</foo:Date></foo:Create>"
        "</rdf:Description></rdf:RDF></x:xmpmeta>";
    static const char xmp_dcterms[] =
        "<x:xmpmeta xmlns:x='adobe:ns:meta/'><rdf:RDF"
        " xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
        "<rdf:Description rdf:about='' xmlns:dcterms='http://purl.org/dc/terms/'"
        " dcterms:created='2001-02-03T04:05:06'/></rdf:RDF></x:xmpmeta>";
    jpeg_opts            o;
    buf                  j;
    exiflite*            h = exiflite_new(5, req, 0);
    const exiflite_info* r;
    int                  i;

    /* no EXIF, XMP or IPTC: all certainly absent */
    memset(&o, 0, sizeof o);
    o.orientation = 1;
    j = make_jpeg(&o);
    CHECK(exiflite_read_mem(h, j.p, j.len) == EXIFLITE_COMPLETE);
    r = exiflite_result(h);
    for (i = 0; i < 5; ++i)
        CHECK(slot(r, i)->count == 0 && slot(r, i)->exact);
    free(j.p);

    /* EXIF with a DateTimeOriginal, XMP with dc:subject only */
    o.exif = o.xmp = 1;
    j = make_jpeg(&o);
    CHECK(exiflite_read_mem(h, j.p, j.len) == EXIFLITE_COMPLETE);
    r = exiflite_result(h);
    CHECK(value_is(slot(r, 0), 0, "2025:05:03 14:22:07"));
    for (i = 1; i < 4; ++i)
        CHECK(slot(r, i)->count == 0 && slot(r, i)->exact);
    free(j.p);

    /* the plain xmp:CreateDate, converted as ExifTool does */
    o.exif = 0;
    o.xmp_packet = xmp_create;
    j = make_jpeg(&o);
    CHECK(exiflite_read_mem(h, j.p, j.len) == EXIFLITE_COMPLETE);
    r = exiflite_result(h);
    CHECK(value_is(slot(r, 1), 0, "2024:06:01 10:20:30+02:00") && slot(r, 1)->exact);
    CHECK(strcmp(slot(r, 1)->group[1], "XMP-xmp") == 0);
    free(j.p);

    /* a structure ExifTool names CreateDate (Create/Date): doubted */
    o.xmp_packet = xmp_other;
    j = make_jpeg(&o);
    CHECK(exiflite_read_mem(h, j.p, j.len) == EXIFLITE_INCOMPLETE);
    r = exiflite_result(h);
    CHECK(!slot(r, 1)->exact && slot(r, 0)->exact && slot(r, 2)->exact);
    free(j.p);

    /* dcterms:created, which ExifTool names CreateDate: doubted */
    o.xmp_packet = xmp_dcterms;
    j = make_jpeg(&o);
    CHECK(exiflite_read_mem(h, j.p, j.len) == EXIFLITE_INCOMPLETE);
    r = exiflite_result(h);
    CHECK(!slot(r, 1)->exact && slot(r, 0)->exact && slot(r, 2)->exact);
    free(j.p);
    exiflite_free(h);
}

/* An empty QuickTime movie with one metadata key and its UTF-8 value. */
static size_t atom_begin(buf* b, const char* type)
{
    size_t at = b->len;
    put32be(b, 0);
    put(b, type, 4);
    return at;
}

static void atom_end(buf* b, size_t at)
{
    size_t n = b->len - at;
    b->p[at] = (unsigned char)(n >> 24);
    b->p[at + 1] = (unsigned char)(n >> 16);
    b->p[at + 2] = (unsigned char)(n >> 8);
    b->p[at + 3] = (unsigned char)n;
}

static buf make_mov(const char* key, const char* value)
{
    buf    b = { 0, 0, 0 };
    size_t moov, meta, a, item;
    a = atom_begin(&b, "ftyp");
    put(&b, "qt  \0\0\0\0qt  ", 12);
    atom_end(&b, a);
    moov = atom_begin(&b, "moov");
    meta = atom_begin(&b, "meta");
    a = atom_begin(&b, "hdlr");
    put32be(&b, 0);
    put32be(&b, 0);
    putstr(&b, "mdta");
    put32be(&b, 0);
    put32be(&b, 0);
    put32be(&b, 0);
    put8(&b, 0);
    atom_end(&b, a);
    a = atom_begin(&b, "keys");
    put32be(&b, 0);
    put32be(&b, 1);
    item = atom_begin(&b, "mdta");
    putstr(&b, key);
    atom_end(&b, item);
    atom_end(&b, a);
    a = atom_begin(&b, "ilst");
    item = atom_begin(&b, "\0\0\0\1");
    {
        size_t data = atom_begin(&b, "data");
        put32be(&b, 1);
        put32be(&b, 0);
        putstr(&b, value);
        atom_end(&b, data);
    }
    atom_end(&b, item);
    atom_end(&b, a);
    atom_end(&b, meta);
    atom_end(&b, moov);
    return b;
}

/* QuickTime metadata keys: only the "com.apple.quicktime." domain is
 * dropped before a key is looked up. Expected values from ExifTool. */
static void test_quicktime_keys(void)
{
    static const exiflite_tagid req[3] = { EXIFLITE_CreationDate, EXIFLITE_AndroidTimeZone,
                                           EXIFLITE_GPSPosition };
    static const struct {
        const char* key;
        const char* value;
        int         tag;             /* index in req, -1: none */
        const char* expect;          /* NULL: doubted */
    } cases[] = {
        { "com.apple.quicktime.creationdate", "2026-12-01T10:11:12+0100", 0, "2026:12:01 10:11:12+01:00" },
        { "creationdate", "2026-12-01T10:11:12+0100", 0, "2026:12:01 10:11:12+01:00" },
        { "com.creationdate", "2026-12-01T10:11:12+0100", 0, NULL },
        { "com.creation_date", "2026-12-01T10:11:12+0100", 0, NULL },
        { "com.samsung.android.utc_offset", "+0100", 1, "+0100" },
        { "samsung.android.utc_offset", "+0100", -1, NULL },
        { "com.location.ISO6709", "+48.1000+011.5000/", -1, NULL },
        { "zyx\xA9", "+48.1000+011.5000/", 2, "48 deg 6' 0.00\" N, 11 deg 30' 0.00\" E" },
    };
    exiflite* h = exiflite_new(3, req, 0);
    size_t    i;
    int       t;
    for (i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        buf                  m = make_mov(cases[i].key, cases[i].value);
        const exiflite_info* r;
        int                  doubted = cases[i].tag >= 0 && !cases[i].expect;
        CHECK(exiflite_read_mem(h, m.p, m.len) == (doubted ? EXIFLITE_INCOMPLETE : EXIFLITE_COMPLETE));
        r = exiflite_result(h);
        for (t = 0; t < 3; ++t) {
            if (t != cases[i].tag)
                CHECK(slot(r, t)->count == 0 && slot(r, t)->exact);
            else if (doubted)
                CHECK(!slot(r, t)->exact);
            else
                CHECK(slot(r, t)->exact && value_is(slot(r, t), 0, cases[i].expect));
        }
        free(m.p);
    }
    exiflite_free(h);
}

/* A TIFF block with only a GPS IFD: GPSAltitudeRef in the given format
 * and value, GPSAltitude 64/1. Layout: 8 IFD0 (1 entry), 26 GPS IFD
 * (2 entries), 56 the rational. */
static buf gps_block(unsigned ref_type, unsigned long ref)
{
    buf b = { 0, 0, 0 };
    putstr(&b, "II");
    put16le(&b, 42);
    put32le(&b, 8);
    put16le(&b, 1);
    ifd_entry(&b, 0x8825, 4, 1, 26);
    put32le(&b, 0);
    put16le(&b, 2);
    ifd_entry(&b, 0x0005, ref_type, 1, ref);
    ifd_entry(&b, 0x0006, 5, 1, 56);
    put32le(&b, 0);
    put32le(&b, 64);
    put32le(&b, 1);
    return b;
}

static void test_gps_altitude_ref(void)
{
    static const exiflite_tagid req[1] = { EXIFLITE_GPSAltitude };
    /* format, value; the expected value and -n value (NULL: doubted) */
    static const struct {
        unsigned      type;
        unsigned long ref;
        const char*   value;
        const char*   num;
    } cases[] = {
        { 1, 0, "64 m Above Sea Level", "64" },
        { 3, 0, "64 m Above Sea Level", "64" },     /* int16u, as Samsung writes it */
        { 3, 1, "64 m Below Sea Level", "-64" },
        { 4, 4, "64 m Below Sea Level", "-64" },    /* Unknown (4): by the sign */
        { 8, 0xFFFF, "64 m Below Sea Level", "-64" }, /* int16s -1 */
        { 7, 0, NULL, NULL },                       /* undef: not understood */
    };
    exiflite*            h = exiflite_new(1, req, 0);
    const exiflite_info* r;
    size_t               i;

    for (i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        jpeg_opts o;
        buf       t = gps_block(cases[i].type, cases[i].ref), j;
        memset(&o, 0, sizeof o);
        o.exif = 1;
        o.tiff = &t;
        j = make_jpeg(&o);
        if (cases[i].value) {
            CHECK(exiflite_read_mem(h, j.p, j.len) == EXIFLITE_COMPLETE);
            r = exiflite_result(h);
            CHECK(value_is(slot(r, 0), 0, cases[i].value));
            CHECK(num_is(slot(r, 0), 0, cases[i].num));
            CHECK(strcmp(slot(r, 0)->group[0], "Composite") == 0);
        } else {
            CHECK(exiflite_read_mem(h, j.p, j.len) == EXIFLITE_INCOMPLETE);
            r = exiflite_result(h);
            CHECK(!slot(r, 0)->exact);
        }
        free(t.p);
        free(j.p);
    }
    exiflite_free(h);
}

/* An APP2 FPXR segment: the 7-byte header of the given type, then body. */
static void fpxr_segment(buf* b, unsigned type, const buf* body)
{
    buf s = { 0, 0, 0 };
    put(&s, "FPXR\0\0", 6);
    put8(&s, type);
    put(&s, body->p, body->len);
    segment(b, 0xE2, &s);
    free(s.p);
}

/* Two FPXR segments: a contents list with one stream of the given name
 * (ASCII, as UTF-16LE) and that stream: a little-endian property set
 * whose only property is a dictionary naming property 0x100 `dict`. */
static buf fpxr_segments(const char* name, const char* dict)
{
    buf      out = { 0, 0, 0 }, list = { 0, 0, 0 }, data = { 0, 0, 0 }, ps = { 0, 0, 0 };
    unsigned i, n = (unsigned)strlen(dict) + 1;
    /* the property set: header (48 bytes), section at 48 with one entry
     * whose value (at section offset 16) is the dictionary */
    put8(&ps, 0xFE);
    put8(&ps, 0xFF);
    for (i = 2; i < 44; ++i)
        put8(&ps, i == 24 ? 1 : 0);
    put32le(&ps, 48);
    put32le(&ps, 16 + 12 + n);   /* section size */
    put32le(&ps, 1);
    put32le(&ps, 0);             /* property 0: the dictionary */
    put32le(&ps, 16);
    put32le(&ps, 1);             /* one entry */
    put32le(&ps, 0x100);
    put32le(&ps, n);
    put(&ps, dict, n);
    /* the contents list */
    put16be(&list, 1);
    put16be(&list, (unsigned)(ps.len >> 16));
    put16be(&list, (unsigned)ps.len);
    put8(&list, 0);
    put16le(&list, '/');
    for (i = 0; name[i]; ++i)
        put16le(&list, (unsigned char)name[i]);
    put16le(&list, 0);
    fpxr_segment(&out, 1, &list);
    /* the stream data: index 0, offset 0 */
    put16be(&data, 0);
    put32le(&data, 0);
    put(&data, ps.p, ps.len);
    fpxr_segment(&out, 2, &data);
    free(list.p);
    free(data.p);
    free(ps.p);
    return out;
}

static void test_flashpix(void)
{
    static const exiflite_tagid req[2] = { EXIFLITE_DateTimeOriginal, EXIFLITE_CreateDate };
    /* stream name, dictionary name, whether the read is complete */
    static const struct {
        const char* name;
        const char* dict;
        int         complete;
    } cases[] = {
        { "\x05" "Extension List", "", 1 },           /* an empty name names no tag */
        { "\x05" "Extension List", "CreateDate", 0 }, /* FlashPix:CreateDate */
        { "\x05" "Audio Info", "my thing", 0 },       /* any name: doubted */
        { "\x05" "Image Info", "", 0 },               /* DateTimeOriginal, CreateDate */
        { "\x05" "Image Info 000000", "", 0 },
        { "Image Info", "CreateDate", 1 },            /* not a table name */
        { "\x05" "Screen Nail_0123456789abcdef", "CreateDate", 1 },
    };
    exiflite* h = exiflite_new(2, req, 0);
    size_t    i;

    for (i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        jpeg_opts o;
        buf       segs = fpxr_segments(cases[i].name, cases[i].dict), j;
        memset(&o, 0, sizeof o);
        o.exif = 1;
        o.orientation = 1;
        o.segments = &segs;
        j = make_jpeg(&o);
        CHECK(exiflite_read_mem(h, j.p, j.len)
              == (cases[i].complete ? EXIFLITE_COMPLETE : EXIFLITE_INCOMPLETE));
        free(segs.p);
        free(j.p);
    }
    exiflite_free(h);
}

/* An extended XMP segment: GUID, full size, offset, the chunk. */
static void ext_segment(buf* b, const char* guid, const char* pkt, size_t size, size_t off,
                        size_t len)
{
    buf s = { 0, 0, 0 };
    put(&s, "http://ns.adobe.com/xmp/extension/\0", 35);
    put(&s, guid, 32);
    put16be(&s, (unsigned)(size >> 16));
    put16be(&s, (unsigned)size);
    put16be(&s, (unsigned)(off >> 16));
    put16be(&s, (unsigned)off);
    put(&s, pkt + off, len);
    segment(b, 0xE1, &s);
    free(s.p);
}

static void test_extended_xmp(void)
{
    static const exiflite_tagid req[2] = { EXIFLITE_CreateDate, EXIFLITE_XMP_Subject };
    static const char guid[] = "0123456789ABCDEF0123456789ABCDEF";
    static const char other[] = "FEDCBA9876543210FEDCBA9876543210";
    static const char main_xmp[] =
        "<x:xmpmeta xmlns:x='adobe:ns:meta/'><rdf:RDF"
        " xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
        "<rdf:Description rdf:about='' xmlns:xmpNote='http://ns.adobe.com/xmp/note/'"
        " xmpNote:HasExtendedXMP='0123456789ABCDEF0123456789ABCDEF'/></rdf:RDF></x:xmpmeta>";
    static const char ext_xmp[] =
        "<x:xmpmeta xmlns:x='adobe:ns:meta/'><rdf:RDF"
        " xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
        "<rdf:Description rdf:about='' xmlns:xmp='http://ns.adobe.com/xap/1.0/'"
        " xmp:CreateDate='2001-02-03T04:05:06'/></rdf:RDF></x:xmpmeta>";
    /* the GUID of the chunks, whether both chunks are there; CreateDate exact */
    static const struct {
        const char* guid;
        int         whole;
        int         exact;
    } cases[] = {
        { guid, 1, 0 },    /* read by ExifTool: CreateDate from it */
        { other, 1, 1 },   /* another GUID: ignored */
        { guid, 0, 1 },    /* incomplete: ignored */
    };
    exiflite*            h = exiflite_new(2, req, 0);
    const exiflite_info* r;
    size_t               i, n = sizeof ext_xmp - 1;

    for (i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        jpeg_opts o;
        buf       segs = { 0, 0, 0 }, j;
        ext_segment(&segs, cases[i].guid, ext_xmp, n, 0, 100);
        if (cases[i].whole)
            ext_segment(&segs, cases[i].guid, ext_xmp, n, 100, n - 100);
        memset(&o, 0, sizeof o);
        o.xmp = 1;
        o.xmp_packet = main_xmp;
        o.segments = &segs;
        j = make_jpeg(&o);
        CHECK(exiflite_read_mem(h, j.p, j.len)
              == (cases[i].exact ? EXIFLITE_COMPLETE : EXIFLITE_INCOMPLETE));
        r = exiflite_result(h);
        CHECK(slot(r, 0)->exact == cases[i].exact);
        CHECK(slot(r, 1)->exact);
        free(segs.p);
        free(j.p);
    }
    exiflite_free(h);
}

/* EXIF's Orientation and XMP-tiff's have priority 0: the first found wins,
 * so an XMP segment before the Exif one decides it. */
static void test_orientation_order(void)
{
    static const exiflite_tagid req[1] = { EXIFLITE_Orientation };
    static const char pkt[] =
        "<x:xmpmeta xmlns:x='adobe:ns:meta/'><rdf:RDF"
        " xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
        "<rdf:Description rdf:about='' xmlns:tiff='http://ns.adobe.com/tiff/1.0/'"
        " tiff:Orientation='6'/></rdf:RDF></x:xmpmeta>";
    exiflite*            h = exiflite_new(1, req, 0);
    const exiflite_info* r;
    jpeg_opts            o;
    buf                  segs = { 0, 0, 0 }, xmp = { 0, 0, 0 }, j;

    /* after the Exif segment: EXIF's Orientation */
    memset(&o, 0, sizeof o);
    o.exif = o.xmp = 1;
    o.orientation = 1;
    o.xmp_packet = pkt;
    j = make_jpeg(&o);
    CHECK(exiflite_read_mem(h, j.p, j.len) == EXIFLITE_COMPLETE);
    r = exiflite_result(h);
    CHECK(value_is(slot(r, 0), 0, "Horizontal (normal)") && slot(r, 0)->exact);
    free(j.p);

    /* before it: XMP-tiff's, not decided here */
    put(&xmp, "http://ns.adobe.com/xap/1.0/\0", 29);
    putstr(&xmp, pkt);
    segment(&segs, 0xE1, &xmp);
    o.xmp = 0;
    o.segments = &segs;
    j = make_jpeg(&o);
    CHECK(exiflite_read_mem(h, j.p, j.len) == EXIFLITE_INCOMPLETE);
    r = exiflite_result(h);
    CHECK(!slot(r, 0)->exact);
    free(j.p);
    free(xmp.p);
    free(segs.p);
    exiflite_free(h);
}

/* Google HDR+ maker notes of version 2 in XMP: text that names tags after
 * its lines ("Summary:", "Time log:" -> SummaryText, TimeLogText;
 * "Orientation: 3" -> Orientation), encrypted and gzipped (zlib). */
static void test_hdrp(void)
{
    static const exiflite_tagid req[2] = { EXIFLITE_Orientation, EXIFLITE_DateTimeOriginal };
    static const char* const notes[2] = {
        "SERSUALvZDVtXnAeLOrjq8Tw1r4x0rZxUO5kouAYcRX9fq4nto7KETQIU8YrAwd8",
        "SERSUALvZDVtXnAeLOrjq8Tw1r4x0rZxUO6cROYZ6fZ9HdAJS9maIVrR4ScsTIVmJvkU",
    };
    exiflite*            h = exiflite_new(2, req, 0);
    const exiflite_info* r;
    int                  k;

    for (k = 0; k < 2; ++k) {
        char      pkt[512];
        jpeg_opts o;
        buf       j;
        snprintf(pkt, sizeof pkt,
                 "<x:xmpmeta xmlns:x='adobe:ns:meta/'><rdf:RDF"
                 " xmlns:rdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#'>"
                 "<rdf:Description rdf:about=''"
                 " xmlns:GCamera='http://ns.google.com/photos/1.0/camera/'"
                 " GCamera:hdrp_makernote='%s'/></rdf:RDF></x:xmpmeta>", notes[k]);
        memset(&o, 0, sizeof o);
        o.exif = o.xmp = 1;
        o.orientation = 1;
        o.xmp_packet = pkt;
        j = make_jpeg(&o);
        r = (exiflite_read_mem(h, j.p, j.len), exiflite_result(h));
        /* the dates stay decided: the text names none */
        CHECK(slot(r, 1)->exact);
        CHECK(slot(r, 0)->exact == (k == 0));
        free(j.p);
    }
    exiflite_free(h);
}

static void test_all_and_binary(void)
{
    jpeg_opts            o = { 1, 6, 1, 0, 0, NULL, NULL, NULL };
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
    exiflite*      h;
    int            n = 0, complete = 0;
    if (!d) {
        fprintf(stderr, "cannot open %s\n", dir);
        return 1;
    }
    h = exiflite_new(S_COUNT, kTags, 0);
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
    test_dates();
    test_quicktime_keys();
    test_gps_altitude_ref();
    test_flashpix();
    test_extended_xmp();
    test_orientation_order();
    test_hdrp();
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
