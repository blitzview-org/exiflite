# exiflite

[![CI](https://github.com/blitzview-org/exiflite/actions/workflows/ci.yml/badge.svg)](https://github.com/blitzview-org/exiflite/actions/workflows/ci.yml)
[![License: Artistic/GPL](https://img.shields.io/badge/License-Artistic%2FGPL-blue.svg)](LICENSE)

exiflite reads a small set of metadata tags from image and video files
and reports them exactly as [ExifTool](https://exiftool.org/) does with
`exiftool -fast`: capture time (`DateTimeOriginal`, `OffsetTimeOriginal`,
`CreateDate` and the video dates), user tags (`XMP:Subject`,
`IPTC:Keywords`), `Orientation` and `Rotation`, image size, GPS position
and the embedded EXIF thumbnail. Where it cannot be sure of ExifTool's
answer, it says so instead of guessing, and the caller falls back to a
full reader. It is a C99 library and a command-line tool for JPEG and the
QuickTime family (MOV, MP4, 3GP).

## Download

[Prebuilt zips for Linux, macOS and Windows](https://blitzview-org.github.io/exiflite/download/)
-- the page offers the latest release and the development build, a
snapshot of the latest commit on master rebuilt on every push, each with
size and SHA-256; `exiflite -ver -v` prints the build's identity. All
versions are on the [releases page](../../releases). Each
`exiflite-<platform>-<version>.zip`
contains the command-line tool, the static and the shared library with
CMake and pkg-config files, the header and the license (Linux x86-64, macOS
universal, Windows x64). The Windows libraries are built with MSVC; the
Windows zip also holds `lib/libexiflite.a`, a static library for MinGW-w64
(GCC, msvcrt), described in its `README-windows.txt`.

## Why exiflite

- Answers are identical to `exiftool -fast`; every build is checked byte
  for byte against the Perl original. Whatever exiflite does not fully
  understand is reported as such, so the file can go to
  [ExifTool](https://exiftool.org/) or
  [lexiftool](https://github.com/blitzview-org/lexiftool).
- It reads only what the requested tags need, without an interpreter; a
  call takes well under a millisecond.
- Plain C99 with zlib as its one dependency, no global state, output
  independent of locale and time zone; the caller keeps control of the
  I/O.

The chart compares exiflite with [ExifTool](https://exiftool.org/) (Perl),
[lexiftool](https://github.com/blitzview-org/lexiftool) and
[Exiv2](https://exiv2.org/) on the same files, and in process also with
[libexif](https://libexif.github.io/); it is rebuilt on every push to
master ([method](doc/benchmark.md),
[tables](https://blitzview-org.github.io/exiflite/)). The libraries do not
do the same amount of work: ExifTool, lexiftool and Exiv2 read all
metadata of a file, libexif the EXIF block alone, exiflite the requested
tags from EXIF, XMP, IPTC and the image frame.

<a href="https://blitzview-org.github.io/exiflite/">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="https://blitzview-org.github.io/exiflite/benchmark-dark.svg">
    <img alt="Performance comparison of exiflite with ExifTool, lexiftool and Exiv2" src="https://blitzview-org.github.io/exiflite/benchmark.svg">
  </picture>
</a>

## Which library for what

| | Reads | Answers | Use it when |
|---|---|---|---|
| [ExifTool](https://exiftool.org/) | every tag of hundreds of formats; writes too | the reference | you want all metadata, or to write it, and a Perl process per call (or a `-stay_open` session) is acceptable |
| [lexiftool](https://github.com/blitzview-org/lexiftool) | what ExifTool reads | ExifTool's, for the formats it supports | you want ExifTool's complete answers from a single executable or a C API, without Perl |
| [Exiv2](https://exiv2.org/) | EXIF, IPTC and XMP of many image formats; writes too | its own keys and value texts | a C++ program reads and writes the common metadata and does not need ExifTool's answers |
| [libexif](https://libexif.github.io/) | the EXIF block of a JPEG; writes too | its own value texts | a small C program needs raw EXIF only -- no XMP, no IPTC, no video -- and is fine with libexif's reading of it; in process it comes closest to exiflite's speed |
| exiflite | the tags listed above, from JPEG and QuickTime-family files | exactly ExifTool's, or "not decided" per tag | see below |

exiflite is the choice when

- a program reads **a few common tags from many files** -- capture time,
  orientation, keywords, GPS position, image size, the thumbnail -- as an
  image browser, a gallery, an indexer or an importer does, and needs them
  fast;
- the answers must be **ExifTool's**, byte for byte, for instance because
  other parts of the program, its users or earlier runs use ExifTool's
  values (the capture time with its offset, the GPS position in
  ExifTool's notation, the orientation ExifTool picks when several
  sources name one, the user tags in ExifTool's character handling);
- a wrong answer is worse than none: exiflite says per tag whether it is
  certain, so the rare file it does not fully understand can go to
  ExifTool or lexiftool (`exiftool -fast` with the same arguments) and the
  result is the same as if every file had gone there.

It is not the choice when the program needs other tags, writes metadata,
reads formats exiflite does not (HEIC, AVIF, camera RAW, PNG, WebP, ...),
or would rather have some answer than ExifTool's answer: then one of the
general readers above fits better. Where that reader is ExifTool or
lexiftool, exiflite can still be its fast path for the tags it knows.

## Status

Early development (version 0.x): the C API may still change. Formats so
far: JPEG and the QuickTime family (MOV, MP4, 3GP).

## C API

```c
static const exiflite_tagid tags[] = {
    EXIFLITE_DateTimeOriginal, EXIFLITE_XMP_Subject, EXIFLITE_Orientation,
};
exiflite* h = exiflite_new(3, tags, 0);

if (exiflite_read_file(h, "photo.jpg") == EXIFLITE_COMPLETE) {
    const exiflite_info* r = exiflite_result(h);
    /* r->tags[i] answers tags[i]: count 0 = absent, value[k].s = the text */
}
exiflite_free(h);
```

A complete program is [examples/read_tags.c](examples/read_tags.c).

To do the I/O yourself (asynchronous reads, network range requests), drive
the handle with `exiflite_begin` and `exiflite_feed`; `exiflite_read_fp`
and `exiflite_read_mem` read from a `FILE*` and from memory -- also an XMP
packet taken from elsewhere, as in
[examples/ffmpeg_xmp.c](examples/ffmpeg_xmp.c), which reads the user tags
of a video through FFmpeg. A handle is used by one thread at a time; any
number of handles may run in parallel. The header documents each function,
[doc/api.md](doc/api.md) (the man page exiflite(3)) how they fit together.

## Command line

`exiflite` accepts a subset of exiftool's command line and always reads as
`exiftool -fast` does:

```sh
exiflite [-fast] [-j] [-s | -s -s | -S] [-n] [-q] [-TAG...] FILE...
exiflite [-fast] -G[0|1|0:1] [-s | -s -s | -S] [-n] [-q] -TAG... FILE...
exiflite -ver [-v]
exiflite -stay_open True -@ ARGFILE
exiflite -h
```

Given tags, it prints the same stdout, stderr and exit status as
`exiftool -fast`. When it cannot give exiftool's exact answer, it prints
nothing on stdout, the reason on stderr and exits with status 3, so a
script can run `exiftool -fast` with the same arguments instead. Given no
tag, it prints the supported tags each file holds, every line one of
exiftool's lines in exiftool's order. The options and tags:
[doc/cli.md](doc/cli.md) (the man page exiflite(1)).

## Building

```sh
cmake -S . -B build && cmake --build build && ctest --test-dir build
```

The build needs zlib (headers and library: Debian/Ubuntu `zlib1g-dev`,
Fedora `zlib-devel`, Arch `zlib`; macOS has it; on Windows for instance
`vcpkg install zlib`, then `-DZLIB_ROOT=<its installed tree>`). A program
linking the static library links zlib too (`-lexiflite -lz`); CMake's
`find_package(exiflite)` and `pkg-config --static exiflite` add it.

`make build` and `make test` do the same; `make install` installs the
release build with the man pages (`PREFIX`, default `/usr/local`, and
`DESTDIR` are honoured) and, unless staged with `DESTDIR`, an
uninstaller, `share/exiflite/uninstall.sh`, that `make uninstall` runs.
Both run as your user and use sudo only when the target is not writable.
The
`vendor/exiftool`
submodule is needed only for the comparison tests against Perl ExifTool
([doc/cli-tests.md](doc/cli-tests.md)).

## Credits

ExifTool by Phil Harvey defines what exiflite reports: tag names, groups,
value conversions and priority rules. exiflite reproduces that behaviour
for a small set of tags.

## License

Same terms as Perl itself: the Artistic License or the GNU General Public
License, version 1 or later. See [LICENSE](LICENSE). zlib, which exiflite
links, has its own license: [LICENSE-THIRD-PARTY](LICENSE-THIRD-PARTY).
