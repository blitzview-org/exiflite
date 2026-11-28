--------------------------------------------------------------------------------
-- File:         test-cli/Util.lua
--
-- Derived from: lexiftool's src/test-cli/Util.lua
--               (github.com/blitzview-org/lexiftool), trimmed.
--
-- Description:  Path, file and process helpers shared by the CLI test harness.
--
--               Nothing here knows anything about exiftool, exiflite or the
--               test matrix -- these are the plumbing primitives the other
--               harness modules are built from.
--
--               Everything goes through luv (the libuv bindings) and plain
--               Lua: the file system through the synchronous uv.fs_* calls,
--               processes through uv.spawn with an argv array. No shell is
--               involved anywhere, so the same code runs on Linux, macOS and
--               Windows. Paths use '/' throughout, which Windows accepts.
--------------------------------------------------------------------------------

local okUv, uv = pcall(require, 'luv')
if not okUv then
    io.stderr:write('test-cli: the CLI tests need luv: luarocks install luv\n  (' ..
                    tostring(uv):match('^[^\n]*') .. ')\n')
    os.exit(2)
end

local Util = {}

Util.uv = uv
Util.isWindows = package.config:sub(1, 1) == '\\'

local function norm(p)
    return Util.isWindows and (p:gsub('\\', '/')) or p
end
Util.norm = norm

-- The argv as one line for display (the tree manifest); never executed.
function Util.shellJoin(argv)
    local parts = {}
    for i, a in ipairs(argv) do
        parts[i] = a:find('[%s\'"]') and ("'" .. a:gsub("'", [['\'']]) .. "'") or a
    end
    return table.concat(parts, ' ')
end

