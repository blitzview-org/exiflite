/* exiflite -- a fast, read-only metadata reader in plain C with ExifTool's
 * answers.
 *
 * exiflite reads a small, fixed set of tags (capture time, user tags,
 * orientation, image size, embedded thumbnail) from image files without
 * decoding the image, and reports them under ExifTool's tag names and
 * groups with ExifTool's values. It is not a general metadata library and
 * never guesses: every requested tag carries an `exact` flag, and the
 * result as a whole a state:
 *
 *   EXIFLITE_COMPLETE     every requested tag is exactly what
 *                         `exiftool -fast` reports for this file: the same
 *                         tags present, the same values (a requested tag
 *                         that is absent here is absent there too)
 *   EXIFLITE_NEED         more bytes of the file are needed
 *   EXIFLITE_INCOMPLETE   the file holds something exiflite does not fully
 *                         understand for the requested tags; the values it
 *                         returns may still be useful (see `exact`), but an
 *                         authoritative answer needs a full reader
 *                         (exiftool, lexiftool)
 *   EXIFLITE_UNSUPPORTED  a file format exiflite does not read
 *
 * The reference behaviour is ExifTool with the option -fast (FastScan 1)
 * and without -a (Duplicates 0): per tag name, the one value ExifTool's
 * priority rules select. Where the result is COMPLETE it is identical to
 * that, byte for byte; the test suite checks this against the Perl
 * original.
 *
 * Reading a file. A handle holds the request -- which tags, which flags --
 * and the bytes of the current file. The handle says which bytes it needs,
 * the caller reads them into the buffer the handle provides:
 *
 *     static const exiflite_tagid tags[] = { EXIFLITE_DateTimeOriginal,
 *                                            EXIFLITE_XMP_Subject };
 *     exiflite* h = exiflite_new(2, tags, 0);
 *     ...
 *     exiflite_need need;
 *     int rc = exiflite_begin(h, file_size, &need);   (or EXIFLITE_SIZE_UNKNOWN)
 *     while (rc == EXIFLITE_NEED) {
 *         size_t got = ...read up to need.len bytes at need.offset
 *                         into need.buf...;
 *         rc = exiflite_feed(h, got, &need);
 *     }
 *     if (rc >= 0) {
 *         const exiflite_info* r = exiflite_result(h);
 *         ...
 *     }
 *     ...
 *     exiflite_free(h);
 *
 * The first need is the head of the file. What the handle asks for is
 * shaped for sequential reading: when the missing bytes lie a short way
 * past what it holds, the need continues there and includes a read-ahead;
 * a real jump (a thumbnail far behind, metadata at the end of a file) is
 * asked for at its target. I/O, blocking and cancelling stay with the
 * caller: synchronous reads, asynchronous I/O and network range requests
 * all fit the same loop. exiflite_read_fp() (inline in this header),
 * exiflite_read_file() and exiflite_read_mem() run that loop on a stdio
 * stream, a file name and bytes in memory.
 *
 * Threads: exiflite has no global state. A handle is used by one thread at
 * a time; any number of handles may be used in parallel.
 *
 * Memory: the handle owns its buffers and its result. The pointer returned
 * by exiflite_result() and everything it points to is valid until the next
 * exiflite_begin(), exiflite_feed(), exiflite_read_*() or exiflite_free()
 * on that handle; ask again afterwards. Strings in a result are
 * NUL-terminated (the NUL is not counted in a length); binary values may
 * contain NUL bytes. A handle reused for file after file keeps its buffers.
 *
 * Locale and time zone: nothing exiflite returns depends on the host's
 * locale or time zone. Numbers use '.' as the decimal separator, text is
 * compared as bytes. (A caller converting a value with strtod() is
 * subject to LC_NUMERIC itself.)
 *
 * Portability: the library is C99 and the C standard library; opening a
 * UTF-8 file name on Windows is its one platform-specific part.
 * exiflite_read_fp() seeks with fseek/ftell where `long` has 64 bits,
 * with _fseeki64/_ftelli64 on Windows, and with fseeko/ftello on 32-bit
 * POSIX systems (which need _FILE_OFFSET_BITS 64 and, in a strict ISO
 * build, _POSIX_C_SOURCE 200112L); EXIFLITE_FSEEK and EXIFLITE_FTELL,
 * defined before including this header, override the choice.
 */
#ifndef EXIFLITE_H
#define EXIFLITE_H

#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Exported symbols. Windows: a program linking the DLL gets dllimport; one
 * linking the static library defines EXIFLITE_STATIC; the library itself
 * is compiled with EXIFLITE_BUILD_DLL or EXIFLITE_STATIC. */
