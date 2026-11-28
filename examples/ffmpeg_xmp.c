/* Example: the user tags (XMP dc:subject) of a video, read with FFmpeg and
 * exiflite.
 *
 * FFmpeg's MP4/MOV demuxer hands out the file's XMP packet as the metadata
 * entry "xmp" when it is opened with the option export_xmp. exiflite reads
 * that packet the way ExifTool reads an .xmp file, so a COMPLETE result is
 * what `exiftool -fast -XMP:Subject VIDEO` reports.
 *
 * Only the container header is read (avformat_open_input), no stream is
 * decoded.
 *
 *     exiflite_ffmpeg_xmp VIDEO...
 */
#include <libavformat/avformat.h>
#include <libavutil/dict.h>
#include <libavutil/log.h>

#include <stdio.h>
#include <string.h>

#include "exiflite.h"

int main(int argc, char** argv)
{
    static const exiflite_tagid tags[] = { EXIFLITE_XMP_Subject };
    exiflite* h = exiflite_new(1, tags, 0);
    int       i, status = 0;

    if (!h)
        return 1;
    /* FFmpeg's messages concern the streams, which are not used here; a
     * file that cannot be opened is reported below */
    av_log_set_level(AV_LOG_FATAL);
    for (i = 1; i < argc; ++i) {
        AVFormatContext*         fmt = NULL;
        AVDictionary*            opts = NULL;
        const AVDictionaryEntry* xmp;

        av_dict_set(&opts, "export_xmp", "1", 0);
        if (avformat_open_input(&fmt, argv[i], NULL, &opts) < 0) {
            fprintf(stderr, "%s: cannot open\n", argv[i]);
            av_dict_free(&opts);
            status = 1;
            continue;
        }
        av_dict_free(&opts);

        xmp = av_dict_get(fmt->metadata, "xmp", NULL, 0);
        if (!xmp) {
            printf("%s: no XMP packet\n", argv[i]);
        } else {
            int                  rc = exiflite_read_mem(h, xmp->value, strlen(xmp->value));
            const exiflite_info* r = exiflite_result(h);
            if (rc != EXIFLITE_COMPLETE) {
                /* not decided: a full reader (exiftool, lexiftool) knows */
                printf("%s: not decided (%s)\n", argv[i], r->reason ? r->reason : "?");
            } else {
                const exiflite_tag* s = &r->tags[0];
                size_t              k;
                printf("%s: %zu subject(s)", argv[i], s->count);
                for (k = 0; k < s->count; ++k)
                    printf("%s%s", k ? ", " : ": ", s->value[k].s);
                printf("\n");
            }
        }
        avformat_close_input(&fmt);
    }
    exiflite_free(h);
    return status;
}
