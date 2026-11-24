#!/bin/bash
# The Windows builder's build tools (tools.lock's windows-x64 entries), made from pinned upstream releases on Linux and
# packed as tools.lock archives into build-windows/deps/tools/ (or $WINDOWS_DEPS/tools): a maintainer's step when one
# changes (docs/dev/reference/releases.md, "Bumping a tool"), and the release's tools-make for the ones its store lacks
# (ONLY="llvm-mingw sdl"). Run after scripts/linux/deps.sh (its pinned zstd packs the archives, its fetch downloads):
#
#   scripts/windows/deps.sh
#
# What it makes (add.sh there holds the `longshot-builder dev tools add` lines that write their tools.lock lines):
#   llvm-mingw/   llvm-mingw's Windows release (UCRT, x86-64 host), trimmed to what a build of the game for x86-64 uses
#                 (trim_llvm_mingw below; tools/llvm-mingw in the builder, build-compile's toolchain.rs)
#   cpm/          the CPM cache longshot-builder reads (build-compile's packages.rs): the Linux cpm's Vulkan, SPIR-V and VMA
#                 headers (the same for both systems, from tools.lock's linux-x64 cpm), dav1d (scripts/windows/dav1d.sh)
#                 and FFmpeg's libavcodec, libswscale, libswresample and libavutil, static and LGPL, VP8 and VP9 (AV1 is
#                 dav1d's, host/dav1d_av1.c), cross-built here with llvm-mingw's Linux build for the GNU ABI the game
#                 links with: lib*.a, no MSVC runtime asked for
#   sdl/          SDL3.dll and SDL2.dll (sdl2-compat), libsdl's own win32-x64 releases at the versions
#                 third_party/sdl2/VERSION.txt names: put beside the game for its controllers
#
# The same pins, llvm-mingw, and scripts/linux/deps.sh's pinned nasm and zstd give the same archives (`longshot-builder dev tools make` is deterministic, dav1d.sh's and
# FFmpeg's objects carry no time stamps). Needs meson, ninja, nasm, make and the network.
set -euo pipefail
cd "$(dirname "$0")/../.."
LINUX_DEPS=${LINUX_DEPS:-${DEPS:-$PWD/build-linux/deps}}
DEPS=${WINDOWS_DEPS:-$PWD/build-windows/deps}
DL=$DEPS/downloads
mkdir -p "$DEPS" "$DL"
# (fetch and its curl: scripts/linux/deps.sh's, one copy of each)
eval "$(sed -n '/^CURL=(/p' scripts/linux/deps.sh)"
eval "$(sed -n '/^fetch_github_api() {/,/^}$/p; /^fetch() {/,/^}$/p' scripts/linux/deps.sh)"
declare -F fetch >/dev/null || { echo "windows/deps.sh: no fetch in scripts/linux/deps.sh"; exit 1; }
wanted() { [ -z "${ONLY:-}" ] || [[ " $ONLY " == *" $1 "* ]]; }
export ZSTD=${ZSTD:-$LINUX_DEPS/zstd/zstd}
[ -x "$ZSTD" ] && [ -x "$LINUX_DEPS/bin/nasm" ] ||
    { echo "windows/deps.sh: run scripts/linux/deps.sh first (its pinned zstd packs the archives, its nasm assembles)"; exit 1; }
export PATH=$LINUX_DEPS/bin:$PATH
# (longshot-builder, whose `dev tools make` packs each archive and `dev tools install` takes a tool: LONGSHOT_BUILD's
# program, else the checkout's own through cargo (mise.toml pins Rust))
builder() {
    if [ -n "${LONGSHOT_BUILD:-}" ]; then "$LONGSHOT_BUILD" "$@"
    else cargo run --release --locked -q -p longshot-builder -- "$@"; fi
}