#ifndef EXIFLITE_API
#  if defined(_WIN32) || defined(__CYGWIN__)
#    if defined(EXIFLITE_BUILD_DLL)
#      define EXIFLITE_API __declspec(dllexport)
#    elif defined(EXIFLITE_STATIC)
#      define EXIFLITE_API
#    else
#      define EXIFLITE_API __declspec(dllimport)
#    endif
#  elif defined(__GNUC__)
#    define EXIFLITE_API __attribute__((visibility("default")))
#  else
#    define EXIFLITE_API
#  endif
#endif

/* Version of exiflite, semantic versioning: MAJOR changes with every
 * incompatible change of the API or ABI -- while MAJOR is 0, MINOR does --
 * so a program built against one version runs with any later version of
 * the same MAJOR (MAJOR 0: the same MINOR). The shared library's soname
 * carries exactly that part: libexiflite.so.MAJOR, libexiflite.so.0.MINOR.
 * EXIFLITE_VERSION_NUMBER is MAJOR * 10000 + MINOR * 100 + PATCH. The build
 * (CMakeLists.txt) reads the version from these lines. */
#define EXIFLITE_VERSION_MAJOR 0
#define EXIFLITE_VERSION_MINOR 0
#define EXIFLITE_VERSION_PATCH 0
#define EXIFLITE_VERSION_NUMBER \
    (EXIFLITE_VERSION_MAJOR * 10000 + EXIFLITE_VERSION_MINOR * 100 + EXIFLITE_VERSION_PATCH)

/* States: returned by exiflite_begin/feed/read_*, and in
 * exiflite_info.state. */
#define EXIFLITE_UNSUPPORTED 0
#define EXIFLITE_INCOMPLETE  1
#define EXIFLITE_COMPLETE    2
#define EXIFLITE_NEED        3

/* Error codes (negative). After an error the current file cannot be
 * continued; exiflite_result() still shows what was found, and the next
 * exiflite_begin() starts over. */
#define EXIFLITE_E_ARG   -1   /* invalid argument or call out of order        */
#define EXIFLITE_E_NOMEM -2   /* out of memory                                */
#define EXIFLITE_E_IO    -3   /* the file could not be opened, sought or read
                                 (read_fp, read_file)                         */

/* Flags of exiflite_new(). */
#define EXIFLITE_BINARY 1u    /* deliver binary values (ThumbnailImage) as
                                 data; without it their bytes are never
                                 asked for                                    */

/* exiflite_begin(): the file's size is not known. */
#define EXIFLITE_SIZE_UNKNOWN ((int64_t)-1)

/* ---------------------------------------------------------------------------
 * Tags
 */

/* The tags exiflite reads. Each value stands for one request in ExifTool's
 * command-line form -- the tag name, with the group where the group is
 * part of the request ("XMP:Subject") -- and means exactly what that
 * request means to ExifTool. The names are ExifTool's, behind the prefix;
 * a ':' between group and name becomes '_'. exiflite_tag_string() gives
 * the request text, e.g. to pass the same request to ExifTool or
 * lexiftool. New values are only ever added before EXIFLITE_TAGID_COUNT. */
typedef enum exiflite_tagid {
    EXIFLITE_DateTimeOriginal,      /* "DateTimeOriginal"   */
    EXIFLITE_OffsetTimeOriginal,    /* "OffsetTimeOriginal" */
    EXIFLITE_XMP_Subject,           /* "XMP:Subject"        */
    EXIFLITE_IPTC_Keywords,         /* "IPTC:Keywords"      */
    EXIFLITE_Orientation,           /* "Orientation"        */
    EXIFLITE_ImageWidth,            /* "ImageWidth"         */
    EXIFLITE_ImageHeight,           /* "ImageHeight"        */
    EXIFLITE_ThumbnailOffset,       /* "ThumbnailOffset"    */
    EXIFLITE_ThumbnailLength,       /* "ThumbnailLength"    */
    EXIFLITE_ThumbnailImage,        /* "ThumbnailImage" (needs EXIFLITE_BINARY
                                       for its data)        */
    EXIFLITE_GPSLatitude,           /* "GPSLatitude"        */
    EXIFLITE_GPSLongitude,          /* "GPSLongitude"       */
    EXIFLITE_GPSAltitude,           /* "GPSAltitude"        */
    EXIFLITE_GPSPosition,           /* "GPSPosition"        */
    EXIFLITE_CreateDate,            /* "CreateDate"         */
    EXIFLITE_MediaCreateDate,       /* "MediaCreateDate"    */
    EXIFLITE_CreationDate,          /* "CreationDate"       */
    EXIFLITE_AndroidTimeZone,       /* "AndroidTimeZone"    */
    EXIFLITE_Rotation,              /* "Rotation"           */
    EXIFLITE_TAGID_COUNT            /* the number of values this library knows */
} exiflite_tagid;

/* The request text of a tag ("XMP:Subject"); static. NULL for a value this
 * library does not know (a newer header than the library). */
