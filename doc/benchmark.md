# Performance comparison

exiflite is measured against the Perl original, ExifTool, and against
[lexiftool](https://github.com/blitzview-org/lexiftool), ExifTool ported to
Lua and shipped as a single executable, and against
[Exiv2](https://exiv2.org/), a compiled C++ reader of the same metadata
(see [below](#exiv2)) -- as command-line tools and, [in
process](#in-process-the-libraries), as libraries; in process also against
[libexif](https://libexif.github.io/), the small C library for EXIF. Every push to master runs the
comparison on a GitHub-hosted Ubuntu runner: the chart (`benchmark.svg`,
`benchmark-dark.svg`), the tables and the raw data (`results.json`) are
the repository's GitHub Pages site,
<https://blitzview-org.github.io/exiflite/>, and the run's job summary and
artifact.

## What is measured

exiflite, lexiftool and the Perl exiftool get the same command line, the
one exiflite exists for:

```sh
-fast -j -n -DateTimeOriginal -OffsetTimeOriginal -XMP:Subject -IPTC:Keywords \
    -Orientation -ImageWidth -ImageHeight -ThumbnailOffset -ThumbnailLength FILE...
```

and all three print the same bytes for it. exiflite answers only what it
can reproduce exactly and declines everything else (exit status 3,
nothing on stdout), so a declined call would measure nothing: before any
timing, the script reads every file once with each tool and stops unless
exiflite answers every file of the mix with exactly the output of the
Perl exiftool. A lexiftool output that differs from the Perl one is noted
in the report.

The tools run on one machine, in the same job, case by case:
[hyperfine](https://github.com/sharkdp/hyperfine) starts them directly
after each other (no shell in between), 2 warm-up runs, then 20 timed runs
each (sessions and the directory run 5 times). The files are JPEGs from
the test images of the vendored ExifTool (`vendor/exiftool/t/images`),
copied to a temporary directory.

A **single call** -- one process for one file, the everyday use from a
script -- costs start-up, module loading, and the processing of the file.
The chart shows the three as one stacked bar per tool (Exiv2, which has no
session, as one plain bar), as the mean over a
mix of seven JPEGs; the table breaks the mix down by file. The parts come
from three measurements:

| Measurement | Command | Gives |
|---|---|---|
| `start` | `-ver` | start-up alone |
| `read-<file>` | `ARGS FILE`, one process per call | the single call |
| `session-<file>` | `-stay_open True -@ ARGFILE`, 30 commands `ARGS FILE` | processing: (session minus `session-empty`) / 30 |
| `session-empty` | `-stay_open True -@ ARGFILE` with `-stay_open False` only | the session's own start and end |

Module loading is the single call minus start-up minus processing,
clamped at zero. For the Perl exiftool it is the compiling of the modules
a file needs beyond those `-ver` loads (the maker-note tables, XMP, IPTC);
for lexiftool the loading of the corresponding Lua modules. exiflite has
no modules: everything is in one small executable, and the residual is
close to zero. What remains of it is the part of a real read that `-ver`
does not do -- the first use of the C library's file and output functions,
the page faults of the code and data that only a read touches, the opening
of the file -- and measurement noise.

The mix, chosen for variety among the files exiflite answers: `Canon.jpg`
(Canon EOS, maker notes), `Nikon.jpg`, `Pentax.jpg` (large maker notes),
`Panasonic.jpg` and `Apple.jpg` (an iPhone; all four with maker notes and
an EXIF thumbnail), `GPS.jpg` (FujiFilm, with IPTC keywords) and `MWG.jpg`
(XMP subject and IPTC keywords).

`dir-read` is one process over many files: every JPEG of the test images
that exiflite answers on its own, in one call -- throughput in files per
second.

Per case and tool: **wall-clock time** (mean, minimum and standard
deviation of the timed runs; the mean is the bar), **CPU time** (user plus
system) and **peak memory** (the maximum resident set size of one extra run
under GNU `time`; the chart shows the mix mean of the single calls and the
directory run). Every ratio is the Perl exiftool's figure divided by the
tool's: how many times faster, or how many times less memory.

ExifTool's test images are cut down to a few kilobytes, so the processing
here is mostly the parsing of the metadata, which is what all the tools
do; the size of the image data does not change the read time of any of
them, since none decodes the picture.

A GitHub runner is a shared virtual machine: the absolute times differ
from run to run by ten or twenty percent. The ratios between the tools,
measured in the same run on the same machine, do not; the tables show the
minimum next to the mean so the noise is visible.

## Exiv2

Perl ExifTool and lexiftool are interpreters: a large part of what a
single call costs them is starting the interpreter and loading code, so
a comparison with them alone says little about a compiled reader beyond
"no interpreter". Exiv2 is a compiled peer -- a C++ library and command
line tool for EXIF, IPTC and XMP, used by digiKam, darktable, GIMP, KDE
and, through gexiv2, GNOME -- and shows what a general-purpose compiled
reader costs for the same job.

It is asked for the corresponding keys, as exact matches, key and value
only:

```sh
exiv2 -Pkv -K Exif.Photo.DateTimeOriginal -K Exif.Photo.OffsetTimeOriginal \
    -K Xmp.dc.subject -K Iptc.Application2.Keywords -K Exif.Image.Orientation \
    -K Exif.Thumbnail.JPEGInterchangeFormat -K Exif.Thumbnail.JPEGInterchangeFormatLength FILE...
```

What differs from the other tools:

- **No image size.** ImageWidth and ImageHeight come from the JPEG frame
  header; Exiv2 has no tag key for them, so they are left out.
- **Output not compared byte for byte.** Exiv2 has an output format and
  value conversions of its own. As a sanity check, its DateTimeOriginal
  must equal the Perl exiftool's for every file of the mix, or the script
  stops; `results.json` records that Exiv2's output is not compared
  otherwise.
- **No session.** Exiv2 has no `-stay_open` mode, so it has only the
  `start` (`exiv2 --version`), `read-<file>` and `dir-read` cases: its
  single call is one plain bar, not split into start-up, module loading
  and processing, and it has no figure in the "processing alone" block.
  Its `start` case is no clean start-up figure to subtract either:
  `exiv2 --version` does work of its own and can take as long as a read.
- **Exit status.** Exiv2 exits with status 1 when a file has none of the
  requested keys (some files of the directory run), so hyperfine ignores
  exit statuses in a run that includes Exiv2; every tool's answers were
  checked before the timing.

Exiv2 is optional: `BENCH_EXIV2` names its command line; without it the
comparison has three tools (or two).

## In process: the libraries

A program that reads metadata for itself -- an image browser, an indexer
-- links a library and calls it per file; no process is started, no code
loaded per file, nothing printed. `tools/bench_api.sh` measures that,
after `tools/bench_cli.sh` and on the same files (the mix and the
directory list of that run), with one small program per library in
`tools/bench_api/`:

| Library | Per file |
|---|---|
| Image::ExifTool (Perl) | `ImageInfo` with the tags, options `FastScan` 1 and `Duplicates` 0, in a Perl loop |
| lexiftool | `lexiftool_image_info` with the same tags and options, one session (its C API package, shared library) |
| libexiv2 | `ImageFactory::open`, `readMetadata`, the keys above and the image size (`pixelWidth`, `pixelHeight`) |
| libexif | `ExifLoader` on the file, `exif_data_load_data` with `EXIF_DATA_OPTION_FOLLOW_SPECIFICATION` off (it would add the mandatory tags a file lacks, with default values), the corresponding EXIF entries (`exif_entry_get_value`; Orientation as its number); EXIF only: no XMP Subject, no IPTC Keywords, and PixelXDimension/PixelYDimension instead of the size of the JPEG frame |
| exiflite | `exiflite_read_file` on one handle for the tags (the static library) |

Each program looks at every value it gets, as a caller would. Per case
(the mix, the directory) every library first reads the files once (a
warm-up round, which also brings them into the page cache), then reads
them round after round for `BENCH_API_SECONDS` (default 3, at least 5
rounds); the figure is the median round divided by the number of files,
in microseconds per file, and the ratio again the Perl figure divided by
the library's. The libraries run directly after each other on the same
machine.

Before the timing every library reads every file once more and lists the
tags it found (`-check`): exiflite's values must equal Image::ExifTool's,
or the script stops; lexiftool's are compared the same way and a
difference is noted; Exiv2's and libexif's DateTimeOriginal must equal
ExifTool's.

The Perl figure is the core of ExifTool without the start of perl and
without the command-line script around it; lexiftool's likewise without
its start. What remains between the libraries is the work per file
itself: a general reader that parses every directory of the metadata
(ExifTool, lexiftool, Exiv2) against one that reads only what the
requested tags need. libexif parses the EXIF block only, and so does less
work than exiflite, which also reads XMP, IPTC and the JPEG frame and
decides for each tag whether its answer is ExifTool's.

## Running it yourself

```sh
sudo apt install hyperfine jq time lua5.4     # Debian/Ubuntu; Arch: pacman -S hyperfine jq time lua
make bench                                    # exiflite and the Perl exiftool
make bench BENCH_LEXIFTOOL=path/to/lexiftool  # with lexiftool
make bench BENCH_LEXIFTOOL=path/to/lexiftool BENCH_EXIV2=/usr/bin/exiv2   # all four (apt install exiv2)
make bench BENCH_LEXIFTOOL=path/to/lexiftool BENCH_EXIV2=/usr/bin/exiv2 \
    BENCH_LEXIFTOOL_CAPI=path/to/lexiftool-capi-linux-... BENCH_EXIV2_API=1 \
    BENCH_LIBEXIF_API=1                         # and all four in process, plus libexif
```

The in-process part needs a C and a C++ compiler; for libexiv2 its
development files (`apt install libexiv2-dev pkg-config`), for libexif
its own (`apt install libexif-dev`), for lexiftool
the folder of its C API package (`lexiftool-capi-linux-*.zip` of its
releases). Without them it measures Image::ExifTool and exiflite.

lexiftool's standalone executable for Linux is part of its releases and
of its [latest-dev pre-release](https://github.com/blitzview-org/lexiftool/releases/tag/latest-dev).

`make bench` builds the release (`build/release/exiflite`) and runs
`tools/bench_cli.sh build/bench PERL EXIFLITE LEXIFTOOL RUNS` with the
vendored Perl exiftool; it needs the `vendor/exiftool` submodule. It writes
`build/bench/README.md` (the tables), `index.html` (chart and tables as a
page), `benchmark.svg`, `benchmark-dark.svg` and `results.json`;
`tools/bench_report.lua` turns the measurements into those files and can
be run again on its own (`lua tools/bench_report.lua build/bench`).
Variables: `BENCH_LEXIFTOOL` (empty: no lexiftool), `BENCH_EXIV2`
(empty: no Exiv2), `BENCH_RUNS`
(default 20; sessions and the directory run a quarter of that, at least
3), `BENCH_PERL`; the script also reads `BENCH_IMAGES`, `BENCH_MIX` (the
files of the mix), `BENCH_WARMUP`, `BENCH_SESSION` (commands per session,
default 30) and `BENCH_LUA`. Then `make bench` installs the release build
to `build/bench-api/exiflite` and runs `tools/bench_api.sh build/bench
vendor/exiftool/lib build/bench-api/exiflite LEXIFTOOL_CAPI`, which adds
the in-process block and writes the report again; its variables are
`BENCH_LEXIFTOOL_CAPI`, `BENCH_EXIV2_API` (1: with libexiv2) and
`BENCH_API_SECONDS`.

In CI the comparison is a job of the CI workflow (`.github/workflows/ci.yml`,
which calls `benchmark.yml`) on every push to master, and of the release
workflow (`release.yml`) on a version tag. It measures the
executable of the Linux download zip built in the same run -- so the chart
belongs to exactly what that run publishes -- and runs alongside the tests;
it downloads lexiftool's Linux executable and C API package from
lexiftool's latest-dev pre-release, installs Exiv2 (tool and library) from
the runner's package archive, links the in-process programs against the
static library of the same download zip, writes the tables into the job summary and keeps the results
as a run artifact. The zips go out with the chart as the latest-dev
pre-release (on a tag: the release), and `.github/workflows/pages.yml`
then publishes the chart and tables as the Pages site, next to the
download page.
