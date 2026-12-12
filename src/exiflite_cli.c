/* exiflite -- the command-line tool (the exiflite executable; not
 * part of the library).
 *
 * Takes a subset of exiftool's command line and prints what exiftool
 * prints. Supported:
 *
 *   exiflite [-fast] [-j] [-s | -s -s | -S] [-n] [-q] [-TAG...] FILE...
 *   exiflite [-fast] -G[0|1|0:1] [-s | -s -s | -S] [-n] [-q] -TAG... FILE...
 *   exiflite -ver [-v]
 *   exiflite -stay_open True -@ ARGFILE      (ARGFILE "-" = stdin)
 *   exiflite [-h | -help | --help]           (alone: the manual page;
 *                                             no argument: the synopsis)
 *
 * exiflite always answers as `exiftool -fast`; -fast is accepted.
 *
 * With tags, the output is exiftool's byte for byte: stdout, stderr and
 * exit status. Whatever exiflite cannot answer exactly -- an option outside
 * the subset, a tag it does not know, a file that is not COMPLETE, a file
 * without any of the requested tags (exiftool would then print its
 * warnings, which exiflite does not know) -- makes it decline the whole
 * call: nothing on stdout, the reason on stderr, exit status 3 (exiftool's
 * own are 0, 1 and 2), so a caller can run exiftool instead.
 *
 * Without tags, exiftool would print every tag it knows; exiflite prints
 * the part of that output it is sure of: each of its lines is a line of
 * exiftool's output (with -j: each member a member of the same object),
 * in exiftool's order. A tag it is not sure of is left out, the file named
 * on stderr, and the exit status is 3.
 *
 * -stay_open: commands are read from ARGFILE, one argument per line, each
 * ended by -execute[NUM]; after each one "{ready[NUM]}" goes to stdout, as
 * from exiftool. A declined command writes nothing to stdout and its
 * reason to stderr before its {ready}; the session goes on. "-stay_open
 * False" ends it, so does the end of ARGFILE (exiftool would wait for more
 * there); the exit status is then 3 if any command was declined.
 */
#include "exiflite.h"
#include "exiflite_cli_help.h"

#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define EXIT_DECLINED 3


/* ---------------------------------------------------------------------------
 * Output buffer: nothing is written before the whole call is decided
 */

typedef struct out {
    char*  p;
    size_t len, cap;
} out;

static void out_put(out* o, const char* s, size_t n)
{
    if (o->len + n > o->cap) {
        size_t cap = o->cap ? o->cap * 2 : 4096;
        while (cap < o->len + n)
            cap *= 2;
        o->p = (char*)realloc(o->p, cap);
        if (!o->p) {
            fputs("exiflite: out of memory\n", stderr);
            exit(1);
        }
        o->cap = cap;
    }
    memcpy(o->p + o->len, s, n);
    o->len += n;
}

static void out_str(out* o, const char* s)
{
    out_put(o, s, strlen(s));
}

static void out_chr(out* o, char c)
{
    out_put(o, &c, 1);
}

/* What one command holds; freed after the command, at exit, and when a
 * declined command is abandoned. */
typedef struct command {
    exiflite_tagid* tags;
    const char**    files;
    exiflite*       h;
    out             so, se;
} command;

static command g_cmd;
static int     g_session;   /* inside -stay_open: declining ends the command only */
static jmp_buf g_declined;

static void command_free(void)
{
    free((void*)g_cmd.tags);
    free((void*)g_cmd.files);
    exiflite_free(g_cmd.h);
    free(g_cmd.so.p);
    free(g_cmd.se.p);
    memset(&g_cmd, 0, sizeof g_cmd);
}

static void vdeclined(const char* file, const char* hint, const char* why, va_list ap)
{
    fputs("exiflite: ", stderr);
    if (file)
        fprintf(stderr, "%s: ", file);
    fputs("not decided: ", stderr);
    vfprintf(stderr, why, ap);
    fprintf(stderr, " (%s)\n", hint);
    if (g_session)
        longjmp(g_declined, 1);
    exit(EXIT_DECLINED);
}

/* Declines the call for a file exiflite cannot answer exactly. */
static void declined(const char* file, const char* why, ...)
{
    va_list ap;
    va_start(ap, why);
    vdeclined(file, "use exiftool", why, ap);
    va_end(ap);
}

