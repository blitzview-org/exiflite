/* exiflite -- the handle: request, byte store, needs, parse passes, result.
 *
 * A file is read in rounds. The handle holds the bytes fed so far in a few
 * chunks; a parse pass runs the format parser over them from the start.
 * When the parser hits a range that is not held, the pass stops, the
 * handle turns that range into the next need (with read-ahead) and hands
 * out room for it; once the caller has fed it, the next pass starts over
 * on the larger input. A pass costs microseconds, so a few of them are far
 * cheaper than one read from storage, and the parsers stay plain
 * synchronous code.
 */
#include "internal.h"

#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------------------
 * Tag table
 */

typedef struct core_tagdef {
    const char* name;
    const char* desc;
    int         is_list;
    int         binary;
    const char* g0;      /* the groups exiflite reads this tag from: a     */
    const char* g1;      /* request naming any other group is never exact  */
} core_tagdef;

static const core_tagdef core_tags[EXL_T_COUNT] = {
    /* EXL_T_DATETIMEORIGINAL   */ { "DateTimeOriginal",   "Date/Time Original",   0, 0, "EXIF", "ExifIFD" },
    /* EXL_T_OFFSETTIMEORIGINAL */ { "OffsetTimeOriginal", "Offset Time Original", 0, 0, "EXIF", "ExifIFD" },
    /* EXL_T_SUBJECT            */ { "Subject",            "Subject",              1, 0, "XMP",  "XMP-dc"  },
    /* EXL_T_KEYWORDS           */ { "Keywords",           "Keywords",             1, 0, "IPTC", "IPTC"    },
    /* EXL_T_ORIENTATION        */ { "Orientation",        "Orientation",          0, 0, "EXIF", "IFD0"    },
    /* EXL_T_IMAGEWIDTH         */ { "ImageWidth",         "Image Width",          0, 0, "File", "File"    },
    /* EXL_T_IMAGEHEIGHT        */ { "ImageHeight",        "Image Height",         0, 0, "File", "File"    },
    /* EXL_T_THUMBNAILOFFSET    */ { "ThumbnailOffset",    "Thumbnail Offset",     0, 0, "EXIF", "IFD1"    },
    /* EXL_T_THUMBNAILLENGTH    */ { "ThumbnailLength",    "Thumbnail Length",     0, 0, "EXIF", "IFD1"    },
    /* EXL_T_THUMBNAILIMAGE     */ { "ThumbnailImage",     "Thumbnail Image",      0, 1, "EXIF", "IFD1"    },
    /* the GPS tags: Composite (signed, from the coordinate and its
       reference), or the GPS IFD's own tag when the reference is missing */
    /* EXL_T_GPSLATITUDE        */ { "GPSLatitude",        "GPS Latitude",         0, 0, "Composite", "GPS" },
    /* EXL_T_GPSLONGITUDE       */ { "GPSLongitude",       "GPS Longitude",        0, 0, "Composite", "GPS" },
    /* EXL_T_GPSALTITUDE        */ { "GPSAltitude",        "GPS Altitude",         0, 0, "Composite", "GPS" },
    /* EXL_T_GPSPOSITION        */ { "GPSPosition",        "GPS Position",         0, 0, "Composite", "Composite" },
    /* the QuickTime dates, time zone and rotation */
    /* EXL_T_CREATEDATE         */ { "CreateDate",         "Create Date",          0, 0, "QuickTime", "QuickTime" },
    /* EXL_T_MEDIACREATEDATE    */ { "MediaCreateDate",    "Media Create Date",    0, 0, "QuickTime", "Track" },
    /* EXL_T_CREATIONDATE       */ { "CreationDate",       "Creation Date",        0, 0, "QuickTime", "Keys" },
    /* EXL_T_ANDROIDTIMEZONE    */ { "AndroidTimeZone",    "Android Time Zone",    0, 0, "QuickTime", "Keys" },
    /* EXL_T_ROTATION           */ { "Rotation",           "Rotation",             0, 0, "Composite", "Composite" },
};

