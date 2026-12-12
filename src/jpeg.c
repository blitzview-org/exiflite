/* exiflite -- JPEG: the segment chain from SOI to SOS.
 *
 * Reads the Exif APP1 segment (tiff.c), the standard XMP APP1 segment
 * (xmp.c), the Photoshop APP13 segment (iptc.c) and the frame header (SOF:
 * ImageWidth, ImageHeight). Like `exiftool -fast`, it stops at SOS.
 *
 * Foreign segments. ExifTool lets a later tag of the same name replace an
 * earlier one when its priority is equal or higher, and most maker and
 * vendor tables have the default priority, so an APPn payload that
 * ExifTool dispatches to a table able to carry a date or user tags can
 * change the answer (FLIR's APP1 DateTimeOriginal wins over the Exif one,
 * Casio's QVCI supplies one where Exif has none). Every such payload fails
 * the file. Signatures ExifTool does not know are ignored there and so are
 * harmless here -- phone JPEGs carry several such vendor blocks. The list
 * mirrors the dispatch of ExifTool's ProcessJPEG for the version named by
 * exiflite_exiftool_version(). FlashPix (FPXR) is looked into stream by
 * stream (jpeg_fpxr_segment).
 */
#include "internal.h"

#include <stdlib.h>
#include <string.h>

#define JPEG_MAX_WALK  (16 * 1024 * 1024)   /* where the segment chain must end */
#define JPEG_MAX_SEGS  4096

static int jpeg_starts(const uint8_t* p, size_t n, const char* lit, size_t len)
{
    return n >= len && memcmp(p, lit, len) == 0;
}

static int jpeg_contains(const uint8_t* p, size_t n, const char* lit, size_t len)
{
    size_t i;
    for (i = 0; i + len <= n; ++i)
        if (memcmp(p + i, lit, len) == 0)
            return 1;
    return 0;
}

/* An APPn payload (other than Exif, XMP and Photoshop 3.0, which are parsed)
 * that ExifTool reads tags from which can carry a date or user tags.
 * Returns the reason or NULL. sig holds the first n payload bytes. */
static const char* jpeg_foreign_app(const char* make, uint8_t m, const uint8_t* sig, size_t n)
{
    switch (m) {
    case 0xE0:
        if (n >= 14 && (jpeg_starts(sig, n, "II", 2) || jpeg_starts(sig, n, "MM", 2))
            && memcmp(sig + 6, "HEAPJPGM", 8) == 0)
            return "Canon CIFF in APP0";
        break;
    case 0xE2:
        if (n >= 10 && memcmp(sig + 4, "IJPEG\0", 6) == 0) return "InfiRay data";
        break;
    case 0xE3:
        if (jpeg_starts(sig, n, "Meta\0\0", 6) || jpeg_starts(sig, n, "META\0\0", 6)
            || jpeg_starts(sig, n, "Exif\0\0", 6))
            return "Kodak Meta IFD (APP3)";
        if (jpeg_starts(sig, n, "Stim\0", 5)) return "Stim (APP3)";
        break;
    case 0xE4:
        if (strncmp(make, "DJI", 3) == 0) return "DJI APP4 data";
        break;
    case 0xE5:
        if (jpeg_starts(sig, n, "RMETA\0", 6)) return "Ricoh RMETA";
        break;
    case 0xE6:
        if (jpeg_starts(sig, n, "EPPIM\0", 6)) return "Toshiba EPPIM";
        if (jpeg_starts(sig, n, "NITF\0", 5)) return "NITF (APP6)";
        if (jpeg_starts(sig, n, "GoPro\0", 6)) return "GoPro (APP6)";
        if (jpeg_starts(sig, n, "DTAT\0\0", 6)) return "DTAT (APP6)";
        break;
    case 0xE7:
        if (jpeg_starts(sig, n, "PENTAX \0", 8) || jpeg_starts(sig, n, "RICOH\0", 6))
            return "Pentax/Ricoh APP7";
        if (jpeg_starts(sig, n, "HUAWEI\0\0", 8)) return "Huawei APP7";
        if (jpeg_starts(sig, n, "DJI-DBG\0", 8)) return "DJI debug (APP7)";
        break;
    case 0xE8:
        if (jpeg_starts(sig, n, "SEAL\0", 5)) return "SEAL (APP8)";
        break;
    case 0xE9:
        if (jpeg_starts(sig, n, "Media Jukebox\0", 14)) return "Media Jukebox (APP9)";
        if (jpeg_starts(sig, n, "SEAL\0", 5)) return "SEAL (APP9)";
        break;
    case 0xEB:
        if (jpeg_starts(sig, n, "JP", 2)) return "JUMBF (APP11)";
        break;
    case 0xEC:
        if (!jpeg_starts(sig, n, "Ducky", 5)) return "APP12 Picture Info";
        break;
    case 0xED:
        /* "Photoshop 3.0" is parsed; Adobe_CM carries nothing */
        if (jpeg_starts(sig, n, "Photoshop", 9) || jpeg_starts(sig, n, "Adobe_Photoshop", 15))
            return "non-standard Photoshop APP13";
        break;
    default:
        break;
    }
    return NULL;
}

