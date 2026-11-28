--------------------------------------------------------------------------------
-- File:         test-cli/Pipeline.lua
--
-- Derived from: lexiftool's src/test-cli/main.lua
--               (github.com/blitzview-org/lexiftool), trimmed.
--
-- Description:  The run itself, shared by the golden test (main.lua) and the
--               corpus run (corpus.lua): build the missing reference cases,
--               run the test tool, compare the two trees, write the report
--               and exit with the verdict.
--
--                   Pipeline.run(cfg)       -- does not return
--
--               cfg (Config.load / Config.loadCorpus): cases, refTree,
--               outTree, ref, test (profiles), mode ('gen' | 'compare'),
--               jobs, driverCfg, perlExiftool, expect (group -> 'declined'),
--               expectIdentical, inputNote (banner), manifestLines,
--               regenTarget, prerequisites (messages that stop the run),
--               and for the report maxShown, subgroupOf, subgroupName.
--
--               Exit status: 0 (a report, whatever differs), 1 (with
--               expectIdentical: a difference, or a positive group declined
--               in full), 2 (a harness error).
--------------------------------------------------------------------------------

local Util    = require('test-cli.Util')
local Runner  = require('test-cli.Runner')
local Compare = require('test-cli.Compare')
local Report  = require('test-cli.Report')

local Pipeline = {}

