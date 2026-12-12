--------------------------------------------------------------------------------
-- File:         tools/bench_report.lua
--
-- Derived from: lexiftool's tools/bench_report.lua
--               (github.com/blitzview-org/lexiftool), trimmed.
--
-- Description:  Report of a tools/bench_cli.sh run: reads the measurements the
--               script left in its output directory and writes
--                 README.md          Markdown tables (job summary)
--                 index.html         the chart and the tables as a web page
--                 benchmark.svg      bar chart, light theme
--                 benchmark-dark.svg the same for a dark background
--                 results.json       everything, machine-readable
--
--               The tools are the Perl exiftool, lexiftool and Exiv2 (when
--               the run had them) and exiflite; all but Exiv2 on the same
--               command line, Exiv2 asked for the corresponding keys. A
--               single call on a file (one process per file, the everyday
--               use) is one stacked bar per tool: start-up (the -ver case),
--               module loading, and the processing of the file -- the mean
--               over the mix of files. The processing is what a -stay_open
--               session of SESSION commands on the same file costs per
--               command (the empty session subtracted); the module loading
--               is what remains of the single call. Then the processing
--               alone, the throughput of one process over all JPEGs
--               exiflite answers, and the peak memory. Every ratio is the
--               Perl exiftool's time divided by the tool's. Exiv2 has no
--               -stay_open session: its single call is a plain bar, and
--               it has no processing figure.
--
--               Inputs (tab-separated, written by bench_cli.sh):
--                 cases.def.tsv  name, description, arguments as shown
--                 cases.tsv      name, tool, mean, min, stddev, user, system
--                                (seconds; tool = exiftool | lexiftool | exiv2 | exiflite)
--                 rss.tsv        name, tool, peak RSS in KB (may be empty)
--                 meta.tsv       key, value (date, identity, tools, versions,
--                                cpu, os, runs, warmup, session, mix, ...)
--               Case names: start, read-<file>, session-<file>,
--               session-empty, dir-read.
--               From tools/bench_api.sh, when it ran (the in-process block):
--                 api.tsv        tool, case (mix | dir), files, rounds, median
--                                and minimum seconds per file, version
--                 api-meta.tsv   key, value (api_seconds, api_tools, api_cc,
--                                api_differs)
--
-- Syntax:       lua tools/bench_report.lua OUTDIR
--               (Lua 5.4 or 5.5, standard library only)
--------------------------------------------------------------------------------

local outdir = arg[1]
if not outdir then
    io.stderr:write('usage: bench_report.lua OUTDIR\n')
    os.exit(2)
end

local LABEL = { exiftool = 'Perl ExifTool', lexiftool = 'lexiftool', exiv2 = 'Exiv2', libexif = 'libexif',
                exiflite = 'exiflite' }
local REF = 'exiftool'
-- the tools without a -stay_open session: no session cases, so no split of
-- the single call and no processing figure
local NO_SESSION = { exiv2 = true }

