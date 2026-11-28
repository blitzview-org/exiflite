-- Turns the Markdown manual pages in doc/ into man pages (troff, man macros),
-- and doc/cli.md also into the CLI's help text (plain text, as a C header).
--
--   lua tools/gen_man.lua IN.md OUT.N     one page
--   lua tools/gen_man.lua -all [OUTDIR [HELP]]
--                                         doc/cli.md -> OUTDIR/exiflite.1 and
--                                         HELP, doc/api.md -> OUTDIR/exiflite.3
--                                         (defaults: man/, src/exiflite_cli_help.h)
--
-- The input is a fixed subset of Markdown; anything outside it stops the
-- script with the file and line, so nothing reaches the page unconverted:
--
--   line 1        # name(N) -- description          .TH, NAME section
--   ## TITLE      .SH            ### Title          .SS
--   paragraphs    lines up to a blank line          .PP
--   ```[lang]     fenced code, literal              .RS/.nf ... .fi/.RE
--   - item        continuation lines indented by 2  .IP \(bu
--   `term`, `t2`  a line of code spans only, followed by lines indented
--                 by 4: the definition of the terms .TP
--   inline        **bold**, `code` (both bold), *italic*, [text](url)
--                 (the url dropped); " -- " becomes an em dash, a word
--                 starting with "-" an option (\-)
--   SEE ALSO      a paragraph "name(N), name(N), ..." -> .BR name (N)
--
-- The help text: section titles at the margin, ### titles indented by 2,
-- text by 4 and definitions by 8, paragraphs and list items re-wrapped to
-- 79 columns, code blocks kept as they are (indented by 8, the SYNOPSIS by
-- 4); markup removed (`code` and
-- **bold** keep their text, links their label). Besides the full text the
-- header holds the description of line 1 and the lines of the SYNOPSIS code
-- block, for a short usage.
--
-- The header carries neither a date nor a version, so a page depends on its
-- source alone: the same Markdown gives the same page on any machine, on
-- any day and in any checkout; the CI regenerates the pages and compares
-- (make check-man).
--
-- Only standard Lua 5.4 or newer.

local MANUAL = {
    ["1"] = "exiflite Manual",
    ["3"] = "exiflite Library Functions",
}

local SOURCES = {   -- for -all: source in doc/, page name
    { "cli.md", "exiflite.1" },
    { "api.md", "exiflite.3" },
}

local function die(msg)
    io.stderr:write("gen_man.lua: ", msg, "\n")
    os.exit(1)
end

local function read(path)
    local f, err = io.open(path, "rb")
    if not f then die(err) end
    local s = f:read("a")
    f:close()
    return s
end

local function write(path, s)
    local f, err = io.open(path, "wb")
    if not f then die(err) end
    f:write(s)
    f:close()
end

-- ---------------------------------------------------------------------------
-- Inline text


-- Inline markup of TEXT (lines joined by "\n") to troff; FILE and LINE
-- for messages.
local function inline(text, file, line)
    local out = {}
    local i, n = 1, #text
    local bold, italic = false, false
    local prev = nil            -- previous literal character (nil: start)
    local function err(msg) die(string.format("%s:%d: %s", file, line, msg)) end

    local function font()
        if bold and italic then return "\\f(BI" end
        if bold then return "\\fB" end
        if italic then return "\\fI" end
        return "\\fR"
    end

    local function at_word_start()
        return prev == nil or prev:match("[%s%(%[\"/]") ~= nil
    end

    -- one literal character of prose (code = false) or of a code span
    local function lit(c, code)
        if c == "\\" then
            out[#out + 1] = "\\e"
        elseif c == "-" then
            -- an option: a word starting with "-" (also "--"); in code
            -- spans every hyphen is a minus sign
            if code or ((at_word_start() or prev == "-") and text:sub(i + 1, i + 1):match("%S")) then
                out[#out + 1] = "\\-"
            else
                out[#out + 1] = "-"
            end
        else
            out[#out + 1] = c
        end
        prev = c
    end

    local function can_open(j, len)   -- delimiter at j..j+len-1
        local after = text:sub(j + len, j + len)
        return after ~= "" and not after:match("%s")
    end
    local function can_close(j)
        local before = text:sub(j - 1, j - 1)
        return before ~= "" and not before:match("%s")
    end

    while i <= n do
        local c = text:sub(i, i)
        if c == "`" then
            local j = text:find("`", i + 1, true)
            if not j then err("unterminated code span") end
            local code = text:sub(i + 1, j - 1):gsub("\n", " ")
            if code == "" then err("empty code span") end
            local was = bold
            if not was then bold = true; out[#out + 1] = font() end
            local save = i
            for k = 1, #code do
                i = save + k   -- for the lookahead in lit()
                lit(code:sub(k, k), true)
            end
            if not was then bold = false; out[#out + 1] = font() end
            i = j + 1
        elseif text:sub(i, i + 1) == "**" then
            if bold and can_close(i) then
                bold = false
            elseif not bold and can_open(i, 2) then
                bold = true
            else
                err("'**' neither opens nor closes bold text")
            end
            out[#out + 1] = font()
            i = i + 2
        elseif c == "*" then
            if italic and can_close(i) then
                italic = false
                out[#out + 1] = font()
            elseif not italic and can_open(i, 1) then
                italic = true
                out[#out + 1] = font()
            else
                lit("*")          -- opens nothing, closes nothing: literal
            end
            i = i + 1
        elseif c == "[" then
            -- [text](url); other brackets are literal (reference links
            -- are refused line by line)
            local label, url, rest = text:match("^%[([^%]]*)%]%(([^%)%s]*)%)()", i)
            if label then
                if label == "" or url == "" then err("link with empty text or url") end
                out[#out + 1] = inline(label, file, line)
                prev = label:sub(-1)
                i = rest
            else
                if text:match("^%[[^%]]*%]%[", i) then err("reference links are not supported") end
                lit(c)
                i = i + 1
            end
        elseif c == "\\" then
            err("backslash in prose (Markdown escapes are not supported)")
        elseif c == "<" or c == ">" then
            err("'" .. c .. "' in prose (HTML is not supported)")
        elseif c == "_" and at_word_start() then
            err("'_' at the start of a word (use * for emphasis)")
        elseif c == " " and text:sub(i, i + 3) == " -- " then
            out[#out + 1] = " \\(em "
            prev = " "
            i = i + 4
        elseif text:sub(i, i + 1) == "--" and not at_word_start() then
            err("'--' that is neither ' -- ' nor an option")
        else
            lit(c)
            i = i + 1
        end
    end
    if bold then err("bold text not closed") end
    if italic then err("italic text not closed") end
    local s = table.concat(out)
    -- a control character at the start of an output line
    s = s:gsub("\n([%.'])", "\n\\&%1")
    s = s:gsub("^([%.'])", "\\&%1")
    return s
end

-- Inline markup of TEXT to plain text: the same checks as inline(), so a
-- source the man page accepts gives the same words here.
local function inline_text(text, file, line)
    inline(text, file, line)
    local s = text:gsub("`([^`]*)`", "%1")
    s = s:gsub("%*%*", "")
    s = s:gsub("%[([^%]]*)%]%([^%)%s]*%)", "%1")
    s = s:gsub("%*(%S[^%*]-%S)%*", "%1"):gsub("%*(%S)%*", "%1")
    return s
end

-- WORDS of TEXT filled into lines of at most WIDTH columns, each starting
-- with INDENT (FIRST for the first line, if given).
local function fill(text, indent, width, first)
    local out, cur = {}, first or indent
    local empty = true
    for word in text:gmatch("%S+") do
        if not empty and #cur + 1 + #word > width then
            out[#out + 1] = cur
            cur, empty = indent, true
        end
        cur = cur .. (empty and "" or " ") .. word
        empty = false
    end
    out[#out + 1] = cur
    return out
end

-- ---------------------------------------------------------------------------
-- Output: troff (the man page) and plain text (the help)

local function roff_backend(path)
    local out = {}
    local B = { out = out }
    local function emit(s) out[#out + 1] = s end
    function B.header(name, section, manual, desc, display)
        emit('.\\" Generated by tools/gen_man.lua from ' .. display .. "; do not edit.")
        emit(string.format('.TH %s %s "" "exiflite" "%s"', name:upper(), section, manual))
        -- no hyphenation: identifiers and options must not be split; .nh for
        -- any formatter, HY because groff's man macros restore hyphenation at
        -- every paragraph from it
        emit('.nr HY 0')
        emit('.nh')
        emit(".SH NAME")
        emit(name:gsub("%-", "\\-") .. " \\- " .. inline(desc, path, 1))
    end
    function B.section(t) emit(".SH " .. t) end
    function B.subsection(t) emit(".SS " .. t) end
    function B.code(lines)
        emit(".PP")
        emit(".RS 4")
        emit(".nf")
        for _, c in ipairs(lines) do
            c = c:gsub("\\", "\\e"):gsub("%-", "\\-")
            if c:match("^[%.']") then c = "\\&" .. c end
            emit(c == "" and ".sp" or c)   -- no blank input lines
        end
        emit(".fi")
        emit(".RE")
    end
    function B.item(text, start)
        emit(".IP \\(bu 2")
        emit(inline(text, path, start))
    end
    function B.term(termline, k, body, start)
        emit(".TP")
        emit(inline(termline, path, k))
        emit(inline(body, path, start))
    end
    function B.para(text, start) emit(".PP"); emit(inline(text, path, start)) end
    function B.see_also(items)
        local res = {}
        for idx, it in ipairs(items) do
            res[#res + 1] = ".BR " .. it[1]:gsub("%-", "\\-") .. " (" .. it[2] .. ")" .. (idx < #items and "," or "")
        end
        emit(".PP")
        emit(table.concat(res, "\n"))
    end
    function B.finish() return table.concat(out, "\n") .. "\n" end
    return B
end

local WIDTH = 79

local function text_backend(path)
    local out = {}
    local B = { out = out, synopsis = {}, desc = nil }
    local section, titled = nil, false
    -- a blank line between blocks, none right after a title
    local function blank()
        if #out > 0 and out[#out] ~= "" and not titled then out[#out + 1] = "" end
        titled = false
    end
    local function add(lines) for _, l in ipairs(lines) do out[#out + 1] = l end end
    function B.header(name, section_, manual, desc)
        B.desc = inline_text(desc, path, 1)
        add({ "NAME" })
        add(fill(name .. " - " .. B.desc, "    ", WIDTH))
    end
    function B.section(t) blank(); out[#out + 1] = t; section = t; titled = true end
    function B.subsection(t) blank(); out[#out + 1] = "  " .. t; titled = true end
    function B.code(lines)
        local indent = section == "SYNOPSIS" and "    " or "        "
        blank()
        for _, c in ipairs(lines) do
            out[#out + 1] = c == "" and "" or indent .. c
            if section == "SYNOPSIS" then B.synopsis[#B.synopsis + 1] = c end
        end
    end
    function B.item(text, start)
        -- items of one list follow each other without a blank line
        if titled or not (out[#out] and (out[#out]:match("^    %- ") or out[#out]:match("^      %S"))) then
            blank()
        end
        add(fill(inline_text(text, path, start), "      ", WIDTH, "    - "))
    end
    function B.term(termline, k, body, start)
        blank()
        add(fill(inline_text(termline, path, k), "    ", WIDTH))
        add(fill(inline_text(body, path, start), "        ", WIDTH))
    end
    function B.para(text, start) blank(); add(fill(inline_text(text, path, start), "    ", WIDTH)) end
    function B.see_also(items)
        local res = {}
        for _, it in ipairs(items) do res[#res + 1] = it[1] .. "(" .. it[2] .. ")" end
        blank()
        add(fill(table.concat(res, ", "), "    ", WIDTH))
    end
    function B.finish() return out end
    return B
end

-- ---------------------------------------------------------------------------
-- Blocks

local function convert(path, display, expected_section, B)
    local src = read(path)
    if src:find("\r", 1, true) then die(path .. ": CR line endings") end
    if not src:match("\n$") then die(path .. ": no newline at the end") end
    local lines = {}
    for l in src:gmatch("([^\n]*)\n") do lines[#lines + 1] = l end
    for k, l in ipairs(lines) do
        if l:find("\t", 1, true) then die(string.format("%s:%d: tab character", path, k)) end
        if l:find("[\128-\255]") then die(string.format("%s:%d: non-ASCII character", path, k)) end
        if l:match("%s$") then die(string.format("%s:%d: trailing whitespace", path, k)) end
    end

    local function err(k, msg) die(string.format("%s:%d: %s", path, k, msg)) end

    local name, section, desc = (lines[1] or ""):match("^# ([%w_%-]+)%((%w+)%) %-%- (.+)$")
    if not name then err(1, "first line must be '# name(section) -- description'") end
    if expected_section and section ~= expected_section then
        err(1, "section " .. section .. " does not match the output file ." .. expected_section)
    end
    local manual = MANUAL[section] or die(path .. ":1: no manual title for section " .. section)

    B.header(name, section, manual, desc, display)

    local current_section = nil
    local k = 2
    local N = #lines

    local function is_term_line(l)
        if not l:match("^`") then return false end
        local rest = l
        while true do
            local span, after = rest:match("^(`[^`]+`)(.*)$")
            if not span then return false end
            if after == "" then return true end
            rest = after:match("^, (.*)$")
            if not rest then return false end
        end
    end

    local function check_plain(l, kk)
        if l:match("^%s") then err(kk, "unexpected indentation") end
        if l:match("^#") then err(kk, "heading level not supported (only ## and ###)") end
        if l:match("^%d+[%.%)] ") then err(kk, "numbered lists are not supported") end
        if l:match("^[%*%+] ") then err(kk, "list items start with '- '") end
        if l:match("^>") then err(kk, "block quotes are not supported") end
        if l:match("^|") then err(kk, "tables are not supported") end
        if l:match("^%-%-%-") or l:match("^===") then err(kk, "rules and setext headings are not supported") end
        if l:match("^~~~") then err(kk, "fences use ```") end
        if l:match("^%[[^%]]*%]:") then err(kk, "link reference definitions are not supported") end
    end

    local function see_also(text, kk)
        local items = {}
        for item in (text .. ", "):gmatch("(.-), ") do items[#items + 1] = item end
        local res = {}
        for _, item in ipairs(items) do
            local nm, sec = item:match("^([%w_%-%.]+)%((%w+)%)$")
            if not nm then err(kk, "SEE ALSO expects 'name(section), ...', got '" .. item .. "'") end
            res[#res + 1] = { nm, sec }
        end
        return res
    end

    while k <= N do
        local l = lines[k]
        if l == "" then
            k = k + 1
        elseif l:match("^## ") then
            local t = l:sub(4)
            if not t:match("^[A-Z][A-Z0-9 ]*$") then err(k, "## titles are upper case words") end
            B.section(t)
            current_section = t
            k = k + 1
        elseif l:match("^### ") then
            if not current_section then err(k, "### before the first ##") end
            local t = l:sub(5)
            if not t:match("^[%w][%w %-,']*$") then err(k, "### title with unsupported characters") end
            B.subsection(t)
            k = k + 1
        elseif l:match("^```") then
            local lang = l:sub(4)
            if not lang:match("^[%w%+%-]*$") then err(k, "invalid code fence") end
            local start = k
            local code = {}
            k = k + 1
            while true do
                if k > N then err(start, "unterminated code block") end
                local c = lines[k]
                if c == "```" then break end
                if c:match("^```") then err(k, "code fence close must be ``` alone") end
                code[#code + 1] = c
                k = k + 1
            end
            B.code(code)
            k = k + 1
        elseif not current_section then
            err(k, "text before the first ## section")
        elseif l:match("^%- ") then
            local start = k
            local body = { l:sub(3) }
            k = k + 1
            while k <= N and lines[k]:match("^  %S") do
                body[#body + 1] = lines[k]:sub(3)
                k = k + 1
            end
            if k <= N and lines[k]:match("^%s") then err(k, "list continuation lines are indented by 2") end
            B.item(table.concat(body, "\n"), start)
        elseif is_term_line(l) and k < N and lines[k + 1]:match("^    %S") then
            local start = k
            local termline = l
            local body = {}
            k = k + 1
            while k <= N and lines[k]:match("^    %S") do
                body[#body + 1] = lines[k]:sub(5)
                k = k + 1
            end
            if k <= N and lines[k] ~= "" then err(k, "a definition ends with a blank line") end
            B.term(termline, start, table.concat(body, "\n"), start + 1)
        else
            local start = k
            local body = {}
            while k <= N and lines[k] ~= "" and not lines[k]:match("^```") and not lines[k]:match("^%- ") do
                check_plain(lines[k], k)
                body[#body + 1] = lines[k]
                k = k + 1
            end
            local text = table.concat(body, "\n")
            if current_section == "SEE ALSO" then
                B.see_also(see_also(text:gsub("\n", " "), start))
            else
                B.para(text, start)
            end
        end
    end
    return B.finish()
end

-- The help text as a C header for the CLI.
local function help_header(path, display)
    local B = text_backend(path)
    local text = convert(path, display, "1", B)
    local function cstr(l)
        return '"' .. l:gsub('\\', '\\\\'):gsub('"', '\\"') .. '"'
    end
    local function list(name, lines)
        local o = { "static const char* const " .. name .. "[] = {" }
        for _, l in ipairs(lines) do o[#o + 1] = "    " .. cstr(l) .. "," end
        o[#o + 1] = "    0"
        o[#o + 1] = "};"
        return table.concat(o, "\n")
    end
    return "/* Generated by tools/gen_man.lua from " .. display .. "; do not edit.\n"
        .. " * The CLI's help text: the manual page as plain text. */\n\n"
        .. "static const char help_desc[] = " .. cstr(B.desc) .. ";\n\n"
        .. list("help_synopsis", B.synopsis) .. "\n\n"
        .. list("help_text", text) .. "\n"
end

-- ---------------------------------------------------------------------------

local function root_dir()
    local script = arg and arg[0] or "tools/gen_man.lua"
    local dir = script:match("^(.*)/[^/]*$") or "."
    return dir .. "/.."
end

if arg[1] == "-all" and not arg[4] then
    local root = root_dir()
    local outdir = arg[2] or (root .. "/man")
    for _, s in ipairs(SOURCES) do
        local src = root .. "/doc/" .. s[1]
        write(outdir .. "/" .. s[2], convert(src, "doc/" .. s[1], s[2]:match("%.(%w+)$"),
                                             roff_backend(src)))
    end
    write(arg[3] or (root .. "/src/exiflite_cli_help.h"),
          help_header(root .. "/doc/cli.md", "doc/cli.md"))
elseif arg[1] and arg[2] and not arg[3] then
    local base = arg[1]:match("([^/]*)$")
    write(arg[2], convert(arg[1], "doc/" .. base, arg[2]:match("%.(%w+)$"), roff_backend(arg[1])))
else
    io.stderr:write("usage: lua tools/gen_man.lua IN.md OUT.N\n"
                 .. "       lua tools/gen_man.lua -all [OUTDIR [HELP]]\n")
    os.exit(2)
end