/* The request text of each public tag id (exiflite.h, exiflite_tagid). */
static const char* const core_request_text[EXIFLITE_TAGID_COUNT] = {
    /* EXIFLITE_DateTimeOriginal   */ "DateTimeOriginal",
    /* EXIFLITE_OffsetTimeOriginal */ "OffsetTimeOriginal",
    /* EXIFLITE_XMP_Subject        */ "XMP:Subject",
    /* EXIFLITE_IPTC_Keywords      */ "IPTC:Keywords",
    /* EXIFLITE_Orientation        */ "Orientation",
    /* EXIFLITE_ImageWidth         */ "ImageWidth",
    /* EXIFLITE_ImageHeight        */ "ImageHeight",
    /* EXIFLITE_ThumbnailOffset    */ "ThumbnailOffset",
    /* EXIFLITE_ThumbnailLength    */ "ThumbnailLength",
    /* EXIFLITE_ThumbnailImage     */ "ThumbnailImage",
    /* EXIFLITE_GPSLatitude        */ "GPSLatitude",
    /* EXIFLITE_GPSLongitude       */ "GPSLongitude",
    /* EXIFLITE_GPSAltitude        */ "GPSAltitude",
    /* EXIFLITE_GPSPosition        */ "GPSPosition",
    /* EXIFLITE_CreateDate         */ "CreateDate",
    /* EXIFLITE_MediaCreateDate    */ "MediaCreateDate",
    /* EXIFLITE_CreationDate       */ "CreationDate",
    /* EXIFLITE_AndroidTimeZone    */ "AndroidTimeZone",
    /* EXIFLITE_Rotation           */ "Rotation",
};

EXIFLITE_API const char* exiflite_tag_string(exiflite_tagid tag)
{
    if ((int)tag < 0 || (int)tag >= (int)EXIFLITE_TAGID_COUNT)
        return NULL;
    return core_request_text[tag];
}

/* ---------------------------------------------------------------------------
 * Limits and read policy
 */

#define CORE_HEAD       (64u * 1024u)          /* the first need             */
#define CORE_GROW_MAX   (1024u * 1024u)        /* read-ahead per need, max   */
#define CORE_MAX_RANGE  (64u * 1024u * 1024u)  /* one range a parser may ask */
#define CORE_MAX_PASSES 256                    /* parse passes per file      */
#define CORE_MAX_GROUPS 4                      /* groups in one request      */

/* ---------------------------------------------------------------------------
 * Data structures
 */

typedef struct core_chunk {
    int64_t  off;
    size_t   len;      /* bytes held */
    size_t   cap;
    uint8_t* data;     /* 64-byte aligned within mem */
    uint8_t* mem;      /* the allocation */
} core_chunk;

/* The alignment of the chunks' data: a caller's read lands there, and
 * copying into a destination off a cache line can cost the kernel several
 * times as much as into an aligned one. */
#define CORE_ALIGN 64u

typedef struct core_req {
    char*       text;                        /* copy of the request        */
    const char* name;                        /* points into text           */
    const char* groups[CORE_MAX_GROUPS];     /* point into text            */
    int         ngroups;
    int         t;                           /* EXL_T_*, or -1 = unknown   */
    const char* reason;                      /* why this slot is never exact */
} core_req;

typedef struct core_entry {
    int         t;
    int         dead;      /* replaced by a later exl_emit or dropped      */
    const char* g0;
    const char* g1;
    size_t      voff, vlen;
    size_t      noff, nlen;
    int         has_num;
} core_entry;

struct exl_ctx {
    exiflite*   h;
    /* outcome of the pass */
    int         missing;
    int64_t     miss_off;
    size_t      miss_len;
    const char* fail;                        /* first reason, file-wide    */
    const char* doubt[EXL_T_COUNT];          /* per tag                    */
    const char* doubt_other[EXL_T_COUNT];    /* per tag, see exl_doubt_other */
    char        scope[EXL_T_COUNT];          /* not looked for, exl_scope  */
    const char* format;
    int64_t     meta_end, frame_offset;
    /* emitted values */
    core_entry* entries;
    size_t      nentries, capentries;
    char*       arena;
    size_t      arena_len, arena_cap;
};

struct exiflite {
    unsigned       flags;
    int            all;                      /* request of every tag       */
    int            nreq;
    core_req*      req;
    int            wanted[EXL_T_COUNT];

    /* the current file */
    int            state;
    int64_t        size;                     /* -1 = unknown               */
    core_chunk*    chunks;
    size_t         nchunks, capchunks;
    size_t         need_chunk;               /* chunk the pending need fills */
    exiflite_need  need;                     /* pending need               */

    exl_ctx        ctx;
    exiflite_diag  diag;

    /* the result */
    exiflite_info  info;
    exiflite_tag*  slots;
    int            capslots;
    exiflite_value* values;
    size_t         capvalues;
};

/* ---------------------------------------------------------------------------
 * ASCII helpers (never the locale's)
 */

