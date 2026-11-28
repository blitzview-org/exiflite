--------------------------------------------------------------------------------
-- File:         test-cli/Config.lua
--
-- Derived from: lexiftool's src/test-cli/Config.lua
--               (github.com/blitzview-org/lexiftool), trimmed.
--
-- Description:  Everything the run is derived from: paths, the image selection,
--               the case list, the tool profiles and the parallelism.
--
--               Env:
--                 TEST_CLI_TOOL      profile in the test role (default exiflite)
--                 TEST_CLI_TRACK     read|tag|multi|misc|neg|all (groups to run)
--                 TEST_CLI_IMAGES    basename patterns (e.g. 'Canon.jpg *.png')
--                 TEST_CLI_LIMIT     max number of images
--                 TEST_CLI_JOBS      cases run at the same time, or 'auto'
--                 TEST_CLI_REGEN     1 = rebuild the reference tree from scratch
--                 TEST_CLI_PERL      Perl interpreter (default perl)
--                 TEST_CLI_EXIFLITE  the exiflite binary
--                                    (default build/release/exiflite)
--                 TEST_CLI_LEXIFTOOL lexiftool's command line (enables the
--                                    lexiftool profile)
--                 TEST_CLI_EXPECT_IDENTICAL  1 = a difference fails the run
--               (the corpus run's own variables: Config.loadCorpus)
--------------------------------------------------------------------------------

local Util     = require('test-cli.Util')
local Cases    = require('test-cli.Cases')
local Profiles = require('test-cli.Profiles')

local Config = {}

local function env(name)
    local v = os.getenv(name)
    if v == '' then return nil end
    return v
end

local function collectImages(imagesDir, pattern, limit)
    -- The vendored directory holds nothing but images, so everything counts.
    local imgs = Util.listFiles(imagesDir)
    if pattern then
        local pats = {}
        for w in pattern:gmatch('%S+') do
            pats[#pats + 1] = '^' .. w:gsub('[%^%$%(%)%%%.%[%]%+%-%?]', '%%%0'):gsub('%*', '.*') .. '$'
        end
        local filtered = {}
        for _, path in ipairs(imgs) do
            local base = path:match('[^/]+$')
            for _, pat in ipairs(pats) do
                if base:match(pat) then filtered[#filtered + 1] = path; break end
            end
        end
        imgs = filtered
    end
    if limit then
        local cut = {}
        for i = 1, math.min(limit, #imgs) do cut[#cut + 1] = imgs[i] end
        imgs = cut
    end
    return imgs
end

-- cfg.repoDir: the repository root, absolute. The harness lives in
-- <repo>/src/test-cli/main.lua.
local function repoRoot(script)
    local dir = Util.absolute(script):gsub('/[^/]+$', '')   -- .../src/test-cli
    return (dir:gsub('/src/test%-cli$', ''))
end

-- The exiflite binary: TEST_CLI_EXIFLITE or build/release/exiflite. On
-- Windows the name may lack its .exe, and a multi-config generator (Visual
-- Studio) puts the binary into a Release/ subdirectory; the first candidate
-- that exists wins, the plain name otherwise (the prerequisite check then
-- names it).
local function exiflitePath(repoDir, given)
    local path = Util.absolute(given or (repoDir .. '/build/release/exiflite'))
    if not Util.isWindows or Util.fileExists(path) then return path end
    local dir, base = path:match('^(.*)/([^/]+)$')
    local exe = base:match('%.exe$') and base or (base .. '.exe')
    for _, cand in ipairs({ dir .. '/' .. exe, dir .. '/Release/' .. exe }) do
        if Util.fileExists(cand) then return cand end
    end
    return path
end

-- What both runs share: the repository, the mode, the parallelism and the
-- tool profiles.
local function common()
    local cfg = {}
    cfg.repoDir = repoRoot(Util.absolute(arg[0]))
    cfg.regen = env('TEST_CLI_REGEN') and true or false
    cfg.mode = cfg.regen and 'gen' or 'compare'
    cfg.expectIdentical = env('TEST_CLI_EXPECT_IDENTICAL') == '1'

    local jobs = env('TEST_CLI_JOBS')
    if jobs == nil or jobs == 'auto' then
        cfg.jobs = Util.cpuCount()
    else
        cfg.jobs = math.max(1, math.floor(tonumber(jobs) or 1))
    end

    cfg.perlExiftool = cfg.repoDir .. '/vendor/exiftool/exiftool'
    cfg.profiles = Profiles.build({
        perlBin      = env('TEST_CLI_PERL') or 'perl',
        perlLib      = cfg.repoDir .. '/vendor/exiftool/lib',
        perlExiftool = cfg.perlExiftool,
        exiflite     = exiflitePath(cfg.repoDir, env('TEST_CLI_EXIFLITE')),
        lexiftool    = env('TEST_CLI_LEXIFTOOL'),
    })

    local testName = env('TEST_CLI_TOOL') or 'exiflite'
    cfg.test = cfg.profiles[testName]
    cfg.ref = cfg.profiles[Profiles.REFERENCE]
    if not cfg.test then
        local names = {}
        for k in pairs(cfg.profiles) do names[#names + 1] = k end
        table.sort(names)
        io.stderr:write('test-cli: unknown TEST_CLI_TOOL "' .. testName .. '"; known: ' ..
                        table.concat(names, ', ') ..
                        (testName == 'lexiftool' and ' (set TEST_CLI_LEXIFTOOL)' or '') .. '\n')
        os.exit(2)
    end
    cfg.expect = {}
    cfg.prerequisites = {}
    return cfg
end

-- The golden test (main.lua).
function Config.load()
    local cfg = common()
    cfg.imagesDir = cfg.repoDir .. '/vendor/exiftool/t/images'
    cfg.refTree = cfg.repoDir .. '/test-cli-ref'
    cfg.outTree = cfg.repoDir .. '/test-cli-out'
    cfg.regenTarget = 'make test-cli-gen'

    local track = env('TEST_CLI_TRACK') or 'all'
    cfg.groups = {}
    local knownGroup = track == 'all'
    for _, g in ipairs(Cases.GROUPS) do
        cfg.groups[g.name] = (track == 'all' or track == g.name)
        if track == g.name then knownGroup = true end
        cfg.expect[g.name] = g.expect
    end
    if not knownGroup then
        io.stderr:write('test-cli: unknown TEST_CLI_TRACK "' .. track .. '"\n')
        os.exit(2)
    end

    -- Every image by basename, before any TEST_CLI_IMAGES/LIMIT filter: what a
    -- row's explicit `images` list is resolved against.
    cfg.knownImages = {}
    for _, img in ipairs(collectImages(cfg.imagesDir)) do
        cfg.knownImages[img:match('[^/]+$')] = img
    end
    cfg.images = collectImages(cfg.imagesDir, env('TEST_CLI_IMAGES'),
                               tonumber(env('TEST_CLI_LIMIT') or ''))
    if next(cfg.knownImages) == nil then
        io.stderr:write('test-cli: no test images found under ' .. cfg.imagesDir ..
                        ' (git submodule update --init)\n')
        os.exit(2)
    end

    local okBuild, cases = pcall(Cases.build, {
        images = cfg.images, known = cfg.knownImages, groups = cfg.groups,
    })
    if not okBuild then
        io.stderr:write('test-cli: ' .. tostring(cases) .. '\n')
        os.exit(2)
    end
    cfg.cases = cases

    local jpgs, names = 0, {}
    for _, img in ipairs(cfg.images) do
        if img:match('%.jpg$') then jpgs = jpgs + 1 end
        names[#names + 1] = img:match('[^/]+$')
    end
    cfg.inputNote = jpgs .. ' JPEG images'
    cfg.manifestLines = { 'images: ' .. table.concat(names, ' ') }
    cfg.driverCfg = { repoDir = cfg.repoDir }
    return cfg
end

-- The corpus run (corpus.lua): Cases.CORPUS over every JPEG file of
-- <corpus>/<Make>/, one case per file and row, named "<Make>~<file>" (the
-- same file name occurs under several makes). The files are not copied: each
-- call runs in the corpus root and names its file relative to it
-- ("Canon/Canon_EOS_5D.jpg"), for both tools alike.
--
-- Env (besides the shared TEST_CLI_* ones):
--   TEST_CORPUS_DIR      the corpus (default vendor/exiftool-samples)
--   TEST_CORPUS_MAKES    only these manufacturers, e.g. 'Canon Nikon'
--   TEST_CORPUS_TIMEOUT  time limit per call in seconds (default 60)
function Config.loadCorpus()
    local cfg = common()
    cfg.corpusDir = Util.absolute(env('TEST_CORPUS_DIR') or
                                  (cfg.repoDir .. '/vendor/exiftool-samples'))
    -- TEST_CORPUS_NAME: a corpus of its own, with its own trees
    -- (test-corpus-<name>-ref/-out), e.g. a private collection next to the
    -- sample images
    local cname = env('TEST_CORPUS_NAME')
    local suffix = cname and ('-' .. cname) or ''
    cfg.refTree = cfg.repoDir .. '/test-corpus' .. suffix .. '-ref'
    cfg.outTree = cfg.repoDir .. '/test-corpus' .. suffix .. '-out'
    cfg.regenTarget = 'make test-corpus-gen'
    cfg.maxShown = math.huge
    cfg.subgroupName = cname and 'folder' or 'manufacturer'
    cfg.subgroupOf = function(r) return r.name:match('^(.-)~') or r.name end

    -- TEST_CORPUS_EXT: the file name extensions read (default jpg);
    -- TEST_CORPUS_ROWS: the rows run on them (Cases.CORPUS_ROWS, default
    -- photo)
    local exts = {}
    for w in (env('TEST_CORPUS_EXT') or 'jpg'):gmatch('[^%s,]+') do exts[w:lower()] = true end
    local rowsName = env('TEST_CORPUS_ROWS') or 'photo'
    local rows = Cases.CORPUS_ROWS[rowsName]
    if not rows then
        io.stderr:write('test-cli: unknown TEST_CORPUS_ROWS "' .. rowsName .. '"\n')
        os.exit(2)
    end
    local wanted
    if env('TEST_CORPUS_MAKES') then
        wanted = {}
        for w in env('TEST_CORPUS_MAKES'):gmatch('%S+') do wanted[w] = true end
    end
    -- every matching file below the corpus, the first directory level
    -- being the group (the manufacturer of the sample images); a case is
    -- named by its relative path with "~" for "/"
    local files, groups = {}, {}
    local function walk(rel, depth)
        local dir = rel == '' and cfg.corpusDir or (cfg.corpusDir .. '/' .. rel)
        for _, e in ipairs(Util.entries(dir)) do
            local path = rel == '' and e.name or (rel .. '/' .. e.name)
            if e.type == 'directory' then
                if not (depth == 0 and (e.name == 'archives' or (wanted and not wanted[e.name]))) then
                    walk(path, depth + 1)
                end
            elseif e.type == 'file' and depth > 0 then
                local ext = e.name:match('%.([^.]+)$')
                if ext and exts[ext:lower()] then
                    files[#files + 1] = path
                    groups[path:match('^[^/]+')] = true
                end
            end
        end
    end
    walk('', 0)
    local makes = 0
    for _ in pairs(groups) do makes = makes + 1 end
    if #files == 0 then
        cfg.prerequisites[#cfg.prerequisites + 1] = 'no corpus files under ' ..
            cfg.corpusDir .. ' (make corpus-fetch, or set CORPUS)'
    end

    local cases = {}
    for _, row in ipairs(rows) do
        for _, f in ipairs(files) do
            local name = f:gsub('/', '~')
            cases[#cases + 1] = {
                group = 'corpus', label = row.label, name = name, args = row.args,
                images = {}, files = { f }, cwd = cfg.corpusDir,
                dir = 'corpus/' .. row.label .. '/' .. name,
            }
        end
    end
    local okCheck, err = pcall(Cases.checkDirs, cases)
    if not okCheck then
        io.stderr:write('test-cli: ' .. tostring(err) .. '\n')
        os.exit(2)
    end
    cfg.cases = cases

    local timeout = tonumber(env('TEST_CORPUS_TIMEOUT') or '') or 60
    cfg.inputNote = ('%d files in %d %ss in %s'):format(#files, makes, cfg.subgroupName, cfg.corpusDir)
    cfg.manifestLines = { 'corpus: ' .. cfg.corpusDir,
                          ('files: %d in %d %ss, rows %s'):format(#files, makes, cfg.subgroupName, rowsName) }
    cfg.driverCfg = { repoDir = cfg.repoDir, timeoutMs = math.floor(timeout * 1000) }
    return cfg
end

return Config
