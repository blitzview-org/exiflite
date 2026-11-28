--------------------------------------------------------------------------------
-- File:         test-cli/Profiles.lua
--
-- Derived from: lexiftool's src/test-cli/Profiles.lua
--               (github.com/blitzview-org/lexiftool), trimmed.
--
-- Description:  Tool profiles -- the ONE place that knows a concrete command
--               line.
--
--               The harness is symmetric: it runs "a tool" over "a case list"
--               and compares the resulting trees. Which tool that is comes from
--               here and nowhere else, so neither the runner, the driver nor
--               the comparison ever asks "am I looking at Perl or at C?".
--
--               A profile is nothing but:
--                 id    short name, also recorded in the tree manifest
--                 name  label for the banner
--                 argv  the command prefix as an array (argv[1] is the program,
--                       run without a shell); the case's arguments follow
--                 cmd   the same as one line, for the manifest
--
--               Profiles:
--                 exiftool-perl  the vendored Perl exiftool, the reference
--                 exiflite       the CLI (TEST_CLI_EXIFLITE, default
--                                build/release/exiflite; on Windows also
--                                with .exe and in a multi-config build's
--                                Release/ directory)
--                 lexiftool      only when TEST_CLI_LEXIFTOOL holds its
--                                command line (split like a shell word list,
--                                never run through a shell)
--
--               There is deliberately no hook for per-tool output rewriting.
--------------------------------------------------------------------------------

local Util = require('test-cli.Util')

local Profiles = {}

-- cfg: perlBin, perlLib, perlExiftool, exiflite, lexiftool (a command
-- string or nil)
function Profiles.build(cfg)
    local function profile(id, name, argv)
        return { id = id, name = name, argv = argv, cmd = Util.shellJoin(argv) }
    end
    local profiles = {
        ['exiftool-perl'] = profile('exiftool-perl', 'Perl exiftool',
            { cfg.perlBin or 'perl', '-I', cfg.perlLib, cfg.perlExiftool }),
        ['exiflite'] = profile('exiflite', 'exiflite', { cfg.exiflite }),
    }
    if cfg.lexiftool and cfg.lexiftool ~= '' then
        profiles['lexiftool'] = profile('lexiftool', 'lexiftool',
                                        Util.shellSplit(cfg.lexiftool))
    end
    return profiles
end

-- The tool the reference tree is built from. Fixed: the vendored Perl exiftool
-- is the definition of "correct" for this project.
Profiles.REFERENCE = 'exiftool-perl'

return Profiles
