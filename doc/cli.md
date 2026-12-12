# exiflite(1) -- read image metadata exactly as exiftool -fast does

## SYNOPSIS

```
exiflite [-fast] [-j] [-s | -s -s | -S] [-n] [-q] [-TAG...] FILE...
exiflite [-fast] -G[0|1|0:1] [-s | -s -s | -S] [-n] [-q] -TAG... FILE...
exiflite -stay_open True -@ ARGFILE
exiflite -ver [-v]
exiflite [-h | -help | --help]
```

## DESCRIPTION

**exiflite** reads a small set of metadata tags from image files and prints
them as **exiftool -fast** prints them. It accepts a subset of exiftool's
options and tags, and always reads as exiftool does with **-fast**.

### With tags

Given tags, exiflite prints exactly what **exiftool -fast** prints for the
same command line: the same standard output, the same standard error and
the same exit status.

When exiflite cannot be sure that its output is exiftool's, it does not
guess: it prints nothing on standard output, writes the reason to standard
error and exits with status 3. A script can then run **exiftool -fast** (or
**lexiftool**) with the same arguments. exiflite declines a call when

- an option or tag is outside the subset,
- a file is in a format exiflite does not read, or holds metadata it does
  not fully understand for the requested tags,
- a file holds none of the requested tags (exiftool would then print
  warnings that exiflite does not know),
- a file cannot be read.

### Without tags

Given no tag, exiftool prints every tag it finds; exiflite prints the part
of that output it is sure of, the supported tags each file holds. Every
line it prints is a line exiftool -fast prints for the same command line,
in the same order (with **-j**, every member is a member of the same
file's object), file headers included. The summary line is left out when
a file could not be read.

A tag exiflite is not sure of is left out. For each file where that may be
the case, a line "exiflite: FILE: not all tags shown: REASON (use
exiftool)" goes to standard error, and the exit status is 3. A file in a
format exiflite does not read gets no tags and such a line.

The formats read are JPEG and the QuickTime family (MOV, MP4, M4V, M4A,
3GP); a tag of the one format requested from the other (Rotation from a
JPEG, Keywords from a video) is declined.

## OPTIONS

`-fast`
    Accepted, and what exiflite always does: it answers as exiftool does
    with this option, which stops reading a JPEG at the start of the image
    data. Without it, exiftool may read more of a file (a trailer after the
    image data), so the output to compare with is that of
    **exiftool -fast**.

`-j`, `-json`
    JSON output, as exiftool's **-j**.

`-s`
    Tag names instead of descriptions; given twice (**-s -s**) or as
    **-S**, the short form without padding.

`-n`
    Numerical values (ValueConv) instead of printed ones (PrintConv), as
    exiftool's **-n**.

`-G`, `-G0`, `-G1`, `-G0:1`
    Each tag with its group, as exiftool's **-G**: family 0 ("EXIF"),
    family 1 ("ExifIFD"), or both joined with a colon, where a repeated or
    empty group name is dropped unless the list starts with a colon
    (**-G:0:1**). Only with tags and without **-j**: without tags exiftool
    sorts its output by group, and with **-j** it also prints the tags of
    the same name that a group of higher priority hides.

`-q`
    No file headers and no summary line.

`-TAG`
    A tag to read, one of those listed under TAGS, in any letter case; tags
    are printed in the order given. Without any, see "Without tags".

`-stay_open True -@ ARGFILE`
    Keep running and read commands from ARGFILE ("-" for standard input),
    one argument per line, each command ended by **-execute** or
    **-executeNUM**. After each command exiflite prints **{ready}** (or
    **{readyNUM}**) on standard output, as exiftool does. A declined command
    writes only its reason to standard error before **{ready}**; the
    session goes on. **-stay_open False** ends the session, so does the end
    of ARGFILE.

`-ver`
    Print the version of ExifTool whose output exiflite reproduces; with
    **-v** also exiflite's own version.

`-h`, `-help`, `--help`
    Print this manual page as plain text; called without arguments,
    exiflite prints only the SYNOPSIS. Only as the only argument: with
    others, **-h** is exiftool's HTML option, which exiflite does not
    support.

## TAGS

The requests exiflite accepts, written as for exiftool; any other tag, and
any other group in front of these, is declined:

- **-DateTimeOriginal**, **-OffsetTimeOriginal** (EXIF)
- **-XMP:Subject** (XMP dc:subject), **-IPTC:Keywords** (IPTC)
- **-Orientation** (EXIF IFD0, or IFD1 when IFD0 has none)
- **-ImageWidth**, **-ImageHeight** (the JPEG frame header)
- **-ThumbnailOffset**, **-ThumbnailLength** (EXIF IFD1)
- **-GPSLatitude**, **-GPSLongitude**, **-GPSAltitude**, **-GPSPosition**
  (the EXIF GPS IFD: the Composite tags exiftool builds from it, with the
  reference -- `54 deg 59' 22.80" N`, with **-n** `54.9896666666667` --
  or the GPS IFD's own tag when the reference is missing; in a video the
  Composite tags of QuickTime's GPSCoordinates)
- **-CreateDate**, **-MediaCreateDate** (QuickTime movie and media header,
  UTC as stored), **-CreationDate**, **-AndroidTimeZone** (QuickTime keys),
  **-Rotation** (the matrix of the video track); in a JPEG, **-CreateDate**
  is EXIF's or the XMP xmp:CreateDate, and **-MediaCreateDate** and
  **-CreationDate** have no source exiflite reads (a file holding them is
  declined)

## EXIT STATUS

`0`
    Success, output identical to exiftool's.

`1`
    An error of exiflite itself (out of memory, an ARGFILE that cannot be
    opened).

`3`
    With tags: declined, exiflite cannot give exiftool's exact answer;
    nothing was written to standard output. Without tags: not all of the
    supported tags may be shown.

## EXAMPLES

Capture time and orientation of a photo:

```
exiflite -DateTimeOriginal -Orientation photo.jpg
```

Everything exiflite knows about some photos, with tag names:

```
exiflite -s *.jpg
```

User tags as JSON, falling back to exiftool when exiflite declines:

```
exiflite -j -XMP:Subject -IPTC:Keywords photo.jpg ||
    { [ $? -eq 3 ] &&
      exiftool -fast -j -XMP:Subject -IPTC:Keywords photo.jpg; }
```

## SEE ALSO

exiflite(3), exiftool(1)
