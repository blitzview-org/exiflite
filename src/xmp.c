/* exiflite -- XMP: the dc:subject list of a packet, and xmp:CreateDate.
 *
 * A minimal, namespace-aware XML tokenizer for exactly the well-formed
 * subset XMP packets use: processing instructions, comments, CDATA,
 * start/end/empty tags with quoted attributes, the five predefined entities
 * and numeric character references, xmlns declarations with prefix scoping.
 * Names are resolved to (namespace URI, local name), so a packet that binds
 * Dublin Core to a prefix other than "dc" is read correctly.
 *
 * It accepts dc:subject only in its plain form: exactly one dc:subject
 * element holding an rdf:Bag or rdf:Seq of rdf:li items without attributes,
 * nested elements or empty text. Anything else -- attribute shorthand,
 * rdf:Alt, structured items, UTF-16, a DOCTYPE -- is refused, and the
 * caller hands the file to a full reader.
 *
 * Besides, it works out which tag names ExifTool may give the packet's
 * properties (exl_xmp_found), so that a tag exiflite reads elsewhere is
 * known to be absent from XMP, and reads xmp:CreateDate when it is a plain
 * property of a top-level rdf:Description. The GUID of a JPEG's extended
 * XMP is taken from a plain xmpNote:HasExtendedXMP of the same kind.
 */
#include "internal.h"

#include <stdlib.h>
#include <string.h>

#define XMP_DEPTH 64
#define XMP_NS    128
#define XMP_ATTRS 64

#define XMP_ERR_MALFORMED 1
#define XMP_ERR_NOMEM     3
#define XMP_ERR_SUBJECT   4   /* a Subject outside dc: */

static const char xmp_ns_dc[]  = "http://purl.org/dc/elements/1.1/";
static const char xmp_ns_rdf[] = "http://www.w3.org/1999/02/22-rdf-syntax-ns#";
/* ExifTool names these Subject too (XMP-pdf:Subject, the undocumented
 * XMP-xmpMM:subject): a packet with one is not decided here. */
static const char xmp_ns_pdf[]   = "http://ns.adobe.com/pdf/1.3/";
static const char xmp_ns_xmpmm[] = "http://ns.adobe.com/xap/1.0/mm/";
/* ... and these Keywords (XMP-pdf, the non-standard XMP-xmp) and
 * Orientation (XMP-tiff): looked for, so that their absence is known. */
static const char xmp_ns_xmp[]   = "http://ns.adobe.com/xap/1.0/";
static const char xmp_ns_tiff[]  = "http://ns.adobe.com/tiff/1.0/";
static const char xmp_ns_exif[]  = "http://ns.adobe.com/exif/1.0/";
/* dcterms:created: ExifTool names it CreateDate (XMP-dcterms, Avoid) */
static const char xmp_ns_dcterms[] = "http://purl.org/dc/terms/";
/* GCamera:HdrPlusMakernote: Google's HDR+ maker notes (Google.pm) */
static const char xmp_ns_gcamera[] = "http://ns.google.com/photos/1.0/camera/";
/* xmpNote:HasExtendedXMP names the GUID of a JPEG's extended XMP */
static const char xmp_ns_note[]  = "http://ns.adobe.com/xmp/note/";

typedef struct xmp_span { const char* p; size_t n; } xmp_span;
typedef struct xmp_nsdecl { xmp_span prefix, uri; } xmp_nsdecl;
typedef struct xmp_attr { xmp_span name, value; } xmp_attr;

enum { XMP_K_OTHER = 0, XMP_K_SUBJECT, XMP_K_CONTAINER, XMP_K_LI, XMP_K_CREATE, XMP_K_GUID };

/* Namespaces ExifTool leaves out of a tag name (GetXMPTagID: x, rdf, svg;
 * office and xml by prefix). */
static const char xmp_ns_meta[] = "adobe:ns:meta/";
static const char xmp_ns_svg[]  = "http://www.w3.org/2000/svg";

/* The items found, NUL-separated, in a growing buffer. */
typedef struct xmp_items {
    char*  buf;
    size_t cap, len;
} xmp_items;

typedef struct xmp_scan {
    const char*   e;                     /* end of input */
    xmp_nsdecl    ns[XMP_NS];
    int           nns;
    int           ns_mark[XMP_DEPTH];    /* nns before the element's own decls */
    unsigned char kind[XMP_DEPTH];
    xmp_span      ename[XMP_DEPTH];      /* qualified name, for end-tag matching */
    /* the property path: the local name of each element, and whether it
     * is part of ExifTool's tag name (not rdf:, x:, ...) */
    xmp_span      comp[XMP_DEPTH];
    unsigned char named[XMP_DEPTH];
    unsigned char desc[XMP_DEPTH];       /* an rdf:Description */
    int           nnamed[XMP_DEPTH + 1]; /* named elements above depth d */
    int           depth;
    int           subjects;              /* dc:subject elements seen */
    int           containers;            /* rdf:Bag/rdf:Seq inside dc:subject */
    exl_xmp_found found;
    size_t        li_start;
    xmp_items     items;
    int           count;
    int           subject_seen;          /* Subject found (an item or an empty list) */
    xmp_items     create;                /* the xmp:CreateDate text */
    int           create_first;          /* found before Subject */
    xmp_items*    out;                   /* where text goes: items or create */
    size_t        guid_len;              /* the HasExtendedXMP text so far */
    int           err;
} xmp_scan;

