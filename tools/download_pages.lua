--------------------------------------------------------------------------------
-- File:         tools/download_pages.lua
--
-- Derived from: lexiftool's tools/download_pages.lua
--               (github.com/blitzview-org/lexiftool), trimmed.
--
-- Description:  The download page of the Pages site, next to the benchmark
--               page (tools/bench_report.lua, index.html):
--                 download/index.html
--               One table per section: platform, system requirements, file
--               name with its direct link, size, SHA-256.
--
--               The page is generated from the zips themselves, the ones
--               that are published (CI: the run's artifacts, after the
--               publishing job attached them to the release), so name, size
--               and checksum always belong to the files behind the links.
--
--               Sections: each --tag starts one, with the files that follow
--               it, in the order given; the CI passes the latest release
--               (when there is one) and then latest-dev, the development
--               build. A section built from the same commit as an earlier
--               one is left out, and the earlier one says so: the
--               development build of a master that has not moved since the
--               release would only repeat it under another version string.
--               Files are named exiflite-<platform>-<version>.zip, platform
--               linux, macos, windows or amalgamation; any other file, or a
--               platform missing from a section, is an error.
--
-- Syntax:       lua tools/download_pages.lua OUTDIR
--                   --tag TAG --title TITLE --commit SHA --date ISODATE ZIP...
--                   [--tag ...]
--               (Lua 5.4 or 5.5, standard library only; sha256sum on PATH)
--               Repository from GITHUB_REPOSITORY, else blitzview-org/exiflite.
--------------------------------------------------------------------------------

local REPO = os.getenv('GITHUB_REPOSITORY') or 'blitzview-org/exiflite'
local GH = 'https://github.com/' .. REPO

local function usage(msg)
    io.stderr:write('download_pages.lua: ' .. msg .. '\n'
        .. 'usage: download_pages.lua OUTDIR --tag TAG --title TITLE --commit SHA --date ISODATE ZIP... [--tag ...]\n')
    os.exit(2)
end

-- the platforms, in page order; requirements as the zips' README-<platform>.txt
-- (tools/package.sh)
local PLATFORMS = {
    { id = 'linux', name = 'Linux',
      req = 'x86-64; the command-line tool is statically linked and runs on any x86-64 Linux' },
    { id = 'macos', name = 'macOS',
      req = '11 or newer, universal (x86-64 and Apple Silicon)' },
    { id = 'windows', name = 'Windows',
      req = 'x64; libraries for MSVC, and a static library for MinGW-w64' },
    { id = 'amalgamation', name = 'Amalgamation',
      req = 'the library as exiflite.c and exiflite.h, for any C99 compiler' },
}
local PLATFORM = {}
for _, p in ipairs(PLATFORMS) do PLATFORM[p.id] = p end

-- the command line ------------------------------------------------------------------

