# Convenience wrapper around CMake and the Lua tools -- not a replacement
# for CMake. Plain `make` lists the targets.

.DEFAULT_GOAL := help
MAKEFLAGS += --no-print-directory

CMAKE ?= cmake
CTEST ?= ctest
LUA   ?= $(shell command -v lua5.5 || command -v lua5.4 || command -v lua)

DEBUG_DIR   := build/debug
RELEASE_DIR := build/release
SAN_DIR     := build/sanitize
AMALG_DIR   := build/amalgamation
DIST_DIR    := dist

VERSION = $(shell git describe --tags --always --long --dirty --match 'v*' 2>/dev/null || echo Unknown)

.PHONY: help build release test test-release sanitize amalgamation test-amalgamation \
        test-strict test-locales check test-cli-gen test-cli-perl test-cli \
        corpus-fetch test-corpus-gen test-corpus-perl test-corpus bench man check-man \
        install uninstall clean

help: ## List the targets
	@grep -hE '^[a-zA-Z_-]+:.*?## ' $(MAKEFILE_LIST) | awk 'BEGIN {FS = ":.*?## "} {printf "  \033[36m%-18s\033[0m %s\n", $$1, $$2}'

build: ## Debug build in build/debug
	$(CMAKE) -S . -B $(DEBUG_DIR) -DCMAKE_BUILD_TYPE=Debug
	$(CMAKE) --build $(DEBUG_DIR)

release: ## Release build in build/release
	$(CMAKE) -S . -B $(RELEASE_DIR) -DCMAKE_BUILD_TYPE=Release
	$(CMAKE) --build $(RELEASE_DIR)

test: build ## Unit tests on the debug build
	$(CTEST) --test-dir $(DEBUG_DIR) --output-on-failure

test-release: release ## Unit tests on the release build
	$(CTEST) --test-dir $(RELEASE_DIR) --output-on-failure

sanitize: ## Unit tests with AddressSanitizer and UBSan
	$(CMAKE) -S . -B $(SAN_DIR) -DCMAKE_BUILD_TYPE=Debug -DEXIFLITE_SANITIZE=ON
	$(CMAKE) --build $(SAN_DIR)
	$(CTEST) --test-dir $(SAN_DIR) --output-on-failure

amalgamation: ## dist/exiflite.c + dist/exiflite.h (needs Lua)
	@mkdir -p $(DIST_DIR)
	$(LUA) tools/amalgamate.lua $(DIST_DIR) "$(VERSION)"

test-amalgamation: amalgamation ## Unit tests on the library built from dist/
	$(CMAKE) -S . -B $(AMALG_DIR) -DCMAKE_BUILD_TYPE=Debug -DEXIFLITE_AMALGAMATION=ON
	$(CMAKE) --build $(AMALG_DIR)
	$(CTEST) --test-dir $(AMALG_DIR) --output-on-failure

test-strict: ## Strict ISO C99 build, warnings as errors
	$(CMAKE) -S . -B build/strict -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_STANDARD=99 \
	    -DCMAKE_C_EXTENSIONS=OFF -DCMAKE_C_FLAGS="-Wall -Wextra -pedantic -Werror"
	$(CMAKE) --build build/strict
	$(CTEST) --test-dir build/strict --output-on-failure

test-locales: build ## Unit tests under the C and a German locale
	LC_ALL=C $(CTEST) --test-dir $(DEBUG_DIR) --output-on-failure
	LC_ALL=de_DE.UTF-8 $(CTEST) --test-dir $(DEBUG_DIR) --output-on-failure

check: test sanitize test-amalgamation test-strict test-locales check-man ## Everything above

# Man pages: man/exiflite.1 and man/exiflite.3 are generated from doc/cli.md
# and doc/api.md by tools/gen_man.lua and committed, so building and
# installing need no Lua; so is the CLI's help text, src/exiflite_cli_help.h
# (doc/cli.md as plain text). check-man fails when they are out of date.
man: ## Regenerate man/ and src/exiflite_cli_help.h from doc/ (needs Lua)
	$(LUA) tools/gen_man.lua -all man src/exiflite_cli_help.h