/* An APP1 that is neither the standard Exif nor the standard XMP segment
 * but one ExifTool reads dates or XMP from: Exif behind junk bytes
 * (matched case-insensitively there), Casio QVCI, FLIR, Parrot,
 * non-standard XMP headers, or an XMP packet with no header at all. */
static int jpeg_foreign_app1(exl_ctx* c, int64_t off, size_t len, const uint8_t* sig, size_t n,
                             int* foreign)
{
    const uint8_t* seg;
    size_t         i;
    int            f = jpeg_starts(sig, n, "QVCI\0", 5) || jpeg_starts(sig, n, "FLIR\0", 5)
                    || jpeg_starts(sig, n, "PARROT\0", 7) || jpeg_starts(sig, n, "http", 4)
                    || jpeg_starts(sig, n, "XMP\0", 4);
    for (i = 0; !f && i + 5 <= n && i <= 4; ++i)
        f = (sig[i] | 0x20) == 'e' && (sig[i + 1] | 0x20) == 'x' && (sig[i + 2] | 0x20) == 'i'
         && (sig[i + 3] | 0x20) == 'f' && sig[i + 4] == 0;
    if (!f) {
        if (!(seg = exl_bytes(c, off, len)))
            return EXL_STOP;
        f = jpeg_contains(seg, len, "<?xpacket", 9) || jpeg_contains(seg, len, "<exif:", 6);
    }
    *foreign = f;
    return EXL_OK;
}

/* An APPn payload ExifTool reads into tags named after its content (Ocad,
 * Qualcomm camera attributes, JPEG-HDR): any date name may come from it.
 * Returns the reason or NULL. */
static const char* jpeg_named_app(uint8_t m, const uint8_t* sig, size_t n)
{
    if (m == 0xE0 && jpeg_starts(sig, n, "Ocad", 4))
        return "Ocad APP0";
    if (m == 0xE7 && jpeg_starts(sig, n, "\x1aQualcomm Camera Attributes", 28))
        return "Qualcomm APP7";
    if (m == 0xEB && jpeg_starts(sig, n, "HDR_RI ", 7))
        return "JPEG-HDR APP11";
    return NULL;
}

EXIFLITE_PRIVATE const char* jpeg_icc_names(const uint8_t* p, size_t n)
{
    uint32_t cnt, i;
    if (n < 132)
        return "ICC tag table not in the first chunk";
    cnt = exl_be32(p + 128);
    if (cnt > (n - 132) / 12)
        return "ICC tag table not in the first chunk";
    for (i = 0; i < cnt; ++i)
        if (memcmp(p + 132 + 12u * i, "meta", 4) == 0)
            return "ICC metadata dictionary";
    return NULL;
}

/* FlashPix in APP2/APP4 (FPXR). ExifTool's ProcessFPXR reads a contents
 * list of named streams, collects the stream data from the following FPXR
 * segments of the same marker and hands each stream by its name to the
 * FlashPix table. Most of its streams carry dates or image properties
 * (SummaryInformation, Image Info, Image Contents, ...): any of them fails
 * the file. Harmless: the FujiFilm preview streams, the screen nail, the
 * audio stream and names the table does not know. Two property sets
 * (Extension List, Audio Info) have no tag of ours, but a dictionary in
 * them names further tags after its strings: they are read, and a
 * dictionary with a name fails the file. */

#define JPEG_FPXR_SETS 8

typedef struct jpeg_fpxr {
    uint8_t  m;        /* the marker of the current run of FPXR segments, 0: none */
    int      list;     /* a contents list is in effect */
    uint32_t entries;  /* its number of entries */
    unsigned nsets;    /* its property sets to read */
    struct {
        uint16_t index;
        uint32_t size;
    } set[JPEG_FPXR_SETS];
} jpeg_fpxr;

/* The stream names of ExifTool's FlashPix::Main table, its special keys
 * (a stream of that name would be looked up there too) and what a stream
 * of that name does: 0 nothing of ours, 1 a property set to read, 2 fails
 * the file. */