-- How many cases each group contributes, for the banner.
function Pipeline.groupCounts(cases)
    local counts, order = {}, {}
    for _, case in ipairs(cases) do
        if not counts[case.group] then
            counts[case.group] = 0
            order[#order + 1] = case.group
        end
        counts[case.group] = counts[case.group] + 1
    end
    return counts, order
end

-- The vendored exiftool's version, for the tree manifest.
function Pipeline.exiftoolVersion(cfg)
    local argv = { table.unpack(cfg.ref.argv) }
    argv[#argv + 1] = '-ver'
    return (Util.runCapture(argv):gsub('%s+$', ''))
end

-- The reference Perl's release and platform ($^V and $^O, "5.42.0 linux"),
-- for the tree manifest: the Perl decides the reference as much as exiftool
-- does.
function Pipeline.perlVersion(cfg)
    return (Util.runCapture({ cfg.ref.argv[1], '-e', 'printf q(%vd %s), $^V, $^O' })
        :gsub('%s+$', ''))
end

function Pipeline.run(cfg)
    -- Which tool writes which tree. The only place the two roles are named.
    local function phaseSpec(name)
        if name == 'ref' then
            return { name = 'ref', tool = cfg.ref, tree = cfg.refTree,
                     resume = cfg.mode ~= 'gen', label = 'building reference' }
        end
        return { name = 'test', tool = cfg.test, tree = cfg.outTree,
                 resume = false, label = 'running ' .. cfg.test.name }
    end

    --------------------------------------------------------------------------------
    -- Prerequisites
    --------------------------------------------------------------------------------
    if not Util.fileExists(cfg.perlExiftool) then
        io.stderr:write('test-cli: vendored Perl exiftool not found at ' .. cfg.perlExiftool ..
                        ' (git submodule update --init)\n')
        os.exit(2)
    end
    for _, msg in ipairs(cfg.prerequisites or {}) do
        io.stderr:write('test-cli: ' .. msg .. '\n')
        os.exit(2)
    end
    if cfg.mode == 'compare' and cfg.test.id == 'exiflite' and
       not Util.fileExists(cfg.test.argv[1]) then
        io.stderr:write('test-cli: exiflite not found at ' .. cfg.test.argv[1] ..
                        ' (make release, or set TEST_CLI_EXIFLITE)\n')
        os.exit(2)
    end
    if #cfg.cases == 0 then
        io.stderr:write('test-cli: the selection leaves no cases\n')
        os.exit(2)
    end
    Util.ensureDir(cfg.refTree)

    --------------------------------------------------------------------------------
    -- Banner
    --------------------------------------------------------------------------------
    local counts, groupOrder = Pipeline.groupCounts(cfg.cases)
    do
        local parts = {}
        for _, g in ipairs(groupOrder) do parts[#parts + 1] = counts[g] .. ' ' .. g end
        if cfg.mode == 'gen' then
            io.stdout:write(('Building reference: %s\n'):format(cfg.ref.name))
        else
            io.stdout:write(('CLI comparison: %s vs %s (reference)\n')
                :format(cfg.test.name, cfg.ref.name))
        end
        io.stdout:write(('  %d cases: %s   (%s)\n\n'):format(
            #cfg.cases, table.concat(parts, ', '), cfg.inputNote))
        io.stdout:flush()
    end

    --------------------------------------------------------------------------------
    -- Phases
    --------------------------------------------------------------------------------
    local phases = {}
    local refSpec = phaseSpec('ref')
    refSpec.cases = Runner.pending({ cases = cfg.cases, tree = cfg.refTree,
                                     resume = refSpec.resume })
    if #refSpec.cases > 0 then phases[#phases + 1] = refSpec end
    if cfg.mode == 'compare' then
        local testSpec = phaseSpec('test')
        testSpec.cases = cfg.cases
        phases[#phases + 1] = testSpec
        phases[#phases + 1] = { name = 'compare', label = 'comparing', cases = cfg.cases }
    end
    local nphases = #phases

    -- (redrawn only when the percentage moves, so a log without a terminal gets
    -- a hundred updates per phase, not one per case)
    local lastShown
    local function progressLine(idx, label, done, total, suffix)
        local p = total > 0 and math.floor(done / total * 100) or 100
        local key = idx .. ':' .. p
        if key == lastShown and done ~= total and not suffix then return end
        lastShown = key
        io.stdout:write(('\r  [%d/%d] %-26s %3d%% (%d/%d)%s'):format(
            idx, nphases, label, p, done, total, suffix or ''))
        io.stdout:flush()
    end

    local function runPhase(idx, spec)
        local total = #spec.cases
        local started = Util.uv.hrtime()
        progressLine(idx, spec.label, 0, total)
        -- The test tree is this run's output, and a full reference rebuild must not
        -- keep cases from variants that no longer exist.
        if spec.name == 'test' or cfg.mode == 'gen' then
            Util.rmrf(spec.tree)
        end
        Util.ensureDir(spec.tree)
        -- An incomplete tree has no run.txt, so the comparison refuses it.
        os.remove(spec.tree .. '/run.txt')

        -- The cases of this phase, cfg.jobs at a time, in this process's event
        -- loop. A harness error (a case directory that cannot be written) is no
        -- result: no run.txt, so the tree stays unusable, and exit 2.
        local jobs = math.max(1, math.min(cfg.jobs, total))
        local okRun, err = pcall(Runner.run, {
            cases = spec.cases, tree = spec.tree, tool = spec.tool, jobs = jobs,
            driverCfg = cfg.driverCfg,
            onProgress = function(done) progressLine(idx, spec.label, done, total) end,
        })
        if not okRun then
            io.stdout:write('\n')
            io.stderr:write('test-cli: ' .. tostring(err) .. '\n')
            os.exit(2)
        end

        -- Written last, so an interrupted build leaves a tree the comparison will
        -- refuse rather than silently mis-compare.
        Util.writeFile(spec.tree .. '/run.txt', Runner.manifest({
            tool = spec.tool, cases = cfg.cases, inputs = cfg.manifestLines,
            exiftoolVersion = Pipeline.exiftoolVersion(cfg),
            perlVersion = Pipeline.perlVersion(cfg),
        }))
        progressLine(idx, spec.label, total, total,
            ('   (%d at a time, %.1f s)\n'):format(jobs, (Util.uv.hrtime() - started) / 1e9))
    end

    -- Declines count only for a test tool other than the reference: in the Perl
    -- self-check the same tool ran twice, and every difference is one.
    local selfCheck = cfg.test.id == cfg.ref.id

    local results
    for idx, spec in ipairs(phases) do
        if spec.name == 'compare' then
            local total = #spec.cases
            local function tally(done, okCount)
                local bad = done - okCount
                local function p(n) return total > 0 and math.floor(n / total * 100) or 0 end
                return ('   OK: %d%% (%d/%d), ERR: %d%% (%d/%d)'):format(
                    p(okCount), okCount, total, p(bad), bad, total)
            end
            progressLine(idx, spec.label, 0, total, tally(0, 0))
            local lastOk = 0
            local err
            results, err = Compare.run({
                refTree = cfg.refTree, testTree = cfg.outTree, cases = cfg.cases,
                regenTarget = cfg.regenTarget,
                declines = not selfCheck,
                onProgress = function(done, okCount) lastOk = okCount end,
            })
            if not results then
                io.stdout:write('\n')
                io.stderr:write('test-cli: ' .. err .. '\n')
                os.exit(2)
            end
            progressLine(idx, spec.label, #results, total, tally(#results, lastOk) .. '\n')
        else
            runPhase(idx, spec)
        end
    end

    --------------------------------------------------------------------------------
    -- Result
    --------------------------------------------------------------------------------
    if not results then
        io.stdout:write(('\n  reference complete in %s\n'):format(cfg.refTree))
        os.exit(0)
    end

    local sum = Report.write(results, {
        outDir = cfg.outTree, refTree = cfg.refTree, testTree = cfg.outTree,
        testName = cfg.test.name, refName = cfg.ref.name, expect = cfg.expect,
        regenTarget = cfg.regenTarget, maxShown = cfg.maxShown,
        subgroupOf = cfg.subgroupOf, subgroupName = cfg.subgroupName,
    })

    local out = io.stdout
    out:write(('\n  %d cases: %d identical, %d declined, %d different\n')
        :format(sum.total, sum.ok, sum.declined, sum.differs + sum.missing))
    for _, name in ipairs(sum.groupOrder) do
        local g = sum.groups[name]
        out:write(('    %-8s %5d identical, %5d declined, %5d different%s\n'):format(
            name, g.ok, g.declined, g.differs,
            (g.expect == 'declined' and not selfCheck) and '   (expected: declined)' or ''))
    end
    if #sum.reasons > 0 then
        out:write('  decline reasons:\n')
        for _, e in ipairs(sum.reasons) do
            out:write(('    %6d  %s\n'):format(e.count, e.reason))
        end
    end
    if sum.subs then
        local bad = {}
        for _, s in ipairs(sum.subs) do
            if s.differs > 0 then bad[#bad + 1] = s end
        end
        if #bad > 0 then
            out:write(('  differences per %s (the full table in summary.txt):\n')
                :format(cfg.subgroupName))
            for _, s in ipairs(bad) do
                out:write(('    %-20s %5d identical, %5d declined, %5d different\n')
                    :format(s.name, s.ok, s.declined, s.differs))
            end
        end
    end
    if sum.differs + sum.missing > 0 then
        out:write(('  %d differences        -> %s/summary.txt\n')
            :format(sum.differs + sum.missing, cfg.outTree))
    end
    if not selfCheck and sum.answered > 0 then
        out:write(('  note: %d case(s) expected to be declined were answered (identically)\n')
            :format(sum.answered))
    end
    for _, key in ipairs(sum.inert) do
        out:write((
            '  WARNING: %s was silent in the reference for ALL of its cases --\n' ..
            '      likely a broken matrix entry rather than that many real no-ops\n')
            :format(key))
    end
    for _, name in ipairs(sum.allDeclined) do
        out:write(('\n' ..
            '  ************************************************************************\n' ..
            '  WARNING: %s declined EVERY case of group "%s".\n' ..
            '  That proves nothing about its answers; a broken tool looks like this.\n' ..
            '  ************************************************************************\n')
            :format(cfg.test.name, name))
    end

    -- A positive group declined in full is a failure too: a tool that declines
    -- everything would otherwise pass as "0 different".
    if #sum.allDeclined > 0 and cfg.expectIdentical then
        io.stderr:write(('test-cli: %s declined every case of %d group(s)\n')
            :format(cfg.test.name, #sum.allDeclined))
        os.exit(1)
    end

    -- With TEST_CLI_EXPECT_IDENTICAL a difference IS a failure. For the Perl
    -- self-check that means the harness is not deterministic; for exiflite it
    -- means it answered differently from the original. Declines never fail.
    if sum.differs > 0 and cfg.expectIdentical then
        if selfCheck then
            io.stderr:write(('test-cli: %d difference(s) where none may be; the harness is not deterministic\n')
                :format(sum.differs))
        else
            io.stderr:write(('test-cli: %s differs from %s in %d case(s); see %s/summary.txt\n')
                :format(cfg.test.name, cfg.ref.name, sum.differs, cfg.outTree))
        end
        os.exit(1)
    end
    -- A case that exists in only one tree is a failure of the harness or its
    -- setup (an interrupted run, a stale reference): exit non-zero so that it cannot
    -- pass as green.
    if sum.missing > 0 then
        io.stderr:write(('test-cli: %d case(s) exist in only one tree; the trees are not comparable\n')
            :format(sum.missing))
        os.exit(2)
    end
    os.exit(0)
end

return Pipeline