static int core_lower(int c)
{
    return (c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c;
}

static int core_ieq(const char* a, const char* b)
{
    for (; *a && *b; ++a, ++b)
        if (core_lower((unsigned char)*a) != core_lower((unsigned char)*b))
            return 0;
    return *a == *b;
}

/* ---------------------------------------------------------------------------
 * Request
 */

static int core_parse_request(core_req* r, const char* text)
{
    size_t n = strlen(text);
    char*  p;
    int    t;

    r->text = (char*)malloc(n + 1);
    if (!r->text)
        return 0;
    memcpy(r->text, text, n + 1);
    r->ngroups = 0;
    r->t = -1;
    r->reason = NULL;

    /* GROUP:GROUP:Name -- every part but the last is a group */
    p = r->text;
    for (;;) {
        char* colon = strchr(p, ':');
        if (!colon)
            break;
        *colon = 0;
        if (r->ngroups == CORE_MAX_GROUPS) {
            r->reason = "too many groups in the request";
            r->name = colon + 1;
            return 1;
        }
        r->groups[r->ngroups++] = p;
        p = colon + 1;
    }
    r->name = p;

    for (t = 0; t < EXL_T_COUNT; ++t)
        if (core_ieq(r->name, core_tags[t].name))
            break;
    if (t == EXL_T_COUNT) {
        r->reason = "tag not supported by exiflite";
        return 1;
    }
    r->t = t;
    {
        int g;
        for (g = 0; g < r->ngroups; ++g)
            if (!core_ieq(r->groups[g], core_tags[t].g0) && !core_ieq(r->groups[g], core_tags[t].g1)) {
                r->reason = "group not read by exiflite";
                break;
            }
    }
    return 1;
}

/* ---------------------------------------------------------------------------
 * Handle
 */

EXIFLITE_API exiflite* exiflite_new(int ntags, const exiflite_tagid tags[], unsigned flags)
{
    exiflite* h;
    int       i;

    if (ntags < 0 || (ntags > 0 && !tags))
        return NULL;
    for (i = 0; i < ntags; ++i)
        if (!exiflite_tag_string(tags[i]))
            return NULL;

    h = (exiflite*)calloc(1, sizeof *h);
    if (!h)
        return NULL;
    h->flags = flags;
    h->ctx.h = h;
    h->state = EXIFLITE_UNSUPPORTED;
    h->size = EXIFLITE_SIZE_UNKNOWN;

    if (ntags == 0) {
        h->all = 1;
        for (i = 0; i < EXL_T_COUNT; ++i)
            h->wanted[i] = 1;
        h->capslots = EXL_T_COUNT;
    } else {
        h->req = (core_req*)calloc((size_t)ntags, sizeof *h->req);
        if (!h->req)
            goto nomem;
        h->nreq = ntags;
        for (i = 0; i < ntags; ++i) {
            if (!core_parse_request(&h->req[i], exiflite_tag_string(tags[i])))
                goto nomem;
            if (h->req[i].t >= 0)
                h->wanted[h->req[i].t] = 1;
        }
        h->capslots = ntags;
    }
    if (!(h->flags & EXIFLITE_BINARY))
        h->wanted[EXL_T_THUMBNAILIMAGE] = 0;

    h->slots = (exiflite_tag*)calloc((size_t)h->capslots, sizeof *h->slots);
    if (!h->slots)
        goto nomem;
    h->info.tags = h->slots;
    h->info.ntags = h->all ? 0 : h->nreq;
    return h;

nomem:
    exiflite_free(h);
    return NULL;
}

EXIFLITE_API void exiflite_free(exiflite* h)
{
    size_t i;
    int    r;

    if (!h)
        return;
    for (r = 0; r < h->nreq; ++r)
        free(h->req[r].text);
    free(h->req);
    for (i = 0; i < h->capchunks; ++i)
        free(h->chunks[i].mem);
    free(h->chunks);
    free(h->ctx.entries);
    free(h->ctx.arena);
    free(h->slots);
    free(h->values);
    free(h);
}

/* ---------------------------------------------------------------------------
 * Byte store
 */

/* Room for `len` more bytes at the end of chunk k. */
static int core_reserve(core_chunk* ch, size_t len)
{
    size_t   want = ch->len + len;
    uint8_t *mem, *data;
    if (want <= ch->cap)
        return 1;
    if (want < ch->cap * 2)
        want = ch->cap * 2;
    /* a new allocation, aligned by hand (C99 has no aligned_alloc) */
    mem = (uint8_t*)malloc(want + CORE_ALIGN - 1);
    if (!mem)
        return 0;
    data = mem + (CORE_ALIGN - (size_t)((uintptr_t)mem % CORE_ALIGN)) % CORE_ALIGN;
    if (ch->len)
        memcpy(data, ch->data, ch->len);
    free(ch->mem);
    ch->mem = mem;
    ch->data = data;
    ch->cap = want;
    return 1;
}

/* A new (or recycled) chunk at `off`; returns its index or (size_t)-1. */
static size_t core_new_chunk(exiflite* h, int64_t off)
{
    if (h->nchunks == h->capchunks) {
        size_t      cap = h->capchunks ? h->capchunks * 2 : 4;
        core_chunk* p = (core_chunk*)realloc(h->chunks, cap * sizeof *p);
        if (!p)
            return (size_t)-1;
        memset(p + h->capchunks, 0, (cap - h->capchunks) * sizeof *p);
        h->chunks = p;
        h->capchunks = cap;
    }
    h->chunks[h->nchunks].off = off;
    h->chunks[h->nchunks].len = 0;
    return h->nchunks++;
}

/* Clamps a need's length to the known end of the file. */
static size_t core_clamp(const exiflite* h, int64_t off, uint64_t len)
{
    if (h->size >= 0) {
        if (off >= h->size)
            return 0;
        if (len > (uint64_t)(h->size - off))
            len = (uint64_t)(h->size - off);
    }
    if (len > CORE_MAX_RANGE + CORE_GROW_MAX)
        len = CORE_MAX_RANGE + CORE_GROW_MAX;
    return (size_t)len;
}

/* Turns the missing range of the last pass into the pending need. A range
 * that starts inside a chunk, or a short way past its end, continues that
 * chunk (sequential reading, with read-ahead: at least the chunk's own
 * size, at most CORE_GROW_MAX); anything else is a jump and starts a new
 * chunk at its target. */
static int core_plan_need(exiflite* h)
{
    int64_t mo = h->ctx.miss_off;
    int64_t mend = mo + (int64_t)h->ctx.miss_len;
    size_t  k, best = (size_t)-1;

    for (k = 0; k < h->nchunks; ++k) {
        const core_chunk* ch = &h->chunks[k];
        int64_t end = ch->off + (int64_t)ch->len;
        int64_t gap = ch->len > CORE_HEAD ? (int64_t)ch->len : (int64_t)CORE_HEAD;
        if (ch->off <= mo && mo <= end + gap) {
            best = k;
            break;
        }
    }

    if (best != (size_t)-1) {
        core_chunk* ch = &h->chunks[best];
        int64_t     start = ch->off + (int64_t)ch->len;
        uint64_t    ahead = ch->len < CORE_GROW_MAX ? ch->len : CORE_GROW_MAX;
        uint64_t    len;
        if (ahead < CORE_HEAD)
            ahead = CORE_HEAD;
        len = (uint64_t)(mend - start);
        if (len < ahead)
            len = ahead;
        len = core_clamp(h, start, len);
        if (!core_reserve(ch, len))
            return 0;
        h->need_chunk = best;
        h->need.offset = start;
        h->need.len = len;
        h->need.buf = ch->data + ch->len;
    } else {
        uint64_t len = h->ctx.miss_len < CORE_HEAD ? CORE_HEAD : h->ctx.miss_len;
        size_t   nk;
        len = core_clamp(h, mo, len);
        nk = core_new_chunk(h, mo);
        if (nk == (size_t)-1 || !core_reserve(&h->chunks[nk], len))
            return 0;
        h->need_chunk = nk;
        h->need.offset = mo;
        h->need.len = len;
        h->need.buf = h->chunks[nk].data;
    }
    ++h->diag.needs;
    return 1;
}

/* ---------------------------------------------------------------------------
 * Parse context (what the parsers call)
 */

EXIFLITE_PRIVATE const uint8_t* exl_bytes(exl_ctx* c, int64_t off, size_t n)
{
    const exiflite* h = c->h;
    size_t          k;

    if (off < 0 || n > CORE_MAX_RANGE) {
        exl_fail(c, "metadata range too large");
        return NULL;
    }
    if (h->size >= 0 && (off > h->size || (uint64_t)n > (uint64_t)(h->size - off))) {
        exl_fail(c, "file truncated");
        return NULL;
    }
    for (k = 0; k < h->nchunks; ++k) {
        const core_chunk* ch = &h->chunks[k];
        if (ch->off <= off && off + (int64_t)n <= ch->off + (int64_t)ch->len)
            return ch->data + (size_t)(off - ch->off);
    }
    if (h->size < 0 && h->state != EXIFLITE_NEED) {
        /* the end of the file was fed: nothing more will come */
        exl_fail(c, "file truncated");
        return NULL;
    }
    if (!c->missing) {
        c->missing = 1;
        c->miss_off = off;
        c->miss_len = n;
    }
    return NULL;
}

EXIFLITE_PRIVATE int exl_wanted(const exl_ctx* c, int t)
{
    return c->h->wanted[t];
}

static int core_arena_put(exl_ctx* c, const char* s, size_t n, size_t* off)
{
    if (c->arena_len + n + 1 > c->arena_cap) {
        size_t cap = c->arena_cap ? c->arena_cap * 2 : 4096;
        char*  p;
        while (cap < c->arena_len + n + 1)
            cap *= 2;
        p = (char*)realloc(c->arena, cap);
        if (!p)
            return 0;
        c->arena = p;
        c->arena_cap = cap;
    }
    *off = c->arena_len;
    if (n)
        memcpy(c->arena + c->arena_len, s, n);
    c->arena[c->arena_len + n] = 0;
    c->arena_len += n + 1;
    return 1;
}

static core_entry* core_add_entry(exl_ctx* c)
{
    if (c->nentries == c->capentries) {
        size_t      cap = c->capentries ? c->capentries * 2 : 32;
        core_entry* p = (core_entry*)realloc(c->entries, cap * sizeof *p);
        if (!p)
            return NULL;
        c->entries = p;
        c->capentries = cap;
    }
    return &c->entries[c->nentries++];
}

EXIFLITE_PRIVATE void exl_drop(exl_ctx* c, int t)
{
    size_t i;
    for (i = 0; i < c->nentries; ++i)
        if (c->entries[i].t == t)
            c->entries[i].dead = 1;
}

EXIFLITE_PRIVATE int exl_emit(exl_ctx* c, int t, const char* g0, const char* g1,
                              const char* value, size_t vlen,
                              const char* num, size_t nlen)
{
    core_entry* e;
    exl_drop(c, t);
    if (!(e = core_add_entry(c)))
        return EXL_NOMEM;
    e->t = t;
    e->dead = 0;
    e->g0 = g0;
    e->g1 = g1;
    e->has_num = num != NULL;
    e->noff = e->nlen = 0;
    if (!core_arena_put(c, value, vlen, &e->voff))
        return EXL_NOMEM;
    e->vlen = vlen;
    if (num) {
        if (!core_arena_put(c, num, nlen, &e->noff))
            return EXL_NOMEM;
        e->nlen = nlen;
    }
    return EXL_OK;
}

EXIFLITE_PRIVATE int exl_emit_item(exl_ctx* c, int t, const char* g0, const char* g1,
                                   const char* value, size_t vlen)
{
    core_entry* e = core_add_entry(c);
    if (!e)
        return EXL_NOMEM;
    e->t = t;
    e->dead = 0;
    e->g0 = g0;
    e->g1 = g1;
    e->has_num = 0;
    e->noff = e->nlen = 0;
    if (!core_arena_put(c, value, vlen, &e->voff))
        return EXL_NOMEM;
    e->vlen = vlen;
    return EXL_OK;
}

EXIFLITE_PRIVATE void exl_doubt(exl_ctx* c, int t, const char* why)
{
    if (!c->doubt[t])
        c->doubt[t] = why;
}

EXIFLITE_PRIVATE void exl_doubt_dates(exl_ctx* c, const char* why)
{
    int t;
    for (t = 0; t < EXL_T_COUNT; ++t)
        if (EXL_DATE_TAGS & (1ul << t))
            exl_doubt(c, t, why);
}

EXIFLITE_PRIVATE void exl_scope(exl_ctx* c, int t, const char* why)
{
    exl_doubt(c, t, why);
    c->scope[t] = 1;
}

EXIFLITE_PRIVATE void exl_doubt_other(exl_ctx* c, int t, const char* why)
{
    if (!c->doubt_other[t])
        c->doubt_other[t] = why;
}

EXIFLITE_PRIVATE int exl_fail(exl_ctx* c, const char* why)
{
    if (!c->fail)
        c->fail = why;
    return EXL_OK;
}

EXIFLITE_PRIVATE void exl_set_format(exl_ctx* c, const char* file_type)
{
    c->format = file_type;
}

EXIFLITE_PRIVATE void exl_set_diag_jpeg(exl_ctx* c, int64_t meta_end, int64_t frame_offset)
{
    c->meta_end = meta_end;
    c->frame_offset = frame_offset;
}

/* ---------------------------------------------------------------------------
 * Parse pass and result
 */

static int core_group_match(const core_req* r, const core_entry* e)
{
    int g;
    for (g = 0; g < r->ngroups; ++g)
        if (!core_ieq(r->groups[g], e->g0) && !core_ieq(r->groups[g], e->g1))
            return 0;
    return 1;
}

static size_t core_count_matches(const exiflite* h, const core_req* r, int t)
{
    size_t i, n = 0;
    for (i = 0; i < h->ctx.nentries; ++i) {
        const core_entry* e = &h->ctx.entries[i];
        if (!e->dead && e->t == t && (!r || core_group_match(r, e)))
            ++n;
    }
    return n;
}

/* Fills slot s for tag t (r = the request, NULL for a request of all). */
static void core_fill_slot(exiflite* h, exiflite_tag* s, const core_req* r, int t,
                           exiflite_value** vp)
{
    const exl_ctx* c = &h->ctx;
    size_t         i;

    memset(s, 0, sizeof *s);
    if (t < 0) {
        s->name = r->name;
        s->reason = r->reason;
        return;
    }
    s->name = core_tags[t].name;
    s->desc = core_tags[t].desc;
    s->is_list = core_tags[t].is_list;
    s->binary = core_tags[t].binary;

    for (i = 0; i < c->nentries; ++i) {
        const core_entry* e = &c->entries[i];
        if (e->dead || e->t != t || (r && !core_group_match(r, e)))
            continue;
        if (s->count == 0) {
            s->group[0] = e->g0;
            s->group[1] = e->g1;
            s->value = *vp;
        }
        (*vp)[s->count].s = c->arena + e->voff;
        (*vp)[s->count].len = e->vlen;
        ++s->count;
    }
    if (s->count) {
        /* num items follow the value items */
        size_t k = 0;
        s->num = s->value + s->count;
        for (i = 0; i < c->nentries; ++i) {
            const core_entry* e = &c->entries[i];
            if (e->dead || e->t != t || (r && !core_group_match(r, e)))
                continue;
            if (e->has_num) {
                ((exiflite_value*)s->num)[k].s = c->arena + e->noff;
                ((exiflite_value*)s->num)[k].len = e->nlen;
            } else {
                ((exiflite_value*)s->num)[k] = s->value[k];
            }
            ++k;
        }
        *vp += 2 * s->count;
    }

    if (h->state == EXIFLITE_NEED)
        s->reason = "more data needed";
    else if (h->state == EXIFLITE_UNSUPPORTED)
        s->reason = "unsupported file format";
    else if (r && r->reason)
        s->reason = r->reason;
    else if (c->fail)
        s->reason = c->fail;
    else if (c->doubt[t])
        s->reason = c->doubt[t];
    else if (c->doubt_other[t] && s->count == 0 && (!r || r->ngroups == 0))
        s->reason = c->doubt_other[t];
    s->exact = s->reason == NULL;
}

static int core_build_result(exiflite* h)
{
    exiflite_info*  info = &h->info;
    size_t          nvalues = 0;
    exiflite_value* vp;
    int             i, t, n = 0, all_exact = 1;

    /* room for the value and num items of every slot */
    if (h->all) {
        for (t = 0; t < EXL_T_COUNT; ++t)
            nvalues += 2 * core_count_matches(h, NULL, t);
    } else {
        for (i = 0; i < h->nreq; ++i)
            if (h->req[i].t >= 0)
                nvalues += 2 * core_count_matches(h, &h->req[i], h->req[i].t);
    }
    if (nvalues > h->capvalues) {
        exiflite_value* p = (exiflite_value*)realloc(h->values, nvalues * sizeof *p);
        if (!p)
            return 0;
        h->values = p;
        h->capvalues = nvalues;
    }
    vp = h->values;

    if (h->all) {
        /* the tags present, in the order ExifTool lists them: as found,
         * then ThumbnailImage (extracted at the end), then the Composite
         * tags in the order ExifTool builds them (by name; GPSPosition,
         * which needs the coordinates, after them) */
        static const int late[] = {
            EXL_T_THUMBNAILIMAGE, EXL_T_GPSALTITUDE, EXL_T_GPSLATITUDE, EXL_T_GPSLONGITUDE,
            EXL_T_ROTATION, EXL_T_GPSPOSITION,
        };
        int    seen[EXL_T_COUNT] = { 0 };
        size_t e, k;
        for (e = 0; e < h->ctx.nentries; ++e) {
            const core_entry* en = &h->ctx.entries[e];
            if (en->dead || seen[en->t] || en->t == EXL_T_THUMBNAILIMAGE
                || strcmp(en->g0, "Composite") == 0)
                continue;
            seen[en->t] = 1;
            core_fill_slot(h, &h->slots[n++], NULL, en->t, &vp);
        }
        for (k = 0; k < sizeof late / sizeof late[0]; ++k)
            for (e = 0; e < h->ctx.nentries; ++e)
                if (!h->ctx.entries[e].dead && h->ctx.entries[e].t == late[k] && !seen[late[k]]) {
                    seen[late[k]] = 1;
                    core_fill_slot(h, &h->slots[n++], NULL, late[k], &vp);
                    break;
                }
        /* (ThumbnailImage without EXIFLITE_BINARY is not part of the request) */
        for (t = 0; t < EXL_T_COUNT; ++t)
            if (h->wanted[t] && !h->ctx.scope[t]
                && (h->ctx.doubt[t] || h->ctx.fail || (h->ctx.doubt_other[t] && !seen[t])))
                all_exact = 0;
        for (i = 0; i < n; ++i)
            if (!h->slots[i].exact)
                all_exact = 0;
    } else {
        for (i = 0; i < h->nreq; ++i) {
            core_fill_slot(h, &h->slots[i], &h->req[i], h->req[i].t, &vp);
            if (!h->slots[i].exact)
                all_exact = 0;
        }
        n = h->nreq;
    }
    if (h->all && h->state != EXIFLITE_NEED && h->state != EXIFLITE_UNSUPPORTED && h->ctx.fail)
        all_exact = 0;

    info->tags = h->slots;
    info->ntags = n;
    info->format = h->ctx.format;
    if (h->state == EXIFLITE_NEED || h->state == EXIFLITE_UNSUPPORTED) {
        info->state = h->state;
        info->reason = h->state == EXIFLITE_NEED ? "more data needed" : "unsupported file format";
    } else {
        h->state = all_exact ? EXIFLITE_COMPLETE : EXIFLITE_INCOMPLETE;
        info->state = h->state;
        info->reason = NULL;
        if (!all_exact) {
            info->reason = h->ctx.fail;
            for (i = 0; !info->reason && i < n; ++i)
                info->reason = h->slots[i].reason;
            for (t = 0; !info->reason && t < EXL_T_COUNT; ++t)
                if (!h->all || (h->wanted[t] && !h->ctx.scope[t]))
                    info->reason = h->ctx.doubt[t] ? h->ctx.doubt[t] : h->ctx.doubt_other[t];
            if (!info->reason)
                info->reason = "not exact";
        }
    }
    h->diag.meta_end = h->ctx.meta_end;
    h->diag.frame_offset = h->ctx.frame_offset;
    return 1;
}

/* Clears the per-pass state of the context, keeping its buffers. */
static void core_reset_ctx(exl_ctx* c)
{
    int t;
    c->missing = 0;
    c->miss_off = 0;
    c->miss_len = 0;
    c->fail = NULL;
    for (t = 0; t < EXL_T_COUNT; ++t) {
        c->doubt[t] = c->doubt_other[t] = NULL;
        c->scope[t] = 0;
    }
    c->format = NULL;
    c->meta_end = c->frame_offset = 0;
    c->nentries = 0;
    c->arena_len = 0;
}

/* After a parser ran: NEED when it stopped at a missing range that can
 * still come, else a final state (refined by core_build_result). */
static int core_settle(exiflite* h, int final_input, int final_state)
{
    exl_ctx* c = &h->ctx;
    if (c->missing && !final_input && h->diag.parses >= CORE_MAX_PASSES) {
        exl_fail(c, "too many reads");
        c->missing = 0;
    }
    if (c->missing && !final_input) {
        if (!core_plan_need(h))
            return 0;
        if (h->need.len) {
            h->state = EXIFLITE_NEED;
            return 1;
        }
        exl_fail(c, "file truncated");   /* the range lies past the end */
    }
    c->missing = 0;
    h->state = final_state;
    return 1;
}

/* One parse pass over the bytes held. Sets h->state: NEED with a planned
 * need, or a final state. Returns the state or a negative error. */
static int core_pass(exiflite* h)
{
    exl_ctx*       c = &h->ctx;
    const uint8_t* p;
    size_t         hn;
    int            final_input = h->state != EXIFLITE_NEED;
    int            rc;

    core_reset_ctx(c);
    ++h->diag.parses;

    /* format detection on the first bytes */
    hn = 16;
    if (h->size >= 0 && h->size < (int64_t)hn)
        hn = (size_t)h->size;
    p = exl_bytes(c, 0, hn);
    if (!p) {
        if (!core_settle(h, final_input, EXIFLITE_UNSUPPORTED))
            return EXIFLITE_E_NOMEM;
    } else if (hn >= 2 && p[0] == 0xFF && p[1] == 0xD8) {
        rc = jpeg_parse(c);
        if (rc == EXL_NOMEM)
            return EXIFLITE_E_NOMEM;
        if (!core_settle(h, final_input, EXIFLITE_INCOMPLETE))
            return EXIFLITE_E_NOMEM;
    } else if (hn >= 12 && qt_detect(p, hn)) {
        rc = qt_parse(c, h->size);
        if (rc == EXL_NOMEM)
            return EXIFLITE_E_NOMEM;
        if (!core_settle(h, final_input, EXIFLITE_INCOMPLETE))
            return EXIFLITE_E_NOMEM;
    } else if (xmp_detect(p, hn)) {
        /* an XMP packet is read as a whole */
        if (h->size < 0) {
            exl_set_format(c, "XMP");
            exl_fail(c, "XMP needs the file size");
            h->state = EXIFLITE_INCOMPLETE;
        } else if ((p = exl_bytes(c, 0, (size_t)h->size)) != NULL) {
            if (xmp_parse_file(c, p, (size_t)h->size) == EXL_NOMEM)
                return EXIFLITE_E_NOMEM;
            h->state = EXIFLITE_INCOMPLETE;
        } else {
            exl_set_format(c, "XMP");
            if (!core_settle(h, final_input, EXIFLITE_INCOMPLETE))
                return EXIFLITE_E_NOMEM;
        }
    } else {
        h->state = EXIFLITE_UNSUPPORTED;
    }

    if (!core_build_result(h))
        return EXIFLITE_E_NOMEM;
    return h->state;
}

/* ---------------------------------------------------------------------------
 * Public entries
 */

EXIFLITE_API int exiflite_begin(exiflite* h, int64_t file_size, exiflite_need* need)
{
    size_t k;
    if (!h || !need || file_size < EXIFLITE_SIZE_UNKNOWN)
        return EXIFLITE_E_ARG;

    h->size = file_size;
    h->nchunks = 0;
    memset(&h->diag, 0, sizeof h->diag);
    memset(&h->need, 0, sizeof h->need);
    core_reset_ctx(&h->ctx);

    k = core_new_chunk(h, 0);
    if (k == (size_t)-1)
        return EXIFLITE_E_NOMEM;
    h->need.offset = 0;
    h->need.len = core_clamp(h, 0, CORE_HEAD);
    if (!core_reserve(&h->chunks[k], h->need.len ? h->need.len : 1))
        return EXIFLITE_E_NOMEM;
    h->need.buf = h->chunks[k].data;
    h->need_chunk = k;
    h->state = EXIFLITE_NEED;
    ++h->diag.needs;

    if (h->need.len == 0) {
        /* an empty file */
        h->state = EXIFLITE_UNSUPPORTED;
        memset(need, 0, sizeof *need);
        if (!core_build_result(h))
            return EXIFLITE_E_NOMEM;
        return h->state;
    }
    core_build_result(h);
    *need = h->need;
    return EXIFLITE_NEED;
}

EXIFLITE_API int exiflite_feed(exiflite* h, size_t n, exiflite_need* need)
{
    int rc;
    if (!h || h->state != EXIFLITE_NEED || n > h->need.len)
        return EXIFLITE_E_ARG;

    ++h->diag.feeds;
    h->diag.bytes += (int64_t)n;
    h->chunks[h->need_chunk].len += n;

    if (n == 0) {
        /* no bytes from need.offset on: the end of what can be read */
        h->size = h->need.offset;
        h->state = EXIFLITE_INCOMPLETE;   /* final input from now on */
    } else if (n < h->need.len) {
        h->need.offset += (int64_t)n;
        h->need.len -= n;
        h->need.buf = (uint8_t*)h->need.buf + n;
        if (need)
            *need = h->need;
        return EXIFLITE_NEED;
    }

    rc = core_pass(h);
    if (rc < 0) {
        h->state = EXIFLITE_INCOMPLETE;
        return rc;
    }
    if (need) {
        if (rc == EXIFLITE_NEED)
            *need = h->need;
        else
            memset(need, 0, sizeof *need);
    }
    return rc;
}

EXIFLITE_API const exiflite_info* exiflite_result(const exiflite* h)
{
    return h ? &h->info : NULL;
}

EXIFLITE_API const exiflite_diag* exiflite_diag_info(const exiflite* h)
{
    return h ? &h->diag : NULL;
}

EXIFLITE_API int exiflite_read_mem(exiflite* h, const void* data, size_t len)
{
    exiflite_need need;
    int           rc;
    if (!h || (!data && len))
        return EXIFLITE_E_ARG;
    rc = exiflite_begin(h, (int64_t)len, &need);
    while (rc == EXIFLITE_NEED) {
        memcpy(need.buf, (const uint8_t*)data + need.offset, need.len);
        rc = exiflite_feed(h, need.len, &need);
    }
    return rc;
}

/* ---------------------------------------------------------------------------
 * Versions
 */

#ifndef EXIFLITE_VERSION_STRING
#  define EXIFLITE_VERSION_STRING "Unknown"
#endif

EXIFLITE_API const char* exiflite_version(void)
{
    return EXIFLITE_VERSION_STRING;
}

EXIFLITE_API int exiflite_version_number(void)
{
    return EXIFLITE_VERSION_NUMBER;
}

EXIFLITE_API const char* exiflite_exiftool_version(void)
{
    return "13.68";
}