static int xmp_fail(xmp_scan* x, int code)
{
    if (x->err == 0)
        x->err = code;
    return -1;
}

static int xmp_put(xmp_scan* x, const char* s, size_t n)
{
    xmp_items* t = x->out;
    if (t->len + n > t->cap) {
        size_t cap = t->cap ? t->cap * 2 : 1024;
        char*  p;
        while (cap < t->len + n)
            cap *= 2;
        p = (char*)realloc(t->buf, cap);
        if (!p)
            return xmp_fail(x, XMP_ERR_NOMEM);
        t->buf = p;
        t->cap = cap;
    }
    memcpy(t->buf + t->len, s, n);
    t->len += n;
    return 0;
}

static int xmp_putc(xmp_scan* x, char ch)
{
    return xmp_put(x, &ch, 1);
}

/* Trims ASCII white space off the open item [start, len) in place; returns
 * its length afterwards. */
static size_t xmp_trim_item(xmp_items* t, size_t start)
{
    size_t b = start, e = t->len;
    while (b < e && exl_is_ws((unsigned char)t->buf[b])) ++b;
    while (e > b && exl_is_ws((unsigned char)t->buf[e - 1])) --e;
    if (b > start)
        memmove(t->buf + start, t->buf + b, e - b);
    t->len = start + (e - b);
    return e - b;
}

static int xmp_span_eq(xmp_span a, const char* lit)
{
    size_t n = strlen(lit);
    return a.n == n && memcmp(a.p, lit, n) == 0;
}

static int xmp_span_eq2(xmp_span a, xmp_span b)
{
    return a.n == b.n && memcmp(a.p, b.p, a.n) == 0;
}

static int xmp_other_subject(xmp_span uri, xmp_span local)
{
    return (xmp_span_eq(uri, xmp_ns_pdf) && xmp_span_eq(local, "Subject"))
        || (xmp_span_eq(uri, xmp_ns_xmpmm) && xmp_span_eq(local, "subject"));
}

/* The tag names exiflite knows, by EXL_T_ number. */
static const char* const xmp_names[EXL_T_COUNT] = {
    "DateTimeOriginal", "OffsetTimeOriginal", "Subject", "Keywords", "Orientation",
    "ImageWidth", "ImageHeight", "ThumbnailOffset", "ThumbnailLength", "ThumbnailImage",
    "GPSLatitude", "GPSLongitude", "GPSAltitude", "GPSPosition", "CreateDate",
    "MediaCreateDate", "CreationDate", "AndroidTimeZone", "Rotation",
};