LLVM_MINGW_VER=20261104
LLVM_MINGW_SHA256=552191b5754c49a5a20723276a6fc56541ea1922c4c50b7b669022333fc1b40f
LLVM_MINGW_TRIM=1
# (llvm-mingw's Linux build of the same release: FFmpeg and dav1d are cross-built with it)
LLVM_MINGW_LINUX_SHA256=919380403de87dca3c581c2053230cd298af5e891286628ba0613b7fed370926
SDL3_VER=3.4.20
SDL3_SHA256=368bed8b24e44ad9ea372990814f2343fcfb9e468abb7f8f4a3bc146c7304752
SDL2_COMPAT_VER=2.32.74
SDL2_COMPAT_SHA256=94a0184bc2d0670151a023656fb58e8f722fc001bda3a6a424234c88c5501cc0

# trim_llvm_mingw <llvm-mingw release folder> <out>: what a build of the game for x86-64 uses of it, nothing else:
#   bin/: clang.exe, clang++.exe (llvm-mingw's small drivers, which run clang-<n>.exe), clang-<n>.exe, ld.lld.exe, the
#     DLLs they load (libLLVM-<n>.dll, libclang-cpp.dll, libc++.dll, libunwind.dll: their import tables), and the x86-64
#     targets' .cfg files (-rtlib=compiler-rt, -stdlib=libc++, -fuse-ld=lld: mingw32-common.cfg);
#   include/ (the MinGW-w64 and libc++ headers, every target's), less its .idl files (widl's input, never compiled);
#   x86_64-w64-mingw32/lib (the import libraries, the C runtime, libc++, libunwind: linked in statically);
#   lib/clang/<n>/include (clang's own headers); lib/clang/<n>/lib/windows/: the x86-64 builtins and profile runtimes;
#   LICENSE.TXT. Not: the aarch64, armv7 and i686 targets, the Linux runtimes and sanitizers, lldb, Python, clangd,
#   clang-tidy, clang-format, the binutils-like tools, busybox, share/.
trim_llvm_mingw() {
    local x=$1 out=$2 major
    major=$(basename "$(ls -d "$x"/lib/clang/*/)")
    rm -rf "$out" && mkdir -p "$out/bin" "$out/x86_64-w64-mingw32" "$out/lib/clang/$major/lib/windows"
    for f in clang.exe clang++.exe "clang-$major.exe" ld.lld.exe "libLLVM-$major.dll" libclang-cpp.dll libc++.dll \
        libunwind.dll x86_64-w64-windows-gnu.cfg x86_64-pc-windows-gnu.cfg mingw32-common.cfg; do
        cp "$x/bin/$f" "$out/bin/$f"
    done
    cp -a "$x/include" "$out/include"
    find "$out/include" -name '*.idl' -delete
    cp -a "$x/x86_64-w64-mingw32/lib" "$out/x86_64-w64-mingw32/lib"
    cp -a "$x/lib/clang/$major/include" "$out/lib/clang/$major/include"
    for f in libclang_rt.builtins-x86_64.a libclang_rt.profile-x86_64.a; do
        cp "$x/lib/clang/$major/lib/windows/$f" "$out/lib/clang/$major/lib/windows/$f"
    done
    cp "$x/LICENSE.TXT" "$out/LICENSE.TXT"
    # (a link in an archive for Windows is no link there: none may be in it)
    [ -z "$(find "$out" -type l -print -quit)" ] || { echo "llvm-mingw: a link in the trimmed tree"; exit 1; }
}

OUT=$DEPS/tools
rm -rf "$OUT" && mkdir -p "$OUT"
echo "# scripts/windows/deps.sh: each archive's line into tools.lock (the release uploads what its store lacks)" > "$OUT/add.sh"
add() { echo "cargo run --release --locked -q -p longshot-builder -- dev tools add $1 $2 \"${OUT#"$PWD/"}/$1.tar.zst\" --system windows-x64 --no-upload" >> "$OUT/add.sh"; }

