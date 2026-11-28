#!/usr/bin/env bash
#-------------------------------------------------------------------------------
# File:         tools/bench_cli.sh
#
# Derived from: lexiftool's tools/bench_cli.sh
#               (github.com/blitzview-org/lexiftool), trimmed.
#
# Description:  Performance comparison of exiflite with the Perl exiftool
#               and, optionally, lexiftool and Exiv2, on the same machine,
#               in the same run (doc/benchmark.md). The exiftool-compatible
#               tools get the same command line, the one exiflite exists
#               for:
#
#                 -fast -j -n -DateTimeOriginal -OffsetTimeOriginal
#                 -XMP:Subject -IPTC:Keywords -Orientation -ImageWidth
#                 -ImageHeight -ThumbnailOffset -ThumbnailLength FILE...
#
#               and are timed by hyperfine in one invocation per case,
#               directly after each other, so the ratios between them are
#               meaningful even on a shared machine whose absolute times
#               vary.
#
#               Cases (JPEGs from vendor/exiftool/t/images, copied to a
#               temporary directory): start-up (-ver); a mix of JPEGs, each
#               read as one process per call and as a -stay_open session of
#               SESSION commands on the same file, plus the empty session;
#               one process over every JPEG of the image directory that
#               exiflite answers. The report takes a session's time per
#               command as the processing of that file and the rest of a
#               single call as start-up (-ver) plus module loading.
#
#               exiflite answers only what it can reproduce exactly and
#               declines the rest (exit status 3, nothing on stdout); a
#               declined call would measure nothing. So before timing, every
#               file is read once by every tool: each file of the mix must
#               be answered by exiflite (exit status 0, output identical to
#               the Perl exiftool's), or the script stops; the directory
#               case takes the files that pass the same check. A lexiftool
#               output that differs from the Perl one is noted in the report.
#
#               Exiv2 (BENCH_EXIV2, optional) is a compiled reader of the
#               same metadata. It has its own command line and output
#               format, so it is asked for the corresponding keys
#               (EXV_ARGS below; image width and height have no Exiv2 key
#               in a JPEG) and its output is not compared byte for byte:
#               only its DateTimeOriginal must equal the Perl exiftool's
#               for every file of the mix. Its cases are start-up
#               (--version), the single calls and the directory; it has no
#               -stay_open session. It exits with status 1 when a file
#               lacks every requested key, so hyperfine ignores exit
#               statuses whenever it runs.
#
#               Per case and tool hyperfine records wall-clock mean, min,
#               standard deviation and user/system CPU time (--export-json);
#               one extra run per case and tool under GNU time measures the
#               peak resident set size (skipped, with a note, when
#               /usr/bin/time is not GNU time). tools/bench_report.lua then
#               writes OUTDIR/README.md (Markdown tables), index.html,
#               benchmark.svg and benchmark-dark.svg (bar charts) and
#               results.json.
#
# Syntax:       tools/bench_cli.sh OUTDIR PERL_CMD EXIFLITE_CMD [LEXIFTOOL_CMD [RUNS]]
#                 OUTDIR         results directory (created)
#                 PERL_CMD       the Perl exiftool command line, one string, e.g.
#                                'perl -Ivendor/exiftool/lib vendor/exiftool/exiftool'
#                 EXIFLITE_CMD   the exiflite command line, e.g. build/release/exiflite
#                 LEXIFTOOL_CMD  the lexiftool command line; empty: compare
#                                exiflite with the Perl exiftool only
#                 RUNS           timed runs per case and tool (default 20)
#               Environment: BENCH_IMAGES (default vendor/exiftool/t/images),
#               BENCH_MIX (the files of the mix, space-separated names in
#               BENCH_IMAGES), BENCH_LUA (the Lua for the report, default:
#               lua5.5, lua5.4 or lua, whichever is found), BENCH_WARMUP
#               (default 2), BENCH_EXIV2 (the exiv2 command line; empty:
#               no Exiv2), BENCH_SESSION (commands per -stay_open
#               session, default 30). Sessions and the directory run RUNS/4
#               times (at least 3). Needs hyperfine and jq; GNU time for the
#               memory column. Run from the repository root (the Makefile's
#               `bench` target does).
#-------------------------------------------------------------------------------
set -eu

