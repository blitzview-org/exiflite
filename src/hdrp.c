/* exiflite -- Google HDR+ maker notes in XMP (Google.pm's ProcessHDRP).
 *
 * GCamera:HdrPlusMakernote, hdrp_makernote and PortraitRequest hold
 * base64 text of "HDRP", a version byte (2 or 3) and data encrypted with a
 * xorshift64* key stream and gzipped (so does shot_log_data, which is read
 * as a protobuf in either version). Version 3 is a protobuf of fixed tags
 * (HdrPlusMakernote: CreateDate the only one of exiflite's; the other
 * properties: none). Version 2 is text that
 * ProcessHDRPMakerNote turns into tags named after its lines; those names
 * are worked out here, so that a tag of exiflite's that the text may name
 * is known. Nothing is emitted from the maker notes themselves.
 *
 * The data is inflated with zlib, as IO::Uncompress::Gunzip does with its
 * defaults: input without the gzip magic number passes through unchanged,
 * the trailer is not checked, data after the deflate stream is ignored.
 */
#include "internal.h"

#include <stdlib.h>
#include <string.h>
#include <zlib.h>

/* More inflated text than this is not looked into (the call fails). */
#define HDRP_MAX_TEXT (64u * 1024 * 1024)

/* The value of a base64 character; -1 for any other byte, -2 for '=' and
 * the white space DecodeBase64 drops. */
static const signed char hdrp_b64[256] = {
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -2, -2, -1, -2, -2, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -2, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 62, -1, -1, -1, 63,
    52, 53, 54, 55, 56, 57, 58, 59, 60, 61, -1, -1, -1, -2, -1, -1,
    -1,  0,  1,  2,  3,  4,  5,  6,  7,  8,  9, 10, 11, 12, 13, 14,
    15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, -1, -1, -1, -1, -1,
    -1, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40,
    41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
};

/* XMP.pm's DecodeBase64: up to the first character outside the base64
 * alphabet, '=' and white space; '=' and white space are dropped; a last
 * group of 2 or 3 characters gives 1 or 2 bytes. out holds n * 3 / 4 + 3
 * bytes. Returns the length. */
static size_t hdrp_decode_base64(const char* s, size_t n, uint8_t* out)
{
    unsigned q[4];
    size_t   i, o = 0, k = 0;
    for (i = 0; i < n; ++i) {
        int v = hdrp_b64[(unsigned char)s[i]];
        if (v == -2)
            continue;
        if (v < 0)
            break;
        q[k++] = (unsigned)v;
        if (k == 4) {
            out[o++] = (uint8_t)(q[0] << 2 | q[1] >> 4);
            out[o++] = (uint8_t)((q[1] & 15) << 4 | q[2] >> 2);
            out[o++] = (uint8_t)((q[2] & 3) << 6 | q[3]);
            k = 0;
        }
    }
    if (k >= 2)
        out[o++] = (uint8_t)(q[0] << 2 | q[1] >> 4);
    if (k == 3)
        out[o++] = (uint8_t)((q[1] & 15) << 4 | q[2] >> 2);
    return o;
}

/* ProcessHDRP's decryption: each 64-bit little-endian word XORed with the
 * next state of a xorshift64* generator (the data padded with zeros to a
 * multiple of 8 bytes, the padding dropped again). */
static void hdrp_decrypt(uint8_t* d, size_t n)
{
    uint64_t key = 0x2515606b4a7791cdULL;
    size_t   i, j;
    for (i = 0; i < n; i += 8) {
        key ^= key >> 12;
        key ^= key << 25;
        key ^= key >> 27;
        key *= 0x2545f4914f6cdd1dULL;
        for (j = 0; j < 8 && i + j < n; ++j)
            d[i + j] ^= (uint8_t)(key >> (8 * j));
    }
}

/* IO::Uncompress::Gunzip::gunzip with its defaults. *out gets the result
 * (malloc'ed, or d itself when it is not gzip data: *owned 0); NULL with
 * EXL_OK when Gunzip fails (ExifTool then warns and reads nothing).
 * Returns EXL_OK, EXL_NOMEM, or EXL_STOP when the result is too big. */
