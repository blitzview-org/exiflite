--------------------------------------------------------------------------------
-- File:         test-cli/corpus.lua
--
-- Derived from: lexiftool's src/test-cli/corpus.lua
--               (github.com/blitzview-org/lexiftool), reduced to read-only
--               calls on top of the golden harness.
--
-- Description:  Corpus run: the golden mechanics (Pipeline.lua) over an
--               external corpus of real camera files, by default Phil Harvey's
--               sample images (tools/fetch_corpus.sh, `make corpus-fetch`).
--               The rows are Cases.CORPUS, the cases come from
--               Config.loadCorpus; preparation, comparison, the DECLINED
--               outcome and the report are those of the golden test, with the
--               report also aggregated per manufacturer.
--
-- Usage:        <lua> src/test-cli/corpus.lua   (Lua 5.4 or newer, with luv)
--               See Config.lua (Config.loadCorpus) for the environment
--               variables, and doc/cli-tests.md, "Corpus run".
--------------------------------------------------------------------------------

-- The harness modules sit next to this script, as test-cli.<Name>.
do
    local srcDir = (arg and arg[0] or ''):match('^(.*)/test%-cli/[^/]+$') or 'src'
    package.path = srcDir .. '/?.lua;' .. package.path
end

local Config   = require('test-cli.Config')
local Pipeline = require('test-cli.Pipeline')

Pipeline.run(Config.loadCorpus())