usage() { echo "usage: tools/bench_cli.sh OUTDIR PERL_CMD EXIFLITE_CMD [LEXIFTOOL_CMD [RUNS]]" >&2; exit 2; }
[ $# -ge 3 ] && [ $# -le 5 ] || usage
OUT=$1 PERL_CMD=$2 EXL_CMD=$3 LEX_CMD=${4:-} RUNS=${5:-20}
IMAGES=${BENCH_IMAGES:-vendor/exiftool/t/images}
MIX_FILES=${BENCH_MIX:-Canon.jpg Nikon.jpg Pentax.jpg Panasonic.jpg Apple.jpg GPS.jpg MWG.jpg}
WARMUP=${BENCH_WARMUP:-2}
SESSION=${BENCH_SESSION:-30}
HERE=$(cd "$(dirname "$0")" && pwd)

# the command line under test, the same for every tool
ARGS='-fast -j -n -DateTimeOriginal -OffsetTimeOriginal -XMP:Subject -IPTC:Keywords -Orientation -ImageWidth -ImageHeight -ThumbnailOffset -ThumbnailLength'
# the same keys for Exiv2, exact matches, key and value only
EXV_CMD=${BENCH_EXIV2:-}
EXV_ARGS='-Pkv -K Exif.Photo.DateTimeOriginal -K Exif.Photo.OffsetTimeOriginal -K Xmp.dc.subject -K Iptc.Application2.Keywords -K Exif.Image.Orientation -K Exif.Thumbnail.JPEGInterchangeFormat -K Exif.Thumbnail.JPEGInterchangeFormatLength'

for tool in hyperfine jq; do
    command -v "$tool" >/dev/null || { echo "bench_cli.sh: $tool not found" >&2; exit 1; }
done
LUA=${BENCH_LUA:-$(command -v lua5.5 || command -v lua5.4 || command -v lua || true)}
[ -n "$LUA" ] || { echo "bench_cli.sh: no Lua interpreter for the report (BENCH_LUA)" >&2; exit 1; }
[ -d "$IMAGES" ] || { echo "bench_cli.sh: no image directory $IMAGES (BENCH_IMAGES)" >&2; exit 1; }
# GNU time: BusyBox/bash builtins have no -f %M
TIME=
if [ -x /usr/bin/time ] && /usr/bin/time -f %M true >/dev/null 2>&1; then TIME=/usr/bin/time; fi

# the tools: name and command line, in report order
TOOL_NAMES=(exiftool) TOOL_CMDS=("$PERL_CMD")
if [ -n "$LEX_CMD" ]; then TOOL_NAMES+=(lexiftool); TOOL_CMDS+=("$LEX_CMD"); fi
if [ -n "$EXV_CMD" ]; then TOOL_NAMES+=(exiv2); TOOL_CMDS+=("$EXV_CMD"); fi
TOOL_NAMES+=(exiflite); TOOL_CMDS+=("$EXL_CMD")
for i in "${!TOOL_NAMES[@]}"; do
    ver=-ver; [ "${TOOL_NAMES[$i]}" = exiv2 ] && ver=--version
    # shellcheck disable=SC2086
    ${TOOL_CMDS[$i]} $ver >/dev/null 2>&1 || { echo "bench_cli.sh: ${TOOL_NAMES[$i]} does not run: ${TOOL_CMDS[$i]}" >&2; exit 1; }
done

IMAGES=$(cd "$IMAGES" && pwd)
mkdir -p "$OUT"
OUT=$(cd "$OUT" && pwd)
rm -f "$OUT"/*.json "$OUT"/*.tsv
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
mkdir "$WORK/img" "$WORK/check"

# one call of tool $1 (name) with ARGS on the files $2..., output in $WORK/check;
# prints the exit status
check_call() {
    local name=$1 cmd rc=0 i; shift
    for i in "${!TOOL_NAMES[@]}"; do [ "${TOOL_NAMES[$i]}" = "$name" ] && cmd=${TOOL_CMDS[$i]}; done
    # shellcheck disable=SC2086
    $cmd $ARGS "$@" > "$WORK/check/$name.out" 2>/dev/null || rc=$?
    echo "$rc"
}

# the mix: every file must be answered by exiflite, identically to Perl
: > "$WORK/differs.txt"
for f in $MIX_FILES; do
    [ -f "$IMAGES/$f" ] || { echo "bench_cli.sh: $IMAGES/$f missing (BENCH_MIX)" >&2; exit 1; }
    cp "$IMAGES/$f" "$WORK/img/$f"
    rc=$(check_call exiflite "$WORK/img/$f")
    [ "$rc" = 0 ] && [ -s "$WORK/check/exiflite.out" ] ||
        { echo "bench_cli.sh: exiflite does not answer $f (exit status $rc); the mix must consist of files it answers" >&2; exit 1; }
    check_call exiftool "$WORK/img/$f" >/dev/null
    cmp -s "$WORK/check/exiflite.out" "$WORK/check/exiftool.out" ||
        { echo "bench_cli.sh: exiflite's output for $f differs from the Perl exiftool's" >&2; exit 1; }
    if [ -n "$LEX_CMD" ]; then
        check_call lexiftool "$WORK/img/$f" >/dev/null
        cmp -s "$WORK/check/lexiftool.out" "$WORK/check/exiftool.out" || echo "$f" >> "$WORK/differs.txt"
    fi
    # Exiv2: a sanity check only, its DateTimeOriginal against exiftool's
    if [ -n "$EXV_CMD" ]; then
        want=$(jq -r '.[0].DateTimeOriginal // empty' "$WORK/check/exiftool.out")
        # shellcheck disable=SC2086
        got=$($EXV_CMD $EXV_ARGS "$WORK/img/$f" 2>/dev/null | sed -n 's/^Exif\.Photo\.DateTimeOriginal  *//p' | head -1) || true
        [ -z "$want" ] || [ "$got" = "$want" ] ||
            { echo "bench_cli.sh: Exiv2's DateTimeOriginal for $f is '$got', exiftool's '$want'" >&2; exit 1; }
    fi
done

# the directory: every JPEG of IMAGES that exiflite answers alone, read in
# one process
DIR_LIST=()
for path in "$IMAGES"/*; do
    f=${path##*/}
    case $f in *.[jJ][pP][gG]|*.[jJ][pP][eE][gG]) ;; *) continue ;; esac
    [ -f "$WORK/img/$f" ] || cp "$path" "$WORK/img/$f"
    rc=$(check_call exiflite "$WORK/img/$f")
    if [ "$rc" = 0 ] && [ -s "$WORK/check/exiflite.out" ]; then DIR_LIST+=("$WORK/img/$f"); fi
