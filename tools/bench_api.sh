#!/usr/bin/env bash
#-------------------------------------------------------------------------------
# File:         tools/bench_api.sh
#
# Description:  In-process part of the performance comparison
#               (doc/benchmark.md): the libraries instead of the command-line
#               tools, each reading the files in one process, with no
#               process start, no module loading and no output formatting
#               in the time. Runs after tools/bench_cli.sh on the same
#               OUTDIR: it takes the files from there (the mix and the
#               directory list of meta.tsv), adds api.tsv and api-meta.tsv
#               and writes the report again, which then has the in-process
#               block as well.
#
#               The libraries, each through the program of the same name
#               in tools/bench_api/ (bench_api.h has the driver):
#                 exiftool   Image::ExifTool in a Perl loop: ImageInfo with
#                            the tags, FastScan 1, Duplicates 0
#                 lexiftool  its C API: lexiftool_image_info with the same
#                            tags and options, one session
#                 exiv2      libexiv2: ImageFactory::open, readMetadata, the
#                            corresponding keys and the image size
#                 libexif    libexif: ExifLoader and exif_data_load_data
#                            (EXIF only), the corresponding entries
#                 exiflite   its C API: one handle, exiflite_read_file
#               Every library reads the same files, warm in the page cache;
#               per case one warm-up round, then rounds over the files for
#               BENCH_API_SECONDS (at least 5), reported as the median of
#               the rounds per file. Before timing, every library reads
#               every file once (-check): exiflite's values must equal the
#               Perl ExifTool's or the script stops; a lexiftool value that
#               differs is noted in the report; Exiv2 and libexif, with their
#               own keys and value formats, must give the same
#               DateTimeOriginal.
#
# Syntax:       tools/bench_api.sh OUTDIR PERL_LIB EXIFLITE_PREFIX [LEXIFTOOL_PREFIX]
#                 OUTDIR            the directory of a tools/bench_cli.sh run
#                 PERL_LIB          lib directory of Image::ExifTool, e.g.
#                                   vendor/exiftool/lib
#                 EXIFLITE_PREFIX   an exiflite installation or package folder
#                                   (include/exiflite.h, lib/libexiflite.a)
#                 LEXIFTOOL_PREFIX  the folder of lexiftool's C API package
#                                   (include/lexiftool.h, lib/liblexiftool.so.3);
#                                   empty: without lexiftool
#               Environment: BENCH_IMAGES (default vendor/exiftool/t/images,
#               as for bench_cli.sh), BENCH_EXIV2_API (1: with libexiv2,
#               found through pkg-config), BENCH_LIBEXIF_API (1: with
#               libexif, found through pkg-config), BENCH_API_SECONDS (default 3),
#               BENCH_LUA (the Lua for the report), CC, CXX. Run from the
#               repository root (the Makefile's `bench` target does).
#-------------------------------------------------------------------------------
set -eu
usage() { echo "usage: tools/bench_api.sh OUTDIR PERL_LIB EXIFLITE_PREFIX [LEXIFTOOL_PREFIX]" >&2; exit 2; }
[ $# -ge 3 ] && [ $# -le 4 ] || usage
OUT=$1 PERL_LIB=$2 EXL=$3 LEX=${4:-}
IMAGES=${BENCH_IMAGES:-vendor/exiftool/t/images}
SECONDS_PER_CASE=${BENCH_API_SECONDS:-3}
CC=${CC:-cc} CXX=${CXX:-c++}
HERE=$(cd "$(dirname "$0")" && pwd)
SRC=$HERE/bench_api
LUA=${BENCH_LUA:-$(command -v lua5.5 || command -v lua5.4 || command -v lua || true)}
[ -n "$LUA" ] || { echo "bench_api.sh: no Lua interpreter for the report (BENCH_LUA)" >&2; exit 1; }
[ -f "$OUT/meta.tsv" ] || { echo "bench_api.sh: $OUT/meta.tsv missing: run tools/bench_cli.sh first" >&2; exit 1; }
[ -f "$EXL/include/exiflite.h" ] || { echo "bench_api.sh: no include/exiflite.h in $EXL" >&2; exit 1; }
IMAGES=$(cd "$IMAGES" && pwd)
OUT=$(cd "$OUT" && pwd)
PERL_LIB=$(cd "$PERL_LIB" && pwd)
EXL=$(cd "$EXL" && pwd)
[ -z "$LEX" ] || LEX=$(cd "$LEX" && pwd)
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT

meta() { sed -n "s/^$1\t//p" "$OUT/meta.tsv"; }
for f in $(meta mix); do echo "$IMAGES/$f"; done > "$WORK/mix.txt"
for f in $(meta dir_list); do echo "$IMAGES/$f"; done > "$WORK/dir.txt"
[ -s "$WORK/mix.txt" ] && [ -s "$WORK/dir.txt" ] || { echo "bench_api.sh: no mix or directory list in $OUT/meta.tsv" >&2; exit 1; }

# the programs; the libraries as their packages ship them: exiflite static,
# lexiftool the shared library (rpath to the package), libexiv2 and libexif
# as the system has them
echo "== building the benchmark programs"
NAMES=(exiftool) RUN=("perl -I$PERL_LIB $SRC/bench_perl.pl")
if [ -n "$LEX" ]; then
    "$CC" -O2 -std=c99 -I"$SRC" -I"$LEX/include" "$SRC/bench_lexiftool.c" \
        "$LEX/lib/liblexiftool.so.3" -Wl,-rpath,"$LEX/lib" -o "$WORK/bench_lexiftool"
    NAMES+=(lexiftool) RUN+=("$WORK/bench_lexiftool")
fi
if [ "${BENCH_EXIV2_API:-}" = 1 ]; then
    # shellcheck disable=SC2046
    "$CXX" -O2 -std=c++17 -I"$SRC" "$SRC/bench_exiv2.cpp" $(pkg-config --cflags --libs exiv2) -o "$WORK/bench_exiv2"
    NAMES+=(exiv2) RUN+=("$WORK/bench_exiv2")
fi
if [ "${BENCH_LIBEXIF_API:-}" = 1 ]; then
    # shellcheck disable=SC2046
    "$CC" -O2 -std=c99 -I"$SRC" -DBENCH_LIBEXIF_VERSION="\"$(pkg-config --modversion libexif)\"" \
        "$SRC/bench_libexif.c" $(pkg-config --cflags --libs libexif) -o "$WORK/bench_libexif"
    NAMES+=(libexif) RUN+=("$WORK/bench_libexif")
fi
"$CC" -O2 -std=c99 -I"$SRC" -I"$EXL/include" -DEXIFLITE_STATIC "$SRC/bench_exiflite.c" "$EXL/lib/libexiflite.a" \
    -lz -o "$WORK/bench_exiflite"
NAMES+=(exiflite) RUN+=("$WORK/bench_exiflite")

# the check: every library reads every file once
echo "== checking the values"
cat "$WORK/mix.txt" "$WORK/dir.txt" | sort -u > "$WORK/all.txt"
for i in "${!NAMES[@]}"; do
    # shellcheck disable=SC2086
    ${RUN[$i]} -check "$WORK/all.txt" | LC_ALL=C sort > "$WORK/${NAMES[$i]}.chk"
done
cmp -s "$WORK/exiflite.chk" "$WORK/exiftool.chk" ||
    { diff "$WORK/exiftool.chk" "$WORK/exiflite.chk" | head -20 >&2
      echo "bench_api.sh: exiflite's values differ from the Perl ExifTool's" >&2; exit 1; }
differs=
if [ -n "$LEX" ] && ! cmp -s "$WORK/lexiftool.chk" "$WORK/exiftool.chk"; then
    differs=$(diff "$WORK/exiftool.chk" "$WORK/lexiftool.chk" | sed -n 's/^[<>] \([^\t]*\)\t.*/\1/p' | sort -u | tr '\n' ' ' | sed 's/ $//')
fi
if [ -f "$WORK/exiv2.chk" ]; then
    want=$(sed -n 's/^\([^\t]*\)\tDateTimeOriginal\t/\1\t/p' "$WORK/exiftool.chk")
    got=$(sed -n 's/^\([^\t]*\)\tExif\.Photo\.DateTimeOriginal\t/\1\t/p' "$WORK/exiv2.chk")
    [ "$want" = "$got" ] ||
        { echo "bench_api.sh: Exiv2's DateTimeOriginal differs from the Perl ExifTool's" >&2; exit 1; }
fi
if [ -f "$WORK/libexif.chk" ]; then
    want=$(sed -n 's/^\([^\t]*\)\tDateTimeOriginal\t/\1\t/p' "$WORK/exiftool.chk")
    got=$(sed -n 's/^\([^\t]*\)\tDateTimeOriginal\t/\1\t/p' "$WORK/libexif.chk")
    [ "$want" = "$got" ] ||
        { diff <(echo "$want") <(echo "$got") | head -10 >&2
          echo "bench_api.sh: libexif's DateTimeOriginal differs from the Perl ExifTool's" >&2; exit 1; }
fi

# the timing: per case all libraries directly after each other
: > "$OUT/api.tsv"
for c in mix dir; do
    for i in "${!NAMES[@]}"; do
        echo "== $c: ${NAMES[$i]}"
        # shellcheck disable=SC2086
        ${RUN[$i]} "$WORK/$c.txt" "$c" "$SECONDS_PER_CASE" >> "$OUT/api.tsv"
    done
done
{
    printf 'api_seconds\t%s\n' "$SECONDS_PER_CASE"
    printf 'api_tools\t%s\n' "${NAMES[*]}"
    printf 'api_cc\t%s\n' "$("$CC" --version | head -1)"
    printf 'api_differs\t%s\n' "$differs"
} > "$OUT/api-meta.tsv"

"$LUA" "$HERE/bench_report.lua" "$OUT"
echo "bench_api.sh: results added to $OUT"