static int xmp_lower(int c)
{
    return (c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c;
}

static int xmp_is_letter(int c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

/* One part of a tag name as ExifTool forms it from a property's local
 * name (GetXMPTagID): the name itself, or, for a name without a lower-case
 * letter, the name in lower case with each '_' before a letter dropped.
 * Fits the part to the end of name[0..*rem), ignoring case: returns 1 and
 * shortens *rem when it does. */
static int xmp_fit(const char* name, size_t* rem, xmp_span part)
{
    char   buf[32];
    size_t n = 0, i;
    int    lower = 0;
    for (i = 0; i < part.n; ++i)
        if (part.p[i] >= 'a' && part.p[i] <= 'z')
            lower = 1;
    for (i = 0; i < part.n; ++i) {
        if (!lower && part.p[i] == '_' && i + 1 < part.n && xmp_is_letter((unsigned char)part.p[i + 1]))
            continue;
        if (n == sizeof buf)
            return 0;
        buf[n++] = part.p[i];
    }
    if (n == 0 || n > *rem)
        return 0;
    for (i = 0; i < n; ++i)
        if (xmp_lower((unsigned char)buf[i]) != xmp_lower((unsigned char)name[*rem - n + i]))
            return 0;
    *rem -= n;
    return 1;
}

/* Whether ExifTool may name the property `last` `name`. Its tag name joins
 * the local names along the property path (the named elements of depth <
 * top, then `last`); a structure ExifTool knows can drop its own part
 * (an empty FlatName: plus:Licensor, Device:Cameras ...), so any tail of
 * the path that spells the name counts. */
static int xmp_spells(const xmp_scan* x, int top, xmp_span last, const char* name)
{
    size_t rem = strlen(name);
    int    d;
    if (!xmp_fit(name, &rem, last))
        return 0;
    for (d = top - 1; rem > 0 && d >= 0; --d)
        if (x->named[d] && !xmp_fit(name, &rem, x->comp[d]))
            return 0;
    return rem == 0;
}

/* Notes a property (an element, or an attribute in RDF shorthand) named
 * `local` in namespace `uri`, below the elements of depth < top: the tags
 * of exiflite it may be reported as. plain_create: it is the plain
 * xmp:CreateDate that is read. value: an attribute's value, else NULL. */
static void xmp_note(xmp_scan* x, xmp_span uri, xmp_span local, int top, int plain_create,
                     const xmp_span* value)
{
    /* renamings ExifTool knows for a top-level property */
    static const struct { const char* local; int t; } extra[] = {
        { "ImageLength", EXL_T_IMAGEHEIGHT },
        { "GPSLatitude", EXL_T_GPSPOSITION },
        { "GPSLongitude", EXL_T_GPSPOSITION },
        { "GPSAltitude", EXL_T_GPSPOSITION },
    };
    /* properties ExifTool reads as a further directory, which may hold any
     * date (GCamera maker notes, Nikon's embedded XMP and IPTC, SEAL ...) */
    static const char* const subdirs[] = {
        "HdrPlusMakernote", "hdrp_makernote", "PortraitRequest", "shot_log_data",
        "XMLPackets", "IPTC", "NineEdits", "seal",
    };
    size_t i;
    int    t;

    if (xmp_span_eq(local, "Keywords")
        && (xmp_span_eq(uri, xmp_ns_pdf) || xmp_span_eq(uri, xmp_ns_xmp)))
        x->found.keywords = 1;
    if (xmp_span_eq(local, "Orientation") && xmp_span_eq(uri, xmp_ns_tiff))
        x->found.orientation = 1;
    if (local.n >= 3 && memcmp(local.p, "GPS", 3) == 0 && xmp_span_eq(uri, xmp_ns_exif))
        x->found.gps = 1;
    for (t = 0; t < EXL_T_COUNT; ++t)
        if (xmp_spells(x, top, local, xmp_names[t])) {
            x->found.names |= 1ul << t;
            if (t == EXL_T_CREATEDATE && !plain_create)
                x->found.create_other = 1;
        }
    /* a DateCreated: ExifTool's Composite DateTimeOriginal (with a
     * TimeCreated, when there is no DateTimeOriginal) */
    if (xmp_spells(x, top, local, "HasExtendedXMP"))
        x->found.ext++;
    if (xmp_spells(x, top, local, "DateCreated"))
        x->found.names |= 1ul << EXL_T_DATETIMEORIGINAL;
    for (i = 0; i < sizeof extra / sizeof extra[0]; ++i)
        if (xmp_span_eq(local, extra[i].local))
            x->found.names |= 1ul << extra[i].t;
    if (xmp_span_eq(local, "created") && xmp_span_eq(uri, xmp_ns_dcterms)) {
        x->found.names |= 1ul << EXL_T_CREATEDATE;
        x->found.create_other = 1;
    }
    for (i = 0; i < sizeof subdirs / sizeof subdirs[0]; ++i) {
        if (!xmp_span_eq(local, subdirs[i]))
            continue;
        /* Google's HDR+ maker notes (the first four): looked into when
         * they are a plain attribute of a top-level rdf:Description
         * without entities (hdrp.c) */
        /* shot_log_data is read as a protobuf of fixed tags (IsProtobuf),
         * none of them ours, in either version */
        if (i == 3 && xmp_span_eq(uri, xmp_ns_gcamera))
            continue;
        if (i < 4 && xmp_span_eq(uri, xmp_ns_gcamera)) {
            int           ver, rc = EXL_STOP;
            unsigned long names;
            if (value && x->nnamed[top] == 0 && !memchr(value->p, '&', value->n))
                rc = hdrp_scan(value->p, value->n, &ver, &names);
            if (rc == EXL_NOMEM) {
                xmp_fail(x, XMP_ERR_NOMEM);
                return;
            }
            if (rc == EXL_OK) {
                /* version 3: a protobuf of fixed tags, CreateDate (priority
                 * 0) the only one of ours, for HdrPlusMakernote */
                if (ver == 3 && i == 0)
                    x->found.hdrp3++;
                x->found.hdrp_names |= names;
                continue;
            }
            x->found.hdrp_unread++;
        }
        x->found.subdirs++;
        x->found.dates_odd = 1;
    }
}

static void xmp_split(xmp_span q, xmp_span* prefix, xmp_span* local)
{
    const char* c = (const char*)memchr(q.p, ':', q.n);
    if (!c) {
        prefix->p = q.p;
        prefix->n = 0;
        *local = q;
        return;
    }
    prefix->p = q.p;
    prefix->n = (size_t)(c - q.p);
    local->p = c + 1;
    local->n = q.n - prefix->n - 1;
}

/* Namespace URI of a prefix ("" = the default namespace). Returns 0 when
 * found, 1 for the reserved "xml" prefix, -1 when undeclared. */
static int xmp_resolve(const xmp_scan* x, xmp_span prefix, xmp_span* uri)
{
    int i;
    for (i = x->nns - 1; i >= 0; --i)
        if (xmp_span_eq2(x->ns[i].prefix, prefix)) {
            *uri = x->ns[i].uri;
            return 0;
        }
    if (xmp_span_eq(prefix, "xml")) {
        uri->p = "";
        uri->n = 0;
        return 1;
    }
    if (prefix.n == 0) {   /* no default namespace */
        uri->p = "";
        uri->n = 0;
        return 0;
    }
    return -1;
}

static int xmp_is_name_char(unsigned char ch)
{
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9')
        || ch == '_' || ch == ':' || ch == '-' || ch == '.' || ch >= 0x80;
}

static int xmp_parse_name(xmp_scan* x, const char** pp, xmp_span* out)
{
    const char* p = *pp;
    const char* s = p;
    while (p < x->e && xmp_is_name_char((unsigned char)*p)) ++p;
    if (p == s || *s == '-' || *s == '.' || (*s >= '0' && *s <= '9'))
        return xmp_fail(x, XMP_ERR_MALFORMED);
    out->p = s;
    out->n = (size_t)(p - s);
    *pp = p;
    return 0;
}

static void xmp_skip_ws(const xmp_scan* x, const char** pp)
{
    while (*pp < x->e && exl_is_ws((unsigned char)**pp)) ++*pp;
}

static int xmp_put_utf8(xmp_scan* x, uint32_t cp)
{
    char   b[4];
    size_t n;
    if (cp < 0x80) {
        b[0] = (char)cp;
        n = 1;
    } else if (cp < 0x800) {
        b[0] = (char)(0xC0 | (cp >> 6));
        b[1] = (char)(0x80 | (cp & 0x3F));
        n = 2;
    } else if (cp < 0x10000) {
        b[0] = (char)(0xE0 | (cp >> 12));
        b[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        b[2] = (char)(0x80 | (cp & 0x3F));
        n = 3;
    } else {
        b[0] = (char)(0xF0 | (cp >> 18));
        b[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        b[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        b[3] = (char)(0x80 | (cp & 0x3F));
        n = 4;
    }
    return xmp_put(x, b, n);
}

/* Text that cannot be decoded: in an item the packet is not understood;
 * soft (the xmp:CreateDate text) only that value is not reproduced. */
static int xmp_bad_text(xmp_scan* x, int soft)
{
    if (!soft)
        return xmp_fail(x, XMP_ERR_MALFORMED);
    x->found.create_bad = 1;
    return 1;
}

/* Appends character data [p, q) to the open text (x->out), decoding
 * entities. Returns 0, -1 on failure, 1 when soft decoding gave up. */
static int xmp_append_text(xmp_scan* x, const char* p, const char* q, int soft)
{
    while (p < q) {
        const char* semi;
        xmp_span    ent;
        if (*p == 0 || *p == '<')
            return xmp_bad_text(x, soft);
        if (*p != '&') {
            if (xmp_putc(x, *p) < 0)
                return -1;
            ++p;
            continue;
        }
        semi = (const char*)memchr(p, ';', (size_t)(q - p));
        if (!semi || semi - p > 12)
            return xmp_bad_text(x, soft);
        ent.p = p + 1;
        ent.n = (size_t)(semi - p - 1);
        if (xmp_span_eq(ent, "amp")) {
            if (xmp_putc(x, '&') < 0) return -1;
        } else if (xmp_span_eq(ent, "lt")) {
            if (xmp_putc(x, '<') < 0) return -1;
        } else if (xmp_span_eq(ent, "gt")) {
            if (xmp_putc(x, '>') < 0) return -1;
        } else if (xmp_span_eq(ent, "quot")) {
            if (xmp_putc(x, '"') < 0) return -1;
        } else if (xmp_span_eq(ent, "apos")) {
            if (xmp_putc(x, '\'') < 0) return -1;
        } else if (ent.n >= 2 && ent.p[0] == '#') {
            uint32_t cp = 0;
            size_t   i = 1;
            int      hex = ent.p[1] == 'x';
            if (hex)
                i = 2;
            if (i >= ent.n)
                return xmp_bad_text(x, soft);
            for (; i < ent.n; ++i) {
                unsigned char ch = (unsigned char)ent.p[i];
                uint32_t      d;
                if (ch >= '0' && ch <= '9') d = ch - '0';
                else if (hex && ch >= 'a' && ch <= 'f') d = ch - 'a' + 10;
                else if (hex && ch >= 'A' && ch <= 'F') d = ch - 'A' + 10;
                else return xmp_bad_text(x, soft);
                cp = cp * (hex ? 16 : 10) + d;
                if (cp > 0x10FFFF)
                    return xmp_bad_text(x, soft);
            }
            if (cp == 0 || (cp >= 0xD800 && cp <= 0xDFFF))
                return xmp_bad_text(x, soft);
            if (xmp_put_utf8(x, cp) < 0)
                return -1;
        } else {
            return xmp_bad_text(x, soft);
        }
        p = semi + 1;
    }
    return 0;
}

static int xmp_is_alnum(int c)
{
    return xmp_is_letter(c) || (c >= '0' && c <= '9');
}

/* Takes a HasExtendedXMP value: 32 letters and digits (what ExifTool
 * accepts as an extended XMP GUID), else the property is not used. */
static void xmp_guid(xmp_scan* x, const char* v, size_t n)
{
    size_t i;
    if (n != 32) {
        x->found.ext_bad = 1;
        return;
    }
    for (i = 0; i < n; ++i)
        if (!xmp_is_alnum((unsigned char)v[i])) {
            x->found.ext_bad = 1;
            return;
        }
    memcpy(x->found.ext_guid, v, n);
    x->found.ext_guid[n] = 0;
}

/* Character data between tags. Inside an rdf:li it is the item text, inside
 * the plain xmp:CreateDate that value; inside dc:subject or its container
 * only white space may appear; elsewhere it is ignored (NULs and packet
 * padding included). */
static int xmp_text(xmp_scan* x, const char* p, const char* q, int cdata)
{
    int k = x->depth ? x->kind[x->depth - 1] : XMP_K_OTHER;
    if (k == XMP_K_LI) {
        if (!cdata)
            return xmp_append_text(x, p, q, 0) < 0 ? -1 : 0;
        for (; p < q; ++p) {
            if (*p == 0)
                return xmp_fail(x, XMP_ERR_MALFORMED);
            if (xmp_putc(x, *p) < 0)
                return -1;
        }
        return 0;
    }
    if (k == XMP_K_CREATE) {
        if (x->found.create_bad)
            return 0;
        if (cdata) {
            x->found.create_bad = 1;
            return 0;
        }
        return xmp_append_text(x, p, q, 1) < 0 ? -1 : 0;
    }
    if (k == XMP_K_GUID) {
        /* collected as is: a GUID has no entities or white space */
        size_t n = (size_t)(q - p);
        if (cdata || x->guid_len + n > 32) {
            x->found.ext_bad = 1;
            return 0;
        }
        memcpy(x->found.ext_guid + x->guid_len, p, n);
        x->guid_len += n;
        return 0;
    }
    if (k == XMP_K_SUBJECT || k == XMP_K_CONTAINER) {
        for (; p < q; ++p)
            if (!exl_is_ws((unsigned char)*p))
                return xmp_fail(x, XMP_ERR_MALFORMED);
    }
    return 0;
}

static int xmp_end(xmp_scan* x, xmp_span qname)
{
    int k;
    if (x->depth == 0 || !xmp_span_eq2(x->ename[x->depth - 1], qname))
        return xmp_fail(x, XMP_ERR_MALFORMED);
    k = x->kind[x->depth - 1];
    if (k == XMP_K_LI) {
        if (xmp_trim_item(&x->items, x->li_start) == 0)
            return xmp_fail(x, XMP_ERR_MALFORMED);   /* an empty item is not guessed */
        if (xmp_putc(x, 0) < 0)
            return -1;
        x->count++;
        x->subject_seen = 1;
    } else if (k == XMP_K_CONTAINER) {
        x->subject_seen = 1;                         /* (an empty list: Subject "") */
    } else if (k == XMP_K_CREATE) {
        x->create_first = !x->subject_seen;
        x->out = &x->items;
    } else if (k == XMP_K_GUID) {
        char v[32];
        memcpy(v, x->found.ext_guid, x->guid_len);
        xmp_guid(x, v, x->guid_len);
    }
    x->depth--;
    x->nns = x->ns_mark[x->depth];
    return 0;
}

static int xmp_is_xmlns(xmp_span n)
{
    return xmp_span_eq(n, "xmlns") || (n.n > 6 && memcmp(n.p, "xmlns:", 6) == 0);
}

/* Whether ExifTool leaves a namespace out of tag names (GetXMPTagID's
 * ignored namespaces, which it finds by URI: rdf, x, svg). */
static int xmp_unnamed_ns(xmp_span uri)
{
    return xmp_span_eq(uri, xmp_ns_rdf) || xmp_span_eq(uri, xmp_ns_meta)
        || xmp_span_eq(uri, xmp_ns_svg);
}

/* A prefix ExifTool ignores by its name ("office" with a URI it does not
 * know) or that is no property ("xml"): a path exiflite does not follow. */
static int xmp_odd_prefix(xmp_span prefix)
{
    return xmp_span_eq(prefix, "office") || xmp_span_eq(prefix, "xml")
        || xmp_span_eq(prefix, "xmlns");
}

static int xmp_start(xmp_scan* x, xmp_span qname, const xmp_attr* attrs, int nattrs,
                     int self_close)
{
    xmp_span prefix, local, uri;
    int      mark = x->nns, i, plain_attrs = 0, parent, kind, is_dc_subject, is_rdf, named;
    int      plain_create = 0, d;

    if (x->depth >= XMP_DEPTH)
        return xmp_fail(x, XMP_ERR_MALFORMED);

    /* the element's namespace declarations first: they scope its own name */
    for (i = 0; i < nattrs; ++i) {
        xmp_span n = attrs[i].name;
        if (!xmp_is_xmlns(n)) {
            plain_attrs++;
            continue;
        }
        if (x->nns >= XMP_NS)
            return xmp_fail(x, XMP_ERR_MALFORMED);
        if (n.n == 5) {
            x->ns[x->nns].prefix.p = "";
            x->ns[x->nns].prefix.n = 0;
        } else {
            x->ns[x->nns].prefix.p = n.p + 6;
            x->ns[x->nns].prefix.n = n.n - 6;
        }
        x->ns[x->nns].uri = attrs[i].value;
        x->nns++;
    }

    xmp_split(qname, &prefix, &local);
    if (xmp_resolve(x, prefix, &uri) < 0)
        return xmp_fail(x, XMP_ERR_MALFORMED);
    if (xmp_other_subject(uri, local))
        return xmp_fail(x, XMP_ERR_SUBJECT);
    if (xmp_odd_prefix(prefix))
        x->found.dates_odd = 1;
    is_dc_subject = xmp_span_eq(uri, xmp_ns_dc) && xmp_span_eq(local, "subject");
    is_rdf = xmp_span_eq(uri, xmp_ns_rdf);
    named = !xmp_unnamed_ns(uri);

    parent = x->depth ? x->kind[x->depth - 1] : XMP_K_OTHER;
    if (parent == XMP_K_GUID) {
        x->found.ext_bad = 1;   /* HasExtendedXMP with content */
        parent = XMP_K_OTHER;
    }
    if (xmp_span_eq(local, "HasExtendedXMP") && !named)
        x->found.ext_bad = 1;   /* (not named: ExifTool may still read it) */
    if (parent == XMP_K_CREATE) {
        /* xmp:CreateDate with content: not a plain value (its text is no
         * longer collected) */
        x->found.create_bad = 1;
        x->out = &x->items;
        parent = XMP_K_OTHER;
    }
    /* the plain xmp:CreateDate: an element of a top-level rdf:Description
     * (no named property above it), without attributes */
    if (named && xmp_span_eq(uri, xmp_ns_xmp) && xmp_span_eq(local, "CreateDate")
        && x->depth > 0 && x->desc[x->depth - 1] && x->nnamed[x->depth] == 0
        && plain_attrs == 0 && parent == XMP_K_OTHER)
        plain_create = 1;
    if (named)
        xmp_note(x, uri, local, x->depth, plain_create, NULL);

    if (parent == XMP_K_LI) {
        return xmp_fail(x, XMP_ERR_MALFORMED);       /* a structured item */
    } else if (parent == XMP_K_CONTAINER) {
        if (!is_rdf || !xmp_span_eq(local, "li") || plain_attrs)
            return xmp_fail(x, XMP_ERR_MALFORMED);
        kind = XMP_K_LI;
        x->li_start = x->items.len;
    } else if (parent == XMP_K_SUBJECT) {
        if (!is_rdf || !(xmp_span_eq(local, "Bag") || xmp_span_eq(local, "Seq")) || plain_attrs)
            return xmp_fail(x, XMP_ERR_MALFORMED);
        kind = XMP_K_CONTAINER;
        x->containers++;
    } else if (is_dc_subject) {
        if (plain_attrs || ++x->subjects > 1)
            return xmp_fail(x, XMP_ERR_MALFORMED);
        kind = XMP_K_SUBJECT;
    } else if (plain_create) {
        kind = XMP_K_CREATE;
        x->found.create++;
        x->create.len = 0;
        x->out = &x->create;
    } else if (named && xmp_span_eq(uri, xmp_ns_note) && xmp_span_eq(local, "HasExtendedXMP")
               && x->depth > 0 && x->desc[x->depth - 1] && x->nnamed[x->depth] == 0
               && plain_attrs == 0) {
        /* the plain xmpNote:HasExtendedXMP of a top-level rdf:Description */
        kind = XMP_K_GUID;
        x->guid_len = 0;
    } else if (named && xmp_span_eq(local, "HasExtendedXMP")) {
        x->found.ext_bad = 1;
        kind = XMP_K_OTHER;
    } else {
        kind = XMP_K_OTHER;
    }

    d = x->depth;
    x->ns_mark[d] = mark;
    x->kind[d] = (unsigned char)kind;
    x->ename[d] = qname;
    x->comp[d] = local;
    x->named[d] = (unsigned char)named;
    x->desc[d] = (unsigned char)(is_rdf && xmp_span_eq(local, "Description"));
    x->nnamed[d + 1] = x->nnamed[d] + named;
    x->depth++;

    /* the attributes: in RDF shorthand, properties below this element */
    for (i = 0; i < nattrs; ++i) {
        xmp_span n = attrs[i].name, v = attrs[i].value, ap, al, au;
        int      anamed;
        if (xmp_is_xmlns(n))
            continue;
        xmp_split(n, &ap, &al);
        if (ap.n > 0) {
            int r = xmp_resolve(x, ap, &au);
            if (r < 0)
                return xmp_fail(x, XMP_ERR_MALFORMED);
            /* (xml:lang and the like are qualifiers, not properties) */
            anamed = r == 0 && !xmp_unnamed_ns(au);
        } else {
            /* ExifTool puts it in the element's namespace */
            au = uri;
            anamed = prefix.n == 0 || named;
        }
        if (xmp_span_eq(al, "HasExtendedXMP")) {
            if (anamed && xmp_span_eq(au, xmp_ns_note) && x->desc[d] && x->nnamed[d] == 0
                && kind == XMP_K_OTHER)
                xmp_guid(x, v.p, v.n);
            else
                x->found.ext_bad = 1;
        }
        if (ap.n > 0 && xmp_span_eq(au, xmp_ns_dc) && xmp_span_eq(al, "subject"))
            return xmp_fail(x, XMP_ERR_MALFORMED);   /* attribute form: not handled */
        if (ap.n > 0 && xmp_other_subject(au, al))
            return xmp_fail(x, XMP_ERR_SUBJECT);
        if (xmp_odd_prefix(ap) && !xmp_span_eq(ap, "xml"))
            x->found.dates_odd = 1;
        /* a blank node (rdf:nodeID) is reassembled by ExifTool, and a '>'
         * in a value ends its tag there */
        if ((xmp_span_eq(au, xmp_ns_rdf) && xmp_span_eq(al, "nodeID")) || memchr(v.p, '>', v.n))
            x->found.dates_odd = 1;
        if (!anamed)
            continue;
        {
            int pc = xmp_span_eq(au, xmp_ns_xmp) && xmp_span_eq(al, "CreateDate")
                  && x->desc[d] && x->nnamed[d] == 0 && kind == XMP_K_OTHER;
            xmp_note(x, au, al, x->depth, pc, x->desc[d] ? &v : NULL);
            if (pc) {
                int rc;
                x->found.create++;
                x->create.len = 0;
                x->out = &x->create;
                rc = xmp_append_text(x, v.p, v.p + v.n, 1);
                x->out = &x->items;
                if (rc < 0)
                    return -1;
                x->create_first = !x->subject_seen;
            }
        }
    }

    if (self_close)
        return xmp_end(x, qname);
    return 0;
}

static const char* xmp_find(const char* p, const char* e, const char* lit)
{
    size_t n = strlen(lit);
    while (p + n <= e) {
        if (memcmp(p, lit, n) == 0)
            return p;
        ++p;
    }
    return NULL;
}

static int xmp_run(xmp_scan* x, const char* p)
{
    const char* e = x->e;
    if (e - p >= 3 && (unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB
        && (unsigned char)p[2] == 0xBF)
        p += 3;   /* UTF-8 BOM */

    while (p < e) {
        const char* lt = (const char*)memchr(p, '<', (size_t)(e - p));
        xmp_span    name;
        xmp_attr    attrs[XMP_ATTRS];
        int         nattrs = 0, self_close = 0;

        if (!lt) {
            if (xmp_text(x, p, e, 0) < 0)
                return -1;
            break;
        }
        if (xmp_text(x, p, lt, 0) < 0)
            return -1;
        p = lt + 1;
        if (p >= e)
            return xmp_fail(x, XMP_ERR_MALFORMED);

        /* (a comment or processing instruction inside the xmp:CreateDate
         * text: not reproduced) */
        if ((*p == '?' || *p == '!') && x->depth && x->kind[x->depth - 1] == XMP_K_CREATE
            && !(e - p >= 8 && memcmp(p, "![CDATA[", 8) == 0))
            x->found.create_bad = 1;
        if ((*p == '?' || *p == '!') && x->depth && x->kind[x->depth - 1] == XMP_K_GUID)
            x->found.ext_bad = 1;
        if (*p == '?') {
            const char* q = xmp_find(p, e, "?>");
            if (!q)
                return xmp_fail(x, XMP_ERR_MALFORMED);
            p = q + 2;
            continue;
        }
        if (*p == '!') {
            if (e - p >= 3 && memcmp(p, "!--", 3) == 0) {
                const char* q = xmp_find(p + 3, e, "-->");
                if (!q)
                    return xmp_fail(x, XMP_ERR_MALFORMED);
                p = q + 3;
                continue;
            }
            if (e - p >= 8 && memcmp(p, "![CDATA[", 8) == 0) {
                const char* q = xmp_find(p + 8, e, "]]>");
                if (!q)
                    return xmp_fail(x, XMP_ERR_MALFORMED);
                if (xmp_text(x, p + 8, q, 1) < 0)
                    return -1;
                p = q + 3;
                continue;
            }
            return xmp_fail(x, XMP_ERR_MALFORMED);   /* DOCTYPE and the like */
        }
        if (*p == '/') {
            ++p;
            if (xmp_parse_name(x, &p, &name) < 0)
                return -1;
            xmp_skip_ws(x, &p);
            if (p >= e || *p != '>')
                return xmp_fail(x, XMP_ERR_MALFORMED);
            ++p;
            if (xmp_end(x, name) < 0)
                return -1;
            continue;
        }

        /* a start tag */
        if (xmp_parse_name(x, &p, &name) < 0)
            return -1;
        for (;;) {
            char        quote;
            const char* q;
            xmp_skip_ws(x, &p);
            if (p >= e)
                return xmp_fail(x, XMP_ERR_MALFORMED);
            if (*p == '>') {
                ++p;
                break;
            }
            if (*p == '/') {
                ++p;
                if (p >= e || *p != '>')
                    return xmp_fail(x, XMP_ERR_MALFORMED);
                ++p;
                self_close = 1;
                break;
            }
            if (nattrs >= XMP_ATTRS)
                return xmp_fail(x, XMP_ERR_MALFORMED);
            if (xmp_parse_name(x, &p, &attrs[nattrs].name) < 0)
                return -1;
            xmp_skip_ws(x, &p);
            if (p >= e || *p != '=')
                return xmp_fail(x, XMP_ERR_MALFORMED);
            ++p;
            xmp_skip_ws(x, &p);
            if (p >= e || (*p != '"' && *p != '\''))
                return xmp_fail(x, XMP_ERR_MALFORMED);
            quote = *p++;
            q = (const char*)memchr(p, quote, (size_t)(e - p));
            if (!q)
                return xmp_fail(x, XMP_ERR_MALFORMED);
            attrs[nattrs].value.p = p;
            attrs[nattrs].value.n = (size_t)(q - p);
            nattrs++;
            p = q + 1;
        }
        if (xmp_start(x, name, attrs, nattrs, self_close) < 0)
            return -1;
    }
    if (x->depth != 0)
        return xmp_fail(x, XMP_ERR_MALFORMED);
    return 0;
}

static int xmp_is_digit(int c)
{
    return c >= '0' && c <= '9';
}

/* ExifTool's ConvertXMPDate for the value of a date property: an ISO 8601
 * date-time "YYYY-MM-DDThh:mm[:ss][zone]" becomes "YYYY:MM:DD hh:mm[:ss]
 * [zone]" (white space before the zone dropped); another value starting
 * with four digits gets every '-' replaced by ':'; anything else stays.
 * s[0..n-1] is printable ASCII, so Perl's \s is ' ' and $ the end. out
 * holds n bytes. Returns the length. */
static size_t xmp_convert_date(const char* s, size_t n, char* out)
{
    size_t i, o, r, k;
    if (n >= 16 && xmp_is_digit(s[0]) && xmp_is_digit(s[1]) && xmp_is_digit(s[2])
        && xmp_is_digit(s[3]) && s[4] == '-' && xmp_is_digit(s[5]) && xmp_is_digit(s[6])
        && s[7] == '-' && xmp_is_digit(s[8]) && xmp_is_digit(s[9]) && (s[10] == 'T' || s[10] == ' ')
        && xmp_is_digit(s[11]) && xmp_is_digit(s[12]) && s[13] == ':' && xmp_is_digit(s[14])
        && xmp_is_digit(s[15])) {
        /* (:\d{2})? \s* (\S*) $ -- seconds taken when the rest then fits */
        for (k = 0; k < 2; ++k) {
            size_t sec = 0;
            r = 16;
            if (k == 0) {
                if (!(n >= 19 && s[16] == ':' && xmp_is_digit(s[17]) && xmp_is_digit(s[18])))
                    continue;
                sec = 3;
                r = 19;
            }
            while (r < n && s[r] == ' ')
                ++r;
            for (i = r; i < n && s[i] != ' '; ++i) {}
            if (i != n)
                continue;
            memcpy(out, s, 4);
            out[4] = ':';
            memcpy(out + 5, s + 5, 2);
            out[7] = ':';
            memcpy(out + 8, s + 8, 2);
            out[10] = ' ';
            memcpy(out + 11, s + 11, 5);
            o = 16;
            memcpy(out + o, s + 16, sec);
            o += sec;
            memcpy(out + o, s + r, n - r);
            return o + n - r;
        }
    }
    memcpy(out, s, n);
    if (n >= 4 && xmp_is_digit(s[0]) && xmp_is_digit(s[1]) && xmp_is_digit(s[2])
        && xmp_is_digit(s[3]))
        for (i = 0; i < n; ++i)
            if (out[i] == '-')
                out[i] = ':';
    return n;
}

/* The plain xmp:CreateDate as ExifTool reports it (XMP-xmp, value =
 * ConvertXMPDate, printed as is); a value that is empty or not printable
 * ASCII is not reproduced. */
static int xmp_emit_create(exl_ctx* c, xmp_scan* x)
{
    char   out[64];
    size_t i, n = x->create.len;
    if (n == 0 || n > sizeof out) {
        x->found.create_bad = 1;
        return EXL_OK;
    }
    for (i = 0; i < n; ++i)
        if ((unsigned char)x->create.buf[i] < 0x20 || (unsigned char)x->create.buf[i] > 0x7E) {
            x->found.create_bad = 1;
            return EXL_OK;
        }
    n = xmp_convert_date(x->create.buf, n, out);
    return exl_emit(c, EXL_T_CREATEDATE, "XMP", "XMP-xmp", out, n, NULL, 0);
}

EXIFLITE_PRIVATE int xmp_subjects(exl_ctx* c, const char* xmp, size_t len, const char** why,
                                  exl_xmp_found* found, unsigned flags)
{
    xmp_scan* x = (xmp_scan*)calloc(1, sizeof *x);
    int       rc = EXL_OK, i, create;

    *why = NULL;
    if (!x)
        return EXL_NOMEM;
    x->e = xmp + len;
    x->out = &x->items;
    /* (x->err: also an error noted on the way, e.g. no memory for HDR+
     * maker notes) */
    if (xmp_run(x, xmp) < 0 || x->err) {
        if (x->err == XMP_ERR_NOMEM)
            rc = EXL_NOMEM;
        else
            *why = x->err == XMP_ERR_SUBJECT ? "XMP Subject outside dc:subject"
                 : "XMP not understood";
    } else if (flags & EXL_XMP_SCAN_ONLY) {
        if (found)
            *found = x->found;
    } else {
        const char* p = x->items.buf;
        create = (flags & EXL_XMP_EMIT_CREATEDATE) && x->found.create == 1 && !x->found.create_bad;
        /* in the order ExifTool finds them: CreateDate before or after the
         * Subject list (whose place is that of its first item) */
        if (create && x->create_first)
            rc = xmp_emit_create(c, x);
        for (i = 0; i < x->count && rc == EXL_OK; ++i) {
            size_t n = strlen(p);
            rc = exl_emit_item(c, EXL_T_SUBJECT, "XMP", "XMP-dc", p, n);
            p += n + 1;
        }
        /* an empty rdf:Bag/rdf:Seq: ExifTool reports Subject as "" */
        if (rc == EXL_OK && x->count == 0 && x->subjects == 1 && x->containers > 0)
            rc = exl_emit_item(c, EXL_T_SUBJECT, "XMP", "XMP-dc", "", 0);
        if (rc == EXL_OK && create && !x->create_first)
            rc = xmp_emit_create(c, x);
        if (found)
            *found = x->found;
    }
    free(x->items.buf);
    free(x->create.buf);
    free(x);
    return rc;
}

EXIFLITE_PRIVATE int xmp_detect(const uint8_t* p, size_t n)
{
    size_t i = 0;
    if (n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF)
        i = 3;
    while (i < n && exl_is_ws(p[i])) ++i;
    if (n - i >= 9 && memcmp(p + i, "<?xpacket", 9) == 0)
        return 1;
    if (n - i >= 10 && memcmp(p + i, "<x:xmpmeta", 10) == 0)
        return 1;
    return 0;
}

/* An XMP packet or .xmp file as the whole input. Only Subject is read; an
 * XMP file can carry every other tag exiflite knows under an XMP group
 * (tiff:Orientation, exif:DateTimeOriginal, ...), which is not looked for,
 * so those are never exact here. */
EXIFLITE_PRIVATE int xmp_parse_file(exl_ctx* c, const uint8_t* p, size_t n)
{
    const char* why;
    int         rc, t;

    exl_set_format(c, "XMP");
    for (t = 0; t < EXL_T_COUNT; ++t)
        if (t != EXL_T_SUBJECT)
            exl_scope(c, t, "not looked for in an XMP file");
    rc = xmp_subjects(c, (const char*)p, n, &why, NULL, 0);
    if (rc == EXL_OK && why)
        exl_fail(c, why);
    return rc;
}