done
[ "${#DIR_LIST[@]}" -gt 0 ] || { echo "bench_cli.sh: exiflite answers no JPEG of $IMAGES" >&2; exit 1; }
rc=$(check_call exiflite "${DIR_LIST[@]}")
[ "$rc" = 0 ] || { echo "bench_cli.sh: exiflite does not answer the directory call (exit status $rc)" >&2; exit 1; }
check_call exiftool "${DIR_LIST[@]}" >/dev/null
cmp -s "$WORK/check/exiflite.out" "$WORK/check/exiftool.out" ||
    { echo "bench_cli.sh: exiflite's output for the directory call differs from the Perl exiftool's" >&2; exit 1; }
if [ -n "$LEX_CMD" ]; then
    check_call lexiftool "${DIR_LIST[@]}" >/dev/null
    cmp -s "$WORK/check/lexiftool.out" "$WORK/check/exiftool.out" || echo "(directory call)" >> "$WORK/differs.txt"
fi
DIR_FILES=${#DIR_LIST[@]}
DIR_ARGS="$ARGS ${DIR_LIST[*]}"

# the sessions: SESSION commands on the same file, one argument per line
printf -- '-stay_open\nFalse\n' > "$WORK/empty.args"
for f in $MIX_FILES; do
    { i=0; while [ $i -lt "$SESSION" ]; do
          printf -- '%s\n' $ARGS "$WORK/img/$f" -execute; i=$((i + 1)); done
      printf -- '-stay_open\nFalse\n'; } > "$WORK/session-${f%.*}.args"
done

# name | description | arguments (@W@ = the work directory, @A@ = ARGS)
# read-* and session-* pair up by file; the long cases (sessions, the
# directory) run RUNS_LONG times instead of RUNS
CASES="start|start-up only|-ver"
# what the default mix holds, for the report
describe() {
    case $1 in
        Canon.jpg)     echo 'Canon EOS, maker notes' ;;
        Nikon.jpg)     echo 'Nikon, maker notes, EXIF thumbnail' ;;
        Pentax.jpg)    echo 'Pentax, large maker notes, EXIF thumbnail' ;;
        Panasonic.jpg) echo 'Panasonic, maker notes, EXIF thumbnail' ;;
        Apple.jpg)     echo 'Apple iPhone, maker notes, EXIF thumbnail' ;;
        GPS.jpg)       echo 'FujiFilm, GPS, IPTC keywords' ;;
        MWG.jpg)       echo 'XMP subject and IPTC keywords' ;;
        *)             echo "$1" ;;
    esac
}
for f in $MIX_FILES; do CASES="$CASES
read-${f%.*}|$(describe "$f")|@A@ @W@/img/$f"; done
CASES="$CASES
dir-read|$DIR_FILES JPEGs, one process|@D@"
for f in $MIX_FILES; do CASES="$CASES
session-${f%.*}|session of $SESSION commands, $f|-stay_open True -@ @W@/session-${f%.*}.args"; done
CASES="$CASES
session-empty|empty session|-stay_open True -@ @W@/empty.args"
RUNS_LONG=$(( RUNS / 4 )); [ "$RUNS_LONG" -ge 3 ] || RUNS_LONG=3

