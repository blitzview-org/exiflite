#!/bin/sh
# tools/package.sh PLATFORM [OUTDIR] - the download zip of one platform
# (linux | macos | windows), built with CMake on that platform itself (the CI's package job runs it on the
# runner of each OS; on Windows from Git Bash, with MSVC). One part of the
# Windows zip is built on Linux first (mingw, below).
#
# Output in OUTDIR (default build/package/):
#   exiflite-PLATFORM-IDENTITY.zip, holding one folder of the same name
#   (without .zip); IDENTITY is the build's `git describe --tags --always
#   --long --dirty --match 'v*'`, the version `exiflite -ver -v` prints.
#   The folder:
#     LICENSE, README.md, README-PLATFORM.txt
#     bin/exiflite                    the command-line tool (exiflite.exe)
#     include/exiflite.h
#     share/man/man1/exiflite.1, share/man/man3/exiflite.3
#                                     the man pages (Linux and macOS)
#     lib/cmake/exiflite/, lib/pkgconfig/exiflite.pc
#                                     the static library, for CMake's
#                                     find_package and for pkg-config
#     linux:   lib/libexiflite.a, lib/libexiflite.so.X.Y.Z with its
#              soname link and libexiflite.so
#     macos:   lib/libexiflite.a, lib/libexiflite.X.Y.Z.dylib with its
#              install-name link and libexiflite.dylib (universal: arm64
#              and x86_64, macOS 11 or newer)
#     windows: lib/exiflite.lib (static), bin/exiflite.dll and its import
#              library lib/exiflite_dll.lib -- all MSVC; lib/cmake/exiflite/
#              describes lib/exiflite.lib. And lib/libexiflite.a, the
#              static library for MinGW-w64 (GCC, x86_64, msvcrt), which
#              the MSVC files do not serve reliably; exiflite.pc fits it
#              too, since MinGW's -lexiflite finds libexiflite.a first.
#   The tool is linked statically on Linux (no shared library needed, any
#   x86-64 Linux) and against the static C runtime on Windows (no Visual
#   C++ redistributable needed); the DLL is built against the static C
#   runtime as well.
#
#   zlib (hdrp.c): the tool and the Windows DLL carry it (linked
#   statically); the shared libraries of Linux and macOS use the system's.
#   A program linking a static library links zlib too: find_package
#   (lib/cmake/exiflite) and exiflite.pc say so. The Windows zip brings it
#   along -- lib/zlib.lib (MSVC, /MD), lib/libz.a (MinGW-w64),
#   include/zlib.h and zconf.h -- from vcpkg
#   (ZLIB_MD and ZLIB_MT: the installed x64-windows-static-md and
#   x64-windows-static trees, by default under VCPKG_INSTALLATION_ROOT)
#   and from package.sh mingw (MINGW_ZLIB, next to MINGW_LIB).
#
#   mingw (on Linux): no zip, OUTDIR/libexiflite.a -- the MinGW-w64 static
#   library of the Windows zip -- and OUTDIR/libz.a, the zlib it was built
#   with, cross-built with the distribution's mingw-w64
#   (x86_64-w64-mingw32-gcc and zlib; Debian/Ubuntu gcc-mingw-w64-x86-64
#   and libz-mingw-w64-dev; MINGW_ZLIB_ROOT, default
#   /usr/x86_64-w64-mingw32)
#   and tested under Wine (WINE, default wine): test/test_api.c
#   as the library's own test, and again built the way a user of the zip
#   builds it (-DEXIFLITE_STATIC, -lexiflite). `package.sh windows` takes
#   that file from MINGW_LIB and requires it.
#
# Before packing, test/package/ builds test/test_api.c against the staged
# folder twice -- through find_package with the static library, and with
# the shared one -- and runs both, so the zip is known to link and work.

set -eu

PLATFORM="${1:?usage: tools/package.sh linux|macos|windows|mingw [OUTDIR]}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
if [ "$PLATFORM" = windows ]; then
    MINGW_LIB="${MINGW_LIB:?package.sh windows: MINGW_LIB, the libexiflite.a of 'package.sh mingw'}"
    MINGW_LIB="$(cd "$(dirname "$MINGW_LIB")" && pwd)/$(basename "$MINGW_LIB")"
    MINGW_ZLIB="${MINGW_ZLIB:-$(dirname "$MINGW_LIB")/libz.a}"
    vcpkg_root="$(cygpath -m "${VCPKG_INSTALLATION_ROOT:-C:/vcpkg}" 2>/dev/null || echo "${VCPKG_INSTALLATION_ROOT:-C:/vcpkg}")"
    ZLIB_MD="${ZLIB_MD:-$vcpkg_root/installed/x64-windows-static-md}"
    ZLIB_MT="${ZLIB_MT:-$vcpkg_root/installed/x64-windows-static}"