local function readTSV(name)
    local rows = {}
    local f = io.open(outdir .. '/' .. name, 'r')
    if not f then return rows end
    for line in f:lines() do
        if line ~= '' then
            local fields = {}
            for field in (line .. '\t'):gmatch('([^\t]*)\t') do fields[#fields + 1] = field end
            rows[#rows + 1] = fields
        end
    end
    f:close()
    return rows
end

local function writeFile(name, text)
    local f = assert(io.open(outdir .. '/' .. name, 'wb'))
    f:write(text)
    f:close()
end

-- the data --------------------------------------------------------------------

local meta = {}
for _, r in ipairs(readTSV('meta.tsv')) do meta[r[1]] = r[2] end
local runs = tonumber(meta.runs) or 0
local runsLong = tonumber(meta.runs_long) or 0
local session = tonumber(meta.session) or 30
local dirFiles = tonumber(meta.dir_files) or 0

local TOOLS = {}
for t in (meta.tools or 'exiftool exiflite'):gmatch('%S+') do
    if LABEL[t] then TOOLS[#TOOLS + 1] = t end
end
local OTHERS = {}      -- every tool but the reference
for _, t in ipairs(TOOLS) do if t ~= REF then OTHERS[#OTHERS + 1] = t end end

local cases, byName = {}, {}
for _, r in ipairs(readTSV('cases.def.tsv')) do
    local c = { name = r[1], desc = r[2], args = r[3] }
    for _, t in ipairs(TOOLS) do c[t] = {} end
    cases[#cases + 1] = c
    byName[c.name] = c
end
for _, r in ipairs(readTSV('cases.tsv')) do
    local c = byName[r[1]]
    if c and c[r[2]] then
        local t = c[r[2]]
        t.mean, t.min, t.stddev = tonumber(r[3]), tonumber(r[4]), tonumber(r[5])
        t.user, t.system = tonumber(r[6]), tonumber(r[7])
    end
end
for _, r in ipairs(readTSV('rss.tsv')) do
    local c = byName[r[1]]
    if c and c[r[2]] then c[r[2]].rss = tonumber(r[3]) end
end

-- does tool t take part in case c?
local function takesPart(c, t)
    return not (NO_SESSION[t] and c.name:match('^session%-'))
end
local function measured(c)
    if not c then return false end
    for _, t in ipairs(TOOLS) do if takesPart(c, t) and not c[t].mean then return false end end
    return true
end

-- the mix: every read-<file> with its session-<file>, in case order
local start, empty, dir = byName['start'], byName['session-empty'], byName['dir-read']
local mix = {}      -- { key, read, session, desc, [tool] = { single, min, proc, load, rss } }
for _, c in ipairs(cases) do
    local key = c.name:match('^read%-(.+)$')
    local sess = key and byName['session-' .. key]
    if key and measured(c) and measured(sess) and measured(start) and measured(empty) then
        local m = { key = key, read = c, session = sess, desc = c.desc }
        for _, tool in ipairs(TOOLS) do
            local single = c[tool].mean
            local proc, load
            if not NO_SESSION[tool] then
                proc = math.max((sess[tool].mean - empty[tool].mean) / session, 0)
                load = math.max(single - start[tool].mean - proc, 0)
            end
            m[tool] = { single = single, min = c[tool].min, proc = proc, load = load, rss = c[tool].rss }
        end
        mix[#mix + 1] = m
    end
end
-- the mean over the mix
local mixMean = {}
if #mix > 0 then
    for _, tool in ipairs(TOOLS) do
        local a = { single = 0, proc = 0, load = 0, rss = 0, rssN = 0 }
        for _, m in ipairs(mix) do
            a.single = a.single + m[tool].single
            a.proc = a.proc + (m[tool].proc or 0)
            a.load = a.load + (m[tool].load or 0)
            if m[tool].rss then a.rss = a.rss + m[tool].rss; a.rssN = a.rssN + 1 end
        end
        a.single, a.proc, a.load = a.single / #mix, a.proc / #mix, a.load / #mix
        if NO_SESSION[tool] then a.proc, a.load = nil, nil end
        a.start = start[tool].mean
        a.rss = a.rssN > 0 and a.rss / a.rssN or nil
        mixMean[tool] = a
    end
end
if measured(dir) and dirFiles > 0 then
    for _, tool in ipairs(TOOLS) do dir[tool].filesPerSecond = dirFiles / dir[tool].mean end
end
local mixNames = {}
for _, m in ipairs(mix) do mixNames[#mixNames + 1] = m.read.args:match('(%S+)$') end
local differs = meta.lexiftool_differs ~= '' and meta.lexiftool_differs or nil

-- the in-process measurements (tools/bench_api.sh): api[case][tool]
local api, apiMeta = {}, {}
for _, r in ipairs(readTSV('api-meta.tsv')) do apiMeta[r[1]] = r[2] end
for _, r in ipairs(readTSV('api.tsv')) do
    api[r[2]] = api[r[2]] or {}
    api[r[2]][r[1]] = { files = tonumber(r[3]), rounds = tonumber(r[4]), median = tonumber(r[5]),
                        min = tonumber(r[6]), version = r[7] }
end
local haveApi = api.mix and api.mix[REF] and true or false
local API_CALL = {
    exiftool  = 'Image::ExifTool ImageInfo, in Perl',
    lexiftool = 'C API, lexiftool_image_info',
    exiv2     = 'libexiv2, open + readMetadata',
    libexif   = 'ExifLoader + exif_data_load_data (EXIF only)',
    exiflite  = 'C API, exiflite_read_file',
}
-- the tools of the in-process block: those of the command-line part, and
-- libraries timed only in process (libexif, which has no tool of the same
-- answers), before exiflite
local API_TOOLS = {}
for _, t in ipairs(TOOLS) do API_TOOLS[#API_TOOLS + 1] = t end
if haveApi then
    for t in (apiMeta.api_tools or ''):gmatch('%S+') do
        local known = not LABEL[t]
        for _, u in ipairs(API_TOOLS) do if u == t then known = true end end
        if not known then
            local at = #API_TOOLS + 1
            for i, u in ipairs(API_TOOLS) do if u == 'exiflite' then at = i end end
            table.insert(API_TOOLS, at, t)
        end
    end
end

-- formatting ------------------------------------------------------------------

local function ms(seconds)
    if not seconds then return '-' end
    local v = seconds * 1000
    if v < 0.1 then return string.format('%.2f', v) end
    if v < 10 then return string.format('%.1f', v) end
    return string.format('%.0f', v)
end

local function ratio(a, b)
    if not (a and b) or b <= 0 then return nil end
    return a / b
end

local function ratioText(r)
    if not r then return '-' end
    if r >= 10 then return string.format('%.0f×', r) end
    return string.format('%.1f×', r)
end

local function us(seconds)
    if not seconds then return '-' end
    local v = seconds * 1e6
    if v < 10 then return string.format('%.1f', v) end
    return string.format('%.0f', v)
end

local function mb(kb)
    if not kb then return '-' end
    return string.format('%.1f', kb / 1024)
end

local function esc(s)
    return (tostring(s):gsub('[&<>]', { ['&'] = '&amp;', ['<'] = '&lt;', ['>'] = '&gt;' }))
end

-- "a / b / c" over the tools, and "x / y" of the ratios against the reference
local function perTool(f)
    local p = {}
    for _, t in ipairs(TOOLS) do p[#p + 1] = f(t) end
    return table.concat(p, ' / ')
end
local function perOther(f)
    local p = {}
    for _, t in ipairs(OTHERS) do p[#p + 1] = f(t) end
    return table.concat(p, ' / ')
end
local toolHead = perTool(function(t) return LABEL[t] end)
local otherHead = perOther(function(t) return LABEL[t] end)

local function versionLine()
    local p = { string.format('exiflite %s', meta.exiflite_version or meta.identity or '?') }
    if meta.lexiftool_version then p[#p + 1] = string.format('lexiftool %s', meta.lexiftool_version) end
    if meta.exiv2_version then p[#p + 1] = string.format('Exiv2 %s', meta.exiv2_version) end
    if haveApi and api.mix.libexif then p[#p + 1] = string.format('libexif %s', api.mix.libexif.version) end
    p[#p + 1] = string.format('Perl ExifTool %s', meta.exiftool_version or '?')
    return table.concat(p, ', ')
end

-- Markdown ----------------------------------------------------------------------

local md = {}
local function out(s) md[#md + 1] = s end
out('## Performance comparison: ' .. versionLine())
out('')
out(string.format('%s, %s, %s; Perl %s; %d timed runs per case and tool after %s warm-up runs (sessions and the directory: %d; [hyperfine](https://github.com/sharkdp/hyperfine) %s); sessions of %d commands.',
    meta.date or '', meta.os or '', meta.cpu or '', meta.perl_version or '?', runs, meta.warmup or '?', runsLong,
    (meta.hyperfine or ''):gsub('^hyperfine ', ''), session))
out('')
out('Every tool runs the same command line: `' .. (meta.args or '') .. ' FILE`.')
out('')
if meta.lexiftool_version and meta.lexiftool_exiftool ~= meta.exiftool_version then
    out(string.format('lexiftool ports ExifTool %s, the Perl exiftool is %s.', meta.lexiftool_exiftool or '?', meta.exiftool_version or '?'))
    out('')
end
if differs then
    out('lexiftool\'s output differs from the Perl exiftool\'s for: ' .. differs .. '.')
    out('')
end
if meta.exiv2_version then
    out('Exiv2 runs `exiv2 ' .. (meta.exiv2_args or '') .. ' FILE` (start-up: `exiv2 --version`), the same keys '
        .. 'except image width and height, which have no Exiv2 key in a JPEG. Its output has a format of its own and is '
        .. 'not compared byte for byte; only its DateTimeOriginal is checked against exiftool\'s. '
        .. 'Exiv2 has no `-stay_open` session, so it has no processing or module-loading figure.')
    out('')
end
if #mix > 0 then
    out('### One process per file')
    out('')
    out('Single call: one process for one file, wall clock. Processing: the time per command of a `-stay_open` session on the same file (the empty session subtracted). Module loading: what remains of the single call after start-up and processing. Faster by: the Perl exiftool\'s time divided by the tool\'s. Memory: peak RSS of the single call.')
    out('')
    out(string.format('| File | Single call ms %s | faster by %s | Processing ms %s | faster by %s | Module loading ms %s | Memory MB %s |',
        toolHead, otherHead, toolHead, otherHead, toolHead, toolHead))
    out('|---|---:|---:|---:|---:|---:|---:|')
    local function row(label, m, bold)
        local b = bold and '**' or ''
        out(string.format('| %s | %s%s%s | %s%s%s | %s%s%s | %s%s%s | %s%s%s | %s%s%s |', label,
            b, perTool(function(t) return ms(m[t].single) end), b,
            b, perOther(function(t) return ratioText(ratio(m[REF].single, m[t].single)) end), b,
            b, perTool(function(t) return ms(m[t].proc) end), b,
            b, perOther(function(t) return ratioText(ratio(m[REF].proc, m[t].proc)) end), b,
            b, perTool(function(t) return ms(m[t].load) end), b,
            b, perTool(function(t) return mb(m[t].rss) end), b))
    end
    for _, m in ipairs(mix) do row(string.format('`%s` (%s)', m.read.args:match('(%S+)$'), m.desc), m) end
    row(string.format('**mean over the mix** (%d files)', #mix), mixMean, true)
    out(string.format('| start-up alone (`-ver`) | %s | %s | | | | %s |',
        perTool(function(t) return ms(start[t].mean) end),
        perOther(function(t) return ratioText(ratio(start[REF].mean, start[t].mean)) end),
        perTool(function(t) return mb(start[t].rss) end)))
    out('')
end
if dir and dir[REF].filesPerSecond then
    out('### One process over many files')
    out('')
    out(string.format('All %d JPEGs of `vendor/exiftool/t/images` that exiflite answers, in one call.', dirFiles))
    out('')
    out('| Tool | Wall clock s | Files/s | faster by | CPU s | Memory MB |')
    out('|---|---:|---:|---:|---:|---:|')
    for _, t in ipairs(TOOLS) do
        local d = dir[t]
        out(string.format('| %s | %.3f | %.0f | %s | %.3f | %s |', LABEL[t], d.mean, d.filesPerSecond,
            t == REF and '' or ratioText(ratio(dir[REF].mean, d.mean)), d.user + d.system, mb(d.rss)))
    end
    out('')
end
if haveApi then
    out('### In process: the libraries')
    out('')
    out(string.format('Each library reads the files in one process of its own, with no process start, no module loading '
        .. 'and no output in the time: one warm-up round over the files, then rounds for %s s (at least 5); '
        .. 'the figure is the median round per file. The mix and the directory are the files above. '
        .. 'Every library is asked for the same tags (Exiv2: the corresponding keys and the image size; '
        .. 'libexif: the EXIF entries among them, it reads no XMP, IPTC or JPEG frame), '
        .. 'with FastScan for the ExifTools; exiflite\'s values are checked against Image::ExifTool\'s before timing, '
        .. 'Exiv2\'s and libexif\'s DateTimeOriginal as well.',
        apiMeta.api_seconds or '?'))
    out('')
    if apiMeta.api_differs and apiMeta.api_differs ~= '' then
        out('lexiftool\'s values differ from Image::ExifTool\'s for: ' .. apiMeta.api_differs .. '.')
        out('')
    end
    out('| Library | Call | Mix µs/file | faster by | Directory µs/file | Files/s | faster by |')
    out('|---|---|---:|---:|---:|---:|---:|')
    for _, t in ipairs(API_TOOLS) do
        local m, d = api.mix[t], api.dir and api.dir[t]
        if m then
            out(string.format('| %s %s | %s | %s | %s | %s | %s | %s |', LABEL[t], m.version, API_CALL[t] or '',
                us(m.median), t == REF and '' or ratioText(ratio(api.mix[REF].median, m.median)),
                d and us(d.median) or '-', d and string.format('%.0f', 1 / d.median) or '-',
                (t == REF or not d) and '' or ratioText(ratio(api.dir[REF].median, d.median))))
        end
    end
    out('')
end
out('### All cases')
out('')
out(string.format('| Case | Command | ms mean (min) %s | CPU ms %s | Memory MB %s |', toolHead, toolHead, toolHead))
out('|---|---|---:|---:|---:|')
for _, c in ipairs(cases) do
    if measured(c) then
        out(string.format('| %s | `%s` | %s | %s | %s |', c.name, c.args,
            perTool(function(t) return c[t].mean and (ms(c[t].mean) .. ' (' .. ms(c[t].min) .. ')') or '-' end),
            perTool(function(t) return c[t].user and ms(c[t].user + c[t].system) or '-' end),
            perTool(function(t) return mb(c[t].rss) end)))
    end
end
out('')
out('`ARGS` is the command line above. All tools run on the same machine, directly after each other, in one hyperfine invocation per case; '
    .. 'the files come from `vendor/exiftool/t/images`, and exiflite answers every call (checked before timing). '
    .. 'On a shared runner the absolute times vary from run to run, the ratios between the tools do not. '
    .. 'CPU is user plus system time of the process; memory is the maximum resident set size'
    .. ((start and start[REF].rss) and ' (GNU time).' or ' (not measured in this run).'))
writeFile('README.md', table.concat(md, '\n') .. '\n')

-- index.html for the Pages site: the chart, then the Markdown above as HTML
-- (the subset this file writes: ##/### headings, paragraphs, tables,
-- `code`, **bold**, [text](url))
local function inlineHtml(t)
    t = esc(t)
    t = t:gsub('`([^`]+)`', '<code>%1</code>')
    t = t:gsub('%*%*(.-)%*%*', '<strong>%1</strong>')
    t = t:gsub('%[([^%]]+)%]%(([^%)]+)%)', '<a href="%2">%1</a>')
    return t
end
local html = {}
local inTable = false
local tableRow = 0
for _, line in ipairs(md) do
    if line:match('^|') then
        if not inTable then
            html[#html + 1] = '<table><thead>'
            inTable, tableRow = true, 0
        end
        tableRow = tableRow + 1
        if tableRow == 2 then
            html[#html + 1] = '</thead><tbody>'
        else
            local cells = {}
            for cell in (line:sub(2)):gmatch('(.-)|') do cells[#cells + 1] = cell:match('^%s*(.-)%s*$') end
            local tag = tableRow == 1 and 'th' or 'td'
            local row = {}
            for i, c in ipairs(cells) do
                row[#row + 1] = string.format('<%s%s>%s</%s>', tag, (i > 1 and tableRow > 1) and ' class="n"' or '', inlineHtml(c), tag)
            end
            html[#html + 1] = '<tr>' .. table.concat(row) .. '</tr>'
        end
    else
        if inTable then html[#html + 1] = '</tbody></table>'; inTable = false end
        local h3 = line:match('^### (.*)')
        local h2 = line:match('^## (.*)')
        if h3 then html[#html + 1] = '<h3>' .. inlineHtml(h3) .. '</h3>'
        elseif h2 then html[#html + 1] = '<h2>' .. inlineHtml(h2) .. '</h2>'
        elseif line ~= '' then html[#html + 1] = '<p>' .. inlineHtml(line) .. '</p>' end
    end
end
if inTable then html[#html + 1] = '</tbody></table>' end
writeFile('index.html', table.concat({
    '<!DOCTYPE html>',
    '<html lang="en"><head><meta charset="utf-8"><title>exiflite performance comparison</title>',
    '<meta name="viewport" content="width=device-width, initial-scale=1">',
    '<style>body{font-family:system-ui,sans-serif;max-width:900px;margin:2em auto;padding:0 1em;line-height:1.45;color:#1f2328;background:#fff}',
    'table{border-collapse:collapse;margin:1em 0;font-size:.92em;display:block;overflow-x:auto}th,td{border:1px solid #d1d9e0;padding:.3em .6em;text-align:left}td.n{text-align:right;white-space:nowrap}',
    'code{font-size:.92em}img{max-width:100%}',
    '@media (prefers-color-scheme:dark){body{color:#e6edf3;background:#0d1117}a{color:#58a6ff}th,td{border-color:#3d444d}}</style></head>',
    '<body>',
    '<p><a href="benchmark.svg"><picture><source media="(prefers-color-scheme: dark)" srcset="benchmark-dark.svg">'
        .. '<img src="benchmark.svg" alt="Performance comparison of exiflite with Perl ExifTool"></picture></a></p>',
    table.concat(html, '\n'),
    '<p>Raw data: <a href="results.json">results.json</a>. How it is measured: '
        .. '<a href="https://github.com/blitzview-org/exiflite/blob/master/doc/benchmark.md">doc/benchmark.md</a>. '
        .. '<a href="download/">Downloads</a> (the latest release, and the build measured here: '
        .. '<a href="https://github.com/blitzview-org/exiflite/releases/tag/latest-dev">latest-dev</a>).</p>',
    '</body></html>' }, '\n') .. '\n')

-- SVG -----------------------------------------------------------------------------

local function svg(theme)
    -- per tool three shades: [1] start-up, [2] module loading, [3] processing;
    -- a plain bar uses [2]
    local col = theme == 'dark'
        and { text = '#e6edf3', muted = '#9198a1', line = '#3d444d',
              exiftool = { '#8b949e', '#6e7681', '#484f58' },
              lexiftool = { '#79c0ff', '#58a6ff', '#1f6feb' },
              exiv2 = { '#ffa657', '#f0883e', '#bd561d' },
              libexif = { '#d2a8ff', '#bc8cff', '#8957e5' },
              exiflite = { '#7ee787', '#3fb950', '#238636' } }
        or  { text = '#1f2328', muted = '#59636e', line = '#d1d9e0',
              exiftool = { '#6e7781', '#8c959f', '#afb8c1' },
              lexiftool = { '#0550ae', '#0969da', '#54aeff' },
              exiv2 = { '#953800', '#bc4c00', '#fb8f44' },
              libexif = { '#6639ba', '#8250df', '#c297ff' },
              exiflite = { '#116329', '#1a7f37', '#4ac26b' } }
    local W, x0, bw, xr = 880, 236, 400, 864      -- width, bar start, bar width, ratio column (right edge)
    local barH, gap = 13, 3
    local font = "ui-sans-serif, system-ui, -apple-system, 'Segoe UI', Helvetica, Arial, sans-serif"
    local parts, y = {}, 0
    local function add(s) parts[#parts + 1] = s end
    local function text(x, yy, s, size, opts)
        opts = opts or {}
        add(string.format('<text x="%g" y="%g" font-size="%g"%s%s fill="%s">%s</text>',
            x, yy, size, opts.anchor and (' text-anchor="' .. opts.anchor .. '"') or '',
            opts.bold and ' font-weight="600"' or '', opts.color or col.text, esc(s)))
    end
    local function total(v) if type(v) == 'table' then local s = 0; for _, x in ipairs(v) do s = s + x end; return s end return v end
    -- rows: { label, note, [tool] = a number or a list of segments }
    local function block(title, unit, rows, fmt, higherIsBetter, tools)
        tools = tools or TOOLS
        y = y + 30
        text(16, y, title, 15, { bold = true })
        text(xr, y, unit, 12, { anchor = 'end', color = col.muted })
        y = y + 9
        local max = 0
        for _, r in ipairs(rows) do for _, t in ipairs(tools) do max = math.max(max, total(r[t] or 0)) end end
        if max <= 0 then max = 1 end
        for _, r in ipairs(rows) do
            local shown = {}      -- the tools with a value in this row
            for _, t in ipairs(tools) do if r[t] then shown[#shown + 1] = t end end
            local rowH = math.max(#shown * (barH + gap) + 12, r.note2 and 58 or 42)
            local top = y
            text(16, top + 17, r.label, 13.5)
            if r.note then text(16, top + 33, r.note, 11, { color = col.muted }) end
            if r.note2 then text(16, top + 47, r.note2, 11, { color = col.muted }) end
            for i, t in ipairs(shown) do
                local v = r[t]
                local shades = col[t]
                local by = top + 5 + (i - 1) * (barH + gap)
                local segs = type(v) == 'table' and v or { v }
                local x = x0
                for k, sv in ipairs(segs) do
                    local len = math.max(0.5, sv / max * bw)
                    local shade = type(v) == 'table' and shades[k] or shades[2]
                    add(string.format('<rect x="%.1f" y="%g" width="%.1f" height="%g" fill="%s"><title>%s: %s</title></rect>',
                        x, by, len, barH, shade, esc(LABEL[t]), fmt(sv)))
                    x = x + len
                end
                text(x + 7, by + 10.5, fmt(total(v), segs), 11.5, { color = col.muted })
                if t ~= REF then
                    local rr = higherIsBetter and ratio(total(v), total(r[REF])) or ratio(total(r[REF]), total(v))
                    text(xr, by + 13, ratioText(rr), 16, { anchor = 'end', bold = true, color = shades[2] })
                end
            end
            y = y + rowH
            add(string.format('<line x1="16" y1="%g" x2="%g" y2="%g" stroke="%s" stroke-width="0.5"/>', y, xr, y, col.line))
        end
    end
    local function msFmt(v, segs)
        if segs and #segs > 1 then
            local p = {}
            for _, s in ipairs(segs) do p[#p + 1] = ms(s) end
            return ms(v) .. ' ms  (' .. table.concat(p, ' + ') .. ')'
        end
        return ms(v) .. ' ms'
    end

    -- header
    y = 30
    -- the build measured in the title, as in lexiftool's chart; the
    -- tools it is compared with below
    -- laid out like lexiftool's chart, so the two read alike: the builds
    -- in the title, one line for the machine, the legend with the ratio
    -- rule on the right
    -- the heading, then one line per tool with its version and its colour
    -- (in the order of the bars): four names with versions do not fit a
    -- title line, and these lines are the legend of the tools as well
    text(16, y, 'Performance comparison', 19, { bold = true })
    y = y + 24
    local VERSION = {
        exiftool  = meta.exiftool_version,
        lexiftool = meta.lexiftool_version,
        exiv2     = meta.exiv2_version,
        libexif   = haveApi and api.mix.libexif and api.mix.libexif.version,
        exiflite  = meta.exiflite_version or meta.identity,
    }
    for _, t in ipairs(API_TOOLS) do
        add(string.format('<rect x="16" y="%g" width="13" height="12" fill="%s"/>', y - 10, col[t][2]))
        local v = VERSION[t] or (haveApi and api.mix[t] and api.mix[t].version)
        text(34, y, LABEL[t] .. ' ' .. (v or '?'), 13.5)
        y = y + 19
    end
    y = y + 3
    text(16, y, string.format('%s · %s · %s · Perl %s', meta.date or '', meta.os or '', meta.cpu or '', meta.perl_version or '?'),
        12.5, { color = col.muted })
    y = y + 22
    -- the segments of a stacked bar, in the reference's (Perl ExifTool's)
    -- shades, and the ratio rule
    local lx = 16
    for k, name in ipairs { 'start-up', 'module loading', 'processing' } do
        add(string.format('<rect x="%g" y="%g" width="13" height="12" fill="%s"/>', lx, y - 10, col.exiftool[k]))
        text(lx + 18, y, name, 12.5, { color = col.muted })
        lx = lx + 18 + 7.2 * #name + 12
    end
    text(xr, y, 'ratio: exiftool ÷ tool', 12.5, { anchor = 'end', color = col.muted })
    y = y + 4

    if #mix > 0 then
        local row = { label = 'read a file', note = string.format('mean over %d JPEGs', #mix) }
        for _, t in ipairs(TOOLS) do
            local a = mixMean[t]
            row[t] = NO_SESSION[t] and a.single or { a.start, a.load, a.proc }
        end
        if mixMean.exiv2 then row.note2 = 'Exiv2: single call, not split' end
        block(string.format('One process per file (wall clock, mean of %d runs)', runs), 'ms', { row }, msFmt)
        local procRow = { label = 'read a file', note = string.format('mean over %d JPEGs', #mix) }
        for _, t in ipairs(TOOLS) do procRow[t] = mixMean[t].proc end
        if mixMean.exiv2 then procRow.note2 = 'Exiv2 has no -stay_open session' end
        block(string.format('Processing alone (per command in a -stay_open session of %d commands)', session), 'ms', { procRow }, msFmt)
    end
    if dir and dir[REF].mean then
        -- a time like every other block; the rate in parentheses
        local row = { label = 'read them all' }
        for _, t in ipairs(TOOLS) do row[t] = dir[t].mean end
        block(string.format('One process over %d JPEGs', dirFiles), 'ms', { row },
            function(v) return string.format('%s ms  (%.0f files/s)', ms(v), dirFiles / v) end)
    end
    if haveApi then
        local rows = {}
        local mixRow = { label = 'read a file', note = string.format('mean over the %d JPEGs of the mix', api.mix[REF].files) }
        for _, t in ipairs(API_TOOLS) do mixRow[t] = api.mix[t] and api.mix[t].median end
        rows[1] = mixRow
        if api.dir and api.dir[REF] then
            local dirRow = { label = 'read them all', note = string.format('%d JPEGs, per file', api.dir[REF].files) }
            for _, t in ipairs(API_TOOLS) do dirRow[t] = api.dir[t] and api.dir[t].median end
            rows[2] = dirRow
        end
        block('In process: the library alone (per file, median of the rounds)', 'µs', rows,
            function(v) return string.format('%s µs  (%.0f files/s)', us(v), 1 / v) end, false, API_TOOLS)
    end
    local memRows = {}
    local haveMix, haveDir = #mix > 0, dir and dir[REF].rss
    for _, t in ipairs(TOOLS) do
        if haveMix and not mixMean[t].rss then haveMix = false end
        if haveDir and not dir[t].rss then haveDir = false end
    end
    if haveMix then
        local row = { label = 'read a file', note = string.format('one process, mean over %d JPEGs', #mix) }
        for _, t in ipairs(TOOLS) do row[t] = mixMean[t].rss / 1024 end
        memRows[#memRows + 1] = row
    end
    if haveDir then
        local row = { label = 'read them all', note = string.format('%d JPEGs, one process', dirFiles) }
        for _, t in ipairs(TOOLS) do row[t] = dir[t].rss / 1024 end
        memRows[#memRows + 1] = row
    end
    if #memRows > 0 then
        block('Peak memory (max RSS)', 'MB', memRows, function(v) return string.format('%.1f MB', v) end)
    end
    y = y + 28
    text(16, y, 'Same machine, same run, one hyperfine invocation per case; GitHub-hosted runner: absolute times vary, the ratios do not.',
        11.5, { color = col.muted })
    y = y + 16
    text(16, y, 'The same command line for every tool: -fast -j -n and the nine tags exiflite reads'
        .. (meta.exiv2_version and '; Exiv2: -Pkv -K with the same keys but image size (no Exiv2 key for it).' or '.'),
        11.5, { color = col.muted })
    y = y + 16
    if haveApi then
        text(16, y, 'In process: Perl ExifTool = Image::ExifTool ImageInfo in a Perl loop, lexiftool and exiflite = their C APIs, '
            .. 'Exiv2 = libexiv2' .. (api.mix.libexif and ', libexif: EXIF only' or '') .. '; FastScan for the ExifTools.',
            11.5, { color = col.muted })
        y = y + 16
    end
    text(16, y, 'Files: ' .. table.concat(mixNames, ', ') .. ' (vendor/exiftool/t/images).', 11.5, { color = col.muted })
    y = y + 16
    text(16, y, 'Source: tools/bench_cli.sh' .. (haveApi and ', tools/bench_api.sh' or '') .. ', data: results.json.',
        11.5, { color = col.muted })
    y = y + 14

    return string.format('<svg xmlns="http://www.w3.org/2000/svg" width="%d" height="%d" viewBox="0 0 %d %d" font-family="%s">\n'
        .. '<title>Performance comparison: exiflite and Perl ExifTool</title>\n%s\n</svg>\n',
        W, y, W, y, font, table.concat(parts, '\n'))
end
writeFile('benchmark.svg', svg('light'))
writeFile('benchmark-dark.svg', svg('dark'))

-- JSON ----------------------------------------------------------------------------

local function jstr(s)
    return '"' .. tostring(s):gsub('[%c"\\]', function(c) return string.format('\\u%04x', c:byte()) end) .. '"'
end
local function jnum(v)
    if v == nil then return 'null' end
    return string.format('%.6g', v)
end
local function perToolJson(f)
    local p = {}
    for _, t in ipairs(TOOLS) do p[#p + 1] = string.format('%s: %s', jstr(t), f(t)) end
    return table.concat(p, ', ')
end
local j = { '{\n  "meta": {' }
local keys = {}
for k in pairs(meta) do keys[#keys + 1] = k end
table.sort(keys)
for i, k in ipairs(keys) do
    j[#j + 1] = string.format('    %s: %s%s', jstr(k), jstr(meta[k]), i < #keys and ',' or '')
end
j[#j + 1] = '  },\n  "mix": ['
local function part(t)
    return string.format('{ "single": %s, "processing": %s, "module_loading": %s, "rss_kb": %s }',
        jnum(t.single), jnum(t.proc), jnum(t.load), jnum(t.rss))
end
for i, m in ipairs(mix) do
    j[#j + 1] = string.format('    { "file": %s, "description": %s, %s }%s',
        jstr(m.read.args:match('(%S+)$')), jstr(m.desc), perToolJson(function(t) return part(m[t]) end),
        i < #mix and ',' or '')
end
j[#j + 1] = '  ],'
if #mix > 0 then
    j[#j + 1] = string.format('  "mix_mean": { %s },', perToolJson(function(t) return part(mixMean[t]) end))
end
j[#j + 1] = '  "cases": ['
for i, c in ipairs(cases) do
    local function tool(t)
        return string.format('{ "mean": %s, "min": %s, "stddev": %s, "user": %s, "system": %s, "rss_kb": %s%s }',
            jnum(t.mean), jnum(t.min), jnum(t.stddev), jnum(t.user), jnum(t.system), jnum(t.rss),
            t.filesPerSecond and (', "files_per_second": ' .. jnum(t.filesPerSecond)) or '')
    end
    local p = {}
    for _, t in ipairs(TOOLS) do p[#p + 1] = string.format('      %s: %s', jstr(t), tool(c[t])) end
    j[#j + 1] = string.format('    { "name": %s, "description": %s, "args": %s,\n%s }%s',
        jstr(c.name), jstr(c.desc), jstr(c.args), table.concat(p, ',\n'), i < #cases and ',' or '')
end
j[#j + 1] = haveApi and '  ],' or '  ]'
if haveApi then
    local p = {}
    for _, c in ipairs { 'mix', 'dir' } do
        if api[c] then
            local q = {}
            for _, t in ipairs(API_TOOLS) do
                local a = api[c][t]
                if a then
                    q[#q + 1] = string.format('%s: { "files": %d, "rounds": %d, "median_per_file": %s, "min_per_file": %s, "version": %s }',
                        jstr(t), a.files, a.rounds, jnum(a.median), jnum(a.min), jstr(a.version))
                end
            end
            p[#p + 1] = string.format('    %s: { %s }', jstr(c), table.concat(q, ', '))
        end
    end
    j[#j + 1] = string.format('  "api": {\n    "seconds": %s,\n%s\n  }', jstr(apiMeta.api_seconds or ''), table.concat(p, ',\n'))
end
j[#j + 1] = '}'
writeFile('results.json', table.concat(j, '\n') .. '\n')

print(string.format('bench_report.lua: %d cases, %d tools, mix of %d files -> %s', #cases, #TOOLS, #mix, outdir))