static const struct {
    const char* name;
    int         kind;
} jpeg_fpxr_table[] = {
    { "\x01" "CompObj", 2 },
    { "\x05" "Audio Info", 1 },
    { "\x05" "Data Object", 2 },
    { "\x05" "DocumentSummaryInformation", 2 },
    { "\x05" "Extension List", 1 },
    { "\x05" "Global Info", 2 },
    { "\x05" "Image Contents", 2 },
    { "\x05" "Image Info", 2 },
    { "\x05" "Operation", 2 },
    { "\x05" "Screen Nail", 0 },
    { "\x05" "SummaryInformation", 2 },
    { "\x05" "Transform", 2 },
    { "0Table", 2 },
    { "1Table", 2 },
    { "Audio Stream", 0 },
    { "BasicFileInfo", 2 },
    { "Contents", 2 },
    { "Current User", 2 },
    { "ICC Profile 0001", 2 },
    { "IeImg", 2 },
    { "IeImg_class", 2 },
    { "IeImg_rect", 2 },
    { "Preview", 0 },
    { "Property", 0 },
    { "Subimage 0000 Header", 2 },
    { "WordDocument", 2 },
    { "_eeJPG", 2 },
    { "_eeLink", 2 },
    { "_eePNG", 2 },
    { "GROUPS", 2 },
    { "NOTES", 2 },
    { "PROCESS_PROC", 2 },
    { "SHORT_NAME", 2 },
    { "TABLE_NAME", 2 },
    { "TAG_PREFIX", 2 },
    { "VARS", 2 },
};

/* The kind of a table key of n bytes, -1 when it is none. */
static int jpeg_fpxr_key(const char* s, size_t n)
{
    size_t i;
    for (i = 0; i < sizeof jpeg_fpxr_table / sizeof jpeg_fpxr_table[0]; ++i)
        if (strlen(jpeg_fpxr_table[i].name) == n && memcmp(jpeg_fpxr_table[i].name, s, n) == 0)
            return jpeg_fpxr_table[i].kind;
    return -1;
}

/* The kind of a stream name: the name itself, else the name without an
 * instance number (" 000000") or a class ID ("_0123456789abcdef"). */
