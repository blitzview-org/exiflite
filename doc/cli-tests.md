# CLI golden tests: exiflite vs. the original exiftool

The CLI harness (`src/test-cli/`) compares the `exiflite` command-line tool
**byte for byte** against the vendored Perl `exiftool`
(`vendor/exiftool/exiftool`): stdout, stderr and the exit status of every
call in a small matrix of the options and tags exiflite supports. It is a
trimmed copy of the harness of [lexiftool](https://github.com/blitzview-org/lexiftool)
(`src/test-cli/` there), reduced to calls that only read.

exiflite answers a call only when it can reproduce `exiftool -fast` exactly;
otherwise it **declines** (see "Declined calls"). The harness therefore has
three outcomes per case: identical, declined, different.

## Principle

1. A **matrix** of invocations (`src/test-cli/Cases.lua`) is applied to the
   JPEG images in `vendor/exiftool/t/images/`.
2. Every case runs **twice with exactly the same argv**: once with
   `exiflite`, once with the Perl `exiftool`.
3. Each run leaves **one directory** holding everything it did: `stdout.txt`,
   `stderr.txt`, `exit.txt`.
4. Rather than normalising differences away afterwards, the harness creates
   **identical preconditions** for both sides (see "Determinism").
5. The comparison runs **afterwards** over the two resulting trees.

```
runner:  one tool -> one observation tree   (produces only)
compare: two trees -> results               (compares only)
```

The runner knows only the tool's command line; the comparison knows neither
tool nor case list -- the trees describe themselves. Which tool fills the
test role is a profile name (`TEST_CLI_TOOL`), so "Perl against its own
reference" is the same program with a different profile.

## Running

Three targets, in the order in which they are used:

```
make test-cli-gen     # 1. BUILD the reference: Perl exiftool -> test-cli-ref/
make test-cli-perl    # 2. VALIDATE the harness: Perl vs. reference (must be 100%)
make test-cli         # 3. TEST exiflite (release build) vs. reference
```

The order is a dependency: a reference that `test-cli-perl` has not
confirmed says nothing about exiflite. `make check` does not run them.

Each target is nothing but a few environment variables (see "Environment")
plus `lua src/test-cli/main.lua`, so the harness runs without make as well:

```
TEST_CLI_REGEN=1 lua src/test-cli/main.lua                                   # test-cli-gen
TEST_CLI_TOOL=exiftool-perl TEST_CLI_EXPECT_IDENTICAL=1 lua src/test-cli/main.lua  # test-cli-perl
TEST_CLI_TOOL=exiflite lua src/test-cli/main.lua                             # test-cli
```

## Requirements

- Perl (the system Perl on Linux and macOS, Strawberry Perl on Windows) and
  the `vendor/exiftool` submodule;
- Lua 5.4 or newer with [luv](https://github.com/luvit/luv), the libuv
  bindings: `luarocks install luv`;
- a release build of exiflite (`make release`, or
  `cmake -S . -B build/release -DCMAKE_BUILD_TYPE=Release` and
  `cmake --build build/release --config Release`).

The harness uses no shell and no external commands: files are handled
through libuv, and every case is started directly from its argv. The same
code therefore runs on Linux, macOS and Windows; CI runs it on all three.

Run by hand, `make test-cli` is a report: it lists the cases in which the
two tools differ and exits 0. It exits 2 when the harness itself did not get
through (a case directory could not be written, a case exists in one tree only, the trees were made
in different environments). With `TEST_CLI_EXPECT_IDENTICAL=1` any
difference exits 1; `make test-cli-perl` always sets it, and CI sets it for
exiflite too.

The reference tree `test-cli-ref/` is built once and reused; cases added to
the matrix are filled in by the next run. `make test-cli-gen` is needed only
to rebuild it from scratch: after updating `vendor/exiftool`, or switching
the reference Perl. Each tree records its environment in `run.txt`, and the
comparison refuses two trees whose environments differ.

## Declined calls

When exiflite cannot reproduce a call exactly it declines it: exit status 3,
nothing on stdout, and one line on stderr starting with `exiflite: ` and
containing `not decided: <reason>`. A caller then runs exiftool instead.

A case in which exiflite declines in exactly this form counts as
**declined**, never as a difference, whatever the reference printed. The
report counts the declined cases per group and lists the reasons (the text
after `not decided: `) with how often each occurred. Exit status 3 with an
empty stdout but any other stderr is a difference (a malformed decline).
A declined case never makes `TEST_CLI_EXPECT_IDENTICAL=1` fail by itself.

A group of the matrix in which **every** case was declined proves nothing
about exiflite's answers -- a broken build looks exactly like that -- so the
harness prints a prominent warning for it, and with
`TEST_CLI_EXPECT_IDENTICAL=1` exits 1.

The `neg` group holds calls exiflite must decline: options outside its
subset (`-a`, `-G1`, `-b`), a tag it does not know
(`-LensModel`), a file it does not read (a PNG image), a missing file. They
are reported separately; one that exiflite answers instead is noted.

In the Perl self-check the same tool runs twice, so nothing counts as
declined there: every difference is one.

## Calls without tags

Without a tag exiflite prints only part of exiftool's output, so these
cases (variants ending in `.sub`) are compared as a subset: every line of
exiflite's stdout must be a line of the reference's, in the same order
(JSON members without their separating comma), and every line of its
stderr one of the reference's or a note `exiflite: FILE: not all tags
shown: <reason> (use exiftool)`. With such a note and exit status 3 the
case counts as declined (reason: the first note), without one exiflite
must exit 0. Lines of the file system tags whose values change from run to
run (FileModifyDate, FileAccessDate, FileInodeChangeDate, FileCreateDate,
FilePermissions) are left out on both sides.

## Reading results

Both trees (`test-cli-ref/`, `test-cli-out/`, gitignored) have the same
layout: one directory per case, `<group>/<variant>/<case>`, holding
`meta.txt` (the argument template), `stdout.txt`, `stderr.txt`, `exit.txt`
and `work/in/`, the copies of the case's images. A case is inspected with an
ordinary `diff` and rerun by hand in its `work/` directory:

```
diff -r test-cli-ref/read/j.all/Canon.jpg test-cli-out/read/j.all/Canon.jpg
```

At the root of `test-cli-out/`, `summary.txt` gives the counts per group and
per variant, the decline reasons and, for each differing case, the first
differing lines; `failures.txt` is the list of differing cases as TSV,
`declines.txt` the decline reasons (count, reason, first case) and
`results.json` the machine-readable form.

A variant whose reference printed nothing in **every** case (empty stdout
and stderr, exit 0) is marked `SILENT`: it usually hides a construction
error in the matrix.

## The matrix

`src/test-cli/Cases.lua` is the only place where cases are maintained:

| Group | Cases |
|---|---|
| `read`  | every option set x { all sixteen tags, letter-case variants, no tag }, and every `-G` option set x { all sixteen tags, letter-case variants }, one case per JPEG image |
| `tag`   | every tag alone with `-fast` and `-fast -j -n`, one case per JPEG image |
| `multi` | every option set x the three tag sets over lists of two and three files |
| `misc`  | `-ver` |
| `video` | every option set x { the video tags, no tag }, and every `-G` option set x the video tags, over the QuickTime-family test images |
| `neg`   | calls exiflite must decline |

The option sets are `-fast` alone and combined with `-s`, `-S`, `-s -s`,
`-j`, `-j -n`, `-n`, `-n -s`, `-q`, `-j -q`. The `-G` option sets, which
only run with tags, are `-fast` with `-G`, `-G1 -s`, `-G -S`, `-G0:1 -n`
and `-G:0:1 -s`.

## Determinism

Each case runs in its own `work/` directory with relative file names
(`in/<image>`), so `SourceFile` and the `========` headers agree between the
two tools. Both sides run with `TZ=UTC`, `LC_ALL=C`, `PERL_HASH_SEED=0` and
`PERL_PERTURB_KEYS=0`, which the harness sets for every case on top of the
inherited environment. Up to `TEST_CLI_JOBS` cases run at the same time,
each in its own directory. Output is never rewritten -- line endings
included: on Windows both tools write text-mode output (CRLF), and a
difference there is a real one;
only an absolute path of the tree would be replaced by `<CASE>` or `<REPO>`,
and the source location Perl appends to a `die` message (`at FILE line N.`)
is neutralised.

## What counts as identical

stdout and stderr are compared byte for byte. Exit codes are compared by
outcome (both zero or both non-zero).

## Environment

All variables are optional.

| Variable | Meaning |
|---|---|
| `TEST_CLI_TOOL` | profile in the test role: `exiflite` (default), `exiftool-perl`, or `lexiftool` |
| `TEST_CLI_EXIFLITE` | the exiflite binary (default `build/release/exiflite`; on Windows also `exiflite.exe` there or in `Release/`) |
| `TEST_CLI_LEXIFTOOL` | lexiftool's command line, split like shell words (never run through a shell); enables the `lexiftool` profile |
| `TEST_CLI_TRACK` | groups to run: `read`, `tag`, `multi`, `misc`, `neg` or `all` (default) |
| `TEST_CLI_IMAGES` | space-separated basename patterns, e.g. `'Canon.jpg N*.jpg'` |
| `TEST_CLI_LIMIT` | maximum number of images |
| `TEST_CLI_JOBS` | cases run at the same time (default: available CPU cores) |
| `TEST_CLI_REGEN` | rebuild the reference tree from scratch and stop (`make test-cli-gen`) |
| `TEST_CLI_EXPECT_IDENTICAL=1` | any difference fails (exit 1), and so does a group other than `neg` declined in full; single declines do not |
| `TEST_CLI_PERL` | Perl interpreter for the reference (default `perl`) |

The Makefile's `LUA` variable picks the Lua interpreter
(`make test-cli LUA=lua5.4`).

## Corpus run

The corpus run applies the same mechanics to an external corpus of real
camera files: by default Phil Harvey's sample images
(<https://exiftool.org/sample_images.html>, one directory per manufacturer,
image data removed, metadata kept). The page states no licence, so the
images are only fetched on demand (`make corpus-fetch [CORPUS=<dir>]`,
`tools/fetch_corpus.sh`; offline: `tools/fetch_corpus.sh --offline` over
archives put into `<dir>/archives/`) and never committed. Any directory of
the form `<dir>/<Make>/<file>.jpg` works as a corpus (`CORPUS=<dir>`).

Every JPEG file runs with the rows of `Cases.CORPUS` (the option and tag
sets of the matrix): `-fast -j -n` with all sixteen tags, `-fast -s` with
all sixteen tags, `-fast -j` with the letter-case variants, `-fast` and
`-fast -j -n` without a tag, `-fast -G1 -s` with all sixteen tags and
`-fast -G` with the letter-case variants. The files are not
copied: every call runs in the corpus directory and names its file relative
to it (`Canon/Canon_EOS_5D.jpg`), the same for both tools. A case is named
`<Make>~<file>`, since equal file names occur under different makes.

```
make corpus-fetch       # 0. fetch or refresh the corpus (vendor/exiftool-samples)
make test-corpus-gen    # 1. BUILD the reference: Perl exiftool -> test-corpus-ref/
make test-corpus-perl   # 2. VALIDATE: Perl vs. reference (must be 100%)
make test-corpus        # 3. TEST exiflite (release build) vs. reference
```

The `test-corpus*` targets fetch the corpus first when `CORPUS` holds no
`archives/` directory; they are not part of `make check`. The comparison,
the declined outcome, the exit status and the report are those of the
golden test; `test-corpus-out/summary.txt` adds a table per manufacturer
(cases, identical, declined, different). The reference tree is reused like
the golden one: rebuild it with `make test-corpus-gen` after fetching a
changed corpus. Each case directory holds only `meta.txt`, `stdout.txt`,
`stderr.txt` and `exit.txt`; the two trees (`test-corpus-ref/`,
`test-corpus-out/`, gitignored) take a few hundred MB each, mostly file
system blocks of small files.

Variables, besides those of the golden test:

| Variable | Meaning |
|---|---|
| `CORPUS` (make) / `TEST_CORPUS_DIR` | the corpus (default `vendor/exiftool-samples`) |
| `TEST_CORPUS_MAKES` | only these manufacturers, e.g. `'Canon Nikon'` |
| `TEST_CORPUS_TIMEOUT` | time limit per call in seconds (default 60); a call that exceeds it is recorded as exit 124 |

The workflow `.github/workflows/corpus.yml` runs all steps on demand,
for one or all operating systems, with the archives cached.
