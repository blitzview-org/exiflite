--------------------------------------------------------------------------------
-- File:         test-cli/Runner.lua
--
-- Derived from: lexiftool's src/test-cli/Runner.lua
--               (github.com/blitzview-org/lexiftool), trimmed.
--
-- Description:  Produces an observation tree: runs ONE tool over the case list
--               and writes what each case did. It never compares anything and
--               never looks at another tree.
--
--               Of the tool it knows `id`, `name`, `argv` and `cmd` -- nothing
--               more. Which tool that is (the Perl reference or exiflite) is
--               decided in main.lua and is invisible here, which is why the
--               same code produces both sides of the comparison.
--
--               Parallelism: one Lua process and one libuv event loop. Up to
--               `jobs` cases run at the same time; whenever one exits, its
--               directory is completed and the next case is started. Every
--               case owns its directory, so the running cases share nothing.
--------------------------------------------------------------------------------

local Util = require('test-cli.Util')
local Driver = require('test-cli.Driver')

local Runner = {}

-- A case is complete when its exit.txt exists -- Driver:runCase writes that
-- last. Used by a resumed run (the reference tree) to skip finished work.
local function isDone(tree, case)
    return Util.fileExists(tree .. '/' .. case.dir .. '/exit.txt')
end

-- The cases a run still has to do. With resume off that is all of them.
function Runner.pending(o)
    if not o.resume then return o.cases end
    local left = {}
    for _, case in ipairs(o.cases) do
        if not isDone(o.tree, case) then left[#left + 1] = case end
    end
    return left
end

-- The tree's identity card. Two trees may only be compared when the
-- environment lines match, because timezone, locale and the reference tool's
-- version all change the output.
-- o.inputs: further lines describing the input (informational, like the
-- case count).
function Runner.manifest(o)
    local lines = {
        'tool: ' .. o.tool.id,
        'name: ' .. o.tool.name,
        'cmd: ' .. o.tool.cmd,
        'TZ: ' .. Driver.ENV.TZ,
        'LC_ALL: ' .. Driver.ENV.LC_ALL,
        'exiftool: ' .. o.exiftoolVersion,
    }
    if o.perlVersion then lines[#lines + 1] = 'perl: ' .. o.perlVersion end
    lines[#lines + 1] = 'cases: ' .. #o.cases
    for _, l in ipairs(o.inputs or {}) do lines[#lines + 1] = l end
    return table.concat(lines, '\n') .. '\n'
end

-- o: cases, tree, tool, jobs, driverCfg, onProgress(done)
-- Runs every case of o.cases into o.tree, o.jobs at a time, and returns once
-- all of them are complete. An error inside a callback (a case directory
-- that cannot be written) stops starting new cases and is raised here once
-- the running ones are gone.
function Runner.run(o)
    local driver = Driver.new(o.driverCfg)
    local nextIdx, running, done = 1, 0, 0
    local failure

    local startNext
    local function finished()
        running = running - 1
        done = done + 1
        if o.onProgress then o.onProgress(done) end
        startNext()
    end
    local function onCaseDone()
        local ok, err = xpcall(finished, debug.traceback)
        if not ok then failure = failure or err end
    end
    function startNext()
        while not failure and running < o.jobs and nextIdx <= #o.cases do
            local case = o.cases[nextIdx]
            nextIdx = nextIdx + 1
            running = running + 1
            local ok, err = xpcall(driver.runCase, debug.traceback, driver, o.tool, case,
                                   o.tree .. '/' .. case.dir, onCaseDone)
            if not ok then
                failure = err
                running = running - 1
            end
        end
    end

    startNext()
    Util.uv.run('default')
    if failure then error(failure, 0) end
    return done
end

return Runner
