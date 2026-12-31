/* exiflite -- the QuickTime family: MOV, MP4, M4V, M4A, 3GP (ISO base media
 * files), as ExifTool's QuickTime.pm reads them with -fast.
 *
 * The atoms are walked by their headers; only the small ones holding a
 * requested value are read whole, so the sample tables and the media data
 * are never loaded (a moov at the end of the file is one jump).
 *
 * Read here: CreateDate (mvhd), MediaCreateDate (mdhd of each track, the
 * last one wins), ImageWidth/ImageHeight (tkhd, the first non-zero),
 * Rotation (Composite, from the matrix of the one video track), the Keys
 * CreationDate and AndroidTimeZone, GPSCoordinates (udta/©xyz or the Keys
 * location) as the Composite GPS tags, and XMP:Subject. Everything else
 * that ExifTool could turn into one of exiflite's tags -- found by walking
 * ExifTool's tag tables (maker data with EXIF, track user data, metadata
 * sample descriptions, XMP, which takes priority in these files ...)
 * makes the tags concerned uncertain; an atom ExifTool reads into none of
 * them is skipped.
 */
#include "internal.h"

#include <string.h>

#define QT4(a, b, c, d) (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 8) | (uint32_t)(d))

#define QB(t)    (1ul << (t))
#define QT_GPS   (QB(EXL_T_GPSLATITUDE) | QB(EXL_T_GPSLONGITUDE) | QB(EXL_T_GPSALTITUDE) | QB(EXL_T_GPSPOSITION))
#define QT_ALL   (~0ul)
#define QT_KEYS  (QB(EXL_T_ANDROIDTIMEZONE) | QB(EXL_T_CREATIONDATE) | QB(EXL_T_DATETIMEORIGINAL) | QT_GPS)

#define QT_MAX_ATOMS 20000
#define QT_MAX_SMALL 65536          /* the atoms read whole */
#define QT_MAX_XMP   (16u << 20)

static const char qt_why_atom[] = "QuickTime atom ExifTool may read the tag from";

/* An atom: [start, end), payload from data. */
typedef struct qt_box {
    int64_t  start, data, end;
    uint32_t type;
} qt_box;

typedef struct qt_track {
    int      has_tkhd;
    int32_t  m0, m1;                /* first two matrix entries, 16.16 */
    uint32_t handler;
} qt_track;

typedef struct qt_walk {
    exl_ctx* c;
    int64_t  fsize;
    int      atoms;
    int      ntracks;
    int      video_tracks;
    qt_track video;                 /* the (one) video track */
    int      video_index;
    int      have_width, have_height;
    int      xmp_packets;
    int      gps_sources;
    char     gps[160];              /* GPSCoordinates text, when found */
    size_t   gps_len;
    int      keys_count;
    char     keys[64][64];          /* key names of the moov/meta keys */
    uint32_t keys_ns[64];
    int      nkeys;
} qt_walk;

static uint64_t qt_rd64(const uint8_t* p)
{
    return ((uint64_t)exl_rd32(p, 1) << 32) | exl_rd32(p + 4, 1);
}

static void qt_doubt(qt_walk* w, unsigned long mask, const char* why)
{
    int t;
    for (t = 0; t < EXL_T_COUNT; ++t)
        if (mask & QB(t))
            exl_doubt(w->c, t, why);
}

/* The atom header at off, inside [.., end) (end < 0: unknown). 1: read;
 * 0: bytes missing (recorded); -1: no atom here (the end, or a malformed
 * header, which ExifTool also stops at). */
static int qt_box_at(qt_walk* w, int64_t off, int64_t end, int top, qt_box* b)
{
    const uint8_t* p;
    uint64_t       size;

    if (end >= 0 && off + 8 > end)
        return -1;
    if (++w->atoms > QT_MAX_ATOMS) {
        exl_fail(w->c, "too many QuickTime atoms");
        return -1;
    }
    if (!(p = exl_bytes(w->c, off, 8)))
        return 0;
    size = exl_rd32(p, 1);
    b->type = exl_rd32(p + 4, 1);
    b->start = off;
    b->data = off + 8;
    if (size == 1) {
        if (!(p = exl_bytes(w->c, off + 8, 8)))
            return 0;
        size = qt_rd64(p);
        b->data = off + 16;
        if (size > ((uint64_t)1 << 62))
            return -1;
    } else if (size == 0) {
        /* to the end of the file (top level only) */
        if (!top || end < 0)
            return -1;
        size = (uint64_t)(end - off);
    }
    if (size < (uint64_t)(b->data - off))
        return -1;
    b->end = off + (int64_t)size;
    if (end >= 0 && b->end > end) {
        exl_fail(w->c, "truncated QuickTime atom");
        return -1;
    }
    return 1;
}

/* The payload of a small atom, or NULL (missing, or too big: the file
 * then fails). */
static const uint8_t* qt_payload(qt_walk* w, const qt_box* b, size_t max)
{
    int64_t n = b->end - b->data;
    if (n > (int64_t)max) {
        exl_fail(w->c, "QuickTime atom too big");
        return NULL;
    }
    return exl_bytes(w->c, b->data, (size_t)n);
}

/* ---------------------------------------------------------------------------
 * Values
 */

/* A QuickTime date (seconds since 1904, or since 1970 when smaller, as
 * ExifTool assumes) as ConvertUnixTime prints it in UTC: "YYYY:MM:DD
 * HH:MM:SS", "0000:00:00 00:00:00" for 0. Returns 0 for a year outside
 * 1..9999. */
