# exiflite(3) -- C library reading image metadata with ExifTool's answers

## SYNOPSIS

```
#include <exiflite.h>

exiflite*   exiflite_new(int ntags, const exiflite_tagid tags[], unsigned flags);
void        exiflite_free(exiflite* h);
const char* exiflite_tag_string(exiflite_tagid tag);

int exiflite_begin(exiflite* h, int64_t file_size, exiflite_need* need);
int exiflite_feed(exiflite* h, size_t n, exiflite_need* need);

int exiflite_read_file(exiflite* h, const char* path);
int exiflite_read_fp(exiflite* h, FILE* f);
int exiflite_read_mem(exiflite* h, const void* data, size_t len);

const exiflite_info* exiflite_result(const exiflite* h);
const exiflite_diag* exiflite_diag_info(const exiflite* h);

const char* exiflite_version(void);
const char* exiflite_exiftool_version(void);
int         exiflite_version_number(void);
```

Link with **-lexiflite** (the static library also needs zlib:
**-lexiflite -lz**), or in CMake with **find_package(exiflite)** and the
target **exiflite::exiflite**, which brings zlib along. A program linking
the static library on Windows defines **EXIFLITE_STATIC**.

## DESCRIPTION

exiflite reads a small set of tags from image files and reports them under
ExifTool's names and groups with ExifTool's values, exactly as
**exiftool -fast** reports them. For every requested tag it also says
whether that answer is certain; it never guesses. The header **exiflite.h**
documents every function; this page explains how they fit together.

### The handle

**exiflite_new** creates a handle for a request: the tags to read, as
values of **exiflite_tagid**; **ntags** 0 requests every tag exiflite
knows (ThumbnailImage only with **EXIFLITE_BINARY**), and the result then
lists the tags present in the order exiftool lists them when no tag is
requested. The handle holds the request, the bytes of the current file and the
result, and is reused for file after file, keeping its buffers.
**exiflite_free** releases it.

### Tags

Each **exiflite_tagid** value stands for one request in exiftool's
command-line form and means exactly what that request means to exiftool.
**exiflite_tag_string** returns that text, for passing the same request to
exiftool or lexiftool.

- **EXIFLITE_DateTimeOriginal**, **EXIFLITE_OffsetTimeOriginal**:
  "DateTimeOriginal", "OffsetTimeOriginal"
- **EXIFLITE_XMP_Subject**, **EXIFLITE_IPTC_Keywords**: "XMP:Subject",
  "IPTC:Keywords"
- **EXIFLITE_Orientation**: "Orientation"
- **EXIFLITE_ImageWidth**, **EXIFLITE_ImageHeight**: "ImageWidth",
  "ImageHeight"
- **EXIFLITE_GPSLatitude**, **EXIFLITE_GPSLongitude**,
  **EXIFLITE_GPSAltitude**, **EXIFLITE_GPSPosition**: "GPSLatitude",
  "GPSLongitude", "GPSAltitude", "GPSPosition" -- the location, from the
  EXIF GPS IFD, as exiftool's Composite tags (group Composite; a signed
  number in **num**) or, without a reference, the GPS IFD's own tags
  (group GPS)
- **EXIFLITE_CreateDate**, **EXIFLITE_MediaCreateDate**,
  **EXIFLITE_CreationDate**: "CreateDate", "MediaCreateDate",
  "CreationDate" -- in QuickTime-family files (MOV, MP4, 3GP ...) the
  movie and media header dates and the Keys creation date. In a JPEG,
  CreateDate is the EXIF one (the Exif sub-IFD or IFD0) or, without it, the
  xmp:CreateDate of the XMP packet, converted as exiftool converts XMP dates
  (`2024-06-01T10:20:30+02:00` becomes `2024:06:01 10:20:30+02:00`);
  MediaCreateDate and CreationDate have no JPEG source exiflite reads, so
  for a JPEG they are exact only as absent (see "Dates in a JPEG")
- **EXIFLITE_AndroidTimeZone**, **EXIFLITE_Rotation**: "AndroidTimeZone",
  "Rotation" -- read from QuickTime-family files; never exact for a JPEG
- **EXIFLITE_ThumbnailOffset**, **EXIFLITE_ThumbnailLength**,
  **EXIFLITE_ThumbnailImage**: "ThumbnailOffset", "ThumbnailLength",
  "ThumbnailImage" (its data only with the flag **EXIFLITE_BINARY**)

New values are added before **EXIFLITE_TAGID_COUNT**. A value the library
does not know, from a newer header, makes **exiflite_new** return NULL;
**exiflite_tag_string** returns NULL for it.

### Dates in a JPEG

In a JPEG, DateTimeOriginal, OffsetTimeOriginal, CreateDate,
MediaCreateDate and CreationDate are exact -- present with exiftool's
value, or certainly absent -- unless the file holds something else
exiftool may report under the tag's name (a file holding only the image
and a JFIF header never does):