check-man: ## Fail when man/ or the help text is not what doc/ generates (needs Lua)
	@tmp=$$(mktemp -d) && trap 'rm -rf "$$tmp"' EXIT && mkdir "$$tmp/man" && \
	$(LUA) tools/gen_man.lua -all "$$tmp/man" "$$tmp/help.h" || exit 1; \
	diff -ru man "$$tmp/man" && diff -u src/exiflite_cli_help.h "$$tmp/help.h" \
	    || { echo "man/ or src/exiflite_cli_help.h is out of date: run make man" >&2; exit 1; }; \
	echo "man/ and the help text are up to date"

# Installation of the release build: PREFIX (default /usr/local), DESTDIR
# for staged installs. PREFIX goes into the configuration as well, since
# exiflite.pc carries it. uninstall removes what the last install recorded
# in build/release/install_manifest.txt, and then the directories of its
# own (named exiflite, as lib/cmake/exiflite) when they are empty.
PREFIX ?= /usr/local
DESTDIR ?=

install: ## Install the release build (PREFIX=/usr/local, DESTDIR=)
	$(CMAKE) -S . -B $(RELEASE_DIR) -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$(PREFIX)"
	$(CMAKE) --build $(RELEASE_DIR)
	DESTDIR="$(DESTDIR)" $(CMAKE) --install $(RELEASE_DIR) --prefix "$(PREFIX)"

uninstall: ## Remove the files of the last install (same DESTDIR)
	@test -f $(RELEASE_DIR)/install_manifest.txt || { echo "no $(RELEASE_DIR)/install_manifest.txt: nothing installed" >&2; exit 1; }
	@while IFS= read -r f || [ -n "$$f" ]; do \
	    case "$$f" in "$(DESTDIR)"/*) ;; *) f="$(DESTDIR)$$f" ;; esac; \
	    if [ -f "$$f" ] || [ -L "$$f" ]; then echo "rm $$f"; rm -f "$$f"; fi; \
	done < $(RELEASE_DIR)/install_manifest.txt
	@sed -n 's|/[^/]*$$||p' $(RELEASE_DIR)/install_manifest.txt | sort -u | while IFS= read -r d; do \
	    case "$$d" in "$(DESTDIR)"/*) ;; *) d="$(DESTDIR)$$d" ;; esac; \
	    case "$$d" in */exiflite) rmdir "$$d" 2>/dev/null && echo "rmdir $$d" || true ;; esac; \
	done

# CLI golden tests (src/test-cli/, doc/cli-tests.md): the CLI against the
# vendored Perl exiftool, byte for byte. They need Perl, Lua with luv
# (luarocks install luv) and the vendor/exiftool submodule, so `check` does
# not run them. The harness sets TZ, LC_ALL and the Perl hash seed for every
# case itself; each target is nothing but the environment below plus
# `$(LUA) src/test-cli/main.lua`, which is how CI runs it without make.
# TEST_CLI_EXPECT_IDENTICAL=1 turns the test-cli report into a gate (CI does
# that); the Perl self-check always sets it.
TEST_CLI_PERL     ?= perl
TEST_CLI_JOBS     ?= auto
TEST_CLI_EXIFLITE ?= $(CURDIR)/$(RELEASE_DIR)/exiflite
TEST_CLI_ENV = env TEST_CLI_PERL="$(TEST_CLI_PERL)" TEST_CLI_JOBS="$(TEST_CLI_JOBS)" \
    TEST_CLI_EXIFLITE="$(TEST_CLI_EXIFLITE)"
TEST_CLI_RUN = $(TEST_CLI_ENV) $(LUA) src/test-cli/main.lua

test-cli-gen: ## Rebuild the golden reference test-cli-ref/ (Perl, Lua + luv)
	TEST_CLI_REGEN=1 $(TEST_CLI_RUN)

test-cli-perl: ## Golden self-check: Perl exiftool against the reference
	TEST_CLI_TOOL=exiftool-perl TEST_CLI_EXPECT_IDENTICAL=1 $(TEST_CLI_RUN)

test-cli: release ## Golden test: exiflite against the reference
	TEST_CLI_TOOL=exiflite TEST_CLI_EXPECT_IDENTICAL=$(TEST_CLI_EXPECT_IDENTICAL) $(TEST_CLI_RUN)