static size_t qt_date(char* out, uint64_t v)
{
    static const uint64_t offset = (66ull * 365 + 17) * 24 * 3600;
    int64_t  days, sod, y, m, d, era, doe, yoe, doy, mp;
    char*    o = out;
    int      i;
    int64_t  f[6];
    if (v == 0) {
        memcpy(out, "0000:00:00 00:00:00", 20);
        return 19;
    }
    if (v >= offset)
        v -= offset;
    if (v > (uint64_t)253402300799ull)      /* 9999-12-31 23:59:59 */
        return 0;
    days = (int64_t)(v / 86400);
    sod = (int64_t)(v % 86400);
    /* civil from days (H. Hinnant) */
    days += 719468;
    era = days / 146097;
    doe = days - era * 146097;
    yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    y = yoe + era * 400;
    doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    mp = (5 * doy + 2) / 153;
    d = doy - (153 * mp + 2) / 5 + 1;
    m = mp < 10 ? mp + 3 : mp - 9;
    y += m <= 2;
    f[0] = y;
    f[1] = m;
    f[2] = d;
    f[3] = sod / 3600;
    f[4] = sod / 60 % 60;
    f[5] = sod % 60;
    for (i = 0; i < 6; ++i) {
        int64_t x = f[i];
        if (i == 0) {
            *o++ = (char)('0' + x / 1000);
            *o++ = (char)('0' + x / 100 % 10);
            *o++ = (char)('0' + x / 10 % 10);
            *o++ = (char)('0' + x % 10);
        } else {
            *o++ = i == 3 ? ' ' : ':';
            *o++ = (char)('0' + x / 10);
            *o++ = (char)('0' + x % 10);
        }
    }
    *o = 0;
    return (size_t)(o - out);
}

static int qt_emit_date(qt_walk* w, int t, const char* g1, uint64_t v)
{
    char   buf[24];
    size_t n = qt_date(buf, v);
    if (n == 0) {
        exl_doubt(w->c, t, "QuickTime date out of range");
        return EXL_OK;
    }
    return exl_emit(w->c, t, "QuickTime", g1, buf, n, NULL, 0);
}

/* ConvertXMPDate plus the colon in the zone (QuickTime.pm %iso8601Date). */
static size_t qt_iso_date(char* out, const char* s, size_t n)
{
    size_t i, o = 0;
    int    ok = n >= 16;
    for (i = 0; ok && i < 16; ++i) {
        char ch = s[i];
        if (i == 4 || i == 7)
            ok = ch == '-';
        else if (i == 10)
            ok = ch == 'T' || ch == ' ';
        else if (i == 13)
            ok = ch == ':';
        else
            ok = ch >= '0' && ch <= '9';
    }
    if (ok) {
        /* YYYY:MM:DD HH:MM[:SS] then the rest after white space, which
         * must be one non-space run */
        size_t r = 16, rs;
        memcpy(out, s, 4);
        out[4] = ':';
        memcpy(out + 5, s + 5, 2);
        out[7] = ':';
        memcpy(out + 8, s + 8, 2);
        out[10] = ' ';
        memcpy(out + 11, s + 11, 5);
        o = 16;
        if (n >= 19 && s[16] == ':' && s[17] >= '0' && s[17] <= '9' && s[18] >= '0' && s[18] <= '9') {
            memcpy(out + 16, s + 16, 3);
            o = 19;
            r = 19;
        }
        while (r < n && (s[r] == ' ' || s[r] == '\t' || s[r] == '\n' || s[r] == '\r' || s[r] == '\f'))
            ++r;
        rs = r;
        for (; r < n; ++r)
            if (s[r] == ' ' || s[r] == '\t' || s[r] == '\n' || s[r] == '\r' || s[r] == '\f')
                return 0;               /* not the form: not reproduced */
        memcpy(out + o, s + rs, n - rs);
        o += n - rs;
    } else {
        return 0;
    }
    /* a zone +HHMM at the end becomes +HH:MM */
    if (o >= 5 && (out[o - 5] == '+' || out[o - 5] == '-')) {
        int dig = 1;
        for (i = o - 4; i < o; ++i)
            dig &= out[i] >= '0' && out[i] <= '9';
        if (dig) {
            memmove(out + o - 1, out + o - 2, 2);
            out[o - 2] = ':';
            ++o;
        }
    }
    out[o] = 0;
    return o;
}

/* ---------------------------------------------------------------------------
 * GPS: GPSCoordinates (ISO 6709) and the Composite tags made of it
 */

static size_t qt_cat(char* dst, size_t o, const char* src)
{
    size_t n = strlen(src);
    memcpy(dst + o, src, n + 1);
    return o + n;
}

/* ConvertISO6709, the first (decimal degrees) form: "+DD.DDD+DDD.DDD" and
 * an optional "+AAA.A"; each part as a Perl number. 0 when not certain. */
static int qt_iso6709(const char* s, size_t n, double v[3], int* nv)
{
    static const int maxint[3] = { 2, 3, 0 };
    size_t i = 0;
    int    k;
    *nv = 0;
    for (k = 0; k < 3; ++k) {
        size_t st = i, d = 0;
        if (i >= n || (s[i] != '+' && s[i] != '-'))
            break;
        ++i;
        while (i < n && s[i] >= '0' && s[i] <= '9')
            ++i, ++d;
        if (d == 0 || (maxint[k] && d > (size_t)maxint[k]))
            return k == 2 ? (*nv = 2, 1) : 0;
        if (i < n && s[i] == '.') {
            ++i;
            while (i < n && s[i] >= '0' && s[i] <= '9')
                ++i;
        }
        if (!num_parse(s + st, i - st, &v[k]))
            return 0;
        *nv = k + 1;
    }
    /* "$3" is true unless it is "0" (a "+0" is true) */
    return *nv >= 2;
}