local outdir = arg[1]
if not outdir or outdir:match('^%-%-') then usage('OUTDIR missing') end
local sections, cur = {}, nil
local i = 2
while arg[i] do
    local a = arg[i]
    local key = a:match('^%-%-(%a+)$')
    if key then
        local v = arg[i + 1] or usage(a .. ' without a value')
        if key == 'tag' then
            cur = { tag = v, zips = {} }
            sections[#sections + 1] = cur
        elseif not cur then
            usage(a .. ' before --tag')
        elseif key == 'title' or key == 'commit' or key == 'date' then
            cur[key] = v
        else
            usage('unknown option ' .. a)
        end
        i = i + 2
    else
        if not cur then usage(a .. ' before --tag') end
        local name = a:match('([^/\\]+)$')
        local platform, version = name:match('^exiflite%-(%a+)%-(.+)%.zip$')
        if not (platform and PLATFORM[platform]) then usage('not a release zip: ' .. a) end
        if cur.zips[platform] then usage('two zips for ' .. platform .. ' in ' .. cur.tag) end
        local f = assert(io.open(a, 'rb'))
        local size = f:seek('end')
        f:close()
        local p = assert(io.popen("sha256sum '" .. a:gsub("'", "'\\''") .. "'"))
        local sha = p:read('a'):match('^(%x+)')
        p:close()
        if not (sha and #sha == 64) then usage('sha256sum failed on ' .. a) end
        cur.zips[platform] = { name = name, size = size, sha256 = sha, version = version }
        cur.version = cur.version or version
        i = i + 1
    end
end
if #sections == 0 then usage('no --tag') end
-- a section of the same commit as an earlier one is not shown
for k, s in ipairs(sections) do
    for j = 1, k - 1 do
        if not sections[j].sameAs and s.commit and sections[j].commit == s.commit then
            s.sameAs = sections[j]
            break
        end
    end
end
for _, s in ipairs(sections) do
    if not (s.title and s.commit and s.date) then usage(s.tag .. ': --title, --commit and --date are required') end
    if not s.commit:match('^%x+$') or #s.commit < 7 then usage(s.tag .. ': not a commit: ' .. s.commit) end
    for _, p in ipairs(PLATFORMS) do
        if not s.zips[p.id] then usage(s.tag .. ': no zip for ' .. p.id) end
    end
end

-- the page --------------------------------------------------------------------------

local function esc(s)
    return (tostring(s):gsub('[&<>"]', { ['&'] = '&amp;', ['<'] = '&lt;', ['>'] = '&gt;', ['"'] = '&quot;' }))
end

local function sizeText(n)
    if n >= 1024 * 1024 then return string.format('%.1f MB', n / (1024 * 1024)) end
    return string.format('%.0f KB', n / 1024)
end

-- YYYY-MM-DDThh:mm:ssZ (or +hh:mm, as the GitHub API gives it) -> YYYY-MM-DD hh:mm UTC
local function dateText(iso)
    local d, t, z = iso:match('^(%d%d%d%d%-%d%d%-%d%d)[T ](%d%d:%d%d)[%d:.]*(.*)$')
    if not d then return iso end
    if z == 'Z' or z == '' or z == '+00:00' then z = 'UTC' end
    return d .. ' ' .. t .. ' ' .. z
end

local INTRO = 'Each platform zip holds a folder <code>exiflite-&lt;platform&gt;-&lt;version&gt;/</code> with '
    .. 'the command-line tool (<code>bin/</code>), the C library as a static and a shared library '
    .. '(<code>lib/</code>, with CMake and pkg-config files for the static one), the header '
    .. '<code>include/exiflite.h</code>, the license, the README and a <code>README-&lt;platform&gt;.txt</code> '
    .. 'that says what is where; <code>exiflite -ver -v</code> prints the build\'s identity. '
    .. 'The amalgamation zip holds the library as two files to compile into a project directly.'

local NOTES = {
    'The files are not signed or notarized: macOS may need '
        .. '<code>xattr -d com.apple.quarantine bin/exiflite</code> before it runs the tool, '
        .. 'Windows SmartScreen may warn.',
    'The C API: <a href="' .. GH .. '/blob/master/doc/api.md">doc/api.md</a>; the command line: '
        .. '<a href="' .. GH .. '/blob/master/doc/cli.md">doc/cli.md</a>; building from source: '
        .. '<a href="' .. GH .. '#readme">README</a>.',
}

local STYLE = table.concat({
    '<style>body{font-family:system-ui,sans-serif;max-width:900px;margin:2em auto;padding:0 1em;line-height:1.45;color:#1f2328;background:#fff}',
    'table{border-collapse:collapse;margin:1em 0;font-size:.92em}th,td{border:1px solid #d1d9e0;padding:.3em .6em;text-align:left;vertical-align:top}',
    'td.n{text-align:right;white-space:nowrap}td.sha code{font-size:.8em;word-break:break-all}',
    'code{font-size:.92em}nav{font-size:.92em;margin-bottom:1.5em}nav a{margin-right:1em}.meta{color:#59636e}',
    '@media (prefers-color-scheme:dark){body{color:#e6edf3;background:#0d1117}a{color:#58a6ff}th,td{border-color:#3d444d}.meta{color:#9198a1}}',
    '</style>' }, '\n')

local h = {}
local function out(s) h[#h + 1] = s end
out('<!DOCTYPE html>')
out('<html lang="en"><head><meta charset="utf-8"><title>exiflite downloads</title>')
out('<meta name="viewport" content="width=device-width, initial-scale=1">')
out(STYLE .. '</head>')
out('<body>')
out('<nav><a href="../download/">Downloads</a><a href="../">Performance comparison</a>'
    .. '<a href="' .. GH .. '/releases">All releases</a><a href="' .. GH .. '">Repository</a></nav>')
out('<h1>Download exiflite</h1>')
out('<p>' .. INTRO .. '</p>')
for si, s in ipairs(sections) do
    if not s.sameAs then
        local short = s.commit:sub(1, 7)
        out('<h2>' .. esc(s.title) .. ' <small class="meta">(' .. esc(s.version) .. ')</small></h2>')
        out(string.format('<p class="meta">Built from commit <a href="%s/commit/%s"><code>%s</code></a> of %s; '
            .. 'release page: <a href="%s/releases/tag/%s">%s</a>.</p>',
            GH, esc(s.commit), esc(short), esc(dateText(s.date)), GH, esc(s.tag), esc(s.tag)))
        if s.tag == 'latest-dev' then
            out('<p>A snapshot of the latest commit on master, rebuilt on every push; not a release.</p>')
        end
        for sj = si + 1, #sections do
            if sections[sj].sameAs == s and sections[sj].tag == 'latest-dev' then
                out('<p>Master has not moved since this release: the '
                    .. string.format('<a href="%s/releases/tag/latest-dev">development build</a>', GH)
                    .. ' is the same commit.</p>')
            end
        end
        out('<table><thead><tr><th>Platform</th><th>System requirements</th><th>File</th><th>Size</th><th>SHA-256</th></tr></thead><tbody>')
        for _, p in ipairs(PLATFORMS) do
            local f = s.zips[p.id]
            out(string.format('<tr><td>%s</td><td>%s</td><td><a href="%s/releases/download/%s/%s">%s</a></td>'
                .. '<td class="n" title="%d bytes">%s</td><td class="sha"><code>%s</code></td></tr>',
                esc(p.name), esc(p.req), GH, esc(s.tag), esc(f.name), esc(f.name), f.size, sizeText(f.size), f.sha256))
        end
        out('</tbody></table>')
    end
end
out('<p>Check a download: <code>sha256sum &lt;file&gt;</code> (Linux), <code>shasum -a 256 &lt;file&gt;</code> (macOS), '
    .. '<code>certutil -hashfile &lt;file&gt; SHA256</code> (Windows).</p>')
out('<ul>')
for _, n in ipairs(NOTES) do out('<li>' .. n .. '</li>') end
out('</ul>')
out('</body></html>')
os.execute("mkdir -p '" .. (outdir .. '/download'):gsub("'", "'\\''") .. "'")
local f = assert(io.open(outdir .. '/download/index.html', 'wb'))
f:write(table.concat(h, '\n'), '\n')
f:close()

local shown = 0
for _, s in ipairs(sections) do
    if not s.sameAs then shown = shown + 1 end
end
print(string.format('download_pages.lua: %d section(s), %d shown -> %s/download/index.html',
    #sections, shown, outdir))