# Corpus run (src/test-cli/corpus.lua, doc/cli-tests.md "Corpus run"): the
# same mechanics over every JPEG file of an external corpus, by default Phil
# Harvey's sample images, fetched by tools/fetch_corpus.sh into
# vendor/exiftool-samples/ (gitignored, never committed). A missing corpus is
# fetched first. Trees: test-corpus-ref/, test-corpus-out/ (gitignored).
# Further variables: TEST_CORPUS_MAKES='Canon Nikon', TEST_CORPUS_TIMEOUT=s.
CORPUS ?= vendor/exiftool-samples
TEST_CORPUS_RUN = $(TEST_CLI_ENV) TEST_CORPUS_DIR="$(CORPUS)" $(LUA) src/test-cli/corpus.lua
# (a named corpus -- TEST_CORPUS_NAME, a collection of one's own -- is never fetched into)
CORPUS_PRESENT = test -n "$$TEST_CORPUS_NAME" || test -d "$(CORPUS)/archives" || $(MAKE) corpus-fetch CORPUS="$(CORPUS)"

corpus-fetch: ## Fetch/refresh the sample image corpus (CORPUS=dir)
	sh tools/fetch_corpus.sh "$(CORPUS)"

test-corpus-gen: ## Rebuild the corpus reference test-corpus-ref/ (Perl)
	@$(CORPUS_PRESENT)
	TEST_CLI_REGEN=1 $(TEST_CORPUS_RUN)

test-corpus-perl: ## Corpus self-check: Perl exiftool against the reference
	@$(CORPUS_PRESENT)
	TEST_CLI_TOOL=exiftool-perl TEST_CLI_EXPECT_IDENTICAL=1 $(TEST_CORPUS_RUN)

test-corpus: release ## Corpus run: exiflite against the reference
	@$(CORPUS_PRESENT)
	TEST_CLI_TOOL=exiflite TEST_CLI_EXPECT_IDENTICAL=$(TEST_CLI_EXPECT_IDENTICAL) $(TEST_CORPUS_RUN)

# Performance comparison (tools/bench_cli.sh, doc/benchmark.md): the
# release build of exiflite against the vendored Perl exiftool and, when
# BENCH_LEXIFTOOL names a lexiftool command line, lexiftool, all on the same
# command line, and, when BENCH_EXIV2 names an exiv2 command line, Exiv2 on
# the corresponding keys; BENCH_RUNS timed runs per case and tool. Then the
# libraries in process (tools/bench_api.sh): Image::ExifTool, exiflite (the
# release build, installed to build/bench-api/exiflite), lexiftool when
# BENCH_LEXIFTOOL_CAPI names the folder of its C API package, libexiv2 when
# BENCH_EXIV2_API is 1 (pkg-config exiv2); BENCH_API_SECONDS per case and
# library. Results in build/bench/. Needs hyperfine, jq, Lua, a C and a C++
# compiler and the vendor/exiftool submodule; not part of `check`.
BENCH_LEXIFTOOL ?=
BENCH_EXIV2 ?=
BENCH_RUNS ?= 20
BENCH_PERL ?= perl -Ivendor/exiftool/lib vendor/exiftool/exiftool
BENCH_LEXIFTOOL_CAPI ?=
BENCH_EXIV2_API ?=
BENCH_API_SECONDS ?= 3

bench: release ## Performance comparison in build/bench (BENCH_LEXIFTOOL=..., BENCH_EXIV2=..., BENCH_LEXIFTOOL_CAPI=..., BENCH_EXIV2_API=1, BENCH_RUNS=n)
	BENCH_LUA="$(LUA)" BENCH_EXIV2='$(BENCH_EXIV2)' tools/bench_cli.sh build/bench '$(BENCH_PERL)' $(RELEASE_DIR)/exiflite '$(BENCH_LEXIFTOOL)' $(BENCH_RUNS)
	rm -rf build/bench-api && cmake --install $(RELEASE_DIR) --prefix build/bench-api/exiflite >/dev/null
	BENCH_LUA="$(LUA)" BENCH_EXIV2_API='$(BENCH_EXIV2_API)' BENCH_API_SECONDS='$(BENCH_API_SECONDS)' \
	    tools/bench_api.sh build/bench vendor/exiftool/lib build/bench-api/exiflite '$(BENCH_LEXIFTOOL_CAPI)'

clean: ## Remove build/ and dist/
	rm -rf build $(DIST_DIR)