: > "$OUT/cases.def.tsv"
: > "$OUT/rss.tsv"
echo "$CASES" | while IFS='|' read -r name desc raw; do
    [ -n "$name" ] || continue
    args=${raw//@D@/$DIR_ARGS}; args=${args//@A@/$ARGS}; args=${args//@W@/$WORK}
    shown=${raw//@D@/ARGS FILE... ($DIR_FILES files)}; shown=${shown//@A@/ARGS}
    shown=${shown//@W@\/img\//}; shown=${shown//@W@\//}
    printf '%s\t%s\t%s\n' "$name" "$desc" "$shown" >> "$OUT/cases.def.tsv"
    echo "== $name: $shown"
    runs=$RUNS
    case $name in dir-read|session-*) runs=$RUNS_LONG ;; esac
    # the command per tool; Exiv2 has its own arguments and no sessions
    cmds=() names=() tools=() extra=()
    for i in "${!TOOL_NAMES[@]}"; do
        a=$args
        if [ "${TOOL_NAMES[$i]}" = exiv2 ]; then
            case $name in
                start)          a=--version ;;
                read-*|dir-read) a="$EXV_ARGS ${args#"$ARGS "}" ;;
                *)              continue ;;
            esac
            extra=(--ignore-failure)    # exit status 1: a file without any of the keys
        fi
        cmds+=("${TOOL_CMDS[$i]} $a"); names+=(--command-name "${TOOL_NAMES[$i]}"); tools+=("${TOOL_NAMES[$i]}")
    done
    # -N: no shell in between, the commands are started directly; all tools
    # in one hyperfine call, so they run on the same machine state
    hyperfine -N --warmup "$WARMUP" --runs "$runs" "${extra[@]}" "${names[@]}" \
        --export-json "$OUT/$name.json" "${cmds[@]}" >/dev/null
    # peak RSS, one run per tool (deterministic enough), GNU time
    if [ -n "$TIME" ]; then
        for i in "${!cmds[@]}"; do
            # shellcheck disable=SC2086
            $TIME -f %M -o "$WORK/rss.txt" ${cmds[$i]} >/dev/null 2>&1 || true
            printf '%s\t%s\t%s\n' "$name" "${tools[$i]}" "$(tail -1 "$WORK/rss.txt")" >> "$OUT/rss.tsv"
        done
    fi
