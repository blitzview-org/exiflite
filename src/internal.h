/* exiflite -- internals shared by the source files. Not installed.
 *
 * Every source file includes this header (plus C library headers). The
 * internals shared between files are EXIFLITE_PRIVATE (hidden from the
 * shared library's symbol table); the static names of a source file carry
 * that file's prefix (core_, jpeg_, tiff_, xmp_, iptc_, num_, hdrp_).
 */
#ifndef EXIFLITE_INTERNAL_H
#define EXIFLITE_INTERNAL_H

#include "exiflite.h"

#include <limits.h>
#include <stddef.h>
#include <stdint.h>

#if CHAR_BIT != 8
#  error "exiflite needs 8-bit bytes"
#endif

/* Functions shared between source files: hidden in the shared library. */
#ifndef EXIFLITE_PRIVATE
#  if defined(__GNUC__) && !defined(_WIN32) && !defined(__CYGWIN__)
#    define EXIFLITE_PRIVATE __attribute__((visibility("hidden")))
#  else
#    define EXIFLITE_PRIVATE
#  endif
#endif

/* ---------------------------------------------------------------------------
 * Byte helpers
 */

static EXIFLITE_INLINE uint16_t exl_be16(const uint8_t* p)
{
    return (uint16_t)((p[0] << 8) | p[1]);
}
static EXIFLITE_INLINE uint32_t exl_be32(const uint8_t* p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static EXIFLITE_INLINE uint16_t exl_rd16(const uint8_t* p, int be)
{
    return be ? exl_be16(p) : (uint16_t)((p[1] << 8) | p[0]);
}
static EXIFLITE_INLINE uint32_t exl_rd32(const uint8_t* p, int be)
{
    return be ? exl_be32(p)
              : (((uint32_t)p[3] << 24) | ((uint32_t)p[2] << 16) | ((uint32_t)p[1] << 8) | p[0]);
}

/* ASCII only, whatever the locale. */
static EXIFLITE_INLINE int exl_is_ws(int c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

/* ---------------------------------------------------------------------------
 * The tags exiflite knows
 */

enum {
    EXL_T_DATETIMEORIGINAL,
    EXL_T_OFFSETTIMEORIGINAL,
    EXL_T_SUBJECT,
    EXL_T_KEYWORDS,
    EXL_T_ORIENTATION,
    EXL_T_IMAGEWIDTH,
    EXL_T_IMAGEHEIGHT,
    EXL_T_THUMBNAILOFFSET,
    EXL_T_THUMBNAILLENGTH,
    EXL_T_THUMBNAILIMAGE,
    EXL_T_GPSLATITUDE,
    EXL_T_GPSLONGITUDE,
    EXL_T_GPSALTITUDE,
    EXL_T_GPSPOSITION,
    EXL_T_CREATEDATE,
    EXL_T_MEDIACREATEDATE,
    EXL_T_CREATIONDATE,
    EXL_T_ANDROIDTIMEZONE,
    EXL_T_ROTATION,
    EXL_T_COUNT
};

/* The table itself (name, list/binary, the groups exiflite fully reads for
 * the tag) lives in core.c; parsers only use the EXL_T_ numbers. */

/* ---------------------------------------------------------------------------
 * Parse context: what a format parser sees
 *
 * A parser is a plain synchronous function over the bytes the handle holds.
 * It asks for a range with exl_bytes(); when the range is not held yet, the
 * call records it as missing and returns NULL, and the parser returns
 * EXL_STOP. The handle then asks the caller for those bytes and runs the
 * parser again from the start over the larger input. Results are reported
 * with exl_emit*(); doubts with exl_doubt() (one tag) or exl_fail() (the
 * whole file).
 */

#define EXL_OK    0
#define EXL_STOP  1   /* a range is missing or the file ended early */
#define EXL_NOMEM 2

typedef struct exl_ctx exl_ctx;

/* The bytes [off, off+n) if they are held contiguously, else NULL: the
 * range is recorded as missing (or, beyond the known end of the file, as
 * a truncation, which also fails the file). */
EXIFLITE_PRIVATE const uint8_t* exl_bytes(exl_ctx* c, int64_t off, size_t n);

/* Whether the request includes tag t (any slot asks for it). Lets a parser
 * skip work, e.g. never touch the thumbnail bytes. */
EXIFLITE_PRIVATE int exl_wanted(const exl_ctx* c, int t);

/* The value of scalar tag t with its groups; a later call replaces an
 * earlier one. num may be NULL (= the same as value). Returns EXL_OK or
 * EXL_NOMEM. */
EXIFLITE_PRIVATE int exl_emit(exl_ctx* c, int t, const char* g0, const char* g1,
                              const char* value, size_t vlen,
                              const char* num, size_t nlen);

/* Appends one item to list tag t. */
EXIFLITE_PRIVATE int exl_emit_item(exl_ctx* c, int t, const char* g0, const char* g1,
                                   const char* value, size_t vlen);

/* Drops what was emitted for tag t (e.g. a list that turned out to be
 * unusable). */
EXIFLITE_PRIVATE void exl_drop(exl_ctx* c, int t);

/* Tag t (present or absent) is not certainly ExifTool's answer. */
EXIFLITE_PRIVATE void exl_doubt(exl_ctx* c, int t, const char* why);

/* Tag t is not looked for in this file format (e.g. Rotation in a JPEG):
 * a request for it is not certain; a request of every tag leaves it out
 * instead of calling the whole result incomplete. */
EXIFLITE_PRIVATE void exl_scope(exl_ctx* c, int t, const char* why);

/* Tag t, if absent from the groups exiflite reads it from, may still come
 * from another group: a request without a group is then not certain; one
 * naming exiflite's group is. */
EXIFLITE_PRIVATE void exl_doubt_other(exl_ctx* c, int t, const char* why);

/* Nothing in this file is certain any more; returns EXL_OK so a parser
 * can `return exl_fail(c, "...")` and go on reporting what it has. The
 * first reason is kept. */
EXIFLITE_PRIVATE int exl_fail(exl_ctx* c, const char* why);

/* Format and diagnostics. */
EXIFLITE_PRIVATE void exl_set_format(exl_ctx* c, const char* file_type);
EXIFLITE_PRIVATE void exl_set_diag_jpeg(exl_ctx* c, int64_t meta_end, int64_t frame_offset);

/* Numbers as text, locale-free (num.c). buf needs 21 bytes; returns the
 * length. */
EXIFLITE_PRIVATE size_t num_u64(char* buf, uint64_t v);
/* printf "%.Nf" and "%.Ng" of a finite double, locale-free and exactly as
 * glibc rounds (half to even on the exact value); buf holds 330 + N bytes
 * for %f of the largest values, 32 for %g. */
EXIFLITE_PRIVATE size_t num_fmt_f(char* buf, double v, int prec);
EXIFLITE_PRIVATE size_t num_fmt_g(char* buf, double v, int prec);
/* GPS.pm's ToDMS: "D deg M' S.SS\"" for |val|, plus " N"/" S" or
 * " E"/" W" by sign when ref ('N' or 'E') is given (tiff.c). */
EXIFLITE_PRIVATE size_t exl_gps_dms(char* out, double val, char ref);
/* A decimal text to the nearest double where that is exact in one IEEE
 * operation (the "%.10g" texts ExifTool makes of rationals); 0 otherwise. */
EXIFLITE_PRIVATE int num_parse(const char* s, size_t len, double* out);

/* ---------------------------------------------------------------------------
 * Format parsers
 */

/* JPEG: the file starts with FF D8 (jpeg.c). */
EXIFLITE_PRIVATE int jpeg_parse(exl_ctx* c);

/* The QuickTime family (MOV, MP4, 3GP ...): an ftyp, moov, mdat, free,
 * skip or wide atom first (qt.c). qt_detect: whether p[0..n-1] (n >= 12)
 * starts like one. */
EXIFLITE_PRIVATE int qt_detect(const uint8_t* p, size_t n);
EXIFLITE_PRIVATE int qt_parse(exl_ctx* c, int64_t file_size);

/* What the EXIF walk tells the container parser. */
typedef struct exl_exif {
    char make[32];      /* IFD0 Make */
    int  has_dto;       /* a DateTimeOriginal emitted (IFD0 or the Exif sub-IFD) */
    int  has_oto;       /* an OffsetTimeOriginal emitted */
    int  has_create;    /* a CreateDate emitted */
} exl_exif;

/* The date tags: those a JPEG may name in places exiflite does not read
 * (exl_doubt_dates doubts them all). */
#define EXL_DATE_TAGS                                                                   \
    ((1ul << EXL_T_DATETIMEORIGINAL) | (1ul << EXL_T_OFFSETTIMEORIGINAL)                \
     | (1ul << EXL_T_CREATEDATE) | (1ul << EXL_T_MEDIACREATEDATE) | (1ul << EXL_T_CREATIONDATE))

/* Doubts every date tag (EXL_DATE_TAGS). */
EXIFLITE_PRIVATE void exl_doubt_dates(exl_ctx* c, const char* why);

/* The TIFF structure of an EXIF block held as a whole: d[0..len-1], at
 * file offset base (tiff.c). Returns EXL_OK (also when the file failed)
 * or EXL_NOMEM. */
EXIFLITE_PRIVATE int tiff_parse_exif(exl_ctx* c, int64_t base, const uint8_t* d, size_t len,
                                     exl_exif* out);

/* What else an XMP packet holds that ExifTool reports under the name of a
 * tag exiflite reads from elsewhere. */
typedef struct exl_xmp_found {
    int keywords;       /* pdf:Keywords or xmp:Keywords (-> Keywords)     */
    int orientation;    /* tiff:Orientation (-> Orientation)              */
    int gps;            /* an exif:GPS... property (-> the GPS tags)      */
    unsigned long names; /* bit t: a property whose ExifTool name may be
                            that of tag t (QuickTime: XMP takes priority);
                            a DateCreated counts for DateTimeOriginal (the
                            Composite tag built from it) */
    int dates_odd;      /* any date name may come from the packet: a
                           property ExifTool reads as a further directory,
                           or a construct its parser reads differently   */
    int create;         /* xmp:CreateDate as a plain property of a top-level
                           rdf:Description (number of them)             */
    int create_bad;     /* ... whose value is not reproduced             */
    int create_other;   /* another property ExifTool may name CreateDate */
    int subdirs;        /* properties read as a further directory (dates_odd
                           is set for them), besides those in hdrp3      */
    int hdrp3;          /* GCamera:HdrPlusMakernote attributes holding
                           HDRP version 3: only CreateDate (priority 0)  */
    unsigned long hdrp_names; /* the tags HDR+ maker notes of version 2
                           name (MakerNotes, default priority: never exact) */
    int hdrp_unread;    /* HDR+ maker notes not looked into: any tag     */
    int ext;            /* properties ExifTool may name HasExtendedXMP    */
    int ext_bad;        /* ... one that is not the plain xmpNote form     */
    char ext_guid[33];  /* the GUID of the plain xmpNote:HasExtendedXMP   */
} exl_xmp_found;

/* xmp_subjects flag: also emit the plain xmp:CreateDate (XMP-xmp), in the
 * order ExifTool finds it relative to Subject. */
#define EXL_XMP_EMIT_CREATEDATE 1u
/* xmp_subjects flag: emit nothing, only fill found (a JPEG's extended XMP). */
#define EXL_XMP_SCAN_ONLY 2u

/* The dc:subject items of an XMP packet, emitted as Subject. When the
 * packet is not understood, nothing is emitted and *why says why; found
 * (may be NULL) is filled for a packet that was understood (xmp.c).
 * Returns EXL_OK or EXL_NOMEM. */
EXIFLITE_PRIVATE int xmp_subjects(exl_ctx* c, const char* xmp, size_t len, const char** why,
                                  exl_xmp_found* found, unsigned flags);

/* Google HDR+ maker notes in an XMP value (GCamera:HdrPlusMakernote,
 * hdrp_makernote, PortraitRequest), base64 text v[0..n-1],
 * as ExifTool's ProcessHDRP reads them (hdrp.c). *ver gets the HDRP
 * version (2 or 3; 0: not HDRP data, which ExifTool reads nothing from);
 * *names the bits (1ul << EXL_T_...) of the tags of exiflite that the text
 * of version 2 may name. Returns EXL_OK, EXL_NOMEM, or EXL_STOP when the
 * value is not looked into (the tags it may name are then unknown). */
EXIFLITE_PRIVATE int hdrp_scan(const char* v, size_t n, int* ver, unsigned long* names);
/* The same for maker note data d[0..n-1] that starts with "HDRP" (the
 * EXIF MakerNote of Google phones). */
EXIFLITE_PRIVATE int hdrp_scan_raw(const uint8_t* d, size_t n, int* ver, unsigned long* names);

/* Whether p[0..n-1] starts like an XMP packet (xmp.c). */
EXIFLITE_PRIVATE int xmp_detect(const uint8_t* p, size_t n);

/* An XMP packet or .xmp file p[0..n-1] as the whole input (xmp.c). */
EXIFLITE_PRIVATE int xmp_parse_file(exl_ctx* c, const uint8_t* p, size_t n);

/* The start of an ICC profile, p[0..n-1] (an APP2 chunk's payload or the
 * EXIF tag): ExifTool names the tags of a 'meta' dictionary after its keys.
 * Returns the reason when the tag table holds one or is not all in p, else
 * NULL (jpeg.c). */
EXIFLITE_PRIVATE const char* jpeg_icc_names(const uint8_t* p, size_t n);

/* What else a Photoshop APP13 block holds that matters for the date tags. */
typedef struct exl_iptc_found {
    int date_created;   /* IPTC DateCreated (2:55): with a TimeCreated,
                           ExifTool's Composite DateTimeOriginal         */
    int icc;            /* an ICC profile resource (its 'meta' dictionary
                           may name any tag)                             */
} exl_iptc_found;

/* IPTC Keywords from a "Photoshop 3.0" APP13 payload; *why as for
 * xmp_subjects; found is filled (iptc.c). */
EXIFLITE_PRIVATE int iptc_parse_app13(exl_ctx* c, const uint8_t* p, size_t n, const char** why,
                                      exl_iptc_found* found);

#endif /* EXIFLITE_INTERNAL_H */
