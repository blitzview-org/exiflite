/* exiflite -- the TIFF structure of an EXIF block: IFD0, the Exif sub-IFD,
 * IFD1 and the GPS IFD; InteropIFDs and IFDs after IFD1 are only looked
 * through for tags that bear on the dates.
 *
 * Works on a block held as a whole (an APP1 "Exif" segment is at most
 * 64 KB). Where ExifTool's handling of an odd structure is known and
 * simple, it is followed (an entry with an invalid format is skipped, a
 * DateTimeOriginal in IFD0 counts). Everything else unusual fails the file
 * -- a value outside the block, a second ExifOffset, a DateTimeOriginal in
 * IFD1, a maker note with a date of its own, a metadata container in an IFD
 * -- since the full reader may read something there that this walk does
 * not.
 */
#include "internal.h"

#include <string.h>

typedef struct tiff_walk {
    exl_ctx*       c;
    const uint8_t* d;          /* the TIFF header */
    size_t         len;        /* bytes of the block */
    int64_t        base;       /* file offset of d */
    int            be;
    exl_exif*      out;
    uint32_t       ifd0, exif_ifd;
    uint32_t       dirs[8];    /* offsets of the other directories pointed to */
    int            ndirs;
    unsigned       orient[2];  /* Orientation in IFD0 and IFD1 */
    int            has_orient[2];
    /* where ExifTool finds each tag (tiff_key), which sets the order it
     * lists them in */
    uint32_t       exif_at;    /* index of the ExifOffset entry in IFD0 */
    uint32_t       n0;         /* entries in IFD0 */
    uint64_t       orient_key[2], dto_key[2], offset_time_key, thumb_off_key, thumb_len_key;
    int            ifd1_priority; /* IFD1 says it is the full-resolution image */
    const uint8_t* offset_time; /* OffsetTimeOriginal (ExifIFD) */
    uint32_t       offset_time_len;
    uint32_t       thumb_off, thumb_len;
    int            has_thumb_off, has_thumb_len;
    const uint8_t* dto[2];     /* DateTimeOriginal in IFD0 and ExifIFD */
    uint32_t       dto_len[2];
    int            dto_ifd0_last; /* IFD0's comes after its ExifOffset entry */
    int            dto_elsewhere;
    const uint8_t* create[2];  /* CreateDate in IFD0 and ExifIFD */
    uint32_t       create_len[2];
    uint64_t       create_key[2];
    int            create_ifd0_last;
    uint32_t       interop[8]; /* InteropIFD offsets met */
    int            ninterop;
    uint32_t       ifd1_next;  /* the link after IFD1 (IFD2 ...) */
    /* the GPS IFD (pointer 0x8825 in IFD0) and its tags 1..6 */
    uint32_t       gps_ifd, gps_at;
    int            gps_ptrs;   /* GPS pointers seen in any IFD */
    const char*    gps_bad;    /* why the GPS tags are not certain */
    struct tiff_gps_entry {
        int      has;
        uint16_t type;
        uint32_t cnt;
        uint64_t voff, key;
    } gps[7];
    const char*    makernote;  /* the maker note has a DateTimeOriginal */
    int            mn_orient;  /* the maker note may have an Orientation */
    int            hdrp3;      /* Google HDR+ maker note version 3: CreateDate */
} tiff_walk;

static int tiff_in(const tiff_walk* w, uint64_t off, uint64_t n)
{
    return off <= w->len && n <= w->len - off;
}

/* Maker notes whose tag tables define a DateTimeOriginal of their own; the
 * full reader lets that one replace the Exif value. Recognized the way
 * ExifTool picks the maker note table: by the first bytes of the value. */
static const char* tiff_makernote_with_date(const uint8_t* v, size_t n)
{
    if (n >= 6 && memcmp(v, "IIII", 4) == 0 && (v[4] == 2 || v[4] == 3) && v[5] == 0)
        return "Kodak type 9 maker note";
    if (n >= 2 && v[0] == 0x01 && v[1] == 0xf1)
        return "Reconyx maker note";
    if (n >= 7 && memcmp(v, "RECONYX", 7) == 0)
        return "Reconyx maker note";
    if (n >= 8 && ((memcmp(v, "IIII", 4) == 0 && memcmp(v + 5, "waR", 3) == 0)
                   || memcmp(v, "MMMMRaw", 7) == 0))
        return "PhaseOne maker note";
    return NULL;
}

/* An ASCII value as ExifTool keeps it: cut at the first NUL, nothing else
 * (leading and trailing spaces stay, so does a control character). */
static void tiff_ascii(const uint8_t* src, size_t n, const char** s, size_t* len)
{
    size_t i;
    for (i = 0; i < n && src[i] != 0; ++i) {}
    *s = (const char*)src;
    *len = i;
}

/* Leica maker notes read with ExifTool's Panasonic::Leica5 table
 * (MakerNoteLeica5 and MakerNoteLeica8) can hold a CameraIFD (tag 0x05ff,
 * Leica Q3, SL3), whose Orientation has the normal priority and so
 * replaces IFD0's (priority 0). Any 0x05ff entry counts, in either byte
 * order (ExifTool guesses it). */
static int tiff_makernote_orientation(const tiff_walk* w, uint64_t off, uint64_t n)
{
    static const char kinds[] = "\x01\x04\x05\x06\x07\x10\x1a\x08\x09\x0a";
    const uint8_t*    v = w->d + off;
    int               be;

    if (n < 10 || memcmp(v, "LEICA\0", 6) != 0 || v[7] != 0 || v[6] == 0
        || !memchr(kinds, v[6], sizeof kinds - 1))
        return 0;
    for (be = 0; be < 2; ++be) {
        uint32_t cnt = exl_rd16(v + 8, be), i;
        if (10 + 12ull * cnt > n)
            continue;
        for (i = 0; i < cnt; ++i)
            if (exl_rd16(v + 10 + 12u * i, be) == 0x05ff)
                return 1;
    }
    return 0;
}

static const char* const tiff_orientation[9] = {
    NULL,
    "Horizontal (normal)",
    "Mirror horizontal",
    "Rotate 180",
    "Mirror vertical",
    "Mirror horizontal and rotate 270 CW",
    "Rotate 90 CW",
    "Mirror horizontal and rotate 90 CW",
    "Rotate 270 CW",
};

static int tiff_emit_orientation(exl_ctx* c, unsigned v, const char* g1)
{
    char   num[24], text[40];
    size_t nn = num_u64(num, v), tn;
    if (v >= 1 && v <= 8) {
        tn = strlen(tiff_orientation[v]);
        memcpy(text, tiff_orientation[v], tn + 1);
    } else {
        memcpy(text, "Unknown (", 9);
        memcpy(text + 9, num, nn);
        text[9 + nn] = ')';
        tn = 10 + nn;
        text[tn] = 0;
    }
    return exl_emit(c, EXL_T_ORIENTATION, "EXIF", g1, text, tn, num, nn);
}