EXIFLITE_API const char* exiflite_tag_string(exiflite_tagid tag);

/* ---------------------------------------------------------------------------
 * Handle and input
 */

typedef struct exiflite exiflite;

/* The bytes the handle wants next: `len` bytes of the file at `offset`,
 * to be written to `buf` (room inside the handle, valid until the next
 * call on the handle). */
typedef struct exiflite_need {
    int64_t offset;
    size_t  len;
    void*   buf;
} exiflite_need;

/* A handle for the request tags[0..ntags-1]; ntags 0 (tags may then be
 * NULL) requests every tag exiflite knows (ThumbnailImage only with
 * EXIFLITE_BINARY). The list is copied. Returns NULL
 * when out of memory or for invalid arguments: ntags < 0, or a value this
 * library does not know (from a newer header; exiflite_tag_string() tells
 * beforehand). */
EXIFLITE_API exiflite* exiflite_new(int ntags, const exiflite_tagid tags[], unsigned flags);

/* Frees the handle with its buffers and result. NULL is ignored. */
EXIFLITE_API void exiflite_free(exiflite* h);

/* Starts a file. file_size is its size in bytes, or EXIFLITE_SIZE_UNKNOWN;
 * a known size lets the handle tell "not read yet" from "the file ends
 * here", so a truncated file is recognized at once and no need reaches
 * past the end. Returns EXIFLITE_NEED with *need set to the head of the
 * file, or a negative error. */
EXIFLITE_API int exiflite_begin(exiflite* h, int64_t file_size, exiflite_need* need);

/* Reports that n bytes have been written to the start of need.buf. Then:
 *   n == need.len      the need is covered; the handle parses and returns
 *                      the new state, with *need set to the next need if
 *                      it is EXIFLITE_NEED
 *   0 < n < need.len   part of it; returns EXIFLITE_NEED with *need set to
 *                      the rest (offset and buf advanced by n)
 *   n == 0             no bytes from need.offset on: the end of the file,
 *                      or as far as the caller can read; the handle
 *                      finishes with what it has
 * n > need.len, or a call while the state is not EXIFLITE_NEED, is
 * EXIFLITE_E_ARG. Returns the state or a negative error. */
EXIFLITE_API int exiflite_feed(exiflite* h, size_t n, exiflite_need* need);

/* ---------------------------------------------------------------------------
 * Result
 */

typedef struct exiflite_value {
    const char* s;
    size_t      len;
} exiflite_value;

/* One requested tag. A list tag (XMP dc:subject, IPTC Keywords) has one
 * item per list entry; a scalar tag one item; an absent tag none. */
typedef struct exiflite_tag {
    const char*           name;      /* ExifTool tag name, "DateTimeOriginal"
                                        (also when absent)                    */
    const char*           desc;      /* ExifTool's description, "Date/Time
                                        Original"; NULL for an unknown tag    */
    const char*           group[2];  /* families 0 and 1: "EXIF", "ExifIFD";
                                        NULL when absent                      */
    size_t                count;     /* number of items; 0 = absent           */
    const exiflite_value* value;     /* the items as ExifTool prints them
                                        (PrintConv)                           */
    const exiflite_value* num;       /* the items as `exiftool -n` prints
                                        them (ValueConv); may share value's
                                        bytes                                 */
    int                   is_list;   /* a list tag (also with one item)       */
    int                   binary;    /* value and num hold binary data        */
    int                   exact;     /* present with exactly ExifTool's value,
                                        or certainly absent                   */
    const char*           reason;    /* static text: why not exact, else NULL */
} exiflite_tag;

typedef struct exiflite_info {
    int                 state;    /* EXIFLITE_UNSUPPORTED/INCOMPLETE/
                                     COMPLETE/NEED                            */
    const char*         reason;   /* static text: why not COMPLETE, else NULL */
    const char*         format;   /* ExifTool FileType ("JPEG"), NULL if not
                                     known (yet)                              */
    int                 ntags;    /* number of slots in tags                  */
    const exiflite_tag* tags;     /* tags[i] answers request i; for a request
                                     of every tag, the tags present, in
                                     ExifTool's order                         */
} exiflite_info;

/* The result for the current file: final for COMPLETE, INCOMPLETE and
 * UNSUPPORTED; partial (what was found so far) for NEED. Never NULL for a
 * valid handle. Valid until the next begin, feed, read_* or free. */
EXIFLITE_API const exiflite_info* exiflite_result(const exiflite* h);

/* Diagnostics of the current file. */
typedef struct exiflite_diag {
    int      needs;        /* needs handed out                               */
    int      feeds;        /* exiflite_feed calls                            */
    int      parses;       /* parse passes over the bytes held               */
    int64_t  bytes;        /* bytes fed                                      */
    int64_t  meta_end;     /* JPEG: offset of the first segment after the
                              metadata (DQT, DHT, SOF, ...), 0 = not reached */
    int64_t  frame_offset; /* JPEG: offset of the SOF segment, 0 = none      */
} exiflite_diag;

