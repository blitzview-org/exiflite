#!/bin/sh
# Test of examples/ffmpeg_xmp.c (CTest: example-ffmpeg-xmp).
#
#   example_ffmpeg_xmp.sh EXAMPLE FFMPEG PERL EXIFTOOL_DIR WORKDIR
#
# Generates a short MP4 and MOV with FFmpeg, writes user tags into them
# with the Perl ExifTool (as a photo manager would), and requires the
# example to report the same subjects as `exiftool -fast -XMP:Subject`;
# a video without XMP must be reported as such.
set -eu

example=$1 ffmpeg=$2 perl=$3 et_dir=$4 work=$5
# absolute, since the test runs inside WORKDIR
et_dir=$(cd "$et_dir" && pwd)
case $example in /*) ;; *) example=$(pwd)/$example ;; esac
exiftool() { "$perl" -I "$et_dir/lib" "$et_dir/exiftool" "$@"; }

rm -rf "$work"
mkdir -p "$work"
cd "$work"

fail=0
for ext in mp4 mov; do
    "$ffmpeg" -loglevel error -f lavfi -i testsrc=size=64x48:rate=5 -t 1 \
        -pix_fmt yuv420p "base.$ext"
    cp "base.$ext" "none.$ext"
    cp "base.$ext" "tags.$ext"
    exiftool -q -overwrite_original '-XMP:Subject=Strand' '-XMP:Subject=Größe & Höhe' \
        '-XMP:Subject=日本' "tags.$ext"

    # the subjects as ExifTool lists them, one line: "a, b, c"
    want=$(exiftool -fast -s -s -s -XMP:Subject "tags.$ext")
    got=$("$example" "tags.$ext" | sed 's/^[^:]*: [0-9]* subject(s): //')
    if [ "$got" != "$want" ]; then
        echo "tags.$ext: exiftool '$want', example '$got'"
        fail=1
    fi

    got=$("$example" "none.$ext" | sed 's/^[^:]*: //')
    if [ "$got" != "no XMP packet" ]; then
        echo "none.$ext: expected 'no XMP packet', example '$got'"
        fail=1
    fi
done

[ "$fail" = 0 ] && echo "example-ffmpeg-xmp: MP4 and MOV agree with ExifTool"
exit "$fail"