static int qt_emit_gps(qt_walk* w)
{
    exl_ctx* c = w->c;
    double   v[3];
    int      nv, rc, k;
    char     num[3][40], prt[2][64], buf[160];
    size_t   n;

    if (!w->gps_len)
        return EXL_OK;
    if (w->gps_sources > 1) {
        qt_doubt(w, QT_GPS, "GPSCoordinates from two places");
        return EXL_OK;
    }
    if (!qt_iso6709(w->gps, w->gps_len, v, &nv)) {
        qt_doubt(w, QT_GPS, "GPSCoordinates in a form not reproduced");
        return EXL_OK;
    }
    /* the composite takes the numbers as text ("$1 + 0") and ToDMS reads
     * that text back */
    for (k = 0; k < 2; ++k) {
        n = num_fmt_g(num[k], v[k], 15);
        /* (a negative zero, "-0" in C, is not reproduced) */
        if (strcmp(num[k], "-0") == 0 || !num_parse(num[k], n, &v[k])) {
            qt_doubt(w, QT_GPS, "GPSCoordinates not read back exactly");
            return EXL_OK;
        }
    }
    exl_gps_dms(prt[0], v[0], 'N');
    exl_gps_dms(prt[1], v[1], 'E');
    if (nv == 3) {
        n = num_fmt_g(num[2], v[2] < 0 ? -v[2] : v[2], 15);
        n = qt_cat(buf, 0, num[2]);
        qt_cat(buf, n, " m");
        if ((rc = exl_emit(c, EXL_T_GPSALTITUDE, "Composite", "Composite", buf, strlen(buf),
                           num[2], strlen(num[2]))) != EXL_OK)
            return rc;
    }
    if ((rc = exl_emit(c, EXL_T_GPSLATITUDE, "Composite", "Composite", prt[0], strlen(prt[0]),
                       num[0], strlen(num[0]))) != EXL_OK)
        return rc;
    if ((rc = exl_emit(c, EXL_T_GPSLONGITUDE, "Composite", "Composite", prt[1], strlen(prt[1]),
                       num[1], strlen(num[1]))) != EXL_OK)
        return rc;
    {
        char vn[96], vp[160];
        n = qt_cat(vn, 0, num[0]);
        n = qt_cat(vn, n, " ");
        qt_cat(vn, n, num[1]);
        n = qt_cat(vp, 0, prt[0]);
        n = qt_cat(vp, n, ", ");
        qt_cat(vp, n, prt[1]);
        return exl_emit(c, EXL_T_GPSPOSITION, "Composite", "Composite", vp, strlen(vp),
                        vn, strlen(vn));
    }
}

/* The GPSCoordinates text found at one place. */
static void qt_gps_text(qt_walk* w, const char* s, size_t n)
{
    ++w->gps_sources;
    if (n >= sizeof w->gps) {
        qt_doubt(w, QT_GPS, "GPSCoordinates too long");
        return;
    }
    memcpy(w->gps, s, n);
    w->gps[n] = 0;
    w->gps_len = n;
}

/* ---------------------------------------------------------------------------
 * XMP (uuid box, udta/XMP_): Subject, and the tags it may give otherwise
 */

static int qt_xmp(qt_walk* w, int64_t off, int64_t len)
{
    const uint8_t* p;
    const char*    why;
    exl_xmp_found  found;
    int            rc, t;
    if (len > (int64_t)QT_MAX_XMP) {
        exl_fail(w->c, "XMP too big");
        return EXL_OK;
    }
    if (++w->xmp_packets > 1) {
        qt_doubt(w, QT_ALL, "two XMP packets");
        return EXL_OK;
    }
    if (!(p = exl_bytes(w->c, off, (size_t)len)))
        return EXL_OK;
    memset(&found, 0, sizeof found);
    if ((rc = xmp_subjects(w->c, (const char*)p, (size_t)len, &why, &found, 0)) != EXL_OK)
        return rc;
    if (why) {
        exl_fail(w->c, why);
        return EXL_OK;
    }
    /* XMP is the priority directory in these files: its tags replace the
     * QuickTime ones */
    for (t = 0; t < EXL_T_COUNT; ++t)
        if (t != EXL_T_SUBJECT && (found.names & QB(t)))
            exl_doubt(w->c, t, "XMP may give the tag");
    if (found.gps || (found.names & QT_GPS))
        qt_doubt(w, QT_GPS, "XMP may give the tag");
    if (found.dates_odd)
        exl_doubt_dates(w->c, "XMP read differently or as a further directory");
    if (found.hdrp3)
        exl_doubt(w->c, EXL_T_CREATEDATE, "CreateDate in HDR+ maker notes");
    for (t = 0; t < EXL_T_COUNT; ++t)
        if (found.hdrp_unread || (found.hdrp_names & QB(t)))
            exl_doubt(w->c, t, found.hdrp_unread ? "HDR+ maker notes not looked into"
                                                  : "tag name in HDR+ maker notes");
    return EXL_OK;
}

/* ---------------------------------------------------------------------------
 * The atom tree
 */

/* The atoms of a container ExifTool may read one of the tags from (found
 * by walking its tag tables), for those not read here. */
typedef struct qt_risk {
    uint32_t      type;
    unsigned long mask;
} qt_risk;

static unsigned long qt_risk_of(const qt_risk* list, size_t n, uint32_t type)
{
    size_t i;
    for (i = 0; i < n; ++i)
        if (list[i].type == type)
            return list[i].mask;
    return 0;
}

/* QuickTime::UserData */
static const qt_risk qt_risk_udta[] = {
    { QT4('G', 'P', 'M', 'F'), QB(EXL_T_CREATIONDATE) | QT_GPS },
    { QT4('L', 'E', 'I', 'C'), QT_ALL }, { QT4('M', 'V', 'T', 'G'), QT_ALL },
    { QT4('P', 'A', 'N', 'A'), QT_ALL }, { QT4('Q', 'V', 'M', 'I'), QT_ALL },
    { QT4('R', 'I', 'C', 'O'), QT_ALL }, { QT4('R', 'M', 'K', 'N'), QT_ALL },
    { QT4('S', 'I', 'G', 'M'), QT_ALL }, { QT4('T', 'T', 'M', 'D'), QT_ALL },
    { QT4('N', 'C', 'D', 'T'), QB(EXL_T_CREATEDATE) | QB(EXL_T_DATETIMEORIGINAL) | QT_GPS },
    { QT4('P', 'E', 'N', 'T'), QT_GPS }, { QT4('R', 'D', 'T', 'L'), QT_GPS },
    { QT4('P', 'X', 'M', 'N'), QB(EXL_T_ROTATION) }, { QT4('t', 'h', 'm', 'b'), QB(EXL_T_ROTATION) },
    { QT4('X', 't', 'r', 'a'), QB(EXL_T_ORIENTATION) },
    { QT4('d', 'a', 't', 'e'), QB(EXL_T_DATETIMEORIGINAL) },
};

