--------------------------------------------------------------------------------
-- File:         test-cli/Report.lua
--
-- Derived from: lexiftool's src/test-cli/Report.lua
--               (github.com/blitzview-org/lexiftool), trimmed; the declined
--               counts and reasons are exiflite's.
--
-- Description:  Turns the comparison results into summary.txt, failures.txt,
--               declines.txt and results.json, and returns the totals for the
--               terminal.
--
--               There are no failure artifacts to write: the observation trees
--               ARE the artifacts. A failing case names its own directory, and
--               the two sides sit at the same path in the two trees:
--
--                   diff -r test-cli-ref/read/j.all/Canon.jpg \
--                           test-cli-out/read/j.all/Canon.jpg
--------------------------------------------------------------------------------

local Util = require('test-cli.Util')

local Report = {}

local MAX_SHOWN = 10  -- failing cases listed per variant in summary.txt (default)

local function pct(n, total)
    return total > 0 and math.floor(n / total * 100) or 0
end

-- o: outDir, refTree, testTree, testName, refName,
--    expect (group name -> expected outcome, e.g. 'declined'),
--    regenTarget (the command that rebuilds the reference),
--    maxShown (failing cases listed per variant, default MAX_SHOWN),
--    subgroupOf (optional: result -> name of a further aggregation, e.g.
--    the manufacturer of a corpus file) and subgroupName (its heading)
function Report.write(results, o)
    local expect = o.expect or {}
    local maxShown = o.maxShown or MAX_SHOWN
    local subs = {}
    local byLabel, order = {}, {}
    local groups, groupOrder = {}, {}
    local sum = { total = 0, ok = 0, declined = 0, differs = 0, missing = 0,
                  answered = 0, inert = {}, allDeclined = {}, groups = groups,
                  groupOrder = groupOrder, reasons = {} }
    local reasonCount, reasonFirst = {}, {}

    for _, r in ipairs(results) do
        local key = r.group .. '/' .. r.label
        local t = byLabel[key]
        if not t then
            t = { ok = 0, declined = 0, total = 0, eff = 0, fails = {} }
            byLabel[key] = t
            order[#order + 1] = key
        end
        local g = groups[r.group]
        if not g then
            g = { name = r.group, expect = expect[r.group], total = 0, ok = 0,
                  declined = 0, differs = 0 }
            groups[r.group] = g
            groupOrder[#groupOrder + 1] = r.group
        end
        local sg
        if o.subgroupOf then
            local name = o.subgroupOf(r)
            sg = subs[name]
            if not sg then
                sg = { name = name, total = 0, ok = 0, declined = 0, differs = 0 }
                subs[name] = sg
            end
            sg.total = sg.total + 1
        end
        t.total = t.total + 1
        g.total = g.total + 1
        sum.total = sum.total + 1
        if r.effective then t.eff = t.eff + 1 end
        if r.status == 'ok' then
            t.ok = t.ok + 1
            g.ok = g.ok + 1
            if sg then sg.ok = sg.ok + 1 end
            sum.ok = sum.ok + 1
            if g.expect == 'declined' then sum.answered = sum.answered + 1 end
        elseif r.status == 'declined' then
            t.declined = t.declined + 1
            g.declined = g.declined + 1
            if sg then sg.declined = sg.declined + 1 end
            sum.declined = sum.declined + 1
            if not reasonCount[r.reason] then
                reasonCount[r.reason] = 0
                reasonFirst[r.reason] = r.dir
            end
            reasonCount[r.reason] = reasonCount[r.reason] + 1
        else
            t.fails[#t.fails + 1] = r
            g.differs = g.differs + 1
            if sg then sg.differs = sg.differs + 1 end
            if r.status == 'differs' then
                sum.differs = sum.differs + 1
            else
                sum.missing = sum.missing + 1
            end
        end
    end

    if o.subgroupOf then
        sum.subs = {}
        for _, sg in pairs(subs) do sum.subs[#sum.subs + 1] = sg end
        table.sort(sum.subs, function(a, b) return a.name < b.name end)
    end

    for reason, n in pairs(reasonCount) do
        sum.reasons[#sum.reasons + 1] = { reason = reason, count = n, first = reasonFirst[reason] }
    end
    table.sort(sum.reasons, function(a, b)
        if a.count ~= b.count then return a.count > b.count end
        return a.reason < b.reason
    end)
    -- A positive group where every single case was declined proves nothing
    -- about the answers: that is what a broken CLI looks like.
    for _, name in ipairs(groupOrder) do
        local g = groups[name]
        if g.expect ~= 'declined' and g.total > 0 and g.declined == g.total then
            sum.allDeclined[#sum.allDeclined + 1] = name
        end
    end

    for _, t in pairs(byLabel) do
        table.sort(t.fails, function(a, b) return a.name < b.name end)
    end
    table.sort(order, function(a, b)
        local ta, tb = byLabel[a], byLabel[b]
        local ra = ta.total > 0 and (ta.ok + ta.declined) / ta.total or 0
        local rb = tb.total > 0 and (tb.ok + tb.declined) / tb.total or 0
        if ra ~= rb then return ra < rb end
        return a < b
    end)

    local failLines = {}
    for _, key in ipairs(order) do
        for _, r in ipairs(byLabel[key].fails) do
            failLines[#failLines + 1] = table.concat({
                key, r.name, r.status, table.concat(r.diffs, ','), r.dir }, '\t')
        end
    end
    Util.writeFile(o.outDir .. '/failures.txt',
        table.concat(failLines, '\n') .. (#failLines > 0 and '\n' or ''))

    local declLines = {}
    for _, e in ipairs(sum.reasons) do
        declLines[#declLines + 1] = ('%d\t%s\t%s'):format(e.count, e.reason, e.first)
    end
    Util.writeFile(o.outDir .. '/declines.txt',
        table.concat(declLines, '\n') .. (#declLines > 0 and '\n' or ''))

    local lines = {}
    local function add(s) lines[#lines + 1] = s end
    local rule = string.rep('-', 72)
    add(o.testName .. ' vs. ' .. o.refName .. ' - CLI comparison')
    add('  test      : ' .. o.testTree)
    add('  reference : ' .. o.refTree)
    add('  inspect a case with:  diff -r ' .. o.refTree .. '/<case> ' .. o.testTree .. '/<case>')
    add(rule)
    add(('Grand total: %d cases, %d identical, %d declined, %d different'):format(
        sum.total, sum.ok, sum.declined, sum.differs + sum.missing))
    for _, name in ipairs(groupOrder) do
        local g = groups[name]
        add(('  %-8s %5d cases: %5d identical, %5d declined, %5d different%s'):format(
            name, g.total, g.ok, g.declined, g.differs,
            g.expect == 'declined' and '   (expected: declined)' or ''))
    end
    if sum.missing > 0 then
        add(('  %d case(s) exist in only one tree -- rebuild with: %s')
            :format(sum.missing, o.regenTarget or 'make test-cli-gen'))
    end
    for _, name in ipairs(sum.allDeclined) do
        add(('  WARNING: every case of group "%s" was declined'):format(name))
    end
    add(rule)

    for _, key in ipairs(order) do
        local t = byLabel[key]
        local mark = ''
        if t.eff == 0 and t.total > 0 then
            mark = '   <- SILENT: reference produced nothing, in every case'
            sum.inert[#sum.inert + 1] = key
        end
        add(('%-28s : %d/%d OK, %d declined%s'):format(key, t.ok, t.total, t.declined, mark))
    end

    if sum.subs then
        add('')
        add(rule)
        add(('Per %s (cases, identical, declined, different, identical share)')
            :format(o.subgroupName or 'subgroup'))
        add(rule)
        for _, sg in ipairs(sum.subs) do
            add(('%-24s %6d %6d %6d %6d   %3d%%%s'):format(sg.name, sg.total, sg.ok,
                sg.declined, sg.differs, pct(sg.ok, sg.total),
                sg.differs > 0 and '   <- differences' or ''))
        end
    end

    if #sum.reasons > 0 then
        add('')
        add(rule)
        add('Decline reasons (count, reason, first case; also in declines.txt)')
        add(rule)
        for _, e in ipairs(sum.reasons) do
            add(('%6d  %s   [%s]'):format(e.count, e.reason, e.first))
        end
    end

    if #failLines > 0 then
        add('')
        add(rule)
        add('Differences (case, what differs, first lines: - reference, + test;')
        add('full list in failures.txt)')
        add(rule)
        for _, key in ipairs(order) do
            local t = byLabel[key]
            if #t.fails > 0 then
                add(('%s (%d of %d):'):format(key, #t.fails, t.total))
                for i, r in ipairs(t.fails) do
                    if i > maxShown then
                        add(('  ... and %d more'):format(#t.fails - maxShown))
                        break
                    end
                    local what = #r.diffs > 0 and table.concat(r.diffs, ', ') or r.status
                    if r.malformed then what = what .. ' (malformed decline message)' end
                    add(('  %s: %s'):format(r.dir, what))
                    for _, l in ipairs(r.excerpt or {}) do add('      ' .. l) end
                end
            end
        end
    end
    Util.writeFile(o.outDir .. '/summary.txt', table.concat(lines, '\n') .. '\n')

    local function jstr(s)
        return '"' .. tostring(s):gsub('[%c"\\]', function(c)
            if c == '"' or c == '\\' then return '\\' .. c end
            return ('\\u%04x'):format(c:byte())
        end) .. '"'
    end
    local jparts = {}
    for _, r in ipairs(results) do
        jparts[#jparts + 1] = table.concat({
            '{"group":' .. jstr(r.group),
            '"label":' .. jstr(r.label),
            '"case":' .. jstr(r.name),
            '"status":' .. jstr(r.status),
            '"diffs":' .. tostring(#r.diffs),
        }, ',') .. (r.reason and (',"reason":' .. jstr(r.reason)) or '') .. '}'
    end
    Util.writeFile(o.outDir .. '/results.json',
        '[\n' .. table.concat(jparts, ',\n') .. '\n]\n')

    sum.pctOk = pct(sum.ok, sum.total)
    return sum
end

return Report