/* Declines the call for its arguments: outside the subset, or wrong. */
static void declined_args(const char* why, ...)
{
    va_list ap;
    va_start(ap, why);
    vdeclined(NULL, "use exiftool, or see exiflite -h", why, ap);
    va_end(ap);
}

/* Declines a call that is wrong for exiftool too. */
static void declined_usage(const char* why)
{
    fprintf(stderr, "exiflite: not decided: %s (see exiflite -h)\n", why);
    if (g_session)
        longjmp(g_declined, 1);
    exit(EXIT_DECLINED);
}

/* ---------------------------------------------------------------------------
 * Values as exiftool prints them
 */

static int utf8_valid(const unsigned char* s, size_t n)
{
    size_t i = 0, j, k;
    while (i < n) {
        unsigned      c = s[i];
        unsigned long cp, min;
        if (c < 0x80) {
            ++i;
            continue;
        }
        if ((c & 0xE0) == 0xC0) { k = 1; cp = c & 0x1F; min = 0x80; }
        else if ((c & 0xF0) == 0xE0) { k = 2; cp = c & 0x0F; min = 0x800; }
        else if ((c & 0xF8) == 0xF0) { k = 3; cp = c & 0x07; min = 0x10000; }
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

static int is_digit(char c) { return c >= '0' && c <= '9'; }

/* exiftool's JSON number test: /^-?(\d|[1-9]\d{1,14})(\.\d{1,16})?(e[-+]?\d{1,3})?$/i */
static int json_number(const char* s, size_t n)
{
    size_t i = 0, d;
    if (i < n && s[i] == '-')
        ++i;
    for (d = 0; i + d < n && is_digit(s[i + d]); ++d) {}
    if (d == 0 || d > 15 || (d > 1 && s[i] == '0'))
        return 0;
    i += d;
    if (i < n && s[i] == '.') {
        ++i;
        for (d = 0; i + d < n && is_digit(s[i + d]); ++d) {}
        if (d == 0 || d > 16)
            return 0;
        i += d;
    }
    if (i < n && (s[i] == 'e' || s[i] == 'E')) {
        ++i;
        if (i < n && (s[i] == '+' || s[i] == '-'))
            ++i;
        for (d = 0; i + d < n && is_digit(s[i + d]); ++d) {}
        if (d == 0 || d > 3)
            return 0;
        i += d;
    }
    return i == n;
}

static int ascii_ieq(const char* s, size_t n, const char* lit)
{
    size_t i;
    if (n != strlen(lit))
        return 0;
    for (i = 0; i < n; ++i) {
        char c = s[i];
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
        if (c != lit[i])
            return 0;
    }
    return 1;
}

/* Two strings equal apart from ASCII letter case (never the locale's). */
static int ascii_ieq2(const char* a, const char* b)
{
    for (; *a && *b; ++a, ++b) {
        char x = *a, y = *b;
        if (x >= 'A' && x <= 'Z') x = (char)(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = (char)(y - 'A' + 'a');
        if (x != y)
            return 0;
    }
    return *a == *b;
}

/* exiftool's EscapeJSON (JSON, not PHP). quote: never a bare number or
 * boolean. Returns 0 when the bytes are not valid UTF-8 (exiftool would
 * repair them with '?'; not reproduced). */
static int json_value(out* o, const char* file, const char* s, size_t n, int quote)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t i;
    if (!quote) {
        if (ascii_ieq(s, n, "true")) {
            out_str(o, "true");
            return 1;
        }
        if (ascii_ieq(s, n, "false")) {
            out_str(o, "false");
            return 1;
        }
        if (json_number(s, n)) {
            out_put(o, s, n);
            return 1;
        }
    }
    if (!utf8_valid((const unsigned char*)s, n))
        declined(file, "a value is not valid UTF-8");
    out_chr(o, '"');
    for (i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\') {
            out_chr(o, '\\');
            out_chr(o, (char)c);
        } else if (c == '\t') {
            out_str(o, "\\t");
        } else if (c == '\n') {
            out_str(o, "\\n");
        } else if (c == '\r') {
            out_str(o, "\\r");
        } else if (c == 0) {
            /* removed */
        } else if (c < 0x20 || c == 0x7F) {
            char u[7] = { '\\', 'u', '0', '0', 0, 0, 0 };
            u[4] = hex[c >> 4];
            u[5] = hex[c & 15];
            out_str(o, u);
        } else {
            out_chr(o, (char)c);
        }
    }
    out_chr(o, '"');
    return 1;
}

/* exiftool's Printable for text output: list items joined with ", ",
 * control characters become '.', NULs vanish, trailing white space goes. */
static void text_value(out* o, const exiflite_value* items, size_t count)
{
    size_t start = o->len, k, i;
    for (k = 0; k < count; ++k) {
        if (k)
            out_str(o, ", ");
        for (i = 0; i < items[k].len; ++i) {
            unsigned char c = (unsigned char)items[k].s[i];
            if (c == 0)
                continue;
            out_chr(o, (c < 0x20 || c == 0x7F) ? '.' : (char)c);
        }
    }
    /* (only spaces can remain at the end: other white space became '.') */
    while (o->len > start && o->p[o->len - 1] == ' ')
        --o->len;
}

/* Whether exiftool reads `name` (the argument without its '-') as one of
 * its options rather than as a tag. Not every option is listed: anything
 * missing here is taken for a tag name, which exiflite does not know
 * either, so the call is declined just the same -- the list only makes the
 * reason right for the common ones. */
static int exiftool_option(const char* name)
{
    static const char* const exact[] = {
        "a", "b", "c", "d", "D", "e", "E", "f", "F", "g", "G", "h", "H", "i", "k", "l", "L",
        "o", "p", "P", "r", "t", "T", "u", "U", "v", "w", "W", "x", "X", "z",
        "all", "api", "args", "csv", "charset", "config", "common_args", "diff", "duplicates",
        "echo", "ee", "efile", "execute", "ext", "extension", "extractEmbedded", "fileOrder",
        "geotag", "globalTimeShift", "groupNames", "help", "htmlFormat", "htmlDump", "if",
        "json", "lang", "list", "listx", "listw", "listf", "listr", "listwf", "listg",
        "listd", "long", "latin", "m", "modules", "overwrite_original",
        "overwrite_original_in_place", "php", "preserve", "printConv", "progress", "quiet",
        "recurse", "scanForXMP", "short", "sort", "srcfile", "stay_open", "struct",
        "tab", "table", "tagsFromFile", "unknown", "unknown2", "use", "userParam",
        "validate", "verbose", "veryShort", "wext", "wm", "xmlFormat", "zip",
    };
    size_t i;
    if ((name[0] == 'G' || name[0] == 'v' || name[0] == 'g') && name[1]
        && ((name[1] >= '0' && name[1] <= '9') || name[1] == ':'))
        return 1;                                   /* -G1, -g0:1, -v2 ... */
    if (strncmp(name, "fast", 4) == 0 && name[4])
        return 1;                                   /* -fast2 ... */
    for (i = 0; i < sizeof exact / sizeof exact[0]; ++i)
        if (strcmp(name, exact[i]) == 0)
            return 1;
    return 0;
}

/* Whether the part of a -G option after the 'G' names group families
 * exiflite knows: empty (family 0), or 0 and 1 separated by ':' (a
 * leading ':' keeps identical neighbours). */
static int group_families(const char* s)
{
    int digit = 0;
    if (*s == 0)
        return 1;
    if (*s == ':')
        ++s;
    for (; *s; ++s) {
        if (*s == '0' || *s == '1') {
            if (digit)
                return 0;   /* (10, 11: other families) */
            digit = 1;
        } else if (*s == ':' && digit) {
            digit = 0;
        } else {
            return 0;
        }
    }
    return digit;
}

/* ---------------------------------------------------------------------------
 * Output of a tag, a file and a call
 */

/* exiftool's GetGroup for -G (families: "0", "1", "0:1" ...; only 0 and 1
 * are known here): one family's name, or several joined with ':', where
 * identical neighbours and empty names are dropped unless the list starts
 * with ':'. */
static void group_name(out* o, const exiflite_tag* tg, const char* families)
{
    const char* last = NULL;
    const char* p;
    int         simplify = families[0] != ':', n = 0;
    for (p = families; *p; ++p) {
        const char* g;
        if (*p == ':')
            continue;
        g = tg->group[*p - '0'] ? tg->group[*p - '0'] : "";
        if (simplify && (!*g || (last && strcmp(g, last) == 0)))
            continue;
        if (n++)
            out_chr(o, ':');
        out_str(o, g);
        last = g;
    }
}

static void json_tag(out* o, const char* file, const exiflite_tag* tg, int numeric,
                     const char* groups)
{
    const exiflite_value* v = numeric ? tg->num : tg->value;
    size_t                k;
    out_str(o, ",\n  \"");
    if (groups) {
        group_name(o, tg, groups);
        out_chr(o, ':');
    }
    out_str(o, tg->name);
    out_str(o, "\": ");
    if (tg->count == 1) {
        json_value(o, file, v[0].s, v[0].len, 0);
        return;
    }
    out_chr(o, '[');
    for (k = 0; k < tg->count; ++k) {
        if (k)
            out_chr(o, ',');
        json_value(o, file, v[k].s, v[k].len, 0);
    }
    out_chr(o, ']');
}

static void text_tag(out* o, const exiflite_tag* tg, int shortfmt, int numeric,
                     const char* groups)
{
    const char* label = shortfmt ? tg->name : tg->desc;
    size_t      wid = 32;
    if (groups) {
        /* sprintf("%-15s ", "[$group]"); a longer group shortens the
         * padding of the label (-S: "[$group] ") */
        size_t start = o->len, gl;
        out_chr(o, '[');
        group_name(o, tg, groups);
        out_chr(o, ']');
        gl = o->len - start;
        if (shortfmt < 2)
            for (; gl < 15; ++gl)
                out_chr(o, ' ');
        out_chr(o, ' ');
        wid = gl > 15 ? 32 - (gl - 15) : 32;
    }
    out_str(o, label);
    if (shortfmt < 2) {
        size_t l = strlen(label);
        for (; l < wid; ++l)
            out_chr(o, ' ');
    }
    out_str(o, ": ");
    text_value(o, numeric ? tg->num : tg->value, tg->count);
    out_chr(o, '\n');
}

static void file_header(out* o, const char* file)
{
    out_str(o, "======== ");
    out_str(o, file);
    out_chr(o, '\n');
}

static void summary(out* o, int nfiles)
{
    char line[64];
    snprintf(line, sizeof line, "%5d image files read\n", nfiles);
    out_str(o, line);
}

/* Writes the buffered output of the call and returns its exit status. */
static int finish(int status)
{
    if (g_cmd.se.len)
        fwrite(g_cmd.se.p, 1, g_cmd.se.len, stderr);
    fwrite(g_cmd.so.p, 1, g_cmd.so.len, stdout);
    command_free();
    return status;
}

/* A file whose tags are not all shown, on stderr. */
static void not_shown(const char* file, const char* why, const char* tag)
{
    out_str(&g_cmd.se, "exiflite: ");
    out_str(&g_cmd.se, file);
    out_str(&g_cmd.se, ": not all tags shown: ");
    if (tag) {
        out_str(&g_cmd.se, tag);
        out_str(&g_cmd.se, ": ");
    }
    out_str(&g_cmd.se, why);
    out_str(&g_cmd.se, " (use exiftool)\n");
}

static int values_utf8(const exiflite_tag* tg, int numeric)
{
    const exiflite_value* v = numeric ? tg->num : tg->value;
    size_t                k;
    for (k = 0; k < tg->count; ++k)
        if (!utf8_valid((const unsigned char*)v[k].s, v[k].len))
            return 0;
    return 1;
}

/* No tags requested: the part of exiftool's output exiflite is sure of.
 * exiftool gives every file it can open a header (or a JSON object), also
 * one in a format it does not know; a file it cannot open gets an error
 * line and a second summary line instead, which are left out here. */
static int run_all(const char** files, int nfiles, int json, int shortfmt, int numeric,
                   int quiet)
{
    exiflite* h = g_cmd.h;
    int       f, t, nobj = 0, unread = 0, unsure = 0;

    for (f = 0; f < nfiles; ++f) {
        const char*          file = files[f];
        int                  rc = exiflite_read_file(h, file);
        const exiflite_info* r = exiflite_result(h);

        if (rc < 0) {
            not_shown(file, rc == EXIFLITE_E_IO ? "cannot read the file" : "error", NULL);
            unread = unsure = 1;
            continue;
        }
        if (json) {
            out_str(&g_cmd.so, nobj++ ? ",\n{\n  \"SourceFile\": " : "[{\n  \"SourceFile\": ");
            json_value(&g_cmd.so, file, file, strlen(file), 1);
        } else if (nfiles > 1 && quiet == 0) {
            file_header(&g_cmd.so, file);
        }
        if (rc != EXIFLITE_COMPLETE) {
            not_shown(file, r->reason ? r->reason : "not complete", NULL);
            unsure = 1;
        }
        for (t = 0; t < r->ntags; ++t) {
            const exiflite_tag* tg = &r->tags[t];
            if (!tg->count || !tg->exact)
                continue;
            if (json) {
                if (!values_utf8(tg, numeric)) {
                    not_shown(file, "a value is not valid UTF-8", tg->name);
                    unsure = 1;
                    continue;
                }
                json_tag(&g_cmd.so, file, tg, numeric, NULL);
            } else {
                text_tag(&g_cmd.so, tg, shortfmt, numeric, NULL);
            }
        }
        if (json)
            out_str(&g_cmd.so, "\n}");
    }
    if (nobj)
        out_str(&g_cmd.so, "]\n");
    if (nfiles > 1 && !quiet && !unread)
        summary(json ? &g_cmd.se : &g_cmd.so, nfiles);
    return finish(unsure ? EXIT_DECLINED : 0);
}

/* ---------------------------------------------------------------------------
 * Main
 */

/* The help, generated from doc/cli.md (make man): the whole manual page
 * for -h, the SYNOPSIS alone without arguments. */
static void help(int full)
{
    const char* const* l;
    if (full) {
        for (l = help_text; *l; ++l)
            printf("%s\n", *l);
        printf("\nVERSION\n    exiflite %s, output of ExifTool %s\n", exiflite_version(),
               exiflite_exiftool_version());
        return;
    }
    printf("exiflite - %s\n(exiflite %s, output of ExifTool %s)\n\nUsage:\n", help_desc,
           exiflite_version(), exiflite_exiftool_version());
    for (l = help_synopsis; *l; ++l)
        printf("  %s\n", *l);
    printf("\nexiflite -h prints the full description.\n");
}

/* One command: argv[0..argc-1] are its arguments (no program name).
 * Returns its exit status; declines through declined(). */
static int run_command(int argc, const char* const* argv)
{
    exiflite_tagid* tags;
    const char**    files;
    int             ntags = 0, nfiles = 0, i, f;
    int          json = 0, shortfmt = 0, numeric = 0, quiet = 0, ver = 0, verbose = 0;
    const char*  groups = NULL;   /* -G: the group families to show */
    exiflite*    h;

    command_free();
    tags = g_cmd.tags = (exiflite_tagid*)calloc((size_t)argc + 1, sizeof *tags);
    files = g_cmd.files = (const char**)calloc((size_t)argc + 1, sizeof *files);
    if (!tags || !files) {
        fputs("exiflite: out of memory\n", stderr);
        return 1;
    }
    for (i = 0; i < argc; ++i) {
        const char* a = argv[i];
        if (a[0] != '-' || a[1] == 0) {
            if (a[0] == '-')
                declined_args("reading from stdin is not supported");
            files[nfiles++] = a;
        } else if (strcmp(a, "-fast") == 0) {
            /* what exiflite always does */
        } else if (strcmp(a, "-j") == 0 || strcmp(a, "-json") == 0) {
            json = 1;
        } else if (strcmp(a, "-s") == 0) {
            ++shortfmt;
        } else if (strcmp(a, "-S") == 0) {
            shortfmt += 2;
        } else if (strcmp(a, "-n") == 0) {
            numeric = 1;
        } else if (strcmp(a, "-q") == 0) {
            ++quiet;
        } else if (strcmp(a, "-ver") == 0) {
            ver = 1;
        } else if (strcmp(a, "-v") == 0) {
            verbose = 1;
        } else if (a[1] == 'G' && group_families(a + 2)) {
            /* -G is -G0 */
            groups = a[2] ? a + 2 : "0";
        } else if (exiftool_option(a + 1)) {
            declined_args("option %s is not supported", a);
        } else {
            /* -TAG or -GROUP:TAG; anything else exiftool would read as an
             * option or a write is outside the subset */
            const char* p;
            int         j, k;
            for (p = a + 1; *p; ++p)
                if (!((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') || is_digit(*p)
                      || *p == '_' || *p == '-' || *p == ':'))
                    declined_args("option %s is not supported", a);
            if (a[1] == '-' || ((a[1] < 'A' || a[1] > 'Z') && (a[1] < 'a' || a[1] > 'z')))
                declined_args("option %s is not supported", a);
            /* the requests exiflite knows, ignoring case as exiftool does */
            for (k = 0; k < (int)EXIFLITE_TAGID_COUNT; ++k)
                if (ascii_ieq2(a + 1, exiflite_tag_string((exiflite_tagid)k)))
                    break;
            if (k == (int)EXIFLITE_TAGID_COUNT)
                declined_args("tag %s is not supported", a);
            for (j = 0; j < ntags; ++j)
                if ((int)tags[j] == k)
                    declined_args("tag %s requested twice", a);
            tags[ntags++] = (exiflite_tagid)k;
        }
    }

    if (ver) {
        if (ntags || nfiles || json || shortfmt || numeric || quiet || groups)
            declined_args("-ver with other arguments is not supported");
        if (verbose)
            printf("exiflite %s\nExifTool-compatible output of ExifTool %s\n",
                   exiflite_version(), exiflite_exiftool_version());
        else
            printf("%s\n", exiflite_exiftool_version());
        command_free();
        return 0;
    }
    if (verbose)
        declined_args("option -v is not supported");
    if (nfiles == 0)
        declined_usage("no file given");
    if (shortfmt > 2)
        declined_args("more than two -s are not supported");

    h = g_cmd.h = exiflite_new(ntags, tags, 0);
    if (!h) {
        fputs("exiflite: out of memory\n", stderr);
        return 1;
    }
    /* (-j turns on exiftool's Duplicates option and drops repeated keys
     * only at output: with groups in the keys, the tags a group of higher
     * priority hides are printed too, which exiflite does not know) */
    if (groups && json)
        declined_args("-G with -j is not supported");
    if (ntags == 0) {
        /* (exiftool then sorts the tags by group) */
        if (groups)
            declined_args("-G without tags is not supported");
        return run_all(files, nfiles, json, shortfmt, numeric, quiet);
    }

    if (json)
        out_chr(&g_cmd.so, '[');
    for (f = 0; f < nfiles; ++f) {
        const char*          file = files[f];
        int                  rc = exiflite_read_file(h, file);
        const exiflite_info* r = exiflite_result(h);
        int                  t, present = 0;

        if (rc == EXIFLITE_E_IO)
            declined(file, "cannot read the file");
        if (rc < 0)
            declined(file, "error %d", rc);
        if (rc != EXIFLITE_COMPLETE)
            declined(file, "%s", r->reason ? r->reason : "not complete");
        for (t = 0; t < r->ntags; ++t)
            present += r->tags[t].count > 0;
        if (!present)
            declined(file, "none of the requested tags is present");

        if (json) {
            if (f)
                out_str(&g_cmd.so, ",\n");
            out_str(&g_cmd.so, "{\n  \"SourceFile\": ");
            json_value(&g_cmd.so, file, file, strlen(file), 1);
            for (t = 0; t < r->ntags; ++t)
                if (r->tags[t].count)
                    json_tag(&g_cmd.so, file, &r->tags[t], numeric, groups);
            out_str(&g_cmd.so, "\n}");
        } else {
            if (nfiles > 1 && quiet == 0)
                file_header(&g_cmd.so, file);
            for (t = 0; t < r->ntags; ++t)
                if (r->tags[t].count)
                    text_tag(&g_cmd.so, &r->tags[t], shortfmt, numeric, groups);
        }
    }
    if (json)
        out_str(&g_cmd.so, "]\n");
    if (nfiles > 1 && !quiet)
        summary(json ? &g_cmd.se : &g_cmd.so, nfiles);
    return finish(0);
}

/* ---------------------------------------------------------------------------
 * -stay_open
 */

/* One line of the argfile without its line end; NULL at the end. */
static char* read_line(FILE* f, out* buf)
{
    int c;
    buf->len = 0;
    while ((c = fgetc(f)) != EOF && c != '\n')
        out_chr(buf, (char)c);
    if (c == EOF && buf->len == 0)
        return NULL;
    while (buf->len && buf->p[buf->len - 1] == '\r')
        --buf->len;
    out_chr(buf, 0);
    return buf->p;
}

/* Runs one session command; returns 1 when it was declined. setjmp lives
 * here, in a frame with nothing of its own to lose, rather than in the
 * session loop. */
static int run_guarded(int argc, const char* const* argv)
{
    if (setjmp(g_declined) == 0) {
        run_command(argc, argv);
        return 0;
    }
    command_free();
    return 1;
}

static int ascii_true(const char* s)
{
    return strcmp(s, "1") == 0 || ascii_ieq(s, strlen(s), "true");
}

/* exiftool's -stay_open loop for the subset: arguments one per line
 * (leading white space removed, empty lines and '#' comments skipped). */
static int stay_open(const char* argfile)
{
    FILE*        f = strcmp(argfile, "-") == 0 ? stdin : fopen(argfile, "rb");
    out          line = { 0, 0, 0 };
    char**       args = NULL;
    size_t       nargs = 0, cap = 0, k;
    int          any_declined = 0, cstr = 0, stop = 0;
    const char*  l;

    if (!f) {
        fprintf(stderr, "Error opening arg file %s\n", argfile);
        return 1;
    }
    g_session = 1;
    while (!stop && (l = read_line(f, &line)) != NULL) {
        const char* a = l;
        while (*a == ' ' || *a == '\t')
            ++a;
        if (*l == '#') {
            if (strncmp(l, "#[CSTR]", 7) == 0)
                cstr = 1;
            continue;
        }
        if (!*a)
            continue;
        if (strncmp(a, "-execute", 8) == 0 && (a[8] == 0 || is_digit(a[8]))) {
            const char* id = a + 8;
            int         quiet = 0;
            fflush(stdout);
            for (k = 0; k < nargs; ++k)
                if (strcmp(args[k], "-q") == 0)
                    quiet = 1;
            if (cstr) {
                fputs("exiflite: not decided: #[CSTR] argfile lines are not supported (use exiftool)\n",
                      stderr);
                any_declined = 1;
            } else if (run_guarded((int)nargs, (const char* const*)args)) {
                any_declined = 1;
            }
            fflush(stderr);
            if (!quiet || *id)
                printf("{ready%s}\n", id);
            fflush(stdout);
            for (k = 0; k < nargs; ++k)
                free(args[k]);
            nargs = 0;
            cstr = 0;
            continue;
        }
        if (nargs && strcmp(args[nargs - 1], "-stay_open") == 0) {
            if (!ascii_true(a)) {
                free(args[--nargs]);
                stop = 1;
                continue;
            }
        }
        if (nargs == cap) {
            cap = cap ? cap * 2 : 16;
            args = (char**)realloc(args, cap * sizeof *args);
            if (!args) {
                fputs("exiflite: out of memory\n", stderr);
                exit(1);
            }
        }
        args[nargs] = (char*)malloc(strlen(a) + 1);
        if (!args[nargs]) {
            fputs("exiflite: out of memory\n", stderr);
            exit(1);
        }
        strcpy(args[nargs++], a);
    }
    for (k = 0; k < nargs; ++k)
        free(args[k]);
    free(args);
    free(line.p);
    if (f != stdin)
        fclose(f);
    g_session = 0;
    return any_declined ? EXIT_DECLINED : 0;
}

int main(int argc, char** argv)
{
    atexit(command_free);
    if (argc == 1
        || (argc == 2
            && (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "-help") == 0
                || strcmp(argv[1], "--help") == 0))) {
        help(argc == 2);
        return 0;
    }
    if (argc > 1 && strcmp(argv[1], "-stay_open") == 0) {
        if (argc != 5 || !ascii_true(argv[2]) || strcmp(argv[3], "-@") != 0)
            declined_args("only `-stay_open True -@ ARGFILE` is supported");
        return stay_open(argv[4]);
    }
    if (argc > 1 && strcmp(argv[1], "-@") == 0)
        declined_args("-@ without -stay_open is not supported");
    return run_command(argc - 1, (const char* const*)(argv + 1));
}