/* QuickTime::Main (the top level) */
static const qt_risk qt_risk_top[] = {
    { QT4('I', 'D', 'I', 'T'), QB(EXL_T_DATETIMEORIGINAL) }, { QT4('S', 'E', 'A', 'L'), QT_ALL },
    { QT4('g', 'd', 'a', 't'), QT_ALL }, { QT4('g', 'p', 's', '0'), QT_ALL },
    { QT4('g', 's', 'e', 'n'), QT_ALL }, { QT4('i', 'n', 's', 't'), QT_ALL },
    { QT4('n', 'b', 'm', 't'), QT_ALL }, { QT4('u', 'd', 't', 'a'), QT_ALL },
    { QT4('m', 'e', 't', 'a'), QT_ALL }, { QT4('m', 'e', 'c', 'o'), QT_ALL },
    { QT4('m', 'o', 'o', 'f'), QT_ALL }, { QT4('m', 'i', 'n', 'i'), QT_ALL },
    { QT4('k', 'f', 'i', 'x'), QT_GPS }, { QT4('k', 's', 't', 'b'), QT_GPS },
    { QT4('k', 'v', 'a', 'r'), QT_GPS }, { QT4('s', 'e', 'f', 'd'), QB(EXL_T_ROTATION) },
};

/* The text of a udta "\xa9xxx" atom with one entry in the default language
 * (2-byte length, 2-byte language, the text); NULL when not that. */
static const char* qt_itext(const uint8_t* p, size_t n, size_t* len)
{
    unsigned l, lang;
    if (n < 4)
        return NULL;
    l = (unsigned)p[0] << 8 | p[1];
    lang = (unsigned)p[2] << 8 | p[3];
    if (4 + (size_t)l != n)
        return NULL;
    if (lang != 0) {
        /* packed ISO 639-2: only "und" and "eng" are the default */
        char c3[3];
        if (lang < 0x400 || lang == 0x7fff)
            return NULL;
        c3[0] = (char)(((lang >> 10) & 0x1f) + 0x60);
        c3[1] = (char)(((lang >> 5) & 0x1f) + 0x60);
        c3[2] = (char)((lang & 0x1f) + 0x60);
        if (memcmp(c3, "und", 3) != 0 && memcmp(c3, "eng", 3) != 0)
            return NULL;
    }
    /* trailing NULs removed */
    while (l > 0 && p[4 + l - 1] == 0)
        --l;
    *len = l;
    return (const char*)p + 4;
}

static int qt_meta(qt_walk* w, const qt_box* parent);

static int qt_udta(qt_walk* w, const qt_box* parent)
{
    qt_box b;
    int64_t off = parent->data;
    int     r;
    while ((r = qt_box_at(w, off, parent->end, 0, &b)) == 1) {
        if (b.type == QT4(0xA9, 'x', 'y', 'z') || b.type == QT4('@', 'x', 'y', 'z')) {
            const uint8_t* p = qt_payload(w, &b, QT_MAX_SMALL);
            const char*    s;
            size_t         n;
            if (!p)
                return EXL_OK;
            if (!(s = qt_itext(p, (size_t)(b.end - b.data), &n)))
                qt_doubt(w, QT_GPS, "GPSCoordinates in an other language or form");
            else
                qt_gps_text(w, s, n);
        } else if (b.type == QT4('X', 'M', 'P', '_')) {
            int rc = qt_xmp(w, b.data, b.end - b.data);
            if (rc != EXL_OK)
                return rc;
        } else if (b.type == QT4('m', 'e', 't', 'a')) {
            /* the same Meta table as moov/meta (an iTunes item list) */
            int rc = qt_meta(w, &b);
            if (rc != EXL_OK)
                return rc;
        } else {
            unsigned long m = qt_risk_of(qt_risk_udta, sizeof qt_risk_udta / sizeof qt_risk_udta[0], b.type);
            if (m)
                qt_doubt(w, m, qt_why_atom);
        }
        off = b.end;
    }
    return EXL_OK;
}

/* ExifTool's name for a key it has no table entry for (ProcessKeys): a
 * leading "com." is dropped from the name only, not from the key looked up. */
static size_t qt_key_name(char* out, size_t cap, const char* k)
{
    size_t i, o = 0;
    int    up = 1;
    if (strncmp(k, "com.", 4) == 0 || strncmp(k, "Com.", 4) == 0)
        k += 4;
    for (i = 0; k[i] && o + 1 < cap; ++i) {
        char ch = k[i];
        if (ch == '.' || ch == ' ') {
            up = 1;
            continue;
        }
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9')
              || ch == '-' || ch == '_'))
            continue;
        if (up && ch >= 'a' && ch <= 'z')
            ch = (char)(ch - 'a' + 'A');
        up = ch == '_';
        /* "a_B" becomes "aB" */
        if (ch >= 'A' && ch <= 'Z' && o >= 2 && out[o - 1] == '_' && out[o - 2] >= 'a' && out[o - 2] <= 'z')
            --o;
        out[o++] = ch;
    }
    out[o] = 0;
    return o;
}