/* The position of entry i of a directory in ExifTool's reading order: it
 * reads IFD0's entries in order, a sub-IFD when it meets the pointer to
 * it, and IFD1 after IFD0. */
static uint64_t tiff_key(const tiff_walk* w, int which, uint32_t i)
{
    if (which == 0)
        return (uint64_t)i << 17;
    return ((uint64_t)(which == 1 ? w->exif_at : which == 3 ? w->gps_at : w->n0) << 17) + i + 1;
}

/* Bytes per value of each TIFF format code (129: UTF-8). */
static uint32_t tiff_format_size(uint16_t type)
{
    static const uint8_t size[14] = { 0, 1, 1, 2, 4, 8, 1, 1, 2, 4, 8, 4, 8, 4 };
    return type == 129 ? 1 : type <= 13 ? size[type] : 0;
}

/* ---------------------------------------------------------------------------
 * Tags of other names. Exif tags ExifTool reads as further directories that
 * this walk does not read, or that give tags the names of their contents,
 * may hold any date (DateTimeOriginal, CreateDate ...).
 */

/* Xiaomi's JSON (0x9999): ExifTool names a tag after its key path (each
 * nested key appended with its first letter upper-cased, then only
 * [-_A-Za-z0-9] kept). Whether a key path spells one of the date names (or
 * DateCreated, for the Composite DateTimeOriginal); -1 when the JSON is not
 * read here. */
static const char* const tiff_date_names[] = {
    "DateTimeOriginal", "OffsetTimeOriginal", "CreateDate", "MediaCreateDate", "CreationDate",
    "DateCreated",
};

typedef struct tiff_json {
    const uint8_t* p;
    const uint8_t* e;
    char           name[48];   /* the tag name so far, filtered; overlong = no match */
    size_t         len;
    int            over;
    int            found;
} tiff_json;

static void tiff_json_ws(tiff_json* j)
{
    while (j->p < j->e && (*j->p == ' ' || *j->p == '\t' || *j->p == '\n' || *j->p == '\r'))
        ++j->p;
}

/* A string: p at the opening quote. Keys must be plain (no escape). */
static int tiff_json_string(tiff_json* j, const uint8_t** s, size_t* n, int key)
{
    const uint8_t* b = ++j->p;
    while (j->p < j->e && *j->p != '"') {
        if (*j->p < 0x20)
            return 0;
        if (*j->p == '\\') {
            if (key || j->p + 1 >= j->e)
                return 0;
            ++j->p;
        }
        ++j->p;
    }
    if (j->p >= j->e)
        return 0;
    *s = b;
    *n = (size_t)(j->p - b);
    ++j->p;
    return 1;
}