# ---- llvm-mingw ----
if wanted llvm-mingw; then
    fetch "https://github.com/mstorsjo/llvm-mingw/releases/download/$LLVM_MINGW_VER/llvm-mingw-$LLVM_MINGW_VER-ucrt-x86_64.zip" \
        llvm-mingw.zip "$LLVM_MINGW_SHA256"
    rm -rf "$DEPS/llvm-mingw-x" && mkdir -p "$DEPS/llvm-mingw-x"
    unzip -q "$DL/llvm-mingw.zip" -d "$DEPS/llvm-mingw-x"
    trim_llvm_mingw "$DEPS/llvm-mingw-x/llvm-mingw-$LLVM_MINGW_VER-ucrt-x86_64" "$DEPS/llvm-mingw"
    rm -rf "$DEPS/llvm-mingw-x"
    builder dev tools make "$DEPS/llvm-mingw" --out "$OUT/llvm-mingw.tar.zst"
    add llvm-mingw "$LLVM_MINGW_VER-x64-$LLVM_MINGW_TRIM"
fi

# ---- the CPM cache: the headers, dav1d, FFmpeg ----
if wanted cpm; then
    eval "$(grep -E '^(FFMPEG_VER|FFMPEG_SHA256|DAV1D_VER|FFMPEG_LGPL_SHA256|FFMPEG_LICENSE_SHA256)=' scripts/linux/deps.sh)"
    fetch "https://github.com/mstorsjo/llvm-mingw/releases/download/$LLVM_MINGW_VER/llvm-mingw-$LLVM_MINGW_VER-ucrt-ubuntu-22.04-x86_64.tar.xz" \
        llvm-mingw-linux.tar.xz "$LLVM_MINGW_LINUX_SHA256"
    MINGW=$DEPS/llvm-mingw-linux
    # (an earlier run's unpacked tree reused only when it is this pin's whole: the stamp, written last, names the archive
    # it came from)
    if [ "$(cat "$MINGW/.from-sha256" 2>/dev/null)" != "$LLVM_MINGW_LINUX_SHA256" ] || [ ! -x "$MINGW/bin/clang" ]; then
        rm -rf "$MINGW" && mkdir -p "$MINGW"
        tar -xJf "$DL/llvm-mingw-linux.tar.xz" -C "$MINGW" --strip-components=1
        echo "$LLVM_MINGW_LINUX_SHA256" > "$MINGW/.from-sha256"
    fi
    C=$DEPS/cpm
    rm -rf "$C" && mkdir -p "$C"
    # (the headers: the Linux cpm's, the same files: scripts/linux/deps.sh tools' when it made them, else tools.lock's)
    if [ -d "$LINUX_DEPS/tools-stage/cpm/vulkanheaders" ]; then
        cp -a "$LINUX_DEPS/tools-stage/cpm/." "$C/"
    else
        rm -rf "$DEPS/linux-cpm"
        builder dev tools install "$DEPS/linux-cpm" --system linux-x64 --only cpm --cache "$DEPS/tools-cache"
        cp -a "$DEPS/linux-cpm/tools/cpm/." "$C/"
    fi
    LONGSHOT_MINGW=$MINGW scripts/windows/dav1d.sh "$C"
    F=$C/ffmpeg/$FFMPEG_VER-windows-mingw
    fetch "https://ffmpeg.org/releases/ffmpeg-$FFMPEG_VER.tar.xz" ffmpeg.tar.xz "$FFMPEG_SHA256"
    rm -rf "$DEPS/src-ffmpeg" && mkdir -p "$DEPS/src-ffmpeg"
    tar -xJf "$DL/ffmpeg.tar.xz" -C "$DEPS/src-ffmpeg" --strip-components=1
    # (nasm through a wrapper with --reproducible: its COFF objects' time stamps, else each build's libraries differ)
    printf '#!/bin/sh\nexec "%s" --reproducible "$@"\n' "$(command -v nasm)" > "$DEPS/nasm"
    chmod +x "$DEPS/nasm"
    # (as scripts/linux/deps.sh's, for x86_64-w64-mingw32: the decoders the game uses and nothing that finds a library by
    # itself; w32threads named, as --disable-autodetect drops it, so VP9 decodes on several threads. No stripping: llvm-strip
    # -x, which FFmpeg runs on each nasm object, takes their global symbols from a win64 one, and the game's link misses
    # every x86 function of swscale)
    (cd "$DEPS/src-ffmpeg" && ./configure --prefix="$F" --target-os=mingw32 --arch=x86_64 --enable-cross-compile \
        --cc="$MINGW/bin/x86_64-w64-mingw32-clang" --cxx="$MINGW/bin/x86_64-w64-mingw32-clang++" --ar="$MINGW/bin/llvm-ar" \
        --ranlib="$MINGW/bin/llvm-ranlib" --nm="$MINGW/bin/llvm-nm" --disable-stripping \
        --extra-cflags=-mno-incremental-linker-compatible --x86asmexe="$DEPS/nasm" \
        --enable-static --disable-shared --disable-programs --disable-doc --disable-network --disable-autodetect \
        --disable-everything --disable-avformat --disable-avfilter --disable-avdevice \
        --enable-avcodec --enable-swscale --enable-swresample --enable-avutil --enable-w32threads \
        --enable-decoder=vp8,vp9 --enable-parser=vp8,vp9,av1 \
        && make -j"$(nproc)" && make install)
    rm -rf "$F/share" "$F/lib/pkgconfig" "$DEPS/src-ffmpeg"
    for l in avcodec swscale swresample avutil; do
        [ -f "$F/lib/lib$l.a" ] || { echo "windows/deps.sh: FFmpeg made no lib$l.a"; exit 1; }
    done
    # (FFmpeg's licenses at its tag, checked by their SHA-256 as every download: scripts/linux/deps.sh pins them)
    fetch "https://raw.githubusercontent.com/FFmpeg/FFmpeg/n$FFMPEG_VER/COPYING.LGPLv2.1" "ffmpeg-$FFMPEG_VER-COPYING.LGPLv2.1" \
        "$FFMPEG_LGPL_SHA256"
    fetch "https://raw.githubusercontent.com/FFmpeg/FFmpeg/n$FFMPEG_VER/LICENSE.md" "ffmpeg-$FFMPEG_VER-LICENSE.md" \
        "$FFMPEG_LICENSE_SHA256"
    cp "$DL/ffmpeg-$FFMPEG_VER-COPYING.LGPLv2.1" "$F/FFmpeg-COPYING.LGPLv2.1"
    cp "$DL/ffmpeg-$FFMPEG_VER-LICENSE.md" "$F/FFmpeg-LICENSE.md"
    builder dev tools make "$C" --out "$OUT/cpm.tar.zst"
    add cpm "ffmpeg-$FFMPEG_VER-dav1d-$DAV1D_VER-vk-$(sed -n 's/^VK_HEADERS=//p' scripts/linux/deps.sh)-mingw"
