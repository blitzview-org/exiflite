--------------------------------------------------------------------------------
-- File:         test-cli/main.lua
--
-- Derived from: lexiftool's src/test-cli/main.lua
--               (github.com/blitzview-org/lexiftool), trimmed.
--
-- Description:  CLI golden test. Runs a tool over the case matrix, writes what
--               every case did into an observation tree, and compares that tree
--               against the reference tree built the same way from the vendored
--               Perl exiftool.
--
--               Two separate phases, and that separation is the point:
--
--                 1. Runner   one tool -> one tree. Produces, never compares,
--                             and knows of the tool only its command line.
--                 2. Compare  two trees -> results. Knows neither tool nor case
--                             list; the trees are self-describing.
--
--               Which tool fills the test role is a profile name in
--               TEST_CLI_TOOL, so the self-test "Perl exiftool against its own
--               reference" is not a special mode but a different profile.
--
--               The reference tree is kept (test-cli-ref/): the vendored
--               exiftool is pinned, so its observations are a stable golden
--               reference. Missing cases are filled in as their own phase;
--               TEST_CLI_REGEN=1 (`make test-cli-gen`) rebuilds it from
--               scratch and stops there.
--
--               Everything runs in this one process: the cases are started
--               through libuv (luv), several at a time, without a shell, so the
--               harness is the same on Linux, macOS and Windows.
--
--               A case exiflite declines (Compare.lua, "DECLINED") is counted
--               and its reason collected, never a difference. Run by hand the
--               test is a report (exit 0 whatever differs, 2 for a harness
--               error); with TEST_CLI_EXPECT_IDENTICAL=1 any difference is a
--               failure (exit 1). See doc/cli-tests.md.
--
-- Usage:        <lua> src/test-cli/main.lua   (Lua 5.4 or newer, with luv)
--               See Config.lua for the environment variables.
--------------------------------------------------------------------------------

-- The harness modules sit next to this script, as test-cli.<Name>.
do
    local srcDir = (arg and arg[0] or ''):match('^(.*)/test%-cli/[^/]+$') or 'src'
    package.path = srcDir .. '/?.lua;' .. package.path
end

local Config   = require('test-cli.Config')
local Pipeline = require('test-cli.Pipeline')

Pipeline.run(Config.load())