static int hdrp_gunzip(const uint8_t* d, size_t n, uint8_t** out, size_t* outlen, int* owned)
{
    z_stream z;
    size_t   pos = 10, cap, len = 0;
    uint8_t* buf;
    int      flag, rc;

    *out = NULL;
    *owned = 0;
    if (n < 2 || d[0] != 0x1F || d[1] != 0x8B) {
        *out = (uint8_t*)d;   /* Transparent */
        *outlen = n;
        return EXL_OK;
    }
    if (n < 10 || d[2] != 8 || (d[3] & 0xE0))
        return EXL_OK;
    flag = d[3];
    if (flag & 0x04) {                                  /* FEXTRA */
        if (n < pos + 2)
            return EXL_OK;
        pos += 2 + (size_t)(d[pos] | d[pos + 1] << 8);
        if (pos > n)
            return EXL_OK;
    }
    if (flag & 0x08) {                                  /* FNAME */
        const uint8_t* z0 = (const uint8_t*)memchr(d + pos, 0, n - pos);
        if (!z0)
            return EXL_OK;
        pos = (size_t)(z0 - d) + 1;
    }
    if (flag & 0x10) {                                  /* FCOMMENT */
        const uint8_t* z0 = (const uint8_t*)memchr(d + pos, 0, n - pos);
        if (!z0)
            return EXL_OK;
        pos = (size_t)(z0 - d) + 1;
    }
    if (flag & 0x02) {                                  /* FHCRC */
        if (n < pos + 2)
            return EXL_OK;
        pos += 2;
    }

    memset(&z, 0, sizeof z);
    if (inflateInit2(&z, -MAX_WBITS) != Z_OK)
        return EXL_NOMEM;
    cap = n * 4 + 1024;
    if (!(buf = (uint8_t*)malloc(cap))) {
        inflateEnd(&z);
        return EXL_NOMEM;
    }
    z.next_in = (Bytef*)(d + pos);
    z.avail_in = (uInt)(n - pos);
    for (;;) {
        if (len == cap) {
            uint8_t* p;
            if (cap >= HDRP_MAX_TEXT) {
                free(buf);
                inflateEnd(&z);
                return EXL_STOP;
            }
            cap *= 2;
            if (!(p = (uint8_t*)realloc(buf, cap))) {
                free(buf);
                inflateEnd(&z);
                return EXL_NOMEM;
            }
            buf = p;
        }
        z.next_out = buf + len;
        z.avail_out = (uInt)(cap - len);
        rc = inflate(&z, Z_NO_FLUSH);
        len = cap - z.avail_out;
        if (rc == Z_STREAM_END)
            break;
        if (rc == Z_OK && z.avail_out == 0)
            continue;
        /* the input ended early, or the data is corrupt */
        free(buf);
        inflateEnd(&z);
        return rc == Z_MEM_ERROR ? EXL_NOMEM : EXL_OK;
    }
    inflateEnd(&z);
    *out = buf;
    *outlen = len;
    *owned = 1;
    return EXL_OK;
}

static int hdrp_upper(int c) { return c >= 'A' && c <= 'Z'; }
static int hdrp_lower(int c) { return c >= 'a' && c <= 'z'; }
static int hdrp_alpha(int c) { return hdrp_upper(c) || hdrp_lower(c); }
static int hdrp_word(int c) { return hdrp_alpha(c) || (c >= '0' && c <= '9') || c == '_'; }

/* The keys of Google::HDRPMakerNote, its special keys included. */
static const char* const hdrp_keys[] = {
    "InitParams", "Logging metadata", "Merged image", "Finished image", "Payload frame",
    "Payload metadata", "ShotLogData", "ShotParams", "StaticMetadata", "Summary",
    "Time log", "Unused logging metadata", "Rectiface", "GoudaRequest", "ProcessingNotes",
};
static const char* const hdrp_special[] = {
    "GROUPS", "TAG_PREFIX", "PROCESS_PROC", "VARS", "NOTES", "TABLE_NAME", "SHORT_NAME",
};

static int hdrp_is(const char* s, size_t n, const char* lit)
{
    return strlen(lit) == n && memcmp(s, lit, n) == 0;
}

static int hdrp_ieq(const char* a, size_t n, const char* b)
{
    size_t i;
    if (strlen(b) != n)
        return 0;
    for (i = 0; i < n; ++i) {
        int x = (unsigned char)a[i], y = (unsigned char)b[i];
        if (hdrp_upper(x)) x += 32;
        if (hdrp_upper(y)) y += 32;
        if (x != y)
            return 0;
    }
    return 1;
}

/* The tag names exiflite knows, by EXL_T_ number. */
static const char* const hdrp_names[EXL_T_COUNT] = {
    "DateTimeOriginal", "OffsetTimeOriginal", "Subject", "Keywords", "Orientation",
    "ImageWidth", "ImageHeight", "ThumbnailOffset", "ThumbnailLength", "ThumbnailImage",
    "GPSLatitude", "GPSLongitude", "GPSAltitude", "GPSPosition", "CreateDate",
    "MediaCreateDate", "CreationDate", "AndroidTimeZone", "Rotation",
};

/* The tags of exiflite a tag name may stand for, Composite tags built from
 * it included (Composite DateTimeOriginal from DateCreated and
 * TimeCreated, the GPS tags from their references). */