fi

# ---- SDL (only the DLLs: third_party/sdl2's notices are the repository's) ----
if wanted sdl; then
    grep -q "sdl2-compat $SDL2_COMPAT_VER" third_party/sdl2/VERSION.txt && grep -q "SDL $SDL3_VER" third_party/sdl2/VERSION.txt ||
        { echo "windows/deps.sh: third_party/sdl2/VERSION.txt names other SDL versions: change it with these"; exit 1; }
    fetch "https://github.com/libsdl-org/SDL/releases/download/release-$SDL3_VER/SDL3-$SDL3_VER-win32-x64.zip" sdl3-win.zip "$SDL3_SHA256"
    fetch "https://github.com/libsdl-org/sdl2-compat/releases/download/release-$SDL2_COMPAT_VER/sdl2-compat-$SDL2_COMPAT_VER-win32-x64.zip" \
        sdl2-compat-win.zip "$SDL2_COMPAT_SHA256"
    S=$DEPS/sdl
    rm -rf "$S" && mkdir -p "$S"
    unzip -q -o -j "$DL/sdl3-win.zip" SDL3.dll -d "$S"
    unzip -q -o -j "$DL/sdl2-compat-win.zip" SDL2.dll -d "$S"
    chmod 0644 "$S"/*.dll
    builder dev tools make "$S" --out "$OUT/sdl.tar.zst"
    add sdl "$SDL3_VER-compat-$SDL2_COMPAT_VER"
fi
cat "$OUT/add.sh"
