/* exiflite -- XMP: the dc:subject list of a packet.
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
 * rdf:Alt, structured items, Extended XMP (xmpNote:HasExtendedXMP), UTF-16,
 * a DOCTYPE -- is refused, and the caller hands the file to a full reader.
 */
#include "internal.h"

#include <stdlib.h>
#include <string.h>

#define XMP_DEPTH 64
#define XMP_NS    128
#define XMP_ATTRS 64

#define XMP_ERR_MALFORMED 1
#define XMP_ERR_EXTENDED  2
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

typedef struct xmp_span { const char* p; size_t n; } xmp_span;
typedef struct xmp_nsdecl { xmp_span prefix, uri; } xmp_nsdecl;
typedef struct xmp_attr { xmp_span name, value; } xmp_attr;

enum { XMP_K_OTHER = 0, XMP_K_SUBJECT, XMP_K_CONTAINER, XMP_K_LI };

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
    int           depth;
    int           subjects;              /* dc:subject elements seen */
    int           containers;            /* rdf:Bag/rdf:Seq inside dc:subject */
    exl_xmp_found found;
    size_t        li_start;
    xmp_items     items;
    int           count;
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
    xmp_items* t = &x->items;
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

/* Notes a property that ExifTool reports as Keywords or Orientation. */
/* Properties whose ExifTool tag name may be that of one of exiflite's
 * tags: the local name itself (ExifTool's name for a property of an
 * unknown namespace is the local name, upper-cased first; requests ignore
 * case), plus the few known renamings. Conservative: any namespace. */
static void xmp_note_names(xmp_scan* x, xmp_span local)
{
    static const struct { const char* local; int t; } extra[] = {
        { "ImageLength", EXL_T_IMAGEHEIGHT },
        { "GPSLatitude", EXL_T_GPSPOSITION },
        { "GPSLongitude", EXL_T_GPSPOSITION },
        { "GPSAltitude", EXL_T_GPSPOSITION },
        { "DateCreated", EXL_T_DATETIMEORIGINAL },    /* Composite DateTimeOriginal */
    };
    static const char* const names[] = {
        "DateTimeOriginal", "OffsetTimeOriginal", "Subject", "Keywords", "Orientation",
        "ImageWidth", "ImageHeight", "ThumbnailOffset", "ThumbnailLength", "ThumbnailImage",
        "GPSLatitude", "GPSLongitude", "GPSAltitude", "GPSPosition", "CreateDate",
        "MediaCreateDate", "CreationDate", "AndroidTimeZone", "Rotation",
    };
    size_t i, k;
    for (i = 0; i < sizeof names / sizeof names[0]; ++i) {
        const char* n = names[i];
        if (strlen(n) != local.n)
            continue;
        for (k = 0; k < local.n; ++k) {
            char a = local.p[k], b = n[k];
            if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
            if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
            if (a != b)
                break;
        }
        if (k == local.n)
            x->found.names |= 1ul << i;
    }
    for (i = 0; i < sizeof extra / sizeof extra[0]; ++i)
        if (xmp_span_eq(local, extra[i].local))
            x->found.names |= 1ul << extra[i].t;
}

