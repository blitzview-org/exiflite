# Contributing to exiflite

## Never guess

`EXIFLITE_COMPLETE` means byte-identical to `exiftool -fast` (no `-a`): the
same tags present, the same values. Anything exiflite does not fully
understand about a file makes the result `EXIFLITE_INCOMPLETE`, never a
best-effort value reported as complete. Relaxing a rule -- accepting a
variant, widening what counts as understood -- needs parity evidence from
running the test suite against the Perl original; an argument alone is not
enough.

Expected output is never written by hand. It always comes from running the
Perl original (`vendor/exiftool`) on the test images and capturing its
output.

## Language

Everything in this repository -- code, comments, commit messages, issues,
pull requests -- is in English.

## C99 and nothing else

The library is C99 and the C standard library, plus zlib for inflating
Google's HDR+ maker notes (`hdrp.c`, as IO::Uncompress::Gunzip does for
ExifTool), with one platform-specific exception: opening a UTF-8 file name
on Windows is handled in `file.c`. No other platform-conditional code, no
other third-party dependency.

No global mutable state. A handle holds its own state; any number of
handles run in parallel.

## Locale and time zone independence

No locale-dependent C library calls: `printf`/`strtod` for floating-point
values, `isalpha` and the other `is*` classifiers, `tolower`/`toupper`,
`strcoll`, `localeconv`, `setlocale`. No time-zone-dependent calls either:
`mktime`, `localtime`. Output must not change with the host's locale or
time zone.

## Names

Static names get a per-file prefix (`jpeg_`, `tiff_`, ...); internals
shared between files are declared in `src/internal.h` with the
`EXIFLITE_PRIVATE` macro, which hides them from the shared library's
symbol table.

## Man pages

`man/exiflite.1` and `man/exiflite.3` are generated from `doc/cli.md` and
`doc/api.md` by `tools/gen_man.lua` and committed, so building and
installing need no Lua. Edit the Markdown, then run `make man`;
`make check` (and the CI) fails when `man/` is out of date. The converter
accepts a fixed Markdown subset, listed at the top of the script, and
stops with the file and line at anything else.

## Versions

The version is defined in one place, `EXIFLITE_VERSION_MAJOR`, `_MINOR` and
`_PATCH` in `src/exiflite.h`; `CMakeLists.txt` reads it from there and
derives the shared library's soname, the pkg-config version and the
`find_package` version check. Semantic versioning, with the soname as the
part that marks an incompatible change:

- An incompatible change of the API or the ABI -- a function removed or
  its signature changed, a public struct's layout changed, a constant's
  value changed, a documented behaviour a caller relies on changed --
  increments MAJOR, and while MAJOR is 0, MINOR. The soname follows:
  `libexiflite.so.0.MINOR`, from version 1 on `libexiflite.so.MAJOR`.
- Everything else increments PATCH (while MAJOR is 0) or MINOR (from
  version 1 on) for compatible additions, and PATCH for fixes.

The commit that makes an incompatible change increments the version in
the same commit, unless it has already been incremented that way since the
last release. A build from any commit between two releases thus has a
soname that matches its ABI: a program built against the last release is
never run against an incompatible library under the same soname.
Compatible changes increment the version at the latest with the release.

A release is the tag `vMAJOR.MINOR.PATCH` on a commit whose header
carries exactly that version; the release workflow refuses to publish a
tag that does not match, and CMake warns when the last tag is newer than
the header or a tagged commit's header differs from its tag. `v0.0.0` is
the base `git describe` counts from, not a release.

The workflows (`.github/workflows/`): `ci.yml` runs the tests on every
push and pull request; on master it also builds the download zips
(`build.yml`) and publishes them as the rolling pre-release `latest-dev`,
with the benchmark (`benchmark.yml`) and the Pages site (`pages.yml`).
`release.yml` runs on a version tag: it builds the zips with the same
`build.yml`, runs the benchmark on them, publishes the release and then
starts `pages.yml` on master, so the download page offers the new release.
It does not run the tests again, so tag a commit whose master run is
green.
