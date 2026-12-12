--------------------------------------------------------------------------------
-- File:         test-cli/Cases.lua
--
-- Derived from: lexiftool's src/test-cli/Cases.lua
--               (github.com/blitzview-org/lexiftool); the matrix is exiflite's
--               own.
--
-- Description:  The CLI test matrix -- pure data, plus the flattening into the
--               list of individual test cases.
--
--               This is where new variants are added, and the only file one
--               needs to read to know WHAT is tested. It contains no logic
--               about how a case is executed or compared.
--
--               The matrix covers exactly the subset exiflite implements
--               (src/exiflite_cli.c): the options -fast, -j, -s, -s -s, -S,
--               -n, -q, -G[0|1|0:1] and -ver, and the tags below, plain and
--               group-qualified.
--
--               Groups (Cases.GROUPS):
--                 read   every option set x { all tags, letter-case variants,
--                        no tag (compared as a subset) }, and the -G option
--                        sets x { all tags, letter-case variants },
--                        one case per JPEG image
--                 tag    every tag alone with -fast and -fast -j -n, one case
--                        per JPEG image
--                 multi  every option set x the same option and tag sets
--                        over a few lists of two and three files
--                 misc   calls without a file (-ver)
--                 video  every option set x { the video tags, no tag }, and
--                        the -G option sets x the video tags, over
--                        the QuickTime-family test images (MOV, M4A)
--                 neg    calls exiflite must decline (an option or tag outside
--                        the subset, a file it does not read);
--                        `expect = 'declined'` reports them separately
--
--               A row is { label = '...', args = '...' } plus, optionally,
--               `images = { basename, ... }`: the case then runs once over
--               exactly these files instead of once per JPEG image. An unknown
--               basename stops the matrix build.
--
--               Placeholders in `args` (substituted as whole words):
--                 @@    the case's files, `in/<image>` each, in list order
--                 %IN%  the directory holding them, `in`
--------------------------------------------------------------------------------

local Cases = {}

-- The option sets. -fast is always present: exiflite always answers as
-- `exiftool -fast`, so that is the reference (without -fast exiftool may
-- read more of a file).
local OPTIONS = {
    { label = 'fast', args = '-fast' },
    { label = 's',    args = '-fast -s' },
    { label = 'vs',   args = '-fast -S' },   -- -S = -veryShort (not 'S': see Cases.build)
    { label = 's-s',  args = '-fast -s -s' },
    { label = 'j',    args = '-fast -j' },
    { label = 'j-n',  args = '-fast -j -n' },
    { label = 'n',    args = '-fast -n' },
    { label = 'n-s',  args = '-fast -n -s' },
    { label = 'q',    args = '-fast -q' },
    { label = 'j-q',  args = '-fast -j -q' },
}

-- The group options (-G), run with tags only and without -j: without tags
-- exiftool sorts its output by group, and with -j it also prints the tags
-- of the same name a group of higher priority hides, neither of which
-- exiflite reproduces.
local GOPTIONS = {
    { label = 'G',       args = '-fast -G' },
    { label = 'G1-s',    args = '-fast -G1 -s' },
    { label = 'G-vs',    args = '-fast -G -S' },
    { label = 'G0-1-n',  args = '-fast -G0:1 -n' },
    { label = 'Gc0-1-s', args = '-fast -G:0:1 -s' },
}

-- The requests exiflite takes, in the form of its exiflite_tagid list
-- (exiflite.h). (ThumbnailImage is known to it but never reproduced
-- exactly, so it is not part of the matrix.)
local TAGS = {
    'DateTimeOriginal', 'OffsetTimeOriginal', 'XMP:Subject', 'IPTC:Keywords', 'Orientation',
    'ImageWidth', 'ImageHeight', 'ThumbnailOffset', 'ThumbnailLength',
    'GPSLatitude', 'GPSLongitude', 'GPSAltitude', 'GPSPosition',
    'CreateDate', 'MediaCreateDate', 'CreationDate',
}

-- 'case': the same requests in other letter case, which exiftool (and so
-- exiflite) accepts, in another order.
-- 'sub': no tag at all -- exiflite prints the part of exiftool's output it
-- is sure of, compared as a subset (Compare.lua, SUBSET).
local TAG_SETS = {
    { label = 'all',  args = '-' .. table.concat(TAGS, ' -') },
    { label = 'sub',  args = '' },
    { label = 'case', args = '-xmp:subject -datetimeoriginal -IPTC:KEYWORDS ' ..
                             '-orientation -IMAGEWIDTH -thumbnailoffset -gpsposition -GPSLATITUDE ' ..
                             '-createdate -CREATIONDATE' },
}

-- The option sets the single tags run with.
local TAG_OPTIONS = { OPTIONS[1], OPTIONS[6] }