- an XMP property exiftool may give that name, in any namespace and also
  as a field of a structure (XMP-exif DateTimeOriginal, XMP-pdf and
  XMP-prism CreationDate, a CreateDate other than a plain xmp:CreateDate),
  where the EXIF tag is missing (an EXIF date wins over XMP's);
- without an EXIF DateTimeOriginal, an IPTC or XMP DateCreated, from which
  exiftool builds a Composite DateTimeOriginal;
- a date tag in an EXIF directory exiflite does not take it from (IFD1,
  an InteropIFD, an IFD after IFD1), or a maker note with a date of its own
  (Google HDR+ has a CreateDate);
- a block whose tags exiftool names after its content: a Xiaomi JSON
  (0x9999) with a key path of that name, a Qualcomm APP7, Ocad APP0 or
  JPEG-HDR APP11 segment, an ICC profile with a metadata dictionary, XMP
  properties exiftool reads as a further directory.

### Reading a file

The handle asks for the bytes it needs; the caller reads them into the
buffer the handle provides. **exiflite_begin** starts a file and returns
the first need, **exiflite_feed** reports how many bytes were read and
returns the next state and need:

```
exiflite_need need;
int rc = exiflite_begin(h, file_size, &need);   /* or EXIFLITE_SIZE_UNKNOWN */
while (rc == EXIFLITE_NEED) {
    size_t got = read_at(need.offset, need.buf, need.len);
    rc = exiflite_feed(h, got, &need);
}
```

Feeding fewer bytes than asked for continues the same need; feeding 0 bytes
marks the end of what can be read. The needs are shaped for sequential
reading and include a read-ahead. The I/O stays with the caller, so
blocking reads, asynchronous I/O and network range requests all fit the
same loop.

**exiflite_read_file** (a UTF-8 file name on every platform),
**exiflite_read_fp** (an open stream, from its current position) and
**exiflite_read_mem** (a whole file in memory) run that loop themselves.
**exiflite_read_mem** also takes an XMP packet taken from elsewhere, for
instance from a video demuxer; it is read as ExifTool reads an .xmp file.

### States

`EXIFLITE_COMPLETE`
    Every requested tag is exactly what exiftool -fast reports: the same
    tags present, the same values.

`EXIFLITE_INCOMPLETE`
    The file holds something exiflite does not fully understand for the
    requested tags. The values found may still be useful; an
    authoritative answer needs a full reader (ExifTool, lexiftool).

`EXIFLITE_UNSUPPORTED`
    A file format exiflite does not read.

`EXIFLITE_NEED`
    More bytes are needed (exiflite_begin, exiflite_feed only).

A negative return value is an error: **EXIFLITE_E_ARG** (an invalid
argument or a call out of order), **EXIFLITE_E_NOMEM**, **EXIFLITE_E_IO**
(the file could not be opened or read).

### The result

**exiflite_result** returns the result of the current file: its state, a
reason when it is not complete, the file format, and one slot per
requested tag, **tags[i]** answering request **i**. A slot carries the tag
name, its groups (families 0 and 1), the number of items (0: absent; a list
tag such as Subject has one item per entry), the items as ExifTool prints
them (**value**) and as exiftool -n prints them (**num**), and **exact**:
the slot is certainly ExifTool's answer, present or absent. Strings are
NUL-terminated.

The result and everything it points to stays valid until the next
exiflite_begin, exiflite_feed, exiflite_read_* or exiflite_free on the
handle.

### Threads and locale

exiflite has no global state. A handle is used by one thread at a time;
any number of handles may be used in parallel. Nothing it returns depends
on the host's locale or time zone: numbers use "." as the decimal
separator, text is compared as bytes.

### Versions

exiflite follows semantic versioning. **EXIFLITE_VERSION_MAJOR**,
**EXIFLITE_VERSION_MINOR** and **EXIFLITE_VERSION_PATCH** in the header
give the version a program is compiled against,
**EXIFLITE_VERSION_NUMBER** the same as MAJOR * 10000 + MINOR * 100 +
PATCH; **exiflite_version_number** returns that number of the library
in use. MAJOR changes with every incompatible change of the API or the
ABI, and while MAJOR is 0, MINOR does. A program therefore runs with any
library of the same MAJOR (MAJOR 0: the same MINOR) that is not older than
its header. The shared library's soname carries exactly that part:
**libexiflite.so.0.MINOR**, from version 1 on **libexiflite.so.MAJOR**.
**exiflite_version** names the build itself (a git describe),
**exiflite_exiftool_version** the ExifTool version whose answers the
build has been verified against.

## EXAMPLE

```
static const exiflite_tagid tags[] = { EXIFLITE_DateTimeOriginal, EXIFLITE_XMP_Subject };
exiflite* h = exiflite_new(2, tags, 0);

if (exiflite_read_file(h, "photo.jpg") == EXIFLITE_COMPLETE) {
    const exiflite_info* r = exiflite_result(h);
    const exiflite_tag*  s = &r->tags[1];
    for (size_t k = 0; k < s->count; ++k)
        printf("%s\n", s->value[k].s);
}
exiflite_free(h);
```

## SEE ALSO

exiflite(1), exiftool(1)
