/* Example: the capture time, user tags and orientation of image files.
 *
 *     exiflite_read_tags FILE...
 *
 * Prints, per file, whether exiflite's answer is complete (identical to
 * `exiftool -fast` for these tags) or why not, then the tags found with
 * their groups. A tag marked "not exact" may differ from ExifTool's
 * answer; a caller that needs certainty asks a full reader for that file.
 */
#include <stdio.h>
#include "exiflite.h"

int main(int argc, char** argv)
{
    static const exiflite_tagid tags[] = {
        EXIFLITE_DateTimeOriginal, EXIFLITE_XMP_Subject, EXIFLITE_IPTC_Keywords,
        EXIFLITE_Orientation,
    };
    exiflite* h = exiflite_new(4, tags, 0);
    if (!h)
        return 1;

    for (int i = 1; i < argc; ++i) {
        int rc = exiflite_read_file(h, argv[i]);
        if (rc < 0)
            continue;
        const exiflite_info* r = exiflite_result(h);
        printf("%s: %s\n", argv[i], rc == EXIFLITE_COMPLETE ? "complete" : r->reason);
        for (int t = 0; t < r->ntags; ++t) {
            const exiflite_tag* tg = &r->tags[t];
            if (tg->count == 0)
                continue;                      /* not present */
            printf("  %s:%s", tg->group[1], tg->name);
            for (size_t k = 0; k < tg->count; ++k)
                printf(" [%s]", tg->value[k].s);
            printf("%s\n", tg->exact ? "" : "  (not exact)");
        }
    }
    exiflite_free(h);
    return 0;
}
