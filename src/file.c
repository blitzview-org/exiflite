/* exiflite -- exiflite_read_file: open a file by its UTF-8 name and run the
 * read loop of exiflite_read_fp on it.
 *
 * The one platform-specific part of the library: on Windows a UTF-8 name
 * has to be converted to UTF-16 and opened with _wfopen, since fopen takes
 * names in the ANSI code page there.
 */
#if !defined(_WIN32) && !defined(_FILE_OFFSET_BITS)
#  define _FILE_OFFSET_BITS 64      /* fseeko on 32-bit POSIX systems */
#endif
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#  define _POSIX_C_SOURCE 200112L
#endif

#include "internal.h"

#include <stdio.h>
#include <stdlib.h>

#if defined(_WIN32)
#  include <windows.h>

static FILE* file_open(const char* path)
{
    int      n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, NULL, 0);
    wchar_t* wpath;
    FILE*    f;
    if (n <= 0)
        return NULL;
    wpath = (wchar_t*)malloc((size_t)n * sizeof *wpath);
    if (!wpath)
        return NULL;
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wpath, n);
    f = _wfopen(wpath, L"rb");
    free(wpath);
    return f;
}
#else
static FILE* file_open(const char* path)
{
    return fopen(path, "rb");
}
#endif

EXIFLITE_API int exiflite_read_file(exiflite* h, const char* path)
{
    FILE* f;
    int   rc;
    if (!h || !path)
        return EXIFLITE_E_ARG;
    f = file_open(path);
    if (!f) {
        exiflite_need need;
        exiflite_begin(h, 0, &need);      /* an empty result, not the last file's */
        return EXIFLITE_E_IO;
    }
    /* exiflite reads in large blocks straight into its own buffers; the
     * stream's buffer would only add a copy. */
    setvbuf(f, NULL, _IONBF, 0);
    rc = exiflite_read_fp(h, f);
    fclose(f);
    return rc;
}