static void xmp_note(xmp_scan* x, xmp_span uri, xmp_span local)
{
    if (xmp_span_eq(local, "Keywords")
        && (xmp_span_eq(uri, xmp_ns_pdf) || xmp_span_eq(uri, xmp_ns_xmp)))
        x->found.keywords = 1;
    if (xmp_span_eq(local, "Orientation") && xmp_span_eq(uri, xmp_ns_tiff))
        x->found.orientation = 1;
    if (local.n >= 3 && memcmp(local.p, "GPS", 3) == 0 && xmp_span_eq(uri, xmp_ns_exif))
        x->found.gps = 1;
    xmp_note_names(x, local);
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
    if (cp == 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
        return xmp_fail(x, XMP_ERR_MALFORMED);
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

/* Appends character data [p, q) to the open item, decoding entities. */
static int xmp_append_text(xmp_scan* x, const char* p, const char* q)
{
    while (p < q) {
        const char* semi;
        xmp_span    ent;
        if (*p == 0 || *p == '<')
            return xmp_fail(x, XMP_ERR_MALFORMED);
        if (*p != '&') {
            if (xmp_putc(x, *p) < 0)
                return -1;
            ++p;
            continue;
        }
        semi = (const char*)memchr(p, ';', (size_t)(q - p));
        if (!semi || semi - p > 12)
            return xmp_fail(x, XMP_ERR_MALFORMED);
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
                return xmp_fail(x, XMP_ERR_MALFORMED);
            for (; i < ent.n; ++i) {
                unsigned char ch = (unsigned char)ent.p[i];
                uint32_t      d;
                if (ch >= '0' && ch <= '9') d = ch - '0';
                else if (hex && ch >= 'a' && ch <= 'f') d = ch - 'a' + 10;
                else if (hex && ch >= 'A' && ch <= 'F') d = ch - 'A' + 10;
                else return xmp_fail(x, XMP_ERR_MALFORMED);
                cp = cp * (hex ? 16 : 10) + d;
                if (cp > 0x10FFFF)
                    return xmp_fail(x, XMP_ERR_MALFORMED);
            }
            if (xmp_put_utf8(x, cp) < 0)
                return -1;
        } else {
            return xmp_fail(x, XMP_ERR_MALFORMED);
        }
        p = semi + 1;
    }
    return 0;
}

/* Character data between tags. Inside an rdf:li it is the item text; inside
 * dc:subject or its container only white space may appear; elsewhere it is
 * ignored (NULs and packet padding included). */
static int xmp_text(xmp_scan* x, const char* p, const char* q, int cdata)
{
    int k = x->depth ? x->kind[x->depth - 1] : XMP_K_OTHER;
    if (k == XMP_K_LI) {
        if (!cdata)
            return xmp_append_text(x, p, q);
        for (; p < q; ++p) {
            if (*p == 0)
                return xmp_fail(x, XMP_ERR_MALFORMED);
            if (xmp_putc(x, *p) < 0)
                return -1;
        }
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
    if (x->depth == 0 || !xmp_span_eq2(x->ename[x->depth - 1], qname))
        return xmp_fail(x, XMP_ERR_MALFORMED);
    if (x->kind[x->depth - 1] == XMP_K_LI) {
        if (xmp_trim_item(&x->items, x->li_start) == 0)
            return xmp_fail(x, XMP_ERR_MALFORMED);   /* an empty item is not guessed */
        if (xmp_putc(x, 0) < 0)
            return -1;
        x->count++;
    }
    x->depth--;
    x->nns = x->ns_mark[x->depth];
    return 0;
}

static int xmp_is_xmlns(xmp_span n)
{
    return xmp_span_eq(n, "xmlns") || (n.n > 6 && memcmp(n.p, "xmlns:", 6) == 0);
}

static int xmp_start(xmp_scan* x, xmp_span qname, const xmp_attr* attrs, int nattrs,
                     int self_close)
{
    xmp_span prefix, local, uri;
    int      mark = x->nns, i, plain_attrs = 0, parent, kind, is_dc_subject, is_rdf;

    if (x->depth >= XMP_DEPTH)
        return xmp_fail(x, XMP_ERR_MALFORMED);

    /* the element's namespace declarations first: they scope its own name */
    for (i = 0; i < nattrs; ++i) {
        xmp_span n = attrs[i].name;
        if (!xmp_is_xmlns(n))
            continue;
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
    if (xmp_span_eq(local, "HasExtendedXMP"))
        return xmp_fail(x, XMP_ERR_EXTENDED);
    if (xmp_other_subject(uri, local))
        return xmp_fail(x, XMP_ERR_SUBJECT);
    xmp_note(x, uri, local);
    is_dc_subject = xmp_span_eq(uri, xmp_ns_dc) && xmp_span_eq(local, "subject");
    is_rdf = xmp_span_eq(uri, xmp_ns_rdf);

    for (i = 0; i < nattrs; ++i) {
        xmp_span n = attrs[i].name, ap, al, au;
        if (xmp_is_xmlns(n))
            continue;
        plain_attrs++;
        xmp_split(n, &ap, &al);
        if (ap.n > 0 && xmp_resolve(x, ap, &au) < 0)
            return xmp_fail(x, XMP_ERR_MALFORMED);
        if (xmp_span_eq(al, "HasExtendedXMP"))
            return xmp_fail(x, XMP_ERR_EXTENDED);
        if (ap.n > 0 && xmp_span_eq(au, xmp_ns_dc) && xmp_span_eq(al, "subject"))
            return xmp_fail(x, XMP_ERR_MALFORMED);   /* attribute form: not handled */
        if (ap.n > 0 && xmp_other_subject(au, al))
            return xmp_fail(x, XMP_ERR_SUBJECT);
        if (ap.n > 0)
            xmp_note(x, au, al);
    }

    parent = x->depth ? x->kind[x->depth - 1] : XMP_K_OTHER;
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
    } else {
        kind = XMP_K_OTHER;
    }

    x->ns_mark[x->depth] = mark;
    x->kind[x->depth] = (unsigned char)kind;
    x->ename[x->depth] = qname;
    x->depth++;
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

EXIFLITE_PRIVATE int xmp_subjects(exl_ctx* c, const char* xmp, size_t len, const char** why,
                                  exl_xmp_found* found)
{
    xmp_scan* x = (xmp_scan*)calloc(1, sizeof *x);
    int       rc = EXL_OK, i;

    *why = NULL;
    if (!x)
        return EXL_NOMEM;
    x->e = xmp + len;
    if (xmp_run(x, xmp) < 0) {
        if (x->err == XMP_ERR_NOMEM)
            rc = EXL_NOMEM;
        else
            *why = x->err == XMP_ERR_EXTENDED ? "Extended XMP"
                 : x->err == XMP_ERR_SUBJECT  ? "XMP Subject outside dc:subject"
                 : "XMP not understood";
    } else {
        const char* p = x->items.buf;
        for (i = 0; i < x->count && rc == EXL_OK; ++i) {
            size_t n = strlen(p);
            rc = exl_emit_item(c, EXL_T_SUBJECT, "XMP", "XMP-dc", p, n);
            p += n + 1;
        }
        /* an empty rdf:Bag/rdf:Seq: ExifTool reports Subject as "" */
        if (rc == EXL_OK && x->count == 0 && x->subjects == 1 && x->containers > 0)
            rc = exl_emit_item(c, EXL_T_SUBJECT, "XMP", "XMP-dc", "", 0);
        if (found)
            *found = x->found;
    }
    free(x->items.buf);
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
    rc = xmp_subjects(c, (const char*)p, n, &why, NULL);
    if (rc == EXL_OK && why)
        exl_fail(c, why);
    return rc;
}
