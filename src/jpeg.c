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
 * exiflite_exiftool_version().
 */
#include "internal.h"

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
        if (jpeg_starts(sig, n, "FPXR\0", 5)) return "FlashPix (APP2)";
        if (n >= 10 && memcmp(sig + 4, "IJPEG\0", 6) == 0) return "InfiRay data";
        break;
    case 0xE3:
        if (jpeg_starts(sig, n, "Meta\0\0", 6) || jpeg_starts(sig, n, "META\0\0", 6)
            || jpeg_starts(sig, n, "Exif\0\0", 6))
            return "Kodak Meta IFD (APP3)";
        if (jpeg_starts(sig, n, "Stim\0", 5)) return "Stim (APP3)";
        break;
    case 0xE4:
        if (jpeg_starts(sig, n, "FPXR\0", 5)) return "FlashPix (APP4)";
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
    exl_xmp_found xmp_found = { 0, 0, 0, 0 };

    /* the QuickTime tags (CreateDate is EXIF's too, but not read here) */
    exl_scope(c, EXL_T_CREATEDATE, "not looked for in a JPEG");
    exl_scope(c, EXL_T_MEDIACREATEDATE, "not looked for in a JPEG");
    exl_scope(c, EXL_T_CREATIONDATE, "not looked for in a JPEG");
    exl_scope(c, EXL_T_ANDROIDTIMEZONE, "not looked for in a JPEG");
    exl_scope(c, EXL_T_ROTATION, "not looked for in a JPEG");

    memset(&exif, 0, sizeof exif);
    exl_set_format(c, "JPEG");

    for (segs = 0; segs < JPEG_MAX_SEGS && pos + 4 <= JPEG_MAX_WALK; ++segs) {
        const uint8_t* h = exl_bytes(c, pos, 4);
        uint8_t        m;
        uint16_t       seglen;
        int64_t        payload_off;
        size_t         payload_len;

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
                if (!(seg = exl_bytes(c, payload_off, payload_len)))
                    goto stop;
                if ((rc = xmp_subjects(c, (const char*)seg + 29, payload_len - 29, &why,
                                       &xmp_found)) != EXL_OK)
                    return rc;
                if (why) {
                    exl_fail(c, why);
                    break;
                }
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
                if ((rc = iptc_parse_app13(c, seg, payload_len, &why)) != EXL_OK)
                    return rc;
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
                if (m == 0xE0 && jpeg_starts(sig, siglen, "JFXX\0", 5))
                    exl_doubt(c, EXL_T_THUMBNAILIMAGE, "JFXX thumbnail");
            }
        }
        pos += 2 + (int64_t)seglen;
    }

    if (!reached_sos)
        exl_fail(c, "no SOS reached");

    /* Tags absent here that the XMP packet supplies under the same name:
     * ExifTool takes XMP-tiff:Orientation when EXIF has none, and
     * XMP-pdf:Keywords / XMP-xmp:Keywords when IPTC has none. A request
     * without a group is then not answered here. The DateTimeOriginal rule
     * is stricter: besides XMP-exif:DateTimeOriginal, ExifTool builds a
     * Composite DateTimeOriginal from IPTC/XMP DateCreated and TimeCreated,
     * which is not reproduced. OffsetTimeOriginal exists in EXIF only. */
    if (!exif.has_dto && (has_exif || has_xmp || has_iptc)) {
        exl_doubt(c, EXL_T_DATETIMEORIGINAL, "no DateTimeOriginal next to other metadata");
        exl_doubt(c, EXL_T_OFFSETTIMEORIGINAL, "no DateTimeOriginal next to other metadata");
    }
    if (xmp_found.orientation)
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
