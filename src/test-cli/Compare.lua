--------------------------------------------------------------------------------
-- File:         test-cli/Compare.lua
--
-- Derived from: lexiftool's src/test-cli/Compare.lua
--               (github.com/blitzview-org/lexiftool), trimmed to read-only
--               cases; the DECLINED outcome is exiflite's.
--
-- Description:  Compares two observation trees and says, per case, whether they
--               agree.
--
--                   Compare.run{ refTree = …, testTree = …, declines = … }
--                       -> results
--
--               It knows neither tool nor case list: the cases are the
--               directories holding an exit.txt, everything else comes from
--               the files in the tree. `diff -r <refTree> <testTree>` is the
--               manual fallback and gives the same verdict for every case that
--               is not declined.
--
--               Outcomes per case:
--                 ok            stdout, stderr and exit outcome agree
--                 declined      the test side declined the call (below);
--                               only with `declines` set
--                 differs       anything else
--                 missing-ref / missing-test   the case exists in one tree only
--
--               SUBSET: a case whose label ends in ".sub" requests no tag;
--               exiflite then prints only part of exiftool's output. It agrees
--               when every line of its stdout is a line of the reference's, in
--               the same order (JSON members compared without the comma that
--               separates them), and every line of its stderr is either one
--               of the reference's or a note "exiflite: FILE: not all tags
--               shown: <reason> (use exiftool)". With such a note and exit
--               status 3 the case counts as declined (with the first reason),
--               without one it must exit 0. Lines of the file system tags that
--               change from run to run (FileAccessDate ...) are left out on
--               both sides.
--
--               DECLINED: exiflite answers only what it reproduces exactly and
--               declines the rest -- exit status 3, nothing on stdout, and one
--               line on stderr, "exiflite: ... not decided: <reason>". Such a
--               case is no difference: the caller runs exiftool instead. Exit
--               3 with an empty stdout but any other stderr is a difference
--               (a malformed decline). `declines` is off for the Perl
--               self-check, where the same tool ran twice and every
--               difference is one.
--------------------------------------------------------------------------------

local Util = require('test-cli.Util')

local Compare = {}

local FILES = { 'stdout.txt', 'stderr.txt', 'exit.txt' }
local EXCERPT_LINES = 3