static int qt_ieq(const char* a, const char* b)
{
    for (; *a && *b; ++a, ++b) {
        char x = *a, y = *b;
        if (x >= 'A' && x <= 'Z') x = (char)(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = (char)(y - 'A' + 'a');
        if (x != y)
            return 0;
    }
    return *a == *b;
}

/* What a key means: 1 CreationDate, 2 AndroidTimeZone, 3 location, 0
 * nothing of ours; doubts for the risky ones. */
static int qt_key_kind(qt_walk* w, const char* full, uint32_t ns)
{
    static const char* const ours[] = {
        "DateTimeOriginal", "OffsetTimeOriginal", "Subject", "Keywords", "Orientation",
        "ImageWidth", "ImageHeight", "ThumbnailOffset", "ThumbnailLength", "ThumbnailImage",
        "GPSLatitude", "GPSLongitude", "GPSAltitude", "GPSPosition", "CreateDate",
        "MediaCreateDate", "CreationDate", "AndroidTimeZone", "Rotation",
    };
    const char* k = full;
    char        name[80];
    size_t      i;
    if (ns == QT4('m', 'd', 't', 'a') && strncmp(k, "com.apple.quicktime.", 20) == 0)
        k += 20;
    if (strcmp(k, "creationdate") == 0)
        return 1;
    if (strcmp(k, "com.samsung.android.utc_offset") == 0)
        return 2;
    if (strcmp(k, "location.ISO6709") == 0)
        return 3;
    if (strcmp(k, "detected-face") == 0 || strcmp(k, "smartstyle-info") == 0) {
        qt_doubt(w, QT_KEYS, "QuickTime key ExifTool may read the tag from");
        return 0;
    }
    /* keys that name ItemList or UserData atoms */
    if (strlen(k) == 4 || strlen(full) == 4) {
        const char* id = strlen(k) == 4 ? k : full;
        uint32_t    t = QT4((uint8_t)id[0], (uint8_t)id[1], (uint8_t)id[2], (uint8_t)id[3]);
        unsigned long m;
        if ((uint8_t)id[3] == 0xA9)             /* ExifTool also knows them reversed */
            t = QT4(0xA9, (uint8_t)id[2], (uint8_t)id[1], (uint8_t)id[0]);
        m = qt_risk_of(qt_risk_udta, sizeof qt_risk_udta / sizeof qt_risk_udta[0], t);
        if (t == QT4(0xA9, 'x', 'y', 'z') || t == QT4('@', 'x', 'y', 'z'))
            return 3;
        if (t == QT4('-', '-', '-', '-'))
            m |= QB(EXL_T_DATETIMEORIGINAL) | QT_GPS;
        if (m)
            qt_doubt(w, m, "QuickTime key ExifTool may read the tag from");
    }
    /* a key of no table: the name ExifTool makes of it */
    qt_key_name(name, sizeof name, k);
    for (i = 0; i < sizeof ours / sizeof ours[0]; ++i)
        if (qt_ieq(name, ours[i]))
            exl_doubt(w->c, (int)i, "QuickTime key named like the tag");
    return 0;
}

static int qt_keys(qt_walk* w, const qt_box* b)
{
    const uint8_t* p = qt_payload(w, b, QT_MAX_SMALL);
    size_t         n, pos = 8;
    if (!p)
        return EXL_OK;
    n = (size_t)(b->end - b->data);
    if (++w->keys_count > 1) {
        qt_doubt(w, QT_KEYS | QT_ALL, "two QuickTime keys lists");
        return EXL_OK;
    }
    while (pos + 4 < n) {
        uint32_t len = exl_rd32(p + pos, 1);
        size_t   kl;
        if (len < 8 || pos + len > n)
            break;
        if (w->nkeys == 64) {
            qt_doubt(w, QT_ALL, "too many QuickTime keys");
            return EXL_OK;
        }
        w->keys_ns[w->nkeys] = exl_rd32(p + pos + 4, 1);
        kl = len - 8;
        if (kl >= sizeof w->keys[0])
            kl = sizeof w->keys[0] - 1;
        memcpy(w->keys[w->nkeys], p + pos + 8, kl);
        w->keys[w->nkeys][kl] = 0;              /* (and cut at a NUL) */
        ++w->nkeys;
        pos += len;
    }
    return EXL_OK;
}

/* The one UTF-8 value of an ilst item ("data" atom, no language); NULL
 * otherwise. */
static const char* qt_item_text(const uint8_t* p, size_t n, size_t* len)
{
    uint32_t l, flags;
    if (n < 16 || memcmp(p + 4, "data", 4) != 0)
        return NULL;
    l = exl_rd32(p, 1);
    flags = exl_rd32(p + 8, 1);
    if (l < 16 || l != n || exl_rd32(p + 12, 1) != 0)     /* country, language */
        return NULL;
    if (flags != 1)                                       /* UTF-8 */
        return NULL;
    *len = l - 16;
    if (*len > 0 && p[16 + *len - 1] == 0)                /* one trailing NUL */
        --*len;
    return (const char*)p + 16;
}

static int qt_ilst(qt_walk* w, const qt_box* parent, uint32_t handler)
{
    qt_box  b;
    int64_t off = parent->data;
    int     r, rc;
    while ((r = qt_box_at(w, off, parent->end, 0, &b)) == 1) {
        if (handler == QT4('m', 'd', 't', 'a')) {
            uint32_t idx = b.type;
            int      kind;
            if (idx < 1 || idx > (uint32_t)w->nkeys) {
                off = b.end;
                continue;
            }
            kind = qt_key_kind(w, w->keys[idx - 1], w->keys_ns[idx - 1]);
            if (kind) {
                const uint8_t* p = qt_payload(w, &b, QT_MAX_SMALL);
                const char*    s;
                size_t         n;
                int            t = kind == 1 ? EXL_T_CREATIONDATE : kind == 2 ? EXL_T_ANDROIDTIMEZONE : -1;
                if (!p)
                    return EXL_OK;
                s = qt_item_text(p, (size_t)(b.end - b.data), &n);
                if (!s) {
                    if (t >= 0)
                        exl_doubt(w->c, t, "QuickTime item not one UTF-8 text");
                    else
                        qt_doubt(w, QT_GPS, "QuickTime item not one UTF-8 text");
                } else if (kind == 1) {
                    char   d[96];
                    size_t dn;
                    if (n > 60 || (dn = qt_iso_date(d, s, n)) == 0)
                        exl_doubt(w->c, t, "CreationDate in a form not reproduced");
                    else if ((rc = exl_emit(w->c, t, "QuickTime", "Keys", d, dn, NULL, 0)) != EXL_OK)
                        return rc;
                } else if (kind == 2) {
                    if ((rc = exl_emit(w->c, t, "QuickTime", "Keys", s, n, NULL, 0)) != EXL_OK)
                        return rc;
                } else {
                    qt_gps_text(w, s, n);
                }
            }
        } else {
            /* an iTunes-style list: the atoms are the tags */
            if (b.type == QT4(0xA9, 'x', 'y', 'z') || b.type == QT4('@', 'x', 'y', 'z'))
                qt_doubt(w, QT_GPS, qt_why_atom);
            else if (b.type == QT4('-', '-', '-', '-'))
                qt_doubt(w, QB(EXL_T_DATETIMEORIGINAL) | QT_GPS, qt_why_atom);
        }
        off = b.end;
    }
    return EXL_OK;
}

/* moov/meta: hdlr, keys, ilst (QuickTime's meta has no version header,
 * ISO's has 4 bytes) */
static int qt_meta(qt_walk* w, const qt_box* parent)
{
    const uint8_t* p;
    qt_box         b, sub;
    int64_t        off;
    uint32_t       handler = 0;
    int            r, rc, seen_ilst = 0;

    if (!(p = exl_bytes(w->c, parent->data, 12)))
        return EXL_OK;
    sub = *parent;
    if (exl_rd32(p + 4, 1) == QT4('h', 'd', 'l', 'r'))
        sub.data = parent->data;
    else if (exl_rd32(p + 8, 1) == QT4('h', 'd', 'l', 'r'))
        sub.data = parent->data + 4;
    else {
        qt_doubt(w, QT_ALL, "QuickTime meta atom not understood");
        return EXL_OK;
    }
    off = sub.data;
    while ((r = qt_box_at(w, off, sub.end, 0, &b)) == 1) {
        switch (b.type) {
        case QT4('h', 'd', 'l', 'r'):
            if (!(p = exl_bytes(w->c, b.data, 12)) || b.end - b.data < 12)
                return EXL_OK;
            handler = exl_rd32(p + 8, 1);
            break;
        case QT4('k', 'e', 'y', 's'):
            if (seen_ilst)
                qt_doubt(w, QT_ALL, "QuickTime keys after the item list");
            if ((rc = qt_keys(w, &b)) != EXL_OK)
                return rc;
            break;
        case QT4('i', 'l', 's', 't'):
            seen_ilst = 1;
            if ((rc = qt_ilst(w, &b, handler)) != EXL_OK)
                return rc;
            break;
        case QT4('x', 'm', 'l', ' '):
            qt_doubt(w, QT_ALL, qt_why_atom);
            break;
        case QT4('i', 'p', 'r', 'p'):
            qt_doubt(w, QB(EXL_T_ROTATION), qt_why_atom);
            break;
        default:
            break;
        }
        off = b.end;
    }
    return EXL_OK;
}

/* stsd: the sample descriptions of a track with handler type h */
static int qt_stsd(qt_walk* w, const qt_box* parent, uint32_t h)
{
    qt_box  b, s;
    int64_t off = parent->data + 8;
    int     r;
    while ((r = qt_box_at(w, off, parent->end, 0, &b)) == 1) {
        if (h == QT4('v', 'i', 'd', 'e')) {
            /* the atoms after the 78 bytes of a visual sample entry */
            int64_t so = b.data + 78;
            while (so < b.end && (r = qt_box_at(w, so, b.end, 0, &s)) == 1) {
                if (s.type == QT4('C', 'M', 'P', '1'))
                    qt_doubt(w, QB(EXL_T_IMAGEWIDTH) | QB(EXL_T_IMAGEHEIGHT), qt_why_atom);
                so = s.end;
            }
            if (r == 0)
                return EXL_OK;
        } else if (h == QT4('m', 'e', 't', 'a')) {
            qt_doubt(w, QT_KEYS, "metadata track");
        }
        off = b.end;
    }
    return EXL_OK;
}

/* a container whose children are walked by fn */
static int qt_children(qt_walk* w, const qt_box* parent, qt_track* t, int depth);

static int qt_trak(qt_walk* w, const qt_box* box)
{
    qt_track t;
    int      rc;
    memset(&t, 0, sizeof t);
    ++w->ntracks;
    if ((rc = qt_children(w, box, &t, 1)) != EXL_OK)
        return rc;
    if (t.handler == QT4('v', 'i', 'd', 'e') && t.has_tkhd) {
        if (++w->video_tracks == 1) {
            w->video = t;
            w->video_index = w->ntracks;
        }
    }
    return EXL_OK;
}

/* The family 1 group of track n (the groups are kept as pointers). */
static const char* qt_track_group(int n)
{
    static const char* const names[] = {
        "Track1", "Track2", "Track3", "Track4", "Track5", "Track6", "Track7", "Track8",
        "Track9", "Track10", "Track11", "Track12", "Track13", "Track14", "Track15", "Track16",
    };
    return n >= 1 && n <= 16 ? names[n - 1] : "Track";
}

/* The children of moov (depth 0), trak (1), mdia (2), minf (3), stbl (4). */
static int qt_children(qt_walk* w, const qt_box* parent, qt_track* t, int depth)
{
    qt_box         b;
    int64_t        off = parent->data;
    int            r, rc;
    const uint8_t* p;

    while ((r = qt_box_at(w, off, parent->end, 0, &b)) == 1) {
        uint32_t ty = b.type;
        int64_t  n = b.end - b.data;
        rc = EXL_OK;
        if (depth == 0) {
            if (ty == QT4('m', 'v', 'h', 'd')) {
                if (!(p = qt_payload(w, &b, QT_MAX_SMALL)))
                    return EXL_OK;
                if (n < 8 || (p[0] == 1 && n < 12)) {
                    exl_fail(w->c, "short mvhd");
                    return EXL_OK;
                }
                rc = qt_emit_date(w, EXL_T_CREATEDATE, "QuickTime", p[0] == 1 ? qt_rd64(p + 4) : exl_rd32(p + 4, 1));
            } else if (ty == QT4('t', 'r', 'a', 'k')) {
                rc = qt_trak(w, &b);
            } else if (ty == QT4('u', 'd', 't', 'a')) {
                rc = qt_udta(w, &b);
            } else if (ty == QT4('m', 'e', 't', 'a')) {
                rc = qt_meta(w, &b);
            } else if (ty == QT4('h', 't', 'k', 'a') || ty == QT4('m', 'e', 'c', 'o')
                       || ty == QT4('u', 'u', 'i', 'd')) {
                qt_doubt(w, QT_ALL, qt_why_atom);
            }
        } else if (depth == 1) {
            if (ty == QT4('t', 'k', 'h', 'd')) {
                uint32_t wd, ht;
                size_t   mo, so;
                if (!(p = qt_payload(w, &b, QT_MAX_SMALL)))
                    return EXL_OK;
                mo = p[0] == 1 ? 52 : 40;
                so = p[0] == 1 ? 88 : 76;
                if ((size_t)n < so + 8) {
                    exl_fail(w->c, "short tkhd");
                    return EXL_OK;
                }
                t->has_tkhd = 1;
                t->m0 = (int32_t)exl_rd32(p + mo, 1);
                t->m1 = (int32_t)exl_rd32(p + mo + 4, 1);
                wd = exl_rd32(p + so, 1);
                ht = exl_rd32(p + so + 4, 1);
                /* Priority 0: the first one stays; FixWrongFormat */
                if (wd && !w->have_width) {
                    char   v[24];
                    size_t k = num_u64(v, (wd & 0xfff00000u) ? wd >> 16 : wd);
                    w->have_width = 1;
                    rc = exl_emit(w->c, EXL_T_IMAGEWIDTH, "QuickTime", qt_track_group(w->ntracks), v, k, NULL, 0);
                    if (rc != EXL_OK)
                        return rc;
                }
                if (ht && !w->have_height) {
                    char   v[24];
                    size_t k = num_u64(v, (ht & 0xfff00000u) ? ht >> 16 : ht);
                    w->have_height = 1;
                    rc = exl_emit(w->c, EXL_T_IMAGEHEIGHT, "QuickTime", qt_track_group(w->ntracks), v, k, NULL, 0);
                }
            } else if (ty == QT4('m', 'd', 'i', 'a')) {
                rc = qt_children(w, &b, t, 2);
            } else if (ty == QT4('m', 'e', 't', 'a') || ty == QT4('m', 'e', 'c', 'o')
                       || ty == QT4('u', 'd', 't', 'a') || ty == QT4('u', 'u', 'i', 'd')) {
                qt_doubt(w, QT_ALL, qt_why_atom);
            }
        } else if (depth == 2) {
            if (ty == QT4('m', 'd', 'h', 'd')) {
                if (!(p = qt_payload(w, &b, QT_MAX_SMALL)))
                    return EXL_OK;
                if (n < 8 || (p[0] == 1 && n < 12)) {
                    exl_fail(w->c, "short mdhd");
                    return EXL_OK;
                }
                rc = qt_emit_date(w, EXL_T_MEDIACREATEDATE, qt_track_group(w->ntracks),
                                  p[0] == 1 ? qt_rd64(p + 4) : exl_rd32(p + 4, 1));
            } else if (ty == QT4('h', 'd', 'l', 'r')) {
                if (n < 12 || !(p = exl_bytes(w->c, b.data, 12)))
                    return EXL_OK;
                t->handler = exl_rd32(p + 8, 1);
            } else if (ty == QT4('m', 'i', 'n', 'f')) {
                rc = qt_children(w, &b, t, 3);
            }
        } else if (depth == 3) {
            if (ty == QT4('h', 'd', 'l', 'r')) {
                if (n < 12 || !(p = exl_bytes(w->c, b.data, 12)))
                    return EXL_OK;
                if (exl_rd32(p + 8, 1) == QT4('v', 'i', 'd', 'e'))
                    qt_doubt(w, QB(EXL_T_ROTATION), "a second video handler");
            } else if (ty == QT4('s', 't', 'b', 'l')) {
                rc = qt_children(w, &b, t, 4);
            }
        } else if (depth == 4) {
            if (ty == QT4('s', 't', 's', 'd'))
                rc = qt_stsd(w, &b, t->handler);
        }
        if (rc != EXL_OK)
            return rc;
        off = b.end;
    }
    return EXL_OK;
}

/* Rotation: CalcRotation for the one video track, from the first two
 * entries of its matrix; only the four right angles are reproduced
 * (ExifTool computes atan2 * 180 / 3.14159 and rounds to 3 decimals). */
static int qt_emit_rotation(qt_walk* w)
{
    const char* v = NULL;
    int32_t     a = w->video.m0, b = w->video.m1;
    if (w->video_tracks == 0)
        return EXL_OK;
    if (w->video_tracks > 1) {
        exl_doubt(w->c, EXL_T_ROTATION, "more than one video track");
        return EXL_OK;
    }
    if (a == 0 && b == 0)
        return EXL_OK;
    if (a == 0x10000 && b == 0)
        v = "0";
    else if (a == 0 && b == 0x10000)
        v = "90";
    else if (a == -0x10000 && b == 0)
        v = "180";
    else if (a == 0 && b == -0x10000)
        v = "270";
    if (!v) {
        exl_doubt(w->c, EXL_T_ROTATION, "rotation matrix not a right angle");
        return EXL_OK;
    }
    return exl_emit(w->c, EXL_T_ROTATION, "Composite", "Composite", v, strlen(v), NULL, 0);
}

/* ---------------------------------------------------------------------------
 * Entry
 */

static int qt_known_brand(uint32_t b)
{
    static const uint32_t brands[] = {
        QT4('q', 't', ' ', ' '), QT4('i', 's', 'o', 'm'), QT4('i', 's', 'o', '2'),
        QT4('i', 's', 'o', '4'), QT4('i', 's', 'o', '5'), QT4('i', 's', 'o', '6'),
        QT4('m', 'p', '4', '1'), QT4('m', 'p', '4', '2'), QT4('a', 'v', 'c', '1'),
        QT4('M', '4', 'V', ' '), QT4('M', '4', 'V', 'H'), QT4('M', '4', 'V', 'P'),
        QT4('M', '4', 'A', ' '), QT4('M', '4', 'B', ' '), QT4('M', '4', 'P', ' '),
        QT4('3', 'g', 'p', '4'), QT4('3', 'g', 'p', '5'), QT4('3', 'g', 'p', '6'),
        QT4('3', 'g', 'p', '7'), QT4('3', 'g', 'p', '8'), QT4('3', 'g', 'p', '9'),
        QT4('3', 'g', '2', 'a'), QT4('3', 'g', '2', 'b'), QT4('3', 'g', '2', 'c'),
        QT4('m', 'm', 'p', '4'), QT4('M', 'S', 'N', 'V'), QT4('X', 'A', 'V', 'C'),
    };
    size_t i;
    for (i = 0; i < sizeof brands / sizeof brands[0]; ++i)
        if (brands[i] == b)
            return 1;
    return 0;
}

EXIFLITE_PRIVATE int qt_detect(const uint8_t* p, size_t n)
{
    uint32_t t;
    if (n < 12)
        return 0;
    t = exl_rd32(p + 4, 1);
    if (t == QT4('f', 't', 'y', 'p'))
        return qt_known_brand(exl_rd32(p + 8, 1));
    /* an old QuickTime movie without ftyp */
    return t == QT4('m', 'o', 'o', 'v') || t == QT4('m', 'd', 'a', 't') || t == QT4('w', 'i', 'd', 'e')
        || t == QT4('f', 'r', 'e', 'e') || t == QT4('s', 'k', 'i', 'p');
}

EXIFLITE_PRIVATE int qt_parse(exl_ctx* c, int64_t file_size)
{
    qt_walk  wk;
    qt_walk* w = &wk;
    qt_box   b;
    int64_t  off = 0;
    int      r, rc, moovs = 0;
    const uint8_t* p;

    memset(w, 0, sizeof *w);
    w->c = c;
    w->fsize = file_size;
    exl_set_format(c, "MOV");
    /* not looked for in these files */
    exl_scope(c, EXL_T_OFFSETTIMEORIGINAL, "not looked for in a QuickTime file");
    exl_scope(c, EXL_T_KEYWORDS, "not looked for in a QuickTime file");
    exl_scope(c, EXL_T_THUMBNAILOFFSET, "not looked for in a QuickTime file");
    exl_scope(c, EXL_T_THUMBNAILLENGTH, "not looked for in a QuickTime file");
    exl_scope(c, EXL_T_THUMBNAILIMAGE, "not looked for in a QuickTime file");

    while ((r = qt_box_at(w, off, file_size, 1, &b)) == 1) {
        int64_t n = b.end - b.data;
        switch (b.type) {
        case QT4('f', 't', 'y', 'p'):
            if (!(p = exl_bytes(c, b.data, 4)) || n < 4)
                return EXL_OK;
            if (exl_rd32(p, 1) != QT4('q', 't', ' ', ' '))
                exl_set_format(c, "MP4");
            break;
        case QT4('m', 'o', 'o', 'v'):
            if (++moovs > 1)
                qt_doubt(w, QT_ALL, "two moov atoms");
            if ((rc = qt_children(w, &b, NULL, 0)) != EXL_OK)
                return rc;
            break;
        case QT4('u', 'u', 'i', 'd'): {
            static const uint8_t xmp_uuid[16] = {
                0xBE, 0x7A, 0xCF, 0xCB, 0x97, 0xA9, 0x42, 0xE8,
                0x9C, 0x71, 0x99, 0x94, 0x91, 0xE3, 0xAF, 0xAC,
            };
            if (n < 16 || !(p = exl_bytes(c, b.data, 16)))
                return EXL_OK;
            if (memcmp(p, xmp_uuid, 16) == 0) {
                if ((rc = qt_xmp(w, b.data + 16, n - 16)) != EXL_OK)
                    return rc;
            } else {
                qt_doubt(w, QT_ALL, qt_why_atom);
            }
            break;
        }
        case QT4('f', 'r', 'e', 'e'):
        case QT4('s', 'k', 'i', 'p'): {
            /* ExifTool reads other makers' data from these when their
             * first bytes say so (the Conditions of QuickTime::Main free
             * and skip); otherwise they are padding */
            uint8_t h[16];
            size_t  hn = n < 16 ? (size_t)n : 16;
            int     risky = 0;
            memset(h, 0, sizeof h);
            if (hn) {
                if (!(p = exl_bytes(c, b.data, hn)))
                    return EXL_OK;
                memcpy(h, p, hn);
            }
            if (b.type == QT4('f', 'r', 'e', 'e')) {
                static const char* const pitta[] = { "cprt", "sttm", "ptnm", "ptrh", "thum", "gps ", "3gf " };
                size_t i;
                if (hn >= 8 && !h[0] && !h[1] && !h[2] && memcmp(h + 4, "Seri", 4) == 0)
                    risky = 1;                                  /* KodakFree */
                for (i = 0; hn >= 8 && !h[0] && !h[1] && i < sizeof pitta / sizeof pitta[0]; ++i)
                    if (memcmp(h + 4, pitta[i], 4) == 0)
                        risky = 1;                              /* Pittasoft */
                if (hn >= 12 && memcmp(h, "data", 4) == 0 && memcmp(h + 8, "hglg", 4) == 0)
                    risky = 1;                                  /* HighlightMarkers */
            } else {
                /* CanonSkip, SkipInfoBE/LE: anything but zeros */
                size_t i;
                for (i = 0; i < hn; ++i)
                    if (h[i])
                        risky = 1;
            }
            if (risky)
                qt_doubt(w, QT_ALL, "a free or skip atom with data ExifTool reads");
            break;
        }
        default: {
            unsigned long m = qt_risk_of(qt_risk_top, sizeof qt_risk_top / sizeof qt_risk_top[0], b.type);
            if (m)
                qt_doubt(w, m, qt_why_atom);
            break;
        }
        }
        off = b.end;
        if (file_size >= 0 && off >= file_size)
            break;
    }
    if (r == 0)
        return EXL_OK;                  /* bytes missing: the next pass */
    if (!moovs)
        exl_fail(c, "no moov atom");
    if ((rc = qt_emit_rotation(w)) != EXL_OK)
        return rc;
    return qt_emit_gps(w);
}