done

# the measurements as one TSV: case, tool, mean, min, stddev, user, system (seconds)
: > "$OUT/cases.tsv"
for f in "$OUT"/*.json; do
    name=$(basename "$f" .json)
    jq -r --arg c "$name" '.results[] | [$c, .command, .mean, .min, .stddev, .user, .system] | @tsv' "$f" >> "$OUT/cases.tsv"
done

# metadata
exiftool_ver=$($PERL_CMD -ver 2>/dev/null | head -1)
exiflite_ver=$($EXL_CMD -ver -v 2>/dev/null | sed -n '1s/^exiflite //p')
exiflite_ref=$($EXL_CMD -ver 2>/dev/null | head -1)
lexiftool_ver= lexiftool_ref=
if [ -n "$LEX_CMD" ]; then
    lexiftool_ver=$($LEX_CMD -ver -v 2>/dev/null | sed -n 's/^lexiftool port \([^,]*\),.*/\1/p')
    lexiftool_ref=$($LEX_CMD -ver 2>/dev/null | head -1)
fi
identity=$(git -C "$HERE/.." describe --tags --always --long --dirty --match 'v*' 2>/dev/null || echo unknown)
cpu=$(sed -n 's/^model name\s*: //p' /proc/cpuinfo 2>/dev/null | head -1)
os=$(. /etc/os-release 2>/dev/null && echo "$PRETTY_NAME")
{
    printf 'date\t%s\n' "$(date -u +%Y-%m-%d)"
    printf 'identity\t%s\n' "$identity"
    printf 'tools\t%s\n' "${TOOL_NAMES[*]}"
    printf 'args\t%s\n' "$ARGS"
    printf 'exiftool_version\t%s\n' "$exiftool_ver"
    printf 'exiflite_version\t%s\n' "${exiflite_ver:-$identity}"
    printf 'exiflite_exiftool\t%s\n' "$exiflite_ref"
    if [ -n "$LEX_CMD" ]; then
        printf 'lexiftool_version\t%s\n' "${lexiftool_ver:-unknown}"
        printf 'lexiftool_exiftool\t%s\n' "$lexiftool_ref"
        printf 'lexiftool_differs\t%s\n' "$(tr '\n' ' ' < "$WORK/differs.txt" | sed 's/ $//')"
    fi
    if [ -n "$EXV_CMD" ]; then
        printf 'exiv2_version\t%s\n' "$($EXV_CMD --version 2>/dev/null | sed -n '1s/^exiv2 //p')"
        printf 'exiv2_args\t%s\n' "$EXV_ARGS"
        printf 'exiv2_compared\t%s\n' 'not byte for byte (own output format); DateTimeOriginal checked against exiftool for every file of the mix'
    fi
    printf 'perl_version\t%s\n' "$(perl -e 'print $^V')"
    printf 'cpu\t%s\n' "${cpu:-unknown}"
    printf 'os\t%s\n' "${os:-unknown}"
    printf 'runs\t%s\n' "$RUNS"
    printf 'runs_long\t%s\n' "$RUNS_LONG"
    printf 'warmup\t%s\n' "$WARMUP"
    printf 'session\t%s\n' "$SESSION"
    printf 'mix\t%s\n' "$MIX_FILES"
    printf 'dir_files\t%s\n' "$DIR_FILES"
    printf 'dir_list\t%s\n' "$(for p in "${DIR_LIST[@]}"; do printf '%s ' "${p##*/}"; done | sed 's/ $//')"
    printf 'hyperfine\t%s\n' "$(hyperfine --version)"
    printf 'rss\t%s\n' "${TIME:+GNU time}"
} > "$OUT/meta.tsv"

"$LUA" "$HERE/bench_report.lua" "$OUT"
echo "bench_cli.sh: results in $OUT (README.md, index.html, benchmark.svg, benchmark-dark.svg, results.json)"