static unsigned long hdrp_bits(const char* name, size_t n)
{
    static const struct { const char* name; unsigned long bits; } extra[] = {
        { "DateCreated", 1ul << EXL_T_DATETIMEORIGINAL },
        { "TimeCreated", 1ul << EXL_T_DATETIMEORIGINAL },
        { "GPSLatitudeRef", (1ul << EXL_T_GPSLATITUDE) | (1ul << EXL_T_GPSPOSITION) },
        { "GPSLongitudeRef", (1ul << EXL_T_GPSLONGITUDE) | (1ul << EXL_T_GPSPOSITION) },
        { "GPSAltitudeRef", 1ul << EXL_T_GPSALTITUDE },
        { "GPSLatitude", 1ul << EXL_T_GPSPOSITION },
        { "GPSLongitude", 1ul << EXL_T_GPSPOSITION },
    };
    unsigned long bits = 0;
    size_t        i;
    int           t;
    for (t = 0; t < EXL_T_COUNT; ++t)
        if (hdrp_ieq(name, n, hdrp_names[t]))
            bits |= 1ul << t;
    for (i = 0; i < sizeof extra / sizeof extra[0]; ++i)
        if (hdrp_ieq(name, n, extra[i].name))
            bits |= extra[i].bits;
    return bits;
}

/* HandleTag of a text tag in Google::HDRPMakerNote: a key of the table
 * keeps its name (none of exiflite's); any other gets the name
 * MakeTagInfo forms. buf holds 2 * n + 8 bytes. Returns 0 for a special
 * key of the table, which HandleTag would misread. */
static int hdrp_tag(const char* tag, size_t n, char* buf, unsigned long* names)
{
    char*  a = buf;
    char*  b = buf + n + 4;
    size_t i, an = 0, bn;
    for (i = 0; i < sizeof hdrp_special / sizeof hdrp_special[0]; ++i)
        if (hdrp_is(tag, n, hdrp_special[i]))
            return 0;
    for (i = 0; i < sizeof hdrp_keys / sizeof hdrp_keys[0]; ++i)
        if (hdrp_is(tag, n, hdrp_keys[i]))
            return 1;
    /* s/([A-Z]) ([A-Z][ A-Z])/${1}_$2/g (keeps the length) */
    for (i = 0; i < n;) {
        if (i + 3 < n && hdrp_upper((unsigned char)tag[i]) && tag[i + 1] == ' '
            && hdrp_upper((unsigned char)tag[i + 2])
            && (tag[i + 3] == ' ' || hdrp_upper((unsigned char)tag[i + 3]))) {
            a[an++] = tag[i];
            a[an++] = '_';
            a[an++] = tag[i + 2];
            a[an++] = tag[i + 3];
            i += 4;
        } else {
            a[an++] = tag[i++];
        }
    }
    /* s/([^A-Za-z])([a-z])/$1\u$2/g (keeps the length) */
    for (i = 0, bn = 0; i < an;) {
        if (i + 1 < an && !hdrp_alpha((unsigned char)a[i]) && hdrp_lower((unsigned char)a[i + 1])) {
            b[bn++] = a[i];
            b[bn++] = (char)(a[i + 1] - 32);
            i += 2;
        } else {
            b[bn++] = a[i++];
        }
    }
    /* s/([a-z])_([A-Z])/$1$2/g */
    for (i = 0, an = 0; i < bn;) {
        if (i + 2 < bn && hdrp_lower((unsigned char)b[i]) && b[i + 1] == '_'
            && hdrp_upper((unsigned char)b[i + 2])) {
            a[an++] = b[i];
            a[an++] = b[i + 2];
            i += 3;
        } else {
            a[an++] = b[i++];
        }
    }
    /* tr/-_a-zA-Z0-9//dc */
    for (i = 0, bn = 0; i < an; ++i)
        if (hdrp_word((unsigned char)a[i]) || a[i] == '-')
            b[bn++] = a[i];
    /* "Tag" in front of a short name or one starting with - or a digit
     * (no name of exiflite's starts with "Tag"); ucfirst */
    if (bn < 2 || b[0] == '-' || (b[0] >= '0' && b[0] <= '9'))
        return 1;
    if (hdrp_lower((unsigned char)b[0]))
        b[0] = (char)(b[0] - 32);
    *names |= hdrp_bits(b, bn);
    return 1;
}

/* ProcessHDRPMakerNote over d[0..n-1]: every tag name its lines may give.
 * Every name formed counts, also one HandleTag would not reach. Returns 0
 * when a line is not understood, -1 without memory. */