static int tiff_json_letter(int c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

/* The tag name of key path name + key, compared with the date names. */
static void tiff_json_check(tiff_json* j)
{
    size_t k, i;
    if (j->over || j->len < 2 || !tiff_json_letter((unsigned char)j->name[0]))
        return;
    for (k = 0; k < sizeof tiff_date_names / sizeof tiff_date_names[0]; ++k) {
        const char* t = tiff_date_names[k];
        if (strlen(t) != j->len)
            continue;
        for (i = 0; i < j->len; ++i) {
            int a = (unsigned char)j->name[i], b = (unsigned char)t[i];
            if (a >= 'A' && a <= 'Z') a += 'a' - 'A';
            if (b >= 'A' && b <= 'Z') b += 'a' - 'A';
            if (a != b)
                break;
        }
        if (i == j->len)
            j->found = 1;
    }
}

static int tiff_json_value(tiff_json* j, int depth);

/* Appends key s[0..n-1] to the name (ExifTool's ProcessTag: '_' between a
 * trailing and a leading digit, the key's first letter upper-cased --
 * irrelevant here, names compare ignoring case). */
static void tiff_json_push(tiff_json* j, const uint8_t* s, size_t n)
{
    size_t i;
    if (j->len > 0 && n > 0 && s[0] >= '0' && s[0] <= '9' && j->name[j->len - 1] >= '0'
        && j->name[j->len - 1] <= '9') {
        if (j->len == sizeof j->name)
            j->over = 1;
        else
            j->name[j->len++] = '_';
    }
    for (i = 0; i < n; ++i) {
        int c = s[i] == ':' ? '_' : s[i];
        if (!(tiff_json_letter(c) || (c >= '0' && c <= '9') || c == '-' || c == '_'))
            continue;
        if (j->len == sizeof j->name)
            j->over = 1;
        else
            j->name[j->len++] = (char)c;
    }
}

static int tiff_json_object(tiff_json* j, int depth)
{
    size_t save_len = j->len;
    int    save_over = j->over;
    ++j->p;
    tiff_json_ws(j);
    if (j->p < j->e && *j->p == '}') {
        ++j->p;
        return 1;
    }
    for (;;) {
        const uint8_t* k;
        size_t         n;
        tiff_json_ws(j);
        if (j->p >= j->e || *j->p != '"' || !tiff_json_string(j, &k, &n, 1))
            return 0;
        tiff_json_ws(j);
        if (j->p >= j->e || *j->p != ':')
            return 0;
        ++j->p;
        tiff_json_push(j, k, n);
        tiff_json_check(j);   /* (also a structure of that name, -struct) */
        if (!tiff_json_value(j, depth + 1))
            return 0;
        j->len = save_len;
        j->over = save_over;
        tiff_json_ws(j);
        if (j->p < j->e && *j->p == ',') {
            ++j->p;
            continue;
        }
        if (j->p < j->e && *j->p == '}') {
            ++j->p;
            return 1;
        }
        return 0;
    }
}

/* A value under the current name: a scalar is a tag of that name, an
 * object adds its keys, an array repeats the name. */
static int tiff_json_value(tiff_json* j, int depth)
{
    const uint8_t* s;
    size_t         n;
    if (depth > 16)
        return 0;
    tiff_json_ws(j);
    if (j->p >= j->e)
        return 0;
    if (*j->p == '{')
        return tiff_json_object(j, depth);
    if (*j->p == '[') {
        ++j->p;
        tiff_json_ws(j);
        if (j->p < j->e && *j->p == ']') {
            ++j->p;
            return 1;
        }
        for (;;) {
            if (!tiff_json_value(j, depth + 1))
                return 0;
            tiff_json_ws(j);
            if (j->p < j->e && *j->p == ',') {
                ++j->p;
                continue;
            }
            if (j->p < j->e && *j->p == ']') {
                ++j->p;
                return 1;
            }
            return 0;
        }
    }
    if (*j->p == '"') {
        if (!tiff_json_string(j, &s, &n, 0))
            return 0;
    } else {
        /* a number, true, false or null */
        const uint8_t* b = j->p;
        while (j->p < j->e && ((*j->p >= '0' && *j->p <= '9') || tiff_json_letter(*j->p)
                               || *j->p == '-' || *j->p == '+' || *j->p == '.'))
            ++j->p;
        if (j->p == b)
            return 0;
    }
    tiff_json_check(j);
    return 1;
}

/* 1: some key path is named like a date tag; 0: none; -1: not read. */
static int tiff_json_dates(const uint8_t* p, size_t n)
{
    tiff_json j;
    memset(&j, 0, sizeof j);
    j.p = p;
    j.e = p + n;
    /* ExifTool cuts nothing; a trailing NUL (a string value) is allowed */
    while (j.e > j.p && j.e[-1] == 0)
        --j.e;
    tiff_json_ws(&j);
    if (j.p >= j.e)
        return 0;   /* nothing (a zero value of another camera): no tags */
    if (*j.p != '{' || !tiff_json_object(&j, 0))
        return -1;
    tiff_json_ws(&j);
    if (j.p != j.e)
        return -1;
    return j.found;
}

/* Exif tags ExifTool follows into a directory this walk does not read, or
 * reads as a container that names its tags after their content. Returns
 * the reason or NULL. */
static const char* tiff_date_risk(uint16_t tag)
{
    switch (tag) {
    case 0x014a: case 0x0190: case 0xc6f5: case 0xc51b:
        return "a further EXIF directory";
    case 0x8290: return "Kodak IFD";
    case 0x8606: case 0x888a: return "Leaf data";
    case 0xc519: return "Hasselblad XML";
    case 0xcd41: return "JUMBF in EXIF";
    case 0xcea1: return "SEAL in EXIF";
    case 0x935c: return "Photoshop document data in EXIF";
    case 0x8568: return "IPTC in EXIF";   /* (DateCreated: Composite DateTimeOriginal) */
    case 0xc68f: case 0xc691: return "ICC profile in EXIF";
    default:
        if (tag >= 0xfde8 && tag <= 0xfe58)
            return "Photoshop text tag in EXIF";   /* named after its text */
        return NULL;
    }
}

/* Walks one IFD. which: 0 = IFD0, 1 = Exif sub-IFD, 2 = IFD1 (3, the GPS
 * IFD, has tiff_gps_ifd). *next gets
 * the link to the next IFD (IFD0 only). Returns EXL_OK, EXL_STOP (the file
 * failed) or EXL_NOMEM. */
static int tiff_ifd(tiff_walk* w, uint32_t off, int which, uint32_t* next)
{
    exl_ctx* c = w->c;
    uint16_t n, i;
    int      warn = 0, seen_exif_offset = 0;

    if (!tiff_in(w, off, 2))
        return exl_fail(c, "IFD outside the EXIF block"), EXL_STOP;
    n = exl_rd16(w->d + off, w->be);
    if (which == 0)
        w->n0 = n;
    if (!tiff_in(w, off, 2 + 12u * n))
        return exl_fail(c, "IFD outside the EXIF block"), EXL_STOP;

    for (i = 0; i < n; ++i) {
        const uint8_t* e = w->d + off + 2 + 12u * i;
        uint16_t tag = exl_rd16(e, w->be), type = exl_rd16(e + 2, w->be);
        uint32_t cnt = exl_rd32(e + 4, w->be);
        uint32_t v32 = exl_rd32(e + 8, w->be);
        uint32_t vint = type == 1 ? e[8] : type == 3 ? exl_rd16(e + 8, w->be) : v32;
        uint64_t size = (uint64_t)cnt * tiff_format_size(type);
        uint64_t voff = size <= 4 ? (uint64_t)(e + 8 - w->d) : v32;

        /* ExifTool gives up on a directory after more than 10 warnings.
         * Counted here are the entries that may warn: an invalid format,
         * a value outside the block, at the TIFF header or over the
         * directory itself -- not all of them do, so this fails early
         * rather than guess where ExifTool stops. */
        if (warn > 10)
            return exl_fail(c, "too many odd IFD entries"), EXL_STOP;
        /* ExifTool skips an entry with an invalid format code, and ignores
         * the whole directory when it is the first one (Sony ILCE models
         * excepted, which only a directory after IFD0 can know) */
        if (tiff_format_size(type) == 0) {
            if (i > 0) {
                warn += type != 0;
                continue;
            }
            if (which != 0)
                return exl_fail(c, "invalid first entry in a sub-IFD"), EXL_STOP;
            if (next)
                *next = 0;
            return EXL_OK;
        }
        if (size > 4 && (!tiff_in(w, voff, size) || voff < 8
                         || (voff < off + 2 + 12u * n && voff + size > off)))
            ++warn;

        if (tag == 0x9003 && which == 2)
            w->dto_elsewhere = 1;
        /* the GPS IFD: read where IFD0 points at it; another pointer (a
         * second one, or one in a sub-IFD) is a GPS directory this walk
         * does not read */
        if (tag == 0x8825) {
            if (which == 0 && !w->gps_ptrs && cnt == 1 && (type == 4 || type == 13)) {
                w->gps_ifd = v32;
                w->gps_at = i;
            } else {
                w->gps_bad = "a GPS directory not pointed at by IFD0";
            }
            w->gps_ptrs++;
        }
        if (tag == 0xC519 && which == 0)
            w->gps_bad = "Hasselblad XML in IFD0";      /* may hold a location */
        /* pointers to further directories (GPS, Interop, SubIFDs) */
        if ((tag == 0x8825 || tag == 0xA005 || tag == 0x014A) && cnt >= 1
            && w->ndirs < (int)(sizeof w->dirs / sizeof w->dirs[0]))
            w->dirs[w->ndirs++] = v32;

        /* the date tags: what else may hold them */
        {
            const char* risk = tiff_date_risk(tag);
            if (risk)
                exl_doubt_dates(c, risk);
        }
        if (tag == 0xA005) {
            if (w->ninterop < (int)(sizeof w->interop / sizeof w->interop[0]))
                w->interop[w->ninterop++] = v32;
            else
                exl_doubt_dates(c, "too many InteropIFDs");
        }
        if (which != 0 && tag == 0x8769)
            exl_doubt_dates(c, "an ExifOffset outside IFD0");
        /* Metadata containers inside the TIFF, in whatever IFD: the full
         * reader takes Keywords, Subject and dates from these too, this
         * walk does not. */
        if (tag == 0x83BB)
            return exl_fail(c, "IPTC-NAA in EXIF"), EXL_STOP;
        if (tag == 0x8649)
            return exl_fail(c, "Photoshop IRB in EXIF"), EXL_STOP;
        if (tag == 0x02BC)
            return exl_fail(c, "XMP in EXIF"), EXL_STOP;
        if (tag == 0x927C) {
            /* Google's HDR+ maker note (hdrp.c): version 3 has a CreateDate
             * of priority 0 (EXIF's wins), version 2 names tags after its
             * text */
            if (tiff_in(w, voff, 5) && memcmp(w->d + voff, "HDRP", 4) == 0
                && (w->d[voff + 4] == 2 || w->d[voff + 4] == 3)) {
                int           ver, t, rc = EXL_STOP;
                unsigned long names = 0;
                if (tiff_in(w, voff, cnt))
                    rc = hdrp_scan_raw(w->d + voff, (size_t)cnt, &ver, &names);
                if (rc == EXL_NOMEM)
                    return rc;
                if (rc == EXL_OK && ver == 3)
                    w->hdrp3 = 1;
                for (t = 0; t < EXL_T_COUNT; ++t)
                    if (rc != EXL_OK || (names & (1ul << t)))
                        exl_doubt(c, t, rc != EXL_OK ? "Google HDR+ maker note not looked into"
                                                     : "tag name in the Google HDR+ maker note");
            } else if (!tiff_in(w, voff, 5) && cnt >= 5)
                exl_doubt(c, EXL_T_CREATEDATE, "MakerNote outside the EXIF block");
            /* a maker note outside the Exif sub-IFD: ExifTool reads it too */
            if (which != 1 && !w->makernote && tiff_in(w, voff, cnt < 16 ? cnt : 16))
                w->makernote = tiff_makernote_with_date(w->d + voff, cnt < 16 ? cnt : 16);
        }
        if (tag == 0x8773) {
            const char* why = tiff_in(w, voff, size) ? jpeg_icc_names(w->d + voff, (size_t)size)
                                                     : "ICC profile outside the EXIF block";
            if (why)
                exl_doubt_dates(c, why);
        }
        if (tag == 0x9999) {
            if (!tiff_in(w, voff, size))
                exl_doubt_dates(c, "Xiaomi JSON not read");
            else if (tiff_json_dates(w->d + voff, (size_t)size) != 0)
                exl_doubt_dates(c, "Xiaomi JSON with a date name");
        }
        if (tag == 0x9004) {
            if (which == 2) {
                exl_doubt(c, EXL_T_CREATEDATE, "CreateDate in IFD1");
            } else if (type != 2) {
                exl_doubt(c, EXL_T_CREATEDATE, "CreateDate not ASCII");
            } else if (!tiff_in(w, voff, cnt)
                       || (size > 4 && (voff < 8 || (voff < off + 2 + 12u * n && voff + size > off)))) {
                exl_doubt(c, EXL_T_CREATEDATE, "CreateDate at an odd offset");
            } else if (w->create[which]) {
                exl_doubt(c, EXL_T_CREATEDATE, "duplicate CreateDate");
            } else {
                w->create[which] = w->d + voff;
                w->create_len[which] = cnt;
                w->create_key[which] = tiff_key(w, which, i);
                if (which == 0)
                    w->create_ifd0_last = seen_exif_offset;
            }
        }
        if (tag == 0x9011 && which != 1)
            exl_doubt(c, EXL_T_OFFSETTIMEORIGINAL, "OffsetTimeOriginal outside the Exif sub-IFD");
        if (tag == 0x0112) {
            if (which == 1)
                exl_doubt(c, EXL_T_ORIENTATION, "Orientation in the Exif sub-IFD");
            else {
                if ((type != 1 && type != 3 && type != 4) || cnt != 1)
                    return exl_fail(c, "Orientation not a single unsigned integer"), EXL_STOP;
                w->orient[which == 2] = vint;
                w->orient_key[which == 2] = tiff_key(w, which, i);
                w->has_orient[which == 2] = 1;
            }
        }
        if (which == 2 && ((tag == 0x00FE && v32 == 0) || (tag == 0x00FF && vint == 1)))
            w->ifd1_priority = 1;

        if (tag == 0x9003 && which != 2) {
            /* kept until the walk is done: which one ExifTool reports
             * depends on the order (see tiff_emit_dates) */
            if (type != 2)
                return exl_fail(c, "date tag not ASCII"), EXL_STOP;
            if (!tiff_in(w, voff, cnt))
                return exl_fail(c, "date value outside the EXIF block"), EXL_STOP;
            if (size > 4 && (voff < 8 || (voff < off + 2 + 12u * n && voff + size > off)))
                return exl_fail(c, "suspicious DateTimeOriginal offset"), EXL_STOP;
            if (w->dto[which])
                return exl_fail(c, "duplicate DateTimeOriginal"), EXL_STOP;
            w->dto[which] = w->d + voff;
            w->dto_len[which] = cnt;
            w->dto_key[which] = tiff_key(w, which, i);
            if (which == 0)
                w->dto_ifd0_last = seen_exif_offset;
        }

        if (which == 0) {
            if (tag == 0x8769) {
                if (cnt != 1 || w->exif_ifd)
                    return exl_fail(c, "odd ExifOffset entry"), EXL_STOP;
                w->exif_ifd = v32;
                w->exif_at = i;
                seen_exif_offset = 1;
            } else if (tag == 0x010F && type == 2) {
                size_t mn = cnt < sizeof w->out->make - 1 ? cnt : sizeof w->out->make - 1;
                if (!tiff_in(w, voff, mn))
                    return exl_fail(c, "Make outside the EXIF block"), EXL_STOP;
                memcpy(w->out->make, w->d + voff, mn);
                w->out->make[mn] = 0;
            }
        } else if (which == 1) {
            if (tag == 0x927C) {
                size_t mn = cnt < 16 ? cnt : 16;
                if (!tiff_in(w, voff, mn))
                    return exl_fail(c, "MakerNote outside the EXIF block"), EXL_STOP;
                if (!w->makernote)
                    w->makernote = tiff_makernote_with_date(w->d + voff, mn);
                if (tiff_in(w, voff, cnt))
                    w->mn_orient = tiff_makernote_orientation(w, voff, cnt);
                else if (cnt >= 6 && memcmp(w->d + voff, "LEICA\0", 6) == 0)
                    return exl_fail(c, "Leica maker note outside the EXIF block"), EXL_STOP;
            }
            if (tag == 0x9011) {
                if (type != 2)
                    return exl_fail(c, "date tag not ASCII"), EXL_STOP;
                if (!tiff_in(w, voff, cnt))
                    return exl_fail(c, "date value outside the EXIF block"), EXL_STOP;
                /* (ExifTool skips a value at a suspicious offset) */
                if (size > 4 && (voff < 8 || (voff < off + 2 + 12u * n && voff + size > off)))
                    exl_doubt(c, EXL_T_OFFSETTIMEORIGINAL, "OffsetTimeOriginal at an odd offset");
                w->offset_time = w->d + voff;
                w->offset_time_len = cnt;
                w->offset_time_key = tiff_key(w, which, i);
            }
        } else {
            if (tag == 0x0201) {
                if (cnt != 1)
                    return exl_fail(c, "odd ThumbnailOffset entry"), EXL_STOP;
                w->thumb_off = vint;
                w->thumb_off_key = tiff_key(w, which, i);
                w->has_thumb_off = 1;
            } else if (tag == 0x0202) {
                if (cnt != 1)
                    return exl_fail(c, "odd ThumbnailLength entry"), EXL_STOP;
                w->thumb_len = vint;
                w->thumb_len_key = tiff_key(w, which, i);
                w->has_thumb_len = 1;
            }
        }
    }
    if (next) {
        /* the link to the next IFD; a block that ends right after the
         * entries has no IFD1 */
        uint32_t lo = off + 2 + 12u * n;
        *next = tiff_in(w, lo, 4) ? exl_rd32(w->d + lo, w->be) : 0;
    }
    return EXL_OK;
}


/* ---------------------------------------------------------------------------
 * GPS. ExifTool's chain for a coordinate, reproduced step by step since
 * every step rounds: each rational to "%.10g" text (GetRational64u), the
 * texts joined and read back as numbers (ToDegrees), d + (m + s/60) / 60;
 * Composite GPSLatitude/GPSLongitude add the sign from the reference
 * (S, W); -n prints the number as Perl does ("%.15g"), the printed value is
 * ToDMS: "%d deg %d' %.2f\"" with the seconds rounded first and a carry
 * when they round to 60.
 */

/* The GPS IFD. Unlike the other directories, anything odd here only
 * makes the GPS tags uncertain (w->gps_bad). */
static void tiff_gps_ifd(tiff_walk* w)
{
    uint32_t off = w->gps_ifd;
    uint16_t n, i;
    int      warn = 0;

    if (off < 8 || !tiff_in(w, off, 2) || !tiff_in(w, off, 2 + 12u * exl_rd16(w->d + off, w->be))) {
        w->gps_bad = "GPS IFD outside the EXIF block";
        return;
    }
    if (off == w->ifd0 || off == w->exif_ifd) {
        w->gps_bad = "GPS IFD shared with another directory";
        return;
    }
    n = exl_rd16(w->d + off, w->be);
    for (i = 0; i < n; ++i) {
        const uint8_t* e = w->d + off + 2 + 12u * i;
        uint16_t tag = exl_rd16(e, w->be), type = exl_rd16(e + 2, w->be);
        uint32_t cnt = exl_rd32(e + 4, w->be);
        uint64_t size = (uint64_t)cnt * tiff_format_size(type);
        uint64_t voff = size <= 4 ? (uint64_t)(e + 8 - w->d) : exl_rd32(e + 8, w->be);
        int      odd;

        if (warn > 10) {
            w->gps_bad = "too many odd GPS entries";
            return;
        }
        if (tiff_format_size(type) == 0) {
            if (i == 0) {
                /* ExifTool ignores the directory, unless the model is a
                 * Sony ILCE */
                w->gps_bad = "invalid first GPS entry";
                return;
            }
            warn += type != 0;
            continue;
        }
        odd = size > 4 && (!tiff_in(w, voff, size) || voff < 8
                           || (voff < off + 2 + 12u * n && voff + size > off));
        warn += odd;
        if (tag >= 1 && tag <= 6) {
            /* a second one replaces the first (equal priority) */
            struct tiff_gps_entry* g = &w->gps[tag];
            if (odd)
                w->gps_bad = "GPS value at an odd offset";
            g->has = 1;
            g->type = type;
            g->cnt = cnt;
            g->voff = voff;
            g->key = tiff_key(w, 3, i);
        }
    }
}

/* One rational of a GPS entry as ExifTool's "%.10g" text and its value
 * read back; 0 when the denominator is 0 ("inf", "undef"). */
static int tiff_gps_rational(const tiff_walk* w, uint64_t at, char* text, size_t* len, double* v)
{
    uint32_t num = exl_rd32(w->d + at, w->be), den = exl_rd32(w->d + at + 4, w->be);
    if (den == 0)
        return 0;
    *len = num_fmt_g(text, (double)num / (double)den, 10);
    return num_parse(text, *len, v);
}

/* ToDegrees of the coordinate entry g: 1, or 2 for ExifTool's empty value
 * (a rational with a zero denominator, "inf" or "undef"); 0 when not
 * certain. */
static int tiff_gps_degrees(tiff_walk* w, const struct tiff_gps_entry* g, double* deg)
{
    double   c[3] = { 0, 0, 0 };
    char     text[40];
    size_t   len;
    uint32_t k;
    if (g->type != 5 || g->cnt < 1 || g->cnt > 3) {
        w->gps_bad = "GPS coordinate not 1 to 3 rationals";
        return 0;
    }
    for (k = 0; k < g->cnt; ++k)
        if (exl_rd32(w->d + g->voff + 8u * k + 4, w->be) == 0)
            return 2;
    for (k = 0; k < g->cnt; ++k)
        if (!tiff_gps_rational(w, g->voff + 8u * k, text, &len, &c[k])) {
            w->gps_bad = "GPS coordinate not read back exactly";
            return 0;
        }
    *deg = c[0] + (c[1] + c[2] / 60) / 60;
    return 1;
}

/* Perl's int(): truncation, and an integer (no negative zero). */
static double tiff_int(double v)
{
    return (double)(int64_t)v;
}

/* ToDMS: "D deg M' S.SS\"" plus " N"/" S" (" E"/" W") when ref is given. */
EXIFLITE_PRIVATE size_t exl_gps_dms(char* out, double val, char ref)
{
    double c0, c1, c2;
    char   sec[40];
    size_t n, o;
    if (ref) {
        if (val < 0) {
            val = -val;
            ref = ref == 'N' ? 'S' : 'W';
        }
    } else if (val < 0) {
        val = -val;
    }
    c0 = tiff_int(val);
    c1 = tiff_int((val - c0) * 60);
    c2 = (val - c0 - c1 / 60) * 3600;
    /* the seconds as printed, and the carry when they reach 60 */
    n = num_fmt_f(sec, c2, 2);
    num_parse(sec, n, &c2);
    if (c2 >= 60) {
        c2 -= 60;
        if ((c1 += 1) >= 60) {
            c1 -= 60;
            c0 += 1;
        }
    }
    o = num_u64(out, (uint64_t)c0);
    memcpy(out + o, " deg ", 5);
    o += 5;
    o += num_u64(out + o, (uint64_t)c1);
    out[o++] = '\'';
    out[o++] = ' ';
    o += num_fmt_f(out + o, c2, 2);
    out[o++] = '"';
    if (ref) {
        out[o++] = ' ';
        out[o++] = ref;
    }
    out[o] = 0;
    return o;
}

/* A GPS tag ready to emit: its value, -n value, groups and position. */
typedef struct tiff_gps_out {
    int         t;
    int         has;
    uint64_t    key;          /* in the file; composites come last (core.c) */
    const char* g0;
    const char* g1;
    char        value[96];
    char        num[64];
} tiff_gps_out;

static size_t tiff_cat(char* dst, size_t o, const char* src)
{
    size_t n = strlen(src);
    memcpy(dst + o, src, n + 1);
    return o + n;
}

/* GPSLatitude / GPSLongitude: Composite with the reference, else the GPS
 * IFD's own (unsigned) tag. */
static void tiff_gps_coord(tiff_walk* w, tiff_gps_out* o, int t, int tag, char pos)
{
    const struct tiff_gps_entry* g = &w->gps[tag];
    const struct tiff_gps_entry* r = &w->gps[tag - 1];
    double                       deg = 0;
    int                          d;
    o->t = t;
    if (!g->has || (d = tiff_gps_degrees(w, g, &deg)) == 0)
        return;
    if (r->has) {
        const char* s;
        size_t      sl;
        if (r->type != 2 || !tiff_in(w, r->voff, r->cnt)) {
            w->gps_bad = "GPS reference not ASCII";
            return;
        }
        tiff_ascii(w->d + r->voff, r->cnt, &s, &sl);
        /* (an empty reference counts: no sign) */
        if (sl > 0 && (s[0] == (pos == 'N' ? 'S' : 'W') || s[0] == (pos == 'N' ? 's' : 'w'))) {
            if (d == 2) {
                w->gps_bad = "empty GPS coordinate with a negative reference";
                return;
            }
            /* 0 is an integer in Perl here and stays 0, printed with N/E */
            if (deg != 0)
                deg = -deg;
        }
        o->g0 = o->g1 = "Composite";
        o->key = UINT64_MAX;
        if (d == 1)
            exl_gps_dms(o->value, deg, pos);
    } else {
        o->g0 = "EXIF";
        o->g1 = "GPS";
        o->key = g->key;
        if (d == 1)
            exl_gps_dms(o->value, deg, 0);
    }
    if (d == 1)
        num_fmt_g(o->num, deg, 15);
    o->has = 1;
}

static const char* const tiff_altitude_ref[4] = {
    "Above Sea Level", "Below Sea Level",
    "Positive Sea Level (sea-level ref)", "Negative Sea Level (sea-level ref)",
};

/* GPSAltitude: Composite with GPSAltitudeRef, else the GPS IFD's own. */
static void tiff_gps_altitude(tiff_walk* w, tiff_gps_out* o)
{
    const struct tiff_gps_entry* g = &w->gps[6];
    const struct tiff_gps_entry* r = &w->gps[5];
    char                         text[40];
    size_t                       len, n;
    double                       v;
    o->t = EXL_T_GPSALTITUDE;
    if (!g->has)
        return;
    if (g->type != 5 || g->cnt != 1) {
        w->gps_bad = "GPS altitude not one rational";
        return;
    }
    if (exl_rd32(w->d + g->voff + 4, w->be) == 0) {
        /* "inf" or "undef": exiftool then lists GPSAltitude in -j output
         * but not in text output; not reproduced */
        w->gps_bad = "GPS altitude with a zero denominator";
        return;
    }
    if (!tiff_gps_rational(w, g->voff, text, &len, &v)) {
        w->gps_bad = "GPS altitude not read back exactly";
        return;
    }
    if (r->has) {
        int64_t        ref;
        double         a;
        const uint8_t* p = w->d + r->voff;
        /* ExifTool reads the reference in the format the file gives it
         * (Samsung phones write an int16u); one integer is understood */
        if (r->cnt != 1) {
            w->gps_bad = "GPS altitude reference not one value";
            return;
        }
        switch (r->type) {
        case 1:
        case 6:
            ref = p[0];
            break;
        case 3:
        case 8:
            ref = exl_rd16(p, w->be);
            break;
        case 4:
        case 9:
            ref = exl_rd32(p, w->be);
            break;
        default:
            w->gps_bad = "GPS altitude reference not an integer";
            return;
        }
        /* the signed formats: two's complement of 8, 16 or 32 bits */
        if (r->type >= 6) {
            int64_t m = (int64_t)1 << (8 * tiff_format_size(r->type) - 1);
            if (ref >= m)
                ref -= 2 * m;
        }
        /* -n: the value, negative (-abs) for a reference other than 0 */
        if (ref && v != 0)
            num_fmt_g(o->num, -v, 15);
        else if (ref)
            memcpy(o->num, "0", 2);
        else
            memcpy(o->num, text, len + 1);
        if (ref >= 0 && ref < 4) {
            /* int(value * 10) / 10 of the GPS value, the reference text */
            n = num_fmt_g(o->value, tiff_int(v * 10) / 10, 15);
            n = tiff_cat(o->value, n, " m ");
            tiff_cat(o->value, n, tiff_altitude_ref[ref]);
        } else {
            /* "Unknown (N)": from the signed value, Above/Below by sign */
            a = tiff_int((ref ? -v : v) * 10) / 10;
            n = num_fmt_g(o->value, a < 0 ? -a : a, 15);
            tiff_cat(o->value, n, a < 0 ? " m Below Sea Level" : " m Above Sea Level");
        }
        o->g0 = o->g1 = "Composite";
        o->key = UINT64_MAX;
    } else {
        memcpy(o->num, text, len + 1);
        n = tiff_cat(o->value, 0, text);
        tiff_cat(o->value, n, " m");
        o->g0 = "EXIF";
        o->g1 = "GPS";
        o->key = g->key;
    }
    o->has = 1;
}

/* The four GPS tags; GPSPosition joins latitude and longitude, whichever
 * form they have. */
static void tiff_gps(tiff_walk* w, tiff_gps_out out[4])
{
    size_t n;
    memset(out, 0, 4 * sizeof out[0]);
    if (w->gps_ifd)
        tiff_gps_ifd(w);
    tiff_gps_coord(w, &out[0], EXL_T_GPSLATITUDE, 2, 'N');
    tiff_gps_coord(w, &out[1], EXL_T_GPSLONGITUDE, 4, 'E');
    tiff_gps_altitude(w, &out[2]);
    out[3].t = EXL_T_GPSPOSITION;
    if (out[0].has && out[1].has && (out[0].num[0] || out[1].num[0])) {
        n = tiff_cat(out[3].num, 0, out[0].num);
        n = tiff_cat(out[3].num, n, " ");
        tiff_cat(out[3].num, n, out[1].num);
        n = tiff_cat(out[3].value, 0, out[0].value);
        n = tiff_cat(out[3].value, n, ", ");
        tiff_cat(out[3].value, n, out[1].value);
        out[3].g0 = out[3].g1 = "Composite";
        out[3].key = UINT64_MAX;
        out[3].has = 1;
    }
    if (w->gps_bad) {
        int k;
        for (k = 0; k < 4; ++k)
            exl_doubt(w->c, out[k].t, w->gps_bad);
    }
}

/* One tag found by the walk, emitted in ExifTool's reading order. */
typedef struct tiff_item {
    uint64_t            key;
    int                 t;
    const tiff_gps_out* gps;    /* a GPS tag, else NULL */
} tiff_item;

static int tiff_emit_item(tiff_walk* w, int t)
{
    exl_ctx*    c = w->c;
    char        buf[24];
    const char* s;
    size_t      n;
    int         k;

    switch (t) {
    case EXL_T_DATETIMEORIGINAL:
        /* of two DateTimeOriginal of equal priority the later one wins:
         * IFD0's when its entry follows the ExifOffset entry (as in a
         * sorted directory), else the sub-IFD's */
        k = w->dto[0] && (!w->dto[1] || w->dto_ifd0_last) ? 0 : 1;
        tiff_ascii(w->dto[k], w->dto_len[k], &s, &n);
        w->out->has_dto = 1;
        return exl_emit(c, t, "EXIF", k ? "ExifIFD" : "IFD0", s, n, NULL, 0);
    case EXL_T_OFFSETTIMEORIGINAL:
        tiff_ascii(w->offset_time, w->offset_time_len, &s, &n);
        w->out->has_oto = 1;
        return exl_emit(c, t, "EXIF", "ExifIFD", s, n, NULL, 0);
    case EXL_T_CREATEDATE:
        /* as DateTimeOriginal: of IFD0's and the sub-IFD's, the later */
        k = w->create[0] && (!w->create[1] || w->create_ifd0_last) ? 0 : 1;
        tiff_ascii(w->create[k], w->create_len[k], &s, &n);
        w->out->has_create = 1;
        return exl_emit(c, t, "EXIF", k ? "ExifIFD" : "IFD0", s, n, NULL, 0);
    case EXL_T_ORIENTATION:
        /* priority 0: the first one found wins (IFD0); without one in
         * IFD0, the IFD1 value is the answer */
        k = w->has_orient[0] ? 0 : 1;
        return tiff_emit_orientation(c, w->orient[k], k ? "IFD1" : "IFD0");
    case EXL_T_THUMBNAILOFFSET:
        n = num_u64(buf, (uint64_t)(w->base + (int64_t)w->thumb_off));
        return exl_emit(c, t, "EXIF", "IFD1", buf, n, NULL, 0);
    case EXL_T_THUMBNAILLENGTH:
        n = num_u64(buf, w->thumb_len);
        return exl_emit(c, t, "EXIF", "IFD1", buf, n, NULL, 0);
    default:
        return EXL_OK;
    }
}

/* Emits what the walk found, in the order ExifTool finds it, which is the
 * order it lists the tags in when none is requested. */
static int tiff_emit(tiff_walk* w)
{
    tiff_item    items[10], tmp;
    tiff_gps_out gps[4];
    int          n = 0, i, j, rc;
    exl_ctx*     c = w->c;

    /* the GPS tags only when one of them is asked for: their exact number
     * formatting is the costliest part of the walk, and trouble in the
     * GPS IFD concerns them alone */
    if (exl_wanted(c, EXL_T_GPSLATITUDE) || exl_wanted(c, EXL_T_GPSLONGITUDE)
        || exl_wanted(c, EXL_T_GPSALTITUDE) || exl_wanted(c, EXL_T_GPSPOSITION))
        tiff_gps(w, gps);
    else
        memset(gps, 0, sizeof gps);
    for (i = 0; i < 4; ++i)
        if (gps[i].has) {
            items[n].t = gps[i].t;
            items[n].gps = &gps[i];
            items[n++].key = gps[i].key;
        }

    if (w->dto[0] || w->dto[1]) {
        items[n].gps = NULL;
        items[n].t = EXL_T_DATETIMEORIGINAL;
        items[n++].key = w->dto[0] && (!w->dto[1] || w->dto_ifd0_last) ? w->dto_key[0] : w->dto_key[1];
    }
    if (w->offset_time) {
        items[n].gps = NULL;
        items[n].t = EXL_T_OFFSETTIMEORIGINAL;
        items[n++].key = w->offset_time_key;
    }
    if (w->create[0] || w->create[1]) {
        items[n].gps = NULL;
        items[n].t = EXL_T_CREATEDATE;
        items[n++].key = w->create[0] && (!w->create[1] || w->create_ifd0_last) ? w->create_key[0]
                                                                                : w->create_key[1];
    }
    if (w->has_orient[0] || w->has_orient[1]) {
        items[n].gps = NULL;
        items[n].t = EXL_T_ORIENTATION;
        items[n++].key = w->has_orient[0] ? w->orient_key[0] : w->orient_key[1];
    }
    if (w->has_thumb_off) {
        items[n].gps = NULL;
        items[n].t = EXL_T_THUMBNAILOFFSET;
        items[n++].key = w->thumb_off_key;
    }
    if (w->has_thumb_len) {
        items[n].gps = NULL;
        items[n].t = EXL_T_THUMBNAILLENGTH;
        items[n++].key = w->thumb_len_key;
    }
    for (i = 1; i < n; ++i)
        for (j = i; j > 0 && items[j - 1].key > items[j].key; --j) {
            tmp = items[j];
            items[j] = items[j - 1];
            items[j - 1] = tmp;
        }
    for (i = 0; i < n; ++i) {
        const tiff_gps_out* g = items[i].gps;
        rc = g ? exl_emit(c, g->t, g->g0, g->g1, g->value, strlen(g->value), g->num, strlen(g->num))
               : tiff_emit_item(w, items[i].t);
        if (rc != EXL_OK)
            return rc;
    }

    /* ThumbnailImage is a composite of the offset and length with
     * ExifTool's own image validation, which is not reproduced: delivered,
     * never exact. */
    exl_doubt(c, EXL_T_THUMBNAILIMAGE, "ThumbnailImage validation not reproduced");
    if (exl_wanted(c, EXL_T_THUMBNAILIMAGE) && w->has_thumb_off && w->has_thumb_len
        && w->thumb_len >= 2 && tiff_in(w, w->thumb_off, w->thumb_len)
        && w->d[w->thumb_off] == 0xFF && w->d[w->thumb_off + 1] == 0xD8) {
        rc = exl_emit(c, EXL_T_THUMBNAILIMAGE, "EXIF", "IFD1",
                      (const char*)w->d + w->thumb_off, w->thumb_len, NULL, 0);
        if (rc != EXL_OK)
            return rc;
    }
    return EXL_OK;
}

/* A directory ExifTool reads with the table of IFD0 that this walk does
 * not read otherwise (an InteropIFD, IFD2 and beyond): a date tag there, or
 * a pointer to a further directory, is found too. Returns the link to the
 * next IFD, or 0. */
static uint32_t tiff_scan_dir(tiff_walk* w, uint32_t off, const char* outside)
{
    uint16_t n, i;
    uint32_t lo;
    if (!tiff_in(w, off, 2) || !tiff_in(w, off, 2 + 12u * exl_rd16(w->d + off, w->be))) {
        exl_doubt_dates(w->c, outside);
        return 0;
    }
    n = exl_rd16(w->d + off, w->be);
    for (i = 0; i < n; ++i) {
        uint16_t tag = exl_rd16(w->d + off + 2 + 12u * i, w->be);
        if (tag == 0x9003)
            exl_doubt(w->c, EXL_T_DATETIMEORIGINAL, "DateTimeOriginal in a further IFD");
        else if (tag == 0x9004)
            exl_doubt(w->c, EXL_T_CREATEDATE, "CreateDate in a further IFD");
        else if (tag == 0x9011)
            exl_doubt(w->c, EXL_T_OFFSETTIMEORIGINAL, "OffsetTimeOriginal in a further IFD");
        else if (tag == 0x8825)
            w->gps_bad = "a GPS directory not pointed at by IFD0";
        else if (tag == 0x02BC || tag == 0x83BB || tag == 0x8649)
            exl_fail(w->c, "XMP, IPTC or Photoshop data in a further IFD");
        else if (tiff_date_risk(tag) || tag == 0x8769 || tag == 0xA005 || tag == 0x927C
                 || tag == 0x9999)
            exl_doubt_dates(w->c, "a further directory in a further IFD");
    }
    lo = off + 2 + 12u * n;
    return tiff_in(w, lo, 4) ? exl_rd32(w->d + lo, w->be) : 0;
}

/* Whether ExifTool has read the directory at off already (it never reads
 * one twice). */
static int tiff_seen(const tiff_walk* w, uint32_t off, uint32_t ifd1, const uint32_t* more, int nmore)
{
    int k;
    if (off == w->ifd0 || off == w->exif_ifd || (ifd1 && off == ifd1) || (w->gps_ifd && off == w->gps_ifd))
        return 1;
    for (k = 0; k < nmore; ++k)
        if (off == more[k])
            return 1;
    return 0;
}

/* The InteropIFDs, and IFD2 and beyond (linked from IFD1; read with the
 * normal priority, unlike IFD1). */
static void tiff_further_dirs(tiff_walk* w, uint32_t ifd1)
{
    uint32_t seen[16];
    int      nseen = 0, k;
    uint32_t off;
    for (k = 0; k < w->ninterop; ++k) {
        off = w->interop[k];
        if (tiff_seen(w, off, ifd1, seen, nseen))
            continue;
        seen[nseen++] = off;
        tiff_scan_dir(w, off, "InteropIFD outside the EXIF block");
    }
    for (off = w->ifd1_next; off; ) {
        if (tiff_seen(w, off, ifd1, seen, nseen))
            break;
        if (nseen == (int)(sizeof seen / sizeof seen[0])) {
            exl_doubt_dates(w->c, "too many IFDs");
            break;
        }
        seen[nseen++] = off;
        off = tiff_scan_dir(w, off, "an IFD after IFD1 outside the EXIF block");
    }
}

EXIFLITE_PRIVATE int tiff_parse_exif(exl_ctx* c, int64_t base, const uint8_t* d, size_t len,
                                     exl_exif* out)
{
    tiff_walk w;
    uint32_t  ifd0, ifd1 = 0;
    int       rc, stopped;

    memset(&w, 0, sizeof w);
    w.c = c;
    w.d = d;
    w.len = len;
    w.base = base;
    w.out = out;

    if (len < 8)
        return exl_fail(c, "EXIF block too short");
    if (d[0] == 'M' && d[1] == 'M')
        w.be = 1;
    else if (d[0] == 'I' && d[1] == 'I')
        w.be = 0;
    else
        return exl_fail(c, "bad TIFF byte order");
    if (exl_rd16(d + 2, w.be) != 42)
        return exl_fail(c, "bad TIFF magic");
    ifd0 = exl_rd32(d + 4, w.be);
    w.ifd0 = ifd0;

    rc = tiff_ifd(&w, ifd0, 0, &ifd1);
    if (rc == EXL_OK && w.exif_ifd) {
        if (w.exif_ifd == ifd0)
            return exl_fail(c, "ExifIFD points at IFD0");
        rc = tiff_ifd(&w, w.exif_ifd, 1, NULL);
    }
    if (rc == EXL_OK && ifd1) {
        /* ExifTool does not read a directory twice: an IFD1 link to one
         * already seen (IFD0, ExifIFD, GPS, Interop ...) is skipped there */
        int k;
        if (ifd1 == ifd0 || ifd1 == w.exif_ifd)
            return exl_fail(c, "IFD1 points at another directory");
        for (k = 0; k < w.ndirs; ++k)
            if (ifd1 == w.dirs[k])
                return exl_fail(c, "IFD1 points at another directory");
        rc = tiff_ifd(&w, ifd1, 2, &w.ifd1_next);
    }
    if (rc == EXL_NOMEM)
        return rc;
    stopped = rc == EXL_STOP;
    if (!stopped) {
        if (w.dto_elsewhere)
            exl_fail(c, "DateTimeOriginal in IFD1");
        if (w.makernote)
            exl_fail(c, w.makernote);
        /* an IFD1 that says it is the full-resolution image is ExifTool's
         * priority directory, whose Orientation would win */
        if (w.has_orient[0] && w.has_orient[1] && w.ifd1_priority)
            exl_doubt(c, EXL_T_ORIENTATION, "Orientation in IFD0 and IFD1");
        if (w.mn_orient)
            exl_doubt(c, EXL_T_ORIENTATION, "Orientation in a Leica CameraIFD");
        tiff_further_dirs(&w, ifd1);
    }
    /* also on a failed file: what was found so far is delivered */
    rc = tiff_emit(&w);
    /* the HDR+ CreateDate (priority 0) when EXIF has none */
    if (w.hdrp3 && !out->has_create)
        exl_doubt(c, EXL_T_CREATEDATE, "CreateDate in the Google HDR+ maker note");
    return rc;
}