-- Split a shell-like argument string into words. Quotes are removed, single
-- quotes are literal, double quotes honour the usual backslash escapes, and a
-- backslash outside quotes escapes the next character. There is deliberately
-- no variable expansion or globbing: the case matrix is a declarative list of
-- arguments, and the file names it names are substituted as whole words.
function Util.shellSplit(s)
    local out, cur, have = {}, {}, false
    local i, n = 1, #s
    while i <= n do
        local c = s:sub(i, i)
        if c == ' ' or c == '\t' or c == '\n' then
            if have then
                out[#out + 1] = table.concat(cur)
                cur, have = {}, false
            end
            i = i + 1
        elseif c == "'" then
            have = true
            local j = s:find("'", i + 1, true)
            if not j then error('unterminated single quote in: ' .. s) end
            cur[#cur + 1] = s:sub(i + 1, j - 1)
            i = j + 1
        elseif c == '"' then
            have = true
            i = i + 1
            local closed = false
            while i <= n do
                local d = s:sub(i, i)
                if d == '"' then
                    i = i + 1
                    closed = true
                    break
                elseif d == '\\' then
                    local e = s:sub(i + 1, i + 1)
                    if e == '"' or e == '\\' or e == '$' or e == '`' or e == '\n' then
                        cur[#cur + 1] = e
                        i = i + 2
                    else
                        cur[#cur + 1] = '\\'
                        i = i + 1
                    end
                else
                    cur[#cur + 1] = d
                    i = i + 1
                end
            end
            if not closed then error('unterminated double quote in: ' .. s) end
        elseif c == '\\' then
            have = true
            local e = s:sub(i + 1, i + 1)
            if e ~= '' then cur[#cur + 1] = e end
            i = i + 2
        else
            have = true
            cur[#cur + 1] = c
            i = i + 1
        end
    end
    if have then out[#out + 1] = table.concat(cur) end
    return out
end

-- Replace every literal occurrence of `needle` with `repl` (no pattern magic).
function Util.replaceLiteral(s, needle, repl)
    local out = {}
    local n = #needle
    local i = 1
    while i <= #s do
        local f = s:find(needle, i, true)
        if not f then
            out[#out + 1] = s:sub(i)
            break
        end
        out[#out + 1] = s:sub(i, f - 1)
        out[#out + 1] = repl
        i = f + n
    end
    return table.concat(out)
end

--------------------------------------------------------------------------------
-- Files
--------------------------------------------------------------------------------

function Util.readFile(path)
    local f = io.open(path, 'rb')
    if not f then return nil end
    local d = f:read('a')
    f:close()
    return d
end

function Util.writeFile(path, content)
    local f, err = io.open(path, 'wb')
    if not f then error('cannot write ' .. path .. ': ' .. tostring(err)) end
    f:write(content)
    f:close()
end

function Util.fileExists(path)
    return uv.fs_stat(path) ~= nil
end

function Util.isDir(path)
    local st = uv.fs_stat(path)
    return st ~= nil and st.type == 'directory'
end

function Util.fileSize(path)
    local st = uv.fs_stat(path)
    return st and st.size
end

-- mkdir -p, including Windows drive roots.
function Util.ensureDir(d)
    d = norm(d):gsub('/+$', '')
    if d == '' or Util.isDir(d) then return end
    local parent = d:match('^(.*)/[^/]+$')
    if parent and parent ~= '' and not parent:match('^%a:$') then
        Util.ensureDir(parent)
    end
    local ok, err = uv.fs_mkdir(d, 493)   -- 0755
    -- (a directory that came into existence meanwhile is no error)
    if not ok and not Util.isDir(d) then error('mkdir ' .. d .. ': ' .. tostring(err)) end
end

-- The entries of a directory as { name, type } records, sorted by name; an
-- empty list for a missing directory.
function Util.entries(dir)
    local out = {}
    local req = uv.fs_scandir(dir)
    if not req then return out end
    while true do
        local name, typ = uv.fs_scandir_next(req)
        if not name then break end
        if not typ then
            local st = uv.fs_lstat(dir .. '/' .. name)
            typ = st and st.type
        end
        out[#out + 1] = { name = name, type = typ }
    end
    table.sort(out, function(a, b) return a.name < b.name end)
    return out
end

-- rm -rf. A read-only file (a Windows habit) is made writable first.
function Util.rmrf(d)
    d = norm(d)
    local st = uv.fs_lstat(d)
    if not st then return end
    if st.type == 'directory' then
        for _, e in ipairs(Util.entries(d)) do Util.rmrf(d .. '/' .. e.name) end
        local ok, err = uv.fs_rmdir(d)
        if not ok then error('rmdir ' .. d .. ': ' .. tostring(err)) end
    elseif not uv.fs_unlink(d) then
        uv.fs_chmod(d, 438)   -- 0666
        local ok, err = uv.fs_unlink(d)
        if not ok then error('remove ' .. d .. ': ' .. tostring(err)) end
    end
end

-- An empty directory `d`, with `sub` below it.
function Util.freshDir(d, sub)
    Util.rmrf(d)
    Util.ensureDir(sub and (d .. '/' .. sub) or d)
end

function Util.copyFile(src, dst)
    local ok, err = uv.fs_copyfile(src, dst)
    if not ok then error('copy ' .. src .. ' -> ' .. dst .. ': ' .. tostring(err)) end
end

-- Regular files directly under `dir`, sorted bytewise. `keep` receives the
-- basename. A missing directory yields an empty list.
function Util.listFiles(dir, keep)
    local out = {}
    dir = norm(dir)
    for _, e in ipairs(Util.entries(dir)) do
        if e.type == 'file' and (not keep or keep(e.name)) then
            out[#out + 1] = dir .. '/' .. e.name
        end
    end
    return out
end

-- The directories below `root` (relative, sorted) that hold a file named
-- `marker`.
function Util.dirsWith(root, marker)
    local out = {}
    local function walk(rel)
        local dir = rel == '' and root or (root .. '/' .. rel)
        for _, e in ipairs(Util.entries(dir)) do
            if e.type == 'directory' then
                walk(rel == '' and e.name or (rel .. '/' .. e.name))
            elseif e.name == marker and rel ~= '' then
                out[#out + 1] = rel
            end
        end
    end
    walk('')
    table.sort(out)
    return out
end

-- An absolute version of `path` (relative to the current directory).
function Util.absolute(path)
    path = norm(path)
    if path:sub(1, 1) == '/' or path:match('^%a:/') then return path end
    path = path:gsub('^%./', '')
    return norm(uv.cwd()) .. '/' .. path
end

function Util.cpuCount()
    local n = uv.available_parallelism()
    return (n and n >= 1) and n or 1
end

--------------------------------------------------------------------------------
-- Processes
--------------------------------------------------------------------------------

-- The environment of every child: the inherited one plus `overrides`, as the
-- "NAME=value" list uv.spawn takes (sorted, so it is the same in every run).
function Util.environment(overrides)
    local vars = {}
    for k, v in pairs(uv.os_environ()) do vars[k] = v end
    for k, v in pairs(overrides or {}) do
        -- (Windows names are case-insensitive: drop a differently cased twin)
        if Util.isWindows then
            for name in pairs(vars) do
                if name:upper() == k:upper() then vars[name] = nil end
            end
        end
        vars[k] = v
    end
    local list = {}
    for k, v in pairs(vars) do list[#list + 1] = k .. '=' .. v end
    table.sort(list)
    return list
end

-- Starts argv in `o.cwd` with stdin closed, stdout and stderr into the files
-- `o.stdout` and `o.stderr`, and the environment list `o.env`. Calls
-- `onExit(code, signal, timedOut)` from the event loop once the process is
-- gone and its handles and files are closed; a process still running after
-- `o.timeoutMs` is killed and reported as timed out. A process that cannot be
-- started at all is reported through onExit as well (code -1, the reason
-- appended to the stderr file), so a caller has one path for every outcome.
-- The caller runs the loop (uv.run).
function Util.spawn(argv, o, onExit)
    local fdOut = assert(uv.fs_open(o.stdout, 'w', 420))
    local fdErr = assert(uv.fs_open(o.stderr, 'w', 420))
    local args = {}
    for i = 2, #argv do args[#args + 1] = argv[i] end
    local proc, timer, timedOut, spawnErr
    local function closeFds()
        uv.fs_close(fdOut)
        uv.fs_close(fdErr)
    end
    proc, spawnErr = uv.spawn(argv[1], {
        args = args, cwd = o.cwd, env = o.env,
        stdio = { nil, fdOut, fdErr },
        hide = true,
    }, function(code, signal)
        if timer then timer:stop(); timer:close() end
        proc:close()
        closeFds()
        onExit(code, signal, timedOut)
    end)
    if not proc then
        closeFds()
        local f = io.open(o.stderr, 'ab')
        if f then f:write('spawn ' .. argv[1] .. ': ' .. tostring(spawnErr) .. '\n'); f:close() end
        -- (deferred, so that onExit never runs before spawn has returned)
        local idle = uv.new_idle()
        idle:start(function()
            idle:stop()
            idle:close()
            onExit(-1, 0, false)
        end)
        return
    end
    if o.timeoutMs then
        timer = uv.new_timer()
        timer:start(o.timeoutMs, 0, function()
            timedOut = true
            proc:kill('sigkill')
        end)
    end
end

-- Runs argv to completion (a pass of the event loop of its own) and returns
-- its stdout; stderr is discarded. Not for use inside a running loop.
function Util.runCapture(argv, env)
    local tmp = assert(uv.fs_mkdtemp(norm(uv.os_tmpdir()) .. '/test-cli-XXXXXX'))
    tmp = norm(tmp)
    Util.spawn(argv, { cwd = tmp, env = env, stdout = tmp .. '/out', stderr = tmp .. '/err',
                       timeoutMs = 60000 }, function() end)
    uv.run('default')
    local out = Util.readFile(tmp .. '/out') or ''
    Util.rmrf(tmp)
    return out
end

return Util