static int hdrp_text(const char* d, size_t n, unsigned long* names)
{
    size_t p = 0;
    char*  buf = (char*)malloc(2 * n + 8);
    int    ok = 1;
    if (!buf)
        return -1;
    while (p < n && ok) {
        size_t s, e, k, colon;
        /* /^ ?([A-Z].*)$/mg: a line starting with one optional space and
         * a capital letter */
        if (p > 0 && d[p - 1] != '\n') {
            const char* nl = (const char*)memchr(d + p, '\n', n - p);
            if (!nl)
                break;
            p = (size_t)(nl - d) + 1;
            continue;
        }
        s = p;
        if (s < n && d[s] == ' ' && s + 1 < n && hdrp_upper((unsigned char)d[s + 1]))
            ++s;
        if (s >= n || !hdrp_upper((unsigned char)d[s])) {
            ++p;
            continue;
        }
        for (e = s; e < n && d[e] != '\n'; ++e)
            ;
        p = e;
        /* a tag: the line has a ':' or is a single word; else
         * ProcessingNotes */
        colon = e;
        for (k = s; k < e; ++k)
            if (d[k] == ':') {
                colon = k;
                break;
            }
        if (colon == e) {
            for (k = s; k < e && hdrp_word((unsigned char)d[k]); ++k)
                ;
            if (k < e)
                continue;
        } else if (colon - s >= 9 && memcmp(d + colon - 9, " (base64)", 9) == 0) {
            /* s/( \(base64\))?: ?(.*)// takes the " (base64)" too */
            colon -= 9;
        }
        ok = hdrp_tag(d + s, colon - s, buf, names);
    }
    free(buf);
    return ok;
}

/* The maker notes in raw[0..len-1] (malloc'ed; freed here), "HDRP" and
 * the version byte first. */
static int hdrp_read(uint8_t* raw, size_t len, int* ver, unsigned long* names)
{
    uint8_t* text;
    size_t   tlen;
    int      rc, owned, ok;
    if (len < 5 || memcmp(raw, "HDRP", 4) != 0 || (raw[4] != 2 && raw[4] != 3)) {
        free(raw);
        return EXL_OK;   /* "Unrecognized HDRP format": nothing read */
    }
    *ver = raw[4];
    if (*ver == 3) {
        free(raw);
        return EXL_OK;   /* the protobuf: fixed tags */
    }
    hdrp_decrypt(raw + 5, len - 5);
    rc = hdrp_gunzip(raw + 5, len - 5, &text, &tlen, &owned);
    if (rc != EXL_OK || !text) {
        free(raw);
        return rc;       /* (no text: Gunzip failed, nothing read) */
    }
    ok = hdrp_text((const char*)text, tlen, names);
    if (owned)
        free(text);
    free(raw);
    return ok < 0 ? EXL_NOMEM : ok ? EXL_OK : EXL_STOP;
}

EXIFLITE_PRIVATE int hdrp_scan(const char* v, size_t n, int* ver, unsigned long* names)
{
    uint8_t* raw;
    *ver = 0;
    *names = 0;
    /* (raw maker note data rather than base64 text: not looked into) */
    if (n >= 5 && memcmp(v, "HDRP", 4) == 0 && (v[4] == 2 || v[4] == 3))
        return EXL_STOP;
    /* the header first: the first 8 characters give "HDRP", the version
     * and a byte; version 3 needs nothing more */
    {
        uint8_t head[8];
        size_t  i, k = 0, hn;
        for (i = 0; i < n && k < 8; ++i) {
            int c = hdrp_b64[(unsigned char)v[i]];
            if (c == -2)
                continue;
            if (c < 0)
                break;
            ++k;
        }
        hn = hdrp_decode_base64(v, i, head);
        if (hn < 5 || memcmp(head, "HDRP", 4) != 0 || (head[4] != 2 && head[4] != 3))
            return EXL_OK;   /* "Unrecognized HDRP format": nothing read */
        if (head[4] == 3) {
            *ver = 3;
            return EXL_OK;   /* the protobuf: fixed tags */
        }
    }
    if (!(raw = (uint8_t*)malloc(n * 3 / 4 + 8)))
        return EXL_NOMEM;
    return hdrp_read(raw, hdrp_decode_base64(v, n, raw), ver, names);
}

EXIFLITE_PRIVATE int hdrp_scan_raw(const uint8_t* d, size_t n, int* ver, unsigned long* names)
{
    uint8_t* raw;
    *ver = 0;
    *names = 0;
    if (n >= 5 && memcmp(d, "HDRP", 4) == 0 && d[4] == 3) {
        *ver = 3;
        return EXL_OK;   /* the protobuf: fixed tags */
    }
    if (!(raw = (uint8_t*)malloc(n + 1)))
        return EXL_NOMEM;
    memcpy(raw, d, n);
    return hdrp_read(raw, n, ver, names);
}