static int jpeg_fpxr_kind(const char* s, size_t n)
{
    size_t i;
    int    k = jpeg_fpxr_key(s, n);
    if (k >= 0)
        return k;
    if (n >= 7 && s[n - 7] == ' ') {
        for (i = n - 6; i < n && s[i] >= '0' && s[i] <= '9'; ++i)
            ;
        if (i == n && (k = jpeg_fpxr_key(s, n - 7)) >= 0)
            return k;
    }
    if (n >= 17 && s[n - 17] == '_') {
        for (i = n - 16; i < n && ((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f'));
             ++i)
            ;
        if (i == n && (k = jpeg_fpxr_key(s, n - 17)) >= 0)
            return k;
    }
    return 0;
}

/* A contents list (FPXR type 1): the entries and their stream names. */
static const char* jpeg_fpxr_list(jpeg_fpxr* f, const uint8_t* p, size_t len)
{
    uint32_t e, n = exl_be16(p + 7);
    size_t   pos = 9;
    /* a second list replaces the first */
    f->list = 0;
    f->nsets = 0;
    for (e = 0; e < n; ++e) {
        char     name[64];
        size_t   nl = 0, j;
        uint32_t size;
        int      kind;
        if (pos + 7 > len || p[pos + 5] != '/' || p[pos + 6] != 0)
            return "FlashPix contents list not understood";
        size = exl_be32(p + pos);
        /* UTF-16LE up to a zero unit; the name is what follows the last '/' */
        for (j = pos + 5;; j += 2) {
            unsigned u;
            if (j + 2 > len)
                return "FlashPix contents list not understood";
            u = p[j] | (unsigned)p[j + 1] << 8;
            if (u == 0)
                break;
            if (u >= 0x80 || u == '\n')
                return "FlashPix stream name not ASCII";
            if (u == '/')
                nl = 0;
            else if (nl < sizeof name)
                name[nl++] = (char)u;
            else
                nl = sizeof name + 1;   /* too long for any table name */
        }
        pos = j + 2;
        if (size == 0xFFFFFFFFu) {
            /* a storage: its class ID follows */
            if (pos + 16 > len)
                return "FlashPix contents list not understood";
            pos += 16;
        }
        kind = nl <= sizeof name ? jpeg_fpxr_kind(name, nl) : 0;
        if (kind == 2)
            return "FlashPix stream with properties";
        if (kind == 1) {
            if (f->nsets == JPEG_FPXR_SETS)
                return "too many FlashPix property sets";
            f->set[f->nsets].index = (uint16_t)e;
            f->set[f->nsets].size = size;
            f->nsets++;
        }
    }
    f->list = 1;
    f->entries = n;
    return NULL;
}

/* Whether a FlashPix property set (ProcessProperties, its first section)
 * holds a dictionary with a name. */
static int jpeg_fpxr_dictionary(const uint8_t* d, uint64_t len)
{
    uint64_t pos, num, i;
    int      be;
    if (len < 48)
        return 0;
    /* (ExifTool's CheckBOM: FE FF is little-endian, FF FE big-endian) */
    if (d[0] == 0xFE && d[1] == 0xFF)
        be = 0;
    else if (d[0] == 0xFF && d[1] == 0xFE)
        be = 1;
    else
        return 0;
    pos = exl_rd32(d + 44, be);
    if (pos < 48 || pos + 8 > len || exl_rd32(d + pos, be) == 0)
        return 0;
    num = exl_rd32(d + pos + 4, be);
    if (pos + 8 + 8 * num > len)
        return 0;
    for (i = 0; i < num; ++i) {
        const uint8_t* entry = d + pos + 8 + 8 * i;
        uint64_t       off = exl_rd32(entry + 4, be), vpos = pos + 4 + off, k, cnt;
        if (vpos >= len)
            break;
        if (exl_rd32(entry, be) != 0)
            continue;
        cnt = exl_rd32(d + pos + off, be);
        for (k = 0; k < cnt; ++k) {
            uint64_t n;
            if (vpos + 8 > len)
                break;
            n = exl_rd32(d + vpos + 4, be);
            vpos += 8 + n;
            if (vpos > len)
                break;
            if (n > 0 && d[vpos - n] != 0)
                return 1;
        }
    }
    return 0;
}

/* One FPXR segment of marker m at off, len bytes, sig its first siglen
 * bytes. *why gets the reason to fail the file, or NULL. */
static int jpeg_fpxr_segment(exl_ctx* c, jpeg_fpxr* f, uint8_t m, int64_t off, size_t len,
                             const uint8_t* sig, size_t siglen, const char** why)
{
    const uint8_t* p;
    unsigned       i;
    *why = NULL;
    if (f->m != m) {
        memset(f, 0, sizeof *f);
        f->m = m;
    }
    if (len < 13 || siglen < 13) {
        /* ExifTool stops before its clean-up then; the list would stay */
        *why = "FlashPix segment too small";
        return EXL_OK;
    }
    if (sig[6] == 1) {
        if (!(p = exl_bytes(c, off, len)))
            return EXL_STOP;
        *why = jpeg_fpxr_list(f, p, len);
    } else if (sig[6] == 2 && f->list && exl_be16(sig + 7) < f->entries) {
        for (i = 0; i < f->nsets; ++i) {
            if (f->set[i].index != exl_be16(sig + 7))
                continue;
            /* a stream is handled once its data is complete; not joined
             * from several segments here */
            if (len - 13 < f->set[i].size) {
                *why = "FlashPix property set over several segments";
                break;
            }
            if (!(p = exl_bytes(c, off, len)))
                return EXL_STOP;
            if (jpeg_fpxr_dictionary(p + 13, f->set[i].size))
                *why = "FlashPix property dictionary";
            break;
        }
    }
    /* stream data of no list entry, reserved and unknown segment types:
     * ExifTool only warns */
    return EXL_OK;
}

/* Extended XMP: APP1 segments "http://ns.adobe.com/xmp/extension/\0",
 * GUID (32), full size (4), offset (4), data. ExifTool collects them and,
 * at SOS, reads the extended XMP whose GUID the main packet names in
 * xmpNote:HasExtendedXMP, provided its chunks cover it exactly; any other
 * GUID and an incomplete one are only warned about. */

#define JPEG_EXT_CHUNKS 256
#define JPEG_EXT_HDR    75

typedef struct jpeg_ext {
    unsigned n;
    int      overflow;
    int64_t  seg[JPEG_EXT_CHUNKS];   /* payload offsets of the valid segments */
    uint32_t len[JPEG_EXT_CHUNKS];   /* their chunk lengths */
} jpeg_ext;

/* One extended XMP segment (payload at off, len bytes). */
static int jpeg_ext_segment(exl_ctx* c, jpeg_ext* x, int64_t off, size_t len)
{
    const uint8_t* p;
    int            i;
    if (len <= JPEG_EXT_HDR)
        return EXL_OK;   /* ExifTool: "Invalid extended XMP segment" */
    if (!(p = exl_bytes(c, off, JPEG_EXT_HDR)))
        return EXL_STOP;
    for (i = 35; i < 67; ++i)
        if (!((p[i] >= '0' && p[i] <= '9') || ((p[i] | 0x20) >= 'a' && (p[i] | 0x20) <= 'z')))
            return EXL_OK;   /* "Invalid extended XMP GUID" */
    if (x->n == JPEG_EXT_CHUNKS) {
        x->overflow = 1;
        return EXL_OK;
    }
    x->seg[x->n] = off;
    x->len[x->n] = (uint32_t)(len - JPEG_EXT_HDR);
    x->n++;
    return EXL_OK;
}

/* The chunk of the extended XMP `guid` at offset `off`: of several, the
 * last one (ExifTool keeps one per offset); -1 when none. h gets the
 * headers. */
static int jpeg_ext_find(const jpeg_ext* x, const uint8_t* const* h, const char* guid,
                         uint64_t off)
{
    int      k = -1;
    unsigned i;
    for (i = 0; i < x->n; ++i)
        if (memcmp(h[i] + 35, guid, 32) == 0 && exl_be32(h[i] + 71) == off)
            k = (int)i;
    return k;
}

/* The extended XMP ExifTool reads, joined into *out (malloc'ed; *out stays
 * NULL when there is none to read). */
static int jpeg_ext_join(exl_ctx* c, const jpeg_ext* x, const char* guid, char** out,
                         size_t* outlen)
{
    const uint8_t* h[JPEG_EXT_CHUNKS];
    uint64_t       size = 0, off = 0;
    unsigned       i;
    int            have = 0, k;
    char*          buf;
    *out = NULL;
    for (i = 0; i < x->n; ++i)
        if (!(h[i] = exl_bytes(c, x->seg[i], JPEG_EXT_HDR)))
            return EXL_STOP;
    /* the full size named by the last chunk of that GUID */
    for (i = 0; i < x->n; ++i)
        if (memcmp(h[i] + 35, guid, 32) == 0) {
            size = exl_be32(h[i] + 67);
            have = 1;
        }
    if (!have)
        return EXL_OK;
    /* the chunks must follow each other from 0 to exactly the size */
    while (off < size && (k = jpeg_ext_find(x, h, guid, off)) >= 0)
        off += x->len[k];
    if (off != size || size == 0)
        return EXL_OK;   /* "Incomplete extended XMP" */
    if (!(buf = (char*)malloc((size_t)size)))
        return EXL_NOMEM;
    for (off = 0; off < size; off += x->len[k]) {
        const uint8_t* p;
        k = jpeg_ext_find(x, h, guid, off);
        if (!(p = exl_bytes(c, x->seg[k] + JPEG_EXT_HDR, x->len[k]))) {
            free(buf);
            return EXL_STOP;
        }
        memcpy(buf + off, p, x->len[k]);
    }
    *out = buf;
    *outlen = (size_t)size;
    return EXL_OK;
}

/* The tags the extended XMP may supply: never exact. A property read as a
 * further directory (other than HDR+ maker notes of version 3) fails the
 * file. Returns the reason to fail it, or NULL. */
static const char* jpeg_ext_doubt(exl_ctx* c, const exl_xmp_found* f, const exl_exif* exif)
{
    static const char why[] = "tag name in the extended XMP";
    int               t;
    if (f->subdirs)
        return "extended XMP with a further directory";
    /* (an EXIF CreateDate wins over the priority-0 HDR+ one) */
    if (f->hdrp3 && !exif->has_create)
        exl_doubt(c, EXL_T_CREATEDATE, "CreateDate in HDR+ maker notes");
    for (t = 0; t < EXL_T_COUNT; ++t)
        if ((f->names | f->hdrp_names) & (1ul << t))
            exl_doubt(c, t, why);
    if (f->dates_odd)
        exl_doubt_dates(c, "extended XMP read differently or as a further directory");
    if (f->orientation)
        exl_doubt(c, EXL_T_ORIENTATION, why);
    if (f->keywords)
        exl_doubt(c, EXL_T_KEYWORDS, why);
    if (f->gps) {
        exl_doubt(c, EXL_T_GPSLATITUDE, why);
        exl_doubt(c, EXL_T_GPSLONGITUDE, why);
        exl_doubt(c, EXL_T_GPSALTITUDE, why);
        exl_doubt(c, EXL_T_GPSPOSITION, why);
    }
    return NULL;
}

static int jpeg_is_sof(uint8_t m)
{
    return (m >= 0xC0 && m <= 0xC3) || (m >= 0xC5 && m <= 0xC7)
        || (m >= 0xC9 && m <= 0xCB) || (m >= 0xCD && m <= 0xCF);
}

/* Frame-structure segments: tables, restart interval, SOF, SOS. The first
 * of them marks where the metadata segments ended (diagnostics only). */
static int jpeg_is_frame_segment(uint8_t m)
{
    return jpeg_is_sof(m) || m == 0xDA || m == 0xDB || m == 0xC4 || m == 0xCC || m == 0xDD;
}

static int jpeg_emit_dimension(exl_ctx* c, int t, unsigned v)
{
    char   buf[24];
    size_t n = num_u64(buf, v);
    return exl_emit(c, t, "File", "File", buf, n, NULL, 0);
}

EXIFLITE_PRIVATE int jpeg_parse(exl_ctx* c)
{
    exl_exif exif;
    int64_t  pos = 2, meta_end = 0, frame_offset = 0;
    int      segs, rc, reached_sos = 0, has_exif = 0, has_xmp = 0, has_iptc = 0, has_sof = 0;
    int      xmp_first = 0;   /* the XMP segment came before the Exif one */
    exl_xmp_found  xmp_found;
    exl_iptc_found iptc_found;
    jpeg_fpxr      fpxr;
    jpeg_ext       ext;

    /* the QuickTime tags of their own */
    exl_scope(c, EXL_T_ANDROIDTIMEZONE, "not looked for in a JPEG");
    exl_scope(c, EXL_T_ROTATION, "not looked for in a JPEG");

    memset(&exif, 0, sizeof exif);
    memset(&xmp_found, 0, sizeof xmp_found);
    memset(&iptc_found, 0, sizeof iptc_found);
    memset(&fpxr, 0, sizeof fpxr);
    ext.n = 0;
    ext.overflow = 0;
    exl_set_format(c, "JPEG");

    for (segs = 0; segs < JPEG_MAX_SEGS && pos + 4 <= JPEG_MAX_WALK; ++segs) {
        const uint8_t* h = exl_bytes(c, pos, 4);
        uint8_t        m;
        uint16_t       seglen;
        int64_t        payload_off;
        size_t         payload_len;
        int            is_fpxr = 0;

        if (!h)
            goto stop;
        if (h[0] != 0xFF) {
            exl_fail(c, "marker sync lost");
            break;
        }
        m = h[1];
        if (m == 0xFF) {                                   /* fill byte */
            pos++;
            continue;
        }
        if (m == 0xD8 || m == 0xD9) {
            exl_fail(c, m == 0xD8 ? "second SOI" : "EOI before SOS");
            break;
        }
        if (m == 0x01 || (m >= 0xD0 && m <= 0xD7)) {       /* no length */
            pos += 2;
            continue;
        }
        seglen = exl_be16(h + 2);
        if (seglen < 2) {
            exl_fail(c, "segment length below 2");
            break;
        }
        payload_off = pos + 4;
        payload_len = seglen - 2u;

        if (!meta_end && jpeg_is_frame_segment(m))
            meta_end = pos;
        if (m == 0xDA) {
            reached_sos = 1;
            break;
        }

        if (jpeg_is_sof(m) && !has_sof) {
            const uint8_t* s;
            frame_offset = pos;
            if (payload_len < 5) {
                exl_fail(c, "SOF too short");
                break;
            }
            if (!(s = exl_bytes(c, payload_off, 5)))
                goto stop;
            has_sof = 1;
            if ((rc = jpeg_emit_dimension(c, EXL_T_IMAGEWIDTH, exl_be16(s + 3))) != EXL_OK
                || (rc = jpeg_emit_dimension(c, EXL_T_IMAGEHEIGHT, exl_be16(s + 1))) != EXL_OK)
                return rc;
        } else if (m >= 0xE0 && m <= 0xEF) {
            const size_t   siglen = payload_len < 36 ? payload_len : 36;
            const uint8_t* sig = exl_bytes(c, payload_off, siglen);
            if (!sig)
                goto stop;

            if (m == 0xE1 && siglen >= 6 && memcmp(sig, "Exif\0\0", 6) == 0) {
                const uint8_t* seg;
                if (has_exif) {
                    exl_fail(c, "second Exif segment");
                    break;
                }
                has_exif = 1;
                if (!(seg = exl_bytes(c, payload_off, payload_len)))
                    goto stop;
                if ((rc = tiff_parse_exif(c, payload_off + 6, seg + 6, payload_len - 6, &exif))
                    != EXL_OK)
                    return rc;
            } else if (m == 0xE1 && siglen >= 29
                       && memcmp(sig, "http://ns.adobe.com/xap/1.0/", 29) == 0) {
                const uint8_t* seg;
                const char*    why;
                if (has_xmp) {
                    exl_fail(c, "second XMP segment");
                    break;
                }
                has_xmp = 1;
                xmp_first = !has_exif;
                if (!(seg = exl_bytes(c, payload_off, payload_len)))
                    goto stop;
                /* (an EXIF CreateDate found before wins over XMP's) */
                if ((rc = xmp_subjects(c, (const char*)seg + 29, payload_len - 29, &why,
                                       &xmp_found, exif.has_create ? 0 : EXL_XMP_EMIT_CREATEDATE))
                    != EXL_OK)
                    return rc;
                if (why) {
                    exl_fail(c, why);
                    break;
                }
            } else if (m == 0xE1 && jpeg_starts(sig, siglen, "http://ns.adobe.com/xmp/extension/\0", 35)) {
                if ((rc = jpeg_ext_segment(c, &ext, payload_off, payload_len)) != EXL_OK)
                    goto stop;
            } else if (m == 0xE1) {
                int foreign;
                if ((rc = jpeg_foreign_app1(c, payload_off, payload_len, sig, siglen, &foreign))
                    != EXL_OK)
                    goto stop;
                if (foreign) {
                    exl_fail(c, "APP1 with a foreign signature");
                    break;
                }
                /* an unknown APP1: ExifTool ignores it too */
            } else if (m == 0xED && siglen >= 14 && memcmp(sig, "Photoshop 3.0\0", 14) == 0) {
                const uint8_t* seg;
                const char*    why;
                if (has_iptc) {
                    exl_fail(c, "second APP13 segment");
                    break;
                }
                has_iptc = 1;
                if (!(seg = exl_bytes(c, payload_off, payload_len)))
                    goto stop;
                if ((rc = iptc_parse_app13(c, seg, payload_len, &why, &iptc_found)) != EXL_OK)
                    return rc;
                if (why) {
                    exl_fail(c, why);
                    break;
                }
            } else if ((m == 0xE2 || m == 0xE4) && jpeg_starts(sig, siglen, "FPXR\0", 5)) {
                const char* why;
                is_fpxr = 1;
                if ((rc = jpeg_fpxr_segment(c, &fpxr, m, payload_off, payload_len, sig, siglen,
                                            &why))
                    != EXL_OK)
                    goto stop;
                if (why) {
                    exl_fail(c, why);
                    break;
                }
            } else {
                const char* why = jpeg_foreign_app(exif.make, m, sig, siglen);
                if (why) {
                    exl_fail(c, why);
                    break;
                }
                if ((why = jpeg_named_app(m, sig, siglen)) != NULL)
                    exl_doubt_dates(c, why);
                if (m == 0xE2 && jpeg_starts(sig, siglen, "ICC_PROFILE\0", 12) && siglen >= 14
                    && sig[12] == 1) {
                    const uint8_t* seg = exl_bytes(c, payload_off, payload_len);
                    if (!seg)
                        goto stop;
                    if ((why = jpeg_icc_names(seg + 14, payload_len - 14)) != NULL)
                        exl_doubt_dates(c, why);
                }
                if (m == 0xE0 && jpeg_starts(sig, siglen, "JFXX\0", 5))
                    exl_doubt(c, EXL_T_THUMBNAILIMAGE, "JFXX thumbnail");
            }
        }
        /* a run of FPXR segments ends at any other segment: ExifTool's
         * clean-up drops the contents list */
        if (!is_fpxr)
            fpxr.m = 0;
        pos += 2 + (int64_t)seglen;
    }

    if (!reached_sos)
        exl_fail(c, "no SOS reached");

    /* the extended XMP the main packet names, read by ExifTool at SOS:
     * the tags it may supply are not decided here */
    if (xmp_found.ext_bad || xmp_found.ext > 1)
        exl_fail(c, "HasExtendedXMP not understood");
    else if (ext.overflow)
        exl_fail(c, "too many extended XMP segments");
    else if (reached_sos && xmp_found.ext_guid[0]) {
        char*         buf;
        size_t        n = 0;
        const char*   why;
        exl_xmp_found ef;
        if ((rc = jpeg_ext_join(c, &ext, xmp_found.ext_guid, &buf, &n)) == EXL_STOP)
            goto stop;
        if (rc != EXL_OK)
            return rc;
        if (buf) {
            memset(&ef, 0, sizeof ef);
            rc = xmp_subjects(c, buf, n, &why, &ef, EXL_XMP_SCAN_ONLY);
            free(buf);
            if (rc != EXL_OK)
                return rc;
            if (why)
                exl_fail(c, "extended XMP not understood");
            else if ((why = jpeg_ext_doubt(c, &ef, &exif)) != NULL)
                exl_fail(c, why);
        }
    }

    /* Tags absent here that the XMP packet supplies under the same name:
     * ExifTool takes XMP-tiff:Orientation when EXIF has none, and
     * XMP-pdf:Keywords / XMP-xmp:Keywords when IPTC has none. A request
     * without a group is then not answered here. */

    /* The date tags. An EXIF one wins over any XMP property of that name
     * (priority 0 in XMP); without it, an XMP property ExifTool may give
     * the name decides, except the plain xmp:CreateDate, which is read.
     * Without an EXIF DateTimeOriginal, ExifTool builds a Composite one
     * from DateCreated and TimeCreated (IPTC, XMP), which is not
     * reproduced. MediaCreateDate and CreationDate have no JPEG source
     * besides XMP (CreationDate: XMP-pdf, XMP-prism). */
    if (xmp_found.dates_odd)
        exl_doubt_dates(c, "XMP read differently or as a further directory");
    if (xmp_found.hdrp3 && !exif.has_create)
        exl_doubt(c, EXL_T_CREATEDATE, "CreateDate in HDR+ maker notes");
    /* HDR+ maker notes of version 2 name tags after their text, in the
     * MakerNotes group with the default priority: such a tag is never
     * decided here; maker notes not looked into may name any */
    {
        int t;
        for (t = 0; t < EXL_T_COUNT; ++t)
            if (xmp_found.hdrp_unread || (xmp_found.hdrp_names & (1ul << t)))
                exl_doubt(c, t, xmp_found.hdrp_unread ? "HDR+ maker notes not looked into"
                                                      : "tag name in HDR+ maker notes");
    }
    if (iptc_found.icc)
        exl_doubt_dates(c, "ICC profile in the Photoshop APP13");
    if (!exif.has_dto) {
        if (xmp_found.names & (1ul << EXL_T_DATETIMEORIGINAL))
            exl_doubt(c, EXL_T_DATETIMEORIGINAL, "DateTimeOriginal or DateCreated in XMP");
        if (iptc_found.date_created)
            exl_doubt(c, EXL_T_DATETIMEORIGINAL, "IPTC DateCreated (Composite DateTimeOriginal)");
    }
    if (!exif.has_oto && (xmp_found.names & (1ul << EXL_T_OFFSETTIMEORIGINAL)))
        exl_doubt(c, EXL_T_OFFSETTIMEORIGINAL, "OffsetTimeOriginal in XMP");
    if (!exif.has_create) {
        if (xmp_found.create_other)
            exl_doubt(c, EXL_T_CREATEDATE, "CreateDate from an XMP property not read");
        if (xmp_found.create > 1 || xmp_found.create_bad)
            exl_doubt(c, EXL_T_CREATEDATE, "XMP CreateDate not reproduced");
    }
    if (xmp_found.names & (1ul << EXL_T_MEDIACREATEDATE))
        exl_doubt(c, EXL_T_MEDIACREATEDATE, "MediaCreateDate in XMP");
    if (xmp_found.names & (1ul << EXL_T_CREATIONDATE))
        exl_doubt(c, EXL_T_CREATIONDATE, "CreationDate in XMP");
    /* EXIF's Orientation has priority 0 like XMP-tiff's, and of two such
     * tags the first one found wins: an XMP segment before the Exif one
     * supplies Orientation even when EXIF has it */
    if (xmp_found.orientation && xmp_first)
        exl_doubt(c, EXL_T_ORIENTATION, "tiff:Orientation in XMP before the Exif segment");
    else if (xmp_found.orientation)
        exl_doubt_other(c, EXL_T_ORIENTATION, "Orientation from XMP (tiff:Orientation)");
    if (xmp_found.keywords)
        exl_doubt_other(c, EXL_T_KEYWORDS, "Keywords from XMP (pdf:Keywords or xmp:Keywords)");
    /* XMP-exif GPS tags: the GPS tags when EXIF has none, and GPSAltitude
       may take its reference from XMP; not sorted out, so never exact */
    if (xmp_found.gps) {
        exl_doubt(c, EXL_T_GPSLATITUDE, "GPS tags in XMP");
        exl_doubt(c, EXL_T_GPSLONGITUDE, "GPS tags in XMP");
        exl_doubt(c, EXL_T_GPSALTITUDE, "GPS tags in XMP");
        exl_doubt(c, EXL_T_GPSPOSITION, "GPS tags in XMP");
    }
    exl_set_diag_jpeg(c, meta_end, frame_offset);
    return EXL_OK;

stop:
    exl_set_diag_jpeg(c, meta_end, frame_offset);
    return EXL_STOP;
}