fi
OUTDIR="${2:-$ROOT/build/package}"
mkdir -p "$OUTDIR"
OUTDIR="$(cd "$OUTDIR" && pwd)"
# Git Bash: paths as D:/a/..., which both the shell and the native CMake
# take as they are
if command -v cygpath >/dev/null 2>&1; then
    ROOT=$(cygpath -m "$ROOT")
    OUTDIR=$(cygpath -m "$OUTDIR")
fi
cd "$ROOT"

identity=$(git describe --tags --always --long --dirty --match 'v*' 2>/dev/null || echo Unknown)
folder="exiflite-$PLATFORM-$identity"
work="$ROOT/build/package-$PLATFORM"
stage="$work/stage/$folder"
rm -rf "$work" "$OUTDIR/exiflite-$PLATFORM-"*.zip
mkdir -p "$stage"

# zip FOLDER from the stage directory into OUTDIR; CMake's archiver, since
# Git Bash on Windows has no zip
pack() {
    find "$stage" -type d -exec chmod 755 {} +
    find "$stage" -type f -exec chmod 644 {} +
    for f in "$stage"/bin/* "$stage"/lib/*.so* "$stage"/lib/*.dylib; do
        if [ -f "$f" ] && [ ! -L "$f" ]; then chmod 755 "$f"; fi
    done
    (cd "$work/stage" && cmake -E tar cf "$OUTDIR/$folder.zip" --format=zip "$folder")
    echo "== $OUTDIR/$folder.zip"
}

# Common CMake arguments; the lib directory fixed to lib/ (GNUInstallDirs
# would pick lib64/ on some systems).
set -- -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_LIBDIR=lib -DEXIFLITE_BUILD_TESTS=OFF -DEXIFLITE_BUILD_EXAMPLES=OFF
case "$PLATFORM" in
    linux)
        static_cli=ON
        static_extra="-DCMAKE_EXE_LINKER_FLAGS=-static -DZLIB_USE_STATIC_LIBS=ON"
        shared_lib='libexiflite.so*' ;;
    macos)
        static_cli=ON
        static_extra=""
        set -- "$@" "-DCMAKE_OSX_ARCHITECTURES=arm64;x86_64" -DCMAKE_OSX_DEPLOYMENT_TARGET=11.0
        shared_lib='libexiflite*.dylib' ;;
    windows)
        static_cli=OFF      # built against the static C runtime below
        static_extra="-DZLIB_ROOT=$ZLIB_MD"
        set -- "$@" -A x64
        shared_lib="" ;;
    mingw)
        triple=x86_64-w64-mingw32
        wine="${WINE:-wine}"
        zroot="${MINGW_ZLIB_ROOT:-/usr/$triple}"
        # quiet, and no prompt for Wine's Mono or Gecko in a new prefix
        export WINEDEBUG=-all WINEDLLOVERRIDES="mscoree,mshtml="
        set -- -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_LIBDIR=lib \
            -DCMAKE_SYSTEM_NAME=Windows -DCMAKE_SYSTEM_PROCESSOR=x86_64 \
            -DCMAKE_C_COMPILER=$triple-gcc -DCMAKE_CROSSCOMPILING_EMULATOR="$wine" \
            -DEXIFLITE_BUILD_CLI=OFF -DEXIFLITE_BUILD_EXAMPLES=OFF -DEXIFLITE_BUILD_TESTS=ON \
            -DZLIB_INCLUDE_DIR="$zroot/include" -DZLIB_LIBRARY="$zroot/lib/libz.a" ;;
    *)
        echo "package.sh: unknown platform '$PLATFORM'" >&2
        exit 1 ;;
esac

build() {   # build DIR CMAKE-ARGS...
    dir="$1"; shift
    cmake -S . -B "$dir" "$@"
    cmake --build "$dir" --config Release
}

# mingw: the static library, its tests under Wine, and the archive alone
# into OUTDIR
if [ "$PLATFORM" = mingw ]; then
    build "$work/static" "$@"
    ctest --test-dir "$work/static" --output-on-failure
    cmake --install "$work/static" --prefix "$work/install"
    # as a user of the Windows zip builds against it (the flags of
    # exiflite.pc), with only the header and the archive
    $triple-gcc -O2 -DEXIFLITE_STATIC -I"$work/install/include" test/test_api.c \
        -L"$work/install/lib" -lexiflite "$zroot/lib/libz.a" -o "$work/consumer.exe"
    "$wine" "$work/consumer.exe"
    echo "== libexiflite.a (MinGW-w64), DLLs a program linking it imports:"
    $triple-objdump -p "$work/consumer.exe" | grep 'DLL Name'
    cp "$work/install/lib/libexiflite.a" "$OUTDIR/libexiflite.a"
    cp "$zroot/lib/libz.a" "$OUTDIR/libz.a"
    echo "== $OUTDIR/libexiflite.a, $OUTDIR/libz.a"
    exit 0
fi

# 1. the static library with header, CMake and pkg-config files (and on
#    Linux and macOS the tool), installed into the stage
# shellcheck disable=SC2086
build "$work/static" "$@" -DEXIFLITE_BUILD_CLI=$static_cli $static_extra
cmake --install "$work/static" --config Release --strip --prefix "$stage"

# no man pages on Windows
if [ "$PLATFORM" = windows ]; then rm -rf "$stage/share"; fi

# exiflite.pc carries the configure-time prefix; the zip's is wherever it
# is unpacked, relative to the .pc file
sed 's|^prefix=.*|prefix=${pcfiledir}/../..|' "$stage/lib/pkgconfig/exiflite.pc" > "$work/exiflite.pc"
mv "$work/exiflite.pc" "$stage/lib/pkgconfig/exiflite.pc"

# 2. the shared library, installed apart; only its library files go into
#    the stage, the versioned file with its links (the CMake and pkg-config
#    files stay the static library's)
if [ "$PLATFORM" = windows ]; then
    build "$work/shared" "$@" -DBUILD_SHARED_LIBS=ON -DEXIFLITE_BUILD_CLI=OFF \
        -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded -DZLIB_ROOT="$ZLIB_MT"
else
    build "$work/shared" "$@" -DBUILD_SHARED_LIBS=ON -DEXIFLITE_BUILD_CLI=OFF
fi
cmake --install "$work/shared" --config Release --strip --prefix "$work/shared-install"
if [ "$PLATFORM" = windows ]; then
    mkdir -p "$stage/bin"
    cp "$work/shared-install/bin/exiflite.dll" "$stage/bin/"
    cp "$work/shared-install/lib/exiflite.lib" "$stage/lib/exiflite_dll.lib"
    cp "$MINGW_LIB" "$stage/lib/libexiflite.a"
    # zlib for programs linking a static library
    # the file the static build linked (its name varies: zlib.lib, zs.lib,
    # libzs.lib ...), as zlib.lib, the name FindZLIB takes by default
    zlib_lib=$(sed -n 's/^ZLIB_LIBRARY_RELEASE:[A-Z]*=//p' "$work/static/CMakeCache.txt")
    [ -f "$zlib_lib" ] || { echo "package.sh: zlib of the static build not found: '$zlib_lib'" >&2; exit 1; }
    cp "$zlib_lib" "$stage/lib/zlib.lib"
    cp "$MINGW_ZLIB" "$stage/lib/libz.a"
    cp "$ZLIB_MD/include/zlib.h" "$ZLIB_MD/include/zconf.h" "$stage/include/"
else
    # shellcheck disable=SC2086
    cp -P "$work/shared-install/lib/"$shared_lib "$stage/lib/"
fi

# 3. Windows: the tool against the static C runtime
if [ "$PLATFORM" = windows ]; then
    build "$work/cli" "$@" -DEXIFLITE_INSTALL=OFF -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded \
        -DZLIB_ROOT="$ZLIB_MT"
    cp "$work/cli/Release/exiflite.exe" "$stage/bin/"
fi

cp LICENSE LICENSE-THIRD-PARTY README.md "$stage/"
case "$PLATFORM" in
    linux) cat > "$stage/README-linux.txt" <<'EOF'
exiflite for Linux (x86-64)

bin/exiflite        the command-line tool, statically linked: it runs on
                    any x86-64 Linux, no library needed
lib/libexiflite.a   the static library; lib/cmake/exiflite/ (find_package)
                    and lib/pkgconfig/exiflite.pc describe this one
                    (link zlib too: -lexiflite -lz; find_package and
                    pkg-config --static add it)
lib/libexiflite.so  the shared library (a link to libexiflite.so.X.Y.Z,
                    as is the soname link libexiflite.so.0.Y -- from
                    version 1 on libexiflite.so.X); a plain -lexiflite
                    picks it over the static one when both are on the
                    search path
include/exiflite.h  the header
share/man/          the man pages exiflite(1) and exiflite(3), for
                    instance: man -l share/man/man1/exiflite.1

See README.md for the C API and the command line.
EOF
        ;;
    macos) cat > "$stage/README-macos.txt" <<'EOF'
exiflite for macOS (11 or newer, universal: arm64 and x86_64)

bin/exiflite           the command-line tool
lib/libexiflite.a      the static library; lib/cmake/exiflite/ (find_package)
                       and lib/pkgconfig/exiflite.pc describe this one
                       (link zlib too: -lexiflite -lz, the system's;
                       find_package and pkg-config --static add it)
lib/libexiflite.dylib  the shared library (a link to
                       libexiflite.X.Y.Z.dylib), install name
                       @rpath/libexiflite.0.Y.dylib (from version 1 on
                       @rpath/libexiflite.X.dylib); a plain -lexiflite picks
                       it over the static one when both are on the search
                       path
include/exiflite.h     the header
share/man/             the man pages exiflite(1) and exiflite(3), for
                       instance: man share/man/man1/exiflite.1

The files are not notarized: a downloaded bin/exiflite may need
`xattr -d com.apple.quarantine bin/exiflite` before macOS runs it.

See README.md for the C API and the command line.
EOF
        ;;
    windows) cat > "$stage/README-windows.txt" <<'EOF'
exiflite for Windows (x64: MSVC, and a static library for MinGW-w64)

bin\exiflite.exe        the command-line tool (static C runtime, no
                        redistributable needed)
lib\exiflite.lib        the static library for MSVC (/MD); define
                        EXIFLITE_STATIC when compiling against it and
                        link lib\zlib.lib too.
                        lib\cmake\exiflite\ (find_package) and
                        lib\pkgconfig\exiflite.pc describe this one and
                        do both for you.
bin\exiflite.dll        the shared library (static C runtime) with its
lib\exiflite_dll.lib    import library for MSVC; do not define
                        EXIFLITE_STATIC
lib\libexiflite.a       the static library for MinGW-w64 (GCC, x86_64,
                        msvcrt; it needs nothing but KERNEL32 and msvcrt):
                        compile with -DEXIFLITE_STATIC and link with
                        -Llib -lexiflite -lz, which picks these files
                        before exiflite.lib and zlib.lib -- the flags
                        pkg-config --static gives with lib\pkgconfig.
                        lib\cmake\exiflite\ is for MSVC only.
lib\zlib.lib, lib\libz.a
include\zlib.h, zconf.h zlib (zlib.net), which the static libraries need
                        (MSVC /MD, MinGW-w64)
include\exiflite.h      the header

See README.md for the C API and the command line.
EOF
        ;;
esac

# 4. the staged folder in use: test/test_api.c against both libraries
if [ "$PLATFORM" = windows ]; then consumer_arch="-A x64"; else consumer_arch=""; fi
# shellcheck disable=SC2086
cmake -S test/package -B "$work/consumer" -DEXIFLITE_PACKAGE_DIR="$stage" $consumer_arch
cmake --build "$work/consumer" --config Release
ctest --test-dir "$work/consumer" -C Release --output-on-failure

echo "== $folder"
"$stage/bin/exiflite" -ver -v
case "$PLATFORM" in
    linux)
        file -L "$stage/bin/exiflite" "$stage/lib/libexiflite.so"
        objdump -p "$stage/lib/libexiflite.so" | grep SONAME
        ldd "$stage/bin/exiflite" || true
        ldd "$stage/lib/libexiflite.so"
        echo "glibc symbol versions of libexiflite.so:"
        objdump -T "$stage/lib/libexiflite.so" | grep -o 'GLIBC_[0-9.]*' | sort -uV ;;
    macos)
        file -L "$stage/bin/exiflite" "$stage/lib/libexiflite.dylib"
        lipo -info "$stage/bin/exiflite" "$stage/lib/libexiflite.a" "$stage/lib/libexiflite.dylib"
        otool -L "$stage/bin/exiflite" "$stage/lib/libexiflite.dylib" ;;
esac

pack