-- The file lists of the multi group: two and three files exiflite reads, and
-- a pair with one file it declines (which declines the whole call).
local MULTI_LISTS = {
    { 'Canon.jpg', 'Nikon.jpg' },
    { 'GPS.jpg', 'Sony.jpg', 'MWG.jpg' },
    { 'Canon.jpg', 'ExifTool.jpg' },
}

local function cross(opts, tagSets)
    local rows = {}
    for _, o in ipairs(opts) do
        for _, t in ipairs(tagSets) do
            rows[#rows + 1] = { label = o.label .. '.' .. t.label,
                                args = o.args .. (t.args ~= '' and ' ' .. t.args or '') .. ' @@' }
        end
    end
    return rows
end

local READ = cross(OPTIONS, TAG_SETS)
for _, r in ipairs(cross(GOPTIONS, { TAG_SETS[1], TAG_SETS[3] })) do READ[#READ + 1] = r end

local TAG = {}
for _, o in ipairs(TAG_OPTIONS) do
    for _, tag in ipairs(TAGS) do
        -- (no ':' in a directory name: Windows does not allow it)
        TAG[#TAG + 1] = { label = o.label .. '.' .. tag:gsub(':', '-'), args = o.args .. ' -' .. tag .. ' @@' }
    end
end

-- The corpus run (corpus.lua) applies these rows to every JPEG file of the
-- corpus, one case per file: the same option and tag sets as above.
local function row(optLabel, tagLabel)
    local o, t
    for _, x in ipairs(OPTIONS) do if x.label == optLabel then o = x end end
    for _, x in ipairs(GOPTIONS) do if x.label == optLabel then o = x end end
    for _, x in ipairs(TAG_SETS) do if x.label == tagLabel then t = x end end
    return { label = o.label .. '.' .. t.label,
             args = o.args .. (t.args ~= '' and ' ' .. t.args or '') .. ' @@' }
end
Cases.CORPUS = { row('j-n', 'all'), row('s', 'all'), row('j', 'case'), row('fast', 'sub'),
                 row('j-n', 'sub'), row('G1-s', 'all'), row('G', 'case') }

-- The video rows (TEST_CORPUS_ROWS=video): the tags exiflite reads from a
-- QuickTime-family file, with -j -n and -s, and no tag at all.
local VIDEO_TAGS = {
    'CreateDate', 'MediaCreateDate', 'CreationDate', 'AndroidTimeZone', 'XMP:Subject',
    'ImageWidth', 'ImageHeight', 'Rotation', 'GPSLatitude', 'GPSLongitude', 'GPSAltitude',
    'GPSPosition', 'DateTimeOriginal', 'Orientation',
}
local VIDEO_ARGS = '-' .. table.concat(VIDEO_TAGS, ' -')
Cases.CORPUS_ROWS = {
    photo = Cases.CORPUS,
    video = {
        { label = 'j-n.video', args = '-fast -j -n ' .. VIDEO_ARGS .. ' @@' },
        { label = 's.video',   args = '-fast -s ' .. VIDEO_ARGS .. ' @@' },
        { label = 'G1-s.video', args = '-fast -G1 -s ' .. VIDEO_ARGS .. ' @@' },
        row('fast', 'sub'),
        row('j-n', 'sub'),
    },
}

local MULTI = {}
for _, list in ipairs(MULTI_LISTS) do
    for _, row in ipairs(cross(OPTIONS, TAG_SETS)) do
        row.images = list
        MULTI[#MULTI + 1] = row
    end
end

local MISC = {
    { label = 'ver', args = '-ver', images = {} },
}

-- The videos of the test images (QuickTime family): every option set with
-- the video tags and with no tag, one case per file.
local GOLDEN_VIDEO_TAGS = {
    'CreateDate', 'MediaCreateDate', 'CreationDate', 'AndroidTimeZone', 'XMP:Subject',
    'ImageWidth', 'ImageHeight', 'Rotation', 'GPSLatitude', 'GPSLongitude', 'GPSAltitude',
    'GPSPosition', 'DateTimeOriginal', 'Orientation',
}
local VIDEO = {}
for _, file in ipairs({ 'QuickTime.mov', 'QuickTime.m4a' }) do
    for _, o in ipairs(OPTIONS) do
        VIDEO[#VIDEO + 1] = { label = o.label .. '.video',
                              args = o.args .. ' -' .. table.concat(GOLDEN_VIDEO_TAGS, ' -') .. ' @@',
                              images = { file } }
        VIDEO[#VIDEO + 1] = { label = o.label .. '.sub', args = o.args .. ' @@', images = { file } }
    end
    for _, o in ipairs(GOPTIONS) do
        VIDEO[#VIDEO + 1] = { label = o.label .. '.video',
                              args = o.args .. ' -' .. table.concat(GOLDEN_VIDEO_TAGS, ' -') .. ' @@',
                              images = { file } }
    end
end

-- Calls exiflite must decline. Canon.jpg and Apple.jpg (which has a
-- LensModel) are files it reads completely, so the reason for declining is
-- the call, not the file.
local NEG = {
    { label = 'opt-a',     args = '-fast -a -DateTimeOriginal @@',      images = { 'Canon.jpg' } },
    { label = 'opt-G2',    args = '-fast -G2 -DateTimeOriginal @@',     images = { 'Canon.jpg' } },
    { label = 'opt-G-j',   args = '-fast -G1 -j -DateTimeOriginal @@',  images = { 'Canon.jpg' } },
    { label = 'opt-b',     args = '-fast -b -DateTimeOriginal @@',      images = { 'Canon.jpg' } },
    { label = 'tag-LensModel', args = '-fast -LensModel @@',            images = { 'Apple.jpg' } },
    -- requests outside the list: another group, no group
    { label = 'tag-EXIF-group', args = '-fast -EXIF:DateTimeOriginal @@', images = { 'Canon.jpg' } },
    { label = 'tag-no-group',   args = '-fast -Subject @@',               images = { 'MWG.jpg' } },
    { label = 'png',       args = '-fast -DateTimeOriginal @@',         images = { 'PNG.png' } },
    -- the same container, formats not read
    { label = 'heic',      args = '-fast -CreateDate -ImageWidth @@',   images = { 'QuickTime.heic' } },
    { label = 'avif',      args = '-fast -CreateDate -ImageWidth @@',   images = { 'Mini.avif' } },
    { label = 'cr3',       args = '-fast -CreateDate -ImageWidth @@',   images = { 'CanonRaw.cr3' } },
    -- the QuickTime tags in a JPEG
    { label = 'jpeg-createdate', args = '-fast -CreateDate -Rotation @@', images = { 'Canon.jpg' } },
    { label = 'missing',   args = '-fast -DateTimeOriginal %IN%/missing.jpg', images = {} },
}

-- `images`: the default image selection of a row without its own list
-- ('jpg': every selected *.jpg, one case each). `expect`: the outcome the
-- test tool must have ('declined'); nil = the reference's output.
Cases.GROUPS = {
    { name = 'read',  list = READ,  images = 'jpg' },
    { name = 'tag',   list = TAG,   images = 'jpg' },
    { name = 'multi', list = MULTI },
    { name = 'misc',  list = MISC },
    { name = 'video', list = VIDEO },
    { name = 'neg',   list = NEG,   expect = 'declined' },
}

--------------------------------------------------------------------------------
-- Flattening
--------------------------------------------------------------------------------

-- opts: images (selected paths), known (basename -> path, before any
-- selection), groups (name -> bool)
-- Returns the flat case list; every case has group, label, name, args,
-- images (paths), expect and dir (<group>/<label>/<name>).
function Cases.build(opts)
    local selected = {}
    for _, img in ipairs(opts.images) do selected[img] = true end
    local jpgs = {}
    for _, img in ipairs(opts.images) do
        if img:match('%.jpg$') then jpgs[#jpgs + 1] = img end
    end

    local cases = {}
    for _, group in ipairs(Cases.GROUPS) do
        for _, v in ipairs(group.list) do
            local function add(name, images)
                cases[#cases + 1] = {
                    group = group.name, label = v.label, name = name,
                    args = v.args, images = images, expect = group.expect,
                    dir = group.name .. '/' .. v.label .. '/' .. name,
                }
            end
            if v.images then
                -- Every name must exist (checked whatever TEST_CLI_TRACK
                -- says, so a typo surfaces); a list with an unselected image
                -- is left out as a whole.
                local imgs, names, complete = {}, {}, true
                for _, base in ipairs(v.images) do
                    local path = opts.known[base]
                    if not path then
                        error(('%s/%s: unknown image "%s"'):format(group.name, v.label, base), 0)
                    end
                    if not selected[path] then complete = false end
                    imgs[#imgs + 1] = path
                    names[#names + 1] = base
                end
                if opts.groups[group.name] and complete then
                    add(#names > 0 and table.concat(names, '+') or 'none', imgs)
                end
            elseif opts.groups[group.name] then
                for _, img in ipairs(jpgs) do
                    add(img:match('[^/]+$'), { img })
                end
            end
        end
    end

    Cases.checkDirs(cases)
    return cases
end

-- Case directories must differ in more than letter case: on a
-- case-insensitive file system (macOS, Windows) "S.all" and "s.all" are the
-- same directory, and two cases running in it at once overwrite each other.
function Cases.checkDirs(cases)
    local seen = {}
    for _, c in ipairs(cases) do
        local key = c.dir:lower()
        if seen[key] then
            error(('case directories "%s" and "%s" differ only in letter case')
                :format(seen[key], c.dir), 0)
        end
        seen[key] = c.dir
    end
end

return Cases
