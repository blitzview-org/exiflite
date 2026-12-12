/* exiflite -- IPTC Keywords from a Photoshop "Photoshop 3.0" APP13 block
 * (image resource 0x0404, IPTC-NAA datasets), and whether the block holds
 * something else that bears on the date tags.
 *
 * The envelope record (1:90 CodedCharacterSet) decides how 2:25 Keywords
 * are encoded. Only declared UTF-8 or pure ASCII is accepted: an
 * undeclared 8-bit value could be Latin-1 or cp1252 and is not guessed.
 */
#include "internal.h"

#include <string.h>

/* Validates UTF-8 (no overlongs, no surrogates, at most U+10FFFF). */
static int iptc_utf8_valid(const uint8_t* s, size_t n)
{
    size_t i = 0, j, k;
    while (i < n) {
        uint8_t  ch = s[i];
        uint32_t cp, min;
        if (ch < 0x80) {
            ++i;
            continue;
        }
        if ((ch & 0xE0) == 0xC0) { k = 1; cp = ch & 0x1F; min = 0x80; }
        else if ((ch & 0xF0) == 0xE0) { k = 2; cp = ch & 0x0F; min = 0x800; }
        else if ((ch & 0xF8) == 0xF0) { k = 3; cp = ch & 0x07; min = 0x10000; }
        else return 0;
        if (i + k >= n)
            return 0;
        for (j = 1; j <= k; ++j) {
            if ((s[i + j] & 0xC0) != 0x80)
                return 0;
            cp = (cp << 6) | (s[i + j] & 0x3F);
        }
        if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
            return 0;
        i += k + 1;
    }
    return 1;
}

/* Walks the datasets twice: the first pass finds the character set, the
 * second checks every keyword. Returns the reason for refusing, or NULL. */
static const char* iptc_check(const uint8_t* p, size_t n, int* utf8)
{
    int pass;
    *utf8 = 0;
    for (pass = 0; pass < 2; ++pass) {
        size_t pos = 0;
        while (pos < n) {
            int            rec, ds;
            uint16_t       l;
            const uint8_t* v;
            if (p[pos] != 0x1C) {
                size_t i;
                /* trailing padding is tolerated when it is all zero */
                for (i = pos; i < n; ++i)
                    if (p[i] != 0)
                        return "IPTC dataset sync lost";
                break;
            }
            if (pos + 5 > n)
                return "IPTC dataset truncated";
            rec = p[pos + 1];
            ds = p[pos + 2];
            l = exl_be16(p + pos + 3);
            if (l & 0x8000)
                return "IPTC extended dataset length";
            v = p + pos + 5;
            if (pos + 5 + l > n)
                return "IPTC dataset truncated";
            if (pass == 0 && rec == 1 && ds == 90) {
                if (l == 3 && memcmp(v, "\x1b%G", 3) == 0)
                    *utf8 = 1;
                else
                    return "IPTC character set not UTF-8";
            }
            if (pass == 1 && rec == 2 && ds == 25) {
                size_t b = 0, e = l, i;
                while (e > b && (v[e - 1] == 0 || exl_is_ws(v[e - 1]))) --e;
                while (b < e && exl_is_ws(v[b])) ++b;
                if (e == b)
                    return "empty IPTC keyword";
                if (*utf8) {
                    if (!iptc_utf8_valid(v + b, e - b))
                        return "IPTC keyword not valid UTF-8";
                } else {
                    for (i = b; i < e; ++i)
                        if (v[i] >= 0x80)
                            return "IPTC keyword not ASCII, no character set declared";
                }
            }
            pos += 5 + l;
        }
    }
    return NULL;
}

static int iptc_emit(exl_ctx* c, const uint8_t* p, size_t n, exl_iptc_found* found)
{
    size_t pos = 0;
    while (pos + 5 <= n && p[pos] == 0x1C) {
        int            rec = p[pos + 1], ds = p[pos + 2];
        uint16_t       l = exl_be16(p + pos + 3);
        const uint8_t* v = p + pos + 5;
        if (rec == 2 && ds == 55)
            found->date_created = 1;
        if (rec == 2 && ds == 25) {
            size_t b = 0, e = l;
            int    rc;
            while (e > b && (v[e - 1] == 0 || exl_is_ws(v[e - 1]))) --e;
            while (b < e && exl_is_ws(v[b])) ++b;
            if ((rc = exl_emit_item(c, EXL_T_KEYWORDS, "IPTC", "IPTC",
                                    (const char*)v + b, e - b)) != EXL_OK)
                return rc;
        }
        pos += 5 + l;
    }
    return EXL_OK;
}

EXIFLITE_PRIVATE int iptc_parse_app13(exl_ctx* c, const uint8_t* p, size_t n, const char** why,
                                      exl_iptc_found* found)
{
    size_t pos = 14;   /* "Photoshop 3.0\0", checked by the caller */
    int    seen = 0;

    *why = NULL;
    memset(found, 0, sizeof *found);
    while (pos < n) {
        uint16_t id;
        size_t   namelen, namefield, sizeoff, data;
        uint32_t size;
        if (pos + 12 > n)
            return *why = "IRB header truncated", EXL_OK;
        if (memcmp(p + pos, "8BIM", 4) != 0)
            return *why = "unknown IRB signature", EXL_OK;
        id = exl_be16(p + pos + 4);
        namelen = p[pos + 6];
        namefield = (1 + namelen + 1) & ~(size_t)1;   /* Pascal string, even-padded */
        sizeoff = pos + 6 + namefield;
        if (sizeoff + 4 > n)
            return *why = "IRB header truncated", EXL_OK;
        size = exl_be32(p + sizeoff);
        data = sizeoff + 4;
        if (size > n - data)
            return *why = "IRB resource truncated", EXL_OK;
        if (id == 0x0404) {
            int utf8, rc;
            if (seen++)
                return *why = "second IPTC resource", EXL_OK;
            if ((*why = iptc_check(p + data, size, &utf8)) != NULL)
                return EXL_OK;
            if ((rc = iptc_emit(c, p + data, size, found)) != EXL_OK)
                return rc;
        }
        /* ExifTool reads EXIF (0x0422) and XMP (0x0424) resources like the
         * segments of their own, and an ICC profile (0x040f) */
        if (id == 0x0422 || id == 0x0424)
            return *why = "EXIF or XMP in the Photoshop APP13", EXL_OK;
        if (id == 0x040f)
            found->icc = 1;
        pos = data + size + (size & 1);
    }
    return EXL_OK;
}
