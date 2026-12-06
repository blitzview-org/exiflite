# exiflite

[![CI](https://github.com/blitzview-org/exiflite/actions/workflows/ci.yml/badge.svg)](https://github.com/blitzview-org/exiflite/actions/workflows/ci.yml)
[![License: Artistic/GPL](https://img.shields.io/badge/License-Artistic%2FGPL-blue.svg)](LICENSE)

exiflite reads a small set of metadata tags from image files and reports
them exactly as [ExifTool](https://exiftool.org/) does with `exiftool -fast`:
capture time (`DateTimeOriginal`, `OffsetTimeOriginal`), user tags
(`XMP:Subject`, `IPTC:Keywords`), `Orientation`, image size and the
embedded EXIF thumbnail. Where it cannot be sure of ExifTool's answer, it
says so instead of guessing, and the caller falls back to a full reader.
It is a C99 library and a command-line tool; JPEG is the first format.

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
`exiflite-amalgamation-<version>.zip` holds
`exiflite.c` and `exiflite.h` for compiling directly into a project.

## Why exiflite

- Answers are identical to `exiftool -fast`; every build is checked byte
  for byte against the Perl original. Whatever exiflite does not fully
  understand is reported as such, so the file can go to
  [ExifTool](https://exiftool.org/) or
  [lexiftool](https://github.com/blitzview-org/lexiftool).
- It reads only what the requested tags need, without an interpreter or
  external libraries; a call takes well under a millisecond.
- Plain C99 without dependencies, no global state, output independent of
  locale and time zone; the caller keeps control of the I/O.

The chart compares exiflite with [ExifTool](https://exiftool.org/) (Perl),
[lexiftool](https://github.com/blitzview-org/lexiftool) and
[Exiv2](https://exiv2.org/) on the same files; it is rebuilt on every push
to master ([method](doc/benchmark.md),
[tables](https://blitzview-org.github.io/exiflite/)). The tools do not do
the same amount of work: ExifTool, lexiftool and Exiv2 read all metadata of
a file, exiflite only the requested tags.

<a href="https://blitzview-org.github.io/exiflite/">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="https://blitzview-org.github.io/exiflite/benchmark-dark.svg">
    <img alt="Performance comparison of exiflite with ExifTool, lexiftool and Exiv2" src="https://blitzview-org.github.io/exiflite/benchmark.svg">
  </picture>
</a>

## Status

Early development (version 0.x): the C API may still change, JPEG is the
only format so far.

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

`make build` and `make test` do the same; `make install` installs the
release build with the man pages (`PREFIX`, default `/usr/local`, and
`DESTDIR` are honoured). `make amalgamation` writes `dist/exiflite.c` and
`dist/exiflite.h` (needs Lua 5.4 or newer). The `vendor/exiftool`
submodule is needed only for the comparison tests against Perl ExifTool
([doc/cli-tests.md](doc/cli-tests.md)).

## Credits

ExifTool by Phil Harvey defines what exiflite reports: tag names, groups,
value conversions and priority rules. exiflite reproduces that behaviour
for a small set of tags.

## License

Same terms as Perl itself: the Artistic License or the GNU General Public
License, version 1 or later. See [LICENSE](LICENSE).