/* Never NULL for a valid handle; same validity as exiflite_result(). */
EXIFLITE_API const exiflite_diag* exiflite_diag_info(const exiflite* h);

/* ---------------------------------------------------------------------------
 * Convenience
 */

/* Reads the file `path` (UTF-8 on every platform): begin, the read loop,
 * close. Returns the final state (never EXIFLITE_NEED) or a negative
 * error; the result is exiflite_result(h). */
EXIFLITE_API int exiflite_read_file(exiflite* h, const char* path);

/* Reads a file that is in memory as a whole (data[0..len-1]): an image, or
 * an XMP packet from elsewhere, e.g. a video demuxer -- an XMP packet is
 * read as ExifTool reads an .xmp file. The bytes are copied. Returns the
 * final state or a negative error. */
EXIFLITE_API int exiflite_read_mem(exiflite* h, const void* data, size_t len);

/* ---------------------------------------------------------------------------
 * Versions
 */

/* The build of exiflite (a git describe, e.g. "v0.1.0-3-gabc1234");
 * static. */
EXIFLITE_API const char* exiflite_version(void);

/* EXIFLITE_VERSION_NUMBER of the library, to check at run time against the
 * header the program was compiled with. */
EXIFLITE_API int exiflite_version_number(void);

/* The ExifTool version whose answers this build has been verified
 * against ("13.64"); static. */
EXIFLITE_API const char* exiflite_exiftool_version(void);

/* ---------------------------------------------------------------------------
 * exiflite_read_fp: the read loop on a stdio stream
 *
 * Inline on purpose: a FILE* belongs to one C runtime, and on Windows a
 * program and a DLL may use different ones. Compiled here, in the caller's
 * translation unit, the stream is only touched by the runtime that opened
 * it; the library sees bytes only.
 *
 * Reads the file from the stream's current position, which counts as
 * offset 0 (a file embedded in a larger one can be read in place), and
 * restores that position afterwards. The stream must be seekable and
 * opened in binary mode ("rb"); a stream that cannot seek is
 * EXIFLITE_E_IO. Returns the final state (never EXIFLITE_NEED) or a
 * negative error; the result is exiflite_result(h).
 */

#if !defined(EXIFLITE_FSEEK) || !defined(EXIFLITE_FTELL)
#  if defined(_WIN32)
#    define EXIFLITE_FSEEK(f, o, w) _fseeki64((f), (__int64)(o), (w))
#    define EXIFLITE_FTELL(f)       ((int64_t)_ftelli64(f))
#  elif LONG_MAX > 2147483647L
#    define EXIFLITE_FSEEK(f, o, w) fseek((f), (long)(o), (w))
#    define EXIFLITE_FTELL(f)       ((int64_t)ftell(f))
#  else
#    define EXIFLITE_FSEEK(f, o, w) fseeko((f), (off_t)(o), (w))
#    define EXIFLITE_FTELL(f)       ((int64_t)ftello(f))
#  endif
#endif

#if defined(_MSC_VER) && !defined(__cplusplus)
#  define EXIFLITE_INLINE __inline
#else
#  define EXIFLITE_INLINE inline
#endif

static EXIFLITE_INLINE int exiflite_read_fp(exiflite* h, FILE* f)
{
    int64_t       base, end;
    exiflite_need need;
    int           rc;

    if (!h || !f)
        return EXIFLITE_E_ARG;
    base = EXIFLITE_FTELL(f);
    if (base < 0 || EXIFLITE_FSEEK(f, 0, SEEK_END) != 0 || (end = EXIFLITE_FTELL(f)) < base) {
        exiflite_begin(h, 0, &need);      /* an empty result, not the last file's */
        if (base >= 0)
            EXIFLITE_FSEEK(f, base, SEEK_SET);
        return EXIFLITE_E_IO;
    }

    /* With the size known, no need reaches past the end of the file, so
     * a short read is an I/O error, not the end. */
    rc = exiflite_begin(h, end - base, &need);
    while (rc == EXIFLITE_NEED) {
        size_t got;
        if (EXIFLITE_FSEEK(f, base + need.offset, SEEK_SET) != 0) {
            rc = EXIFLITE_E_IO;
            break;
        }
        got = fread(need.buf, 1, need.len, f);
        if (got < need.len) {
            rc = EXIFLITE_E_IO;
            break;
        }
        rc = exiflite_feed(h, got, &need);
    }
    if (EXIFLITE_FSEEK(f, base, SEEK_SET) != 0 && rc >= 0)
        rc = EXIFLITE_E_IO;
    return rc;
}

#ifdef __cplusplus
}
#endif

#endif /* EXIFLITE_H */