-- Two trees are only comparable when their environment (timezone, locale, the
-- reference tool's and the reference Perl's version) matches; the tool
-- identity is of course expected to differ.
local function comparableKey(tree)
    local keep = {}
    for line in (Util.readFile(tree .. '/run.txt') or ''):gmatch('[^\n]+') do
        local key = line:match('^(%S+):')
        if key == 'TZ' or key == 'LC_ALL' or key == 'exiftool' or key == 'perl' then
            keep[#keep + 1] = line
        end
    end
    return table.concat(keep, '\n')
end

function Compare.comparable(refTree, testTree, regen)
    regen = regen or 'make test-cli-gen'
    if not Util.fileExists(refTree .. '/run.txt') then
        return nil, 'the reference tree is incomplete (no ' .. refTree .. '/run.txt);\n' ..
                    '  rebuild it with:  ' .. regen
    end
    if comparableKey(refTree) == comparableKey(testTree) then return true end
    return nil, 'the two trees were produced with a different environment and\n' ..
                '  cannot be compared:\n' ..
                '    ' .. refTree .. '/run.txt\n' ..
                '    ' .. testTree .. '/run.txt\n' ..
                '  Rebuild the reference with:  ' .. regen
end

-- Exit codes are compared by outcome: both zero, or both non-zero. What must
-- agree is whether the call failed at all.
local function sameOutcome(a, b)
    local x = tonumber((a or ''):match('^%s*(%S+)'))
    local y = tonumber((b or ''):match('^%s*(%S+)'))
    return x ~= nil and y ~= nil and (x == 0) == (y == 0)
end

-- The decline reason when the test side declined in exactly the documented
-- form; false when it looks like a decline (exit 3, empty stdout) with a
-- malformed message; nil when it is no decline at all.
local function declineReason(files)
    if tonumber((files['exit.txt'] or ''):match('%-?%d+')) ~= 3 then return nil end
    if (files['stdout.txt'] or '') ~= '' then return nil end
    local err = files['stderr.txt'] or ''
    local line = err:match('^(exiflite: [^\n]*)\n$')
    local reason = line and line:match('not decided: (.*)$')
    if not reason then return false end
    return (reason:gsub(' %(use exiftool[^)]*%)$', ''))
end

local function lines(text)
    local out = {}
    for l in ((text or '') .. '\n'):gmatch('([^\n]*)\n') do out[#out + 1] = l end
    if out[#out] == '' then out[#out] = nil end
    return out
end

-- The file system tags whose values change between two runs, by name (-s,
-- JSON) and by description.
local VOLATILE = {
    FileModifyDate = true, FileAccessDate = true, FileInodeChangeDate = true,
    FileCreateDate = true, FilePermissions = true,
    ['File Modification Date/Time'] = true, ['File Access Date/Time'] = true,
    ['File Inode Change Date/Time'] = true, ['File Creation Date/Time'] = true,
    ['File Permissions'] = true,
}

local function subsetLines(text)
    local out = {}
    for _, l in ipairs(lines(text)) do
        local name = l:match('^%s*"([^"]+)":') or l:match('^(.-)%s*:')
        -- (also a comma before a CR: on Windows both tools end lines in CRLF)
        if not (name and VOLATILE[name]) then out[#out + 1] = (l:gsub(',(\r?)$', '%1')) end
    end
    return out
end

-- Whether `a` is a subsequence of `b`; else the first line of `a` that is not.
local function subsequence(a, b)
    local j = 1
    for _, x in ipairs(a) do
        while j <= #b and b[j] ~= x do j = j + 1 end
        if j > #b then return false, x end
        j = j + 1
    end
    return true
end

-- A case without tags (see SUBSET above): status and, if declined, reason.
local function compareSubset(r, ref, test)
    local ok, bad = subsequence(subsetLines(test['stdout.txt']), subsetLines(ref['stdout.txt']))
    if not ok then
        r.diffs = { 'stdout.txt' }
        r.excerpt = { 'stdout.txt: not a line of the reference, or out of order:', '+ ' .. bad }
        return 'differs'
    end
    local notes, other = {}, {}
    for _, l in ipairs(lines(test['stderr.txt'])) do
        local why = l:match('^exiflite: .-: not all tags shown: (.*)$')
        if why then notes[#notes + 1] = (why:gsub(' %(use exiftool[^)]*%)$', ''))
        else other[#other + 1] = l end
    end
    ok, bad = subsequence(other, lines(ref['stderr.txt']))
    if not ok then
        r.diffs = { 'stderr.txt' }
        r.excerpt = { 'stderr.txt: not a line of the reference:', '+ ' .. bad }
        return 'differs'
    end
    local exit = tonumber((test['exit.txt'] or ''):match('%-?%d+'))
    if #notes > 0 and exit == 3 then
        r.reason = notes[1]
        return 'declined'
    end
    if #notes == 0 and (exit == 0 or sameOutcome(ref['exit.txt'], test['exit.txt'])) then
        return 'ok'
    end
    r.diffs = { 'exit.txt' }
    r.excerpt = { ('exit.txt: %s with %d note(s) on stderr'):format(tostring(exit), #notes) }
    return 'differs'
end

-- The first lines from where two texts part, '-' for the reference and '+'
-- for the test side.
local function excerpt(file, a, b)
    local la, lb = lines(a), lines(b)
    local i = 1
    while i <= #la and i <= #lb and la[i] == lb[i] do i = i + 1 end
    local out = { ('%s, line %d:'):format(file, i) }
    for k = i, math.min(#la, i + EXCERPT_LINES - 1) do out[#out + 1] = '- ' .. la[k] end
    if #la >= i + EXCERPT_LINES then out[#out + 1] = '- ...' end
    for k = i, math.min(#lb, i + EXCERPT_LINES - 1) do out[#out + 1] = '+ ' .. lb[k] end
    if #lb >= i + EXCERPT_LINES then out[#out + 1] = '+ ...' end
    if #la < i and #lb < i then out[#out + 1] = '  (differs only in the final newline)' end
    return out
end

local function readCase(tree, dir)
    local files = {}
    for _, f in ipairs(FILES) do files[f] = Util.readFile(tree .. '/' .. dir .. '/' .. f) end
    return files
end

-- One case; `inRef`/`inTest`: whether the case exists in either tree.
local function compareCase(o, dir, inRef, inTest)
    local group, label, name = dir:match('^([^/]+)/([^/]+)/(.+)$')
    local r = { group = group, label = label, name = name, dir = dir, diffs = {}, excerpt = {} }
    local ref = inRef and readCase(o.refTree, dir) or {}

    -- Did the REFERENCE produce anything observable at all? Silence can be
    -- correct (a tag the file does not have), but a variant whose reference
    -- is silent in EVERY case is usually a broken matrix entry.
    r.effective = inRef and ((#(ref['stdout.txt'] or '') > 0)
        or (#(ref['stderr.txt'] or '') > 0)
        or ((ref['exit.txt'] or '0\n'):match('^%s*(%S*)') ~= '0'))

    if not inRef then
        r.status = 'missing-ref'
        return r
    elseif not inTest then
        r.status = 'missing-test'
        return r
    end
    local test = readCase(o.testTree, dir)
    if label:match('%.sub$') then
        r.status = compareSubset(r, ref, test)
        if r.status == 'declined' and not o.declines then r.status = 'differs' end
        return r
    end
    for _, f in ipairs(FILES) do
        local a, b = ref[f], test[f]
        if not (a == b or (f == 'exit.txt' and sameOutcome(a, b))) then
            r.diffs[#r.diffs + 1] = f
        end
    end
    if #r.diffs == 0 then
        r.status = 'ok'
        return r
    end
    if o.declines then
        local reason = declineReason(test)
        if reason then
            r.status, r.reason, r.diffs = 'declined', reason, {}
            return r
        elseif reason == false then
            r.malformed = true
        end
    end
    r.status = 'differs'
    for _, f in ipairs(r.diffs) do
        for _, l in ipairs(excerpt(f, ref[f], test[f])) do r.excerpt[#r.excerpt + 1] = l end
    end
    return r
end

-- o: refTree, testTree, declines, cases (optional: restrict to these case
--    dirs), regenTarget (named in a refusal), onProgress (optional)
-- Returns results, or nil plus a message when the trees cannot be compared.
function Compare.run(o)
    local ok, err = Compare.comparable(o.refTree, o.testTree, o.regenTarget)
    if not ok then return nil, err end

    local refDirs = Util.dirsWith(o.refTree, 'exit.txt')
    local testDirs = Util.dirsWith(o.testTree, 'exit.txt')
    local inRef, inTest = {}, {}
    for _, d in ipairs(refDirs) do inRef[d] = true end
    for _, d in ipairs(testDirs) do inTest[d] = true end

    -- A narrowed run (TEST_CLI_TRACK, TEST_CLI_IMAGES) compares the subset it
    -- selected against a reference tree that may hold more cases.
    local order = refDirs
    if o.cases then
        order = {}
        for _, case in ipairs(o.cases) do order[#order + 1] = case.dir end
    end
    local seen = {}
    local results = {}
    local okCount = 0
    for i, dir in ipairs(order) do
        seen[dir] = true
        local r = compareCase(o, dir, inRef[dir], inTest[dir])
        results[#results + 1] = r
        if r.status == 'ok' or r.status == 'declined' then okCount = okCount + 1 end
        if o.onProgress then o.onProgress(i, okCount) end
    end
    -- Anything the test run produced that is not in the comparison: a
    -- reference that predates a case.
    for _, dir in ipairs(testDirs) do
        if not seen[dir] then
            results[#results + 1] = compareCase(o, dir, false, true)
        end
    end
    return results
end

return Compare
