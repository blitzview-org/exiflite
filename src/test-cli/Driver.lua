--------------------------------------------------------------------------------
-- File:         test-cli/Driver.lua
--
-- Derived from: lexiftool's src/test-cli/Driver.lua
--               (github.com/blitzview-org/lexiftool), trimmed to read-only
--               cases.
--
-- Description:  Runs ONE case with ONE tool and writes down everything it did.
--
--                   driver:runCase(tool, case, caseDir, done)
--
--               (asynchronous: the process runs in the caller's event loop,
--               `done` follows once the case directory is complete). That is
--               the whole interface, and it is deliberately symmetric:
--               the driver never learns whether `tool` is the Perl reference or
--               exiflite. It prepares identical preconditions for both, runs
--               the command, and records the result -- so a difference in what
--               lands in the tree is a difference in the tools, never in the
--               harness.
--
--               One case = one directory, self-contained and reproducible by
--               hand (cd work && <tool> <args>):
--
--                   <caseDir>/
--                       meta.txt     group, label, name, argument template
--                       stdout.txt
--                       stderr.txt
--                       exit.txt     written last: marks the case complete
--                       work/in/     copies of the case's images (not
--                                    for a case with its own cwd: the
--                                    corpus run reads the corpus in place)
--
--               Determinism is created, not normalised away: both tools run in
--               work/ with the same relative file names (so SourceFile and the
--               "======== in/..." headers agree), the same argv, and the same
--               environment (Driver.ENV on top of the inherited one). Output
--               is never rewritten, apart from the tree paths and the source
--               location of a Perl `die` (normalise); line endings included.
--------------------------------------------------------------------------------

local Util = require('test-cli.Util')

local replaceLiteral = Util.replaceLiteral

local Driver = {}
Driver.__index = Driver

-- The variables every child runs with, on top of the inherited environment:
-- what makes the two runs comparable (and is recorded in the tree manifest).
Driver.ENV = {
    TZ = 'UTC', LC_ALL = 'C', PERL_HASH_SEED = '0', PERL_PERTURB_KEYS = '0',
}

-- A case still running after this long is killed and recorded as exit 124,
-- as timeout(1) would (cfg.timeoutMs overrides it).
local TIMEOUT_MS = 120000

-- cfg: repoDir, timeoutMs
function Driver.new(cfg)
    return setmetatable({
        repoDir = cfg.repoDir,
        timeoutMs = cfg.timeoutMs or TIMEOUT_MS,
        env = Util.environment(Driver.ENV),
    }, Driver)
end

-- Wipe and rebuild the case directory and copy the case's images into
-- work/in/. The tools only read them. A case with its own `cwd` (the corpus
-- run) names its `files` relative to that directory instead and gets no
-- copies.
function Driver:prepare(case, caseDir)
    if case.cwd then
        Util.freshDir(caseDir)
        return
    end
    Util.freshDir(caseDir, 'work/in')
    for _, p in ipairs(case.images) do
        Util.copyFile(p, caseDir .. '/work/in/' .. p:match('[^/]+$'))
    end
end

-- The tool's argv followed by the case's arguments, placeholders replaced.
-- `@@` stands for all of the case's files, as separate words: `case.files`
-- as given, or `in/<basename>` of each image copy.
function Driver:expand(tool, case)
    local argv = {}
    for _, a in ipairs(tool.argv) do argv[#argv + 1] = a end
    for _, tok in ipairs(Util.shellSplit(case.args or '')) do
        if tok == '@@' and case.files then
            for _, f in ipairs(case.files) do argv[#argv + 1] = f end
        elseif tok == '@@' then
            for _, p in ipairs(case.images) do
                argv[#argv + 1] = 'in/' .. p:match('[^/]+$')
            end
        else
            argv[#argv + 1] = replaceLiteral(tok, '%IN%', 'in')
        end
    end
    return argv
end

-- Each tool works in its own tree, so an absolute path in the output differs
-- by the tree root alone. Replacing the case directory and the repository root
-- keeps the comparison about content rather than about where the run happened.
-- The source location Perl appends to a `die`/`croak` message ("at FILE line
-- N.") is neutralised; the message before it must still agree.
function Driver:normalise(text, caseDir)
    -- caseDir first: it lives under the root, so the longer path must win.
    local t = replaceLiteral(text, caseDir, '<CASE>')
    t = replaceLiteral(t, self.repoDir, '<REPO>')
    t = t:gsub(' at (%S+) line (%d+)%.(\r?\n)', ' at <FILE> line <N>.%3')
    t = t:gsub(' at (%S+) line (%d+)%.$', ' at <FILE> line <N>.')
    return t
end

-- Starts the case; `done()` is called from the event loop once its directory
-- is complete. The caller runs the loop.
function Driver:runCase(tool, case, caseDir, done)
    self:prepare(case, caseDir)
    -- Self-describing tree: identical in every tree, since it says nothing
    -- about the tool. The resolved command line is tool-specific and lives in
    -- the tree's run.txt instead.
    Util.writeFile(caseDir .. '/meta.txt', ('group: %s\nlabel: %s\nname: %s\nargs: %s\n')
        :format(case.group, case.label, case.name, case.args))
    local outF, errF = caseDir .. '/.run.stdout', caseDir .. '/.run.stderr'
    Util.spawn(self:expand(tool, case), {
        cwd = case.cwd or (caseDir .. '/work'), env = self.env,
        stdout = outF, stderr = errF, timeoutMs = self.timeoutMs,
    }, function(code, signal, timedOut)
        local out, err = Util.readFile(outF) or '', Util.readFile(errF) or ''
        os.remove(outF)
        os.remove(errF)
        Util.writeFile(caseDir .. '/stdout.txt', self:normalise(out, caseDir))
        Util.writeFile(caseDir .. '/stderr.txt', self:normalise(err, caseDir))
        -- Written last: its presence is what marks the case as complete,
        -- which is how a resumed run knows what it may skip.
        local status = timedOut and '124 timeout'
            or (signal and signal ~= 0) and (tostring(code) .. ' signal ' .. signal)
            or tostring(code)
        Util.writeFile(caseDir .. '/exit.txt', status .. '\n')
        done()
    end)
end

return Driver
