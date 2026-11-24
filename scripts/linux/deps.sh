#!/bin/bash
# The Linux build tools (tools.lock's linux-x64 lines), made from their pinned sources and releases into build-linux/deps
# (or $DEPS): each part once, kept while its version stays the same, then packed as tools.lock archives into
# build-linux/deps/tools/. Run on the oldest system the game is for (CI: Ubuntu 22.04, glibc 2.35; scripts/linux/docker.sh).
#
#   scripts/linux/deps.sh                         the pinned zstd and nasm alone, which pack every tool's archive and
#                                                 assemble FFmpeg's and dav1d's x86 code (and scripts/windows/deps.sh's)
#   scripts/linux/deps.sh tools                   also every Linux tool, packed (a maintainer's step when a tool changes:
#                                                 docs/dev/reference/releases.md, "Bumping a tool"; add.sh there holds the
#                                                 `longshot-builder dev tools add` lines)
#   ONLY="llvm cpm" scripts/linux/deps.sh tools   only those tools (the release's tools-make: those its store lacks)
#
#   zstd              the pinned zstd (`longshot-builder dev tools make`, $ZSTD): the same files give the same bytes on every PC that
#                     runs this, whatever zstd its system has
#   bin/nasm          the pinned nasm, first on the PATH here and in scripts/windows/deps.sh: FFmpeg's and dav1d's x86
#                     code assembled the same everywhere, whatever nasm the system has
# The build tools (each <name>/ here packed as tools/<name>.tar.zst; longshot-builder carries them at tools/<name>):
#   llvm/             LLVM's clang and lld for x86-64 Linux, trimmed from the LLVM release (trim_llvm below: the
#                     compiler, the linker, clang's own headers, the builtins and profile runtimes; build-compile's
#                     toolchain.rs): the player's PC compiles the game with them
#   ffmpeg/           FFmpeg's libavcodec, libswscale, libswresample, libavutil, static and LGPL, with dav1d for OoT's
#                     AV1 movies (VP8 / VP9 too) - linked into the game
#   sdl2/             libSDL2-2.0.so.0: the window, sound and controllers, placed beside the game
#   cpm/              Vulkan-Headers, SPIRV-Headers and VulkanMemoryAllocator, in the CPM cache layout longshot-builder reads
#                     (their include/ folders and licenses go in the archive)
#   sysroot/          this system's C library (headers, start files, the libraries to link against) and GCC's runtime
#                     pieces: the game is compiled and linked against it, so it runs on glibc 2.35 and newer
set -euo pipefail
cd "$(dirname "$0")/../.."
WHAT=${1:-zstd}
case $WHAT in zstd|tools) ;; *) echo "usage: [ONLY=\"<tool> ...\"] scripts/linux/deps.sh [tools]"; exit 2 ;; esac
# (a tool this run makes: `tools`, and ONLY names it or is unset)
wanted() { [ "$WHAT" = tools ] && { [ -z "${ONLY:-}" ] || [[ " $ONLY " == *" $1 "* ]]; }; }
DEPS=${DEPS:-$PWD/build-linux/deps}
DL=$DEPS/downloads
mkdir -p "$DEPS" "$DL"
JOBS=$(nproc)

LLVM_VER=23.1.5
# (the trimmed package's own revision: what trim_llvm keeps changed, the same LLVM)
LLVM_TRIM=1
ZSTD_VER=1.5.7
ZSTD_SHA256=eb33e51f49a15e023950cd7825ca74a4a2b43db8354825ac24fc1b7ee09e6fa3
NASM_VER=2.16.03
NASM_SHA256=1412a1c760bbd05db026b6c0d1657affd6631cd0a63cddb6f73cc6d4aa616148
SDL_VER=2.32.10
FFMPEG_VER=9.0.2
DAV1D_VER=1.5.4
VK_HEADERS=v1.4.345
SPIRV_HEADERS=vulkan-sdk-1.4.341.0
VMA=v3.3.0
# (the SHA-256 of each release download: a part whose download differs stops the script. Change them with the versions)
LLVM_SHA256=f72edb0b36580ece7f52e23858f00c18fad4e87395ea7ad05d7e55c39f8fc78a
FFMPEG_SHA256=8c3850283eb25fa026482078a04051e0be17347b09ef81a0849bec15a96e002e
SDL_SHA256=5f5993c530f084535c65a6879e9b26ad441169b3e25d789d83287040a9ca5165
# (the licenses the ffmpeg and cpm tools carry, at those versions' tags: files of the archives tools.lock names)
FFMPEG_LGPL_SHA256=246041b6ecf9bc32d718a62c57877c78b5eb397b6467e74ed7ae2626ab189c30
FFMPEG_LICENSE_SHA256=2e1d16c72fd74e12063776371da757322f8b77589386532f4fd8634bde7de1af
DAV1D_COPYING_SHA256=dd92c3c2247c5651606fc23a5e2d6a1ebc5ace9a3e49cbde0e12f05ad1cb1ee5
# (GitHub's and GitLab's tag archives (dav1d, the headers) are made on demand, and their bytes may change with the host's
# compression: these are pinned by what they unpack to, tree_is below. dav1d is linked into the game's executable, the
# headers are compiled into its renderer. Each equals a clone of its tag. Change them with the versions: the script says the
# new one when it stops)
DAV1D_TREE=01ecdd01d24e9946c5ad67837390620bc943ef521c661cebebd1d7e4263d61ea
VK_HEADERS_TREE=f420c9f8639ce3a078c8792624b292ae60858318c4741f609d8a087ddd958669
SPIRV_HEADERS_TREE=d2eb655ad74ecf31e039866232142199476ffac691a8e3cfeba90993c2de5209
VMA_TREE=ab0e5e18a0b0ba7303d0df7d3f5610e5dc99f045f8006c2404cb0e49d242d322

# (--retry-all-errors: a refused connection, a host briefly out of reach, is retried as a timeout is)
CURL=(curl -fL --retry 5 --retry-all-errors --retry-delay 10 --proto '=https')
# A GitHub release link (github.com/O/R/releases/download/TAG/NAME) can answer 504 for a long while: the same file is
# then fetched through the GitHub API (with $GH_TOKEN when it is set).
fetch_github_api() {   # url out
    [[ $1 =~ ^https://github\.com/([^/]+/[^/]+)/releases/download/([^/]+)/([^/]+)$ ]] || return 1
    local repo=${BASH_REMATCH[1]} tag=${BASH_REMATCH[2]} name=${BASH_REMATCH[3]} auth=() id
    [ -n "${GH_TOKEN:-}" ] && auth=(-H "Authorization: Bearer $GH_TOKEN")
    id=$("${CURL[@]}" -sS "${auth[@]}" "https://api.github.com/repos/$repo/releases/tags/$tag" |
        python3 -c 'import json,sys; print(next(a["id"] for a in json.load(sys.stdin)["assets"] if a["name"] == sys.argv[1]))' "$name") ||
        return 1
    echo "release link failed: fetching $name through the GitHub API"
    "${CURL[@]}" "${auth[@]}" -H "Accept: application/octet-stream" -o "$2" "https://api.github.com/repos/$repo/releases/assets/$id"
}
fetch() {   # url file [sha256: checked on every run, the download removed when it differs]
    if [ ! -f "$DL/$2" ]; then
        "${CURL[@]}" -o "$DL/$2.part" "$1" || fetch_github_api "$1" "$DL/$2.part"
        mv -f "$DL/$2.part" "$DL/$2"
    fi
    if [ -n "${3:-}" ] && ! echo "$3  $DL/$2" | sha256sum -c --quiet -; then
        rm -f "$DL/$2"
        echo "$2: not the expected download (SHA-256 differs)"
        exit 1
    fi
}
tree_is() {   # folder sha256 download: an unpacked archive's files by name and content; anything else in it (a link) stops too
    local got other
    other=$(find "$1" ! -type f ! -type d -print -quit)
    got=$(cd "$1" && find . -type f -print0 | LC_ALL=C sort -z | xargs -0 sha256sum | sha256sum | cut -d' ' -f1)
    if [ -n "$other" ] || [ "$got" != "$2" ]; then
        rm -rf "$1" "$DL/$3"
        echo "$3: not the expected files (${other:+$other is not a file; }the SHA-256 of what it unpacks to is $got, expected $2)"
        exit 1
    fi
}
done_for() { [ -f "$DEPS/.$1" ] && [ "$(cat "$DEPS/.$1")" = "$2" ]; }
mark() { echo "$2" > "$DEPS/.$1"; }

# ---- zstd, pinned: it packs the tools' archives ----
if ! done_for zstd "$ZSTD_VER"; then
    fetch "https://github.com/facebook/zstd/releases/download/v$ZSTD_VER/zstd-$ZSTD_VER.tar.gz" zstd.tar.gz "$ZSTD_SHA256"
    rm -rf "$DEPS/src-zstd" && mkdir -p "$DEPS/src-zstd"
    tar -xzf "$DL/zstd.tar.gz" -C "$DEPS/src-zstd" --strip-components=1
    make -C "$DEPS/src-zstd/programs" -j"$JOBS" zstd-release HAVE_ZLIB=0 HAVE_LZMA=0 HAVE_LZ4=0 >/dev/null
    mkdir -p "$DEPS/zstd" && cp "$DEPS/src-zstd/programs/zstd" "$DEPS/zstd/zstd"
    rm -rf "$DEPS/src-zstd"
    mark zstd "$ZSTD_VER"
fi
export ZSTD=$DEPS/zstd/zstd
# (longshot-builder, whose `dev tools make` packs each archive and `dev tools install` takes a tool: LONGSHOT_BUILD's
# program, else the checkout's own through cargo (mise.toml pins Rust))
builder() {
    if [ -n "${LONGSHOT_BUILD:-}" ]; then "$LONGSHOT_BUILD" "$@"
    else cargo run --release --locked -q -p longshot-builder -- "$@"; fi
}

# ---- nasm, pinned: FFmpeg's and dav1d's x86 code ----
if ! done_for nasm "$NASM_VER"; then
    fetch "https://www.nasm.us/pub/nasm/releasebuilds/$NASM_VER/nasm-$NASM_VER.tar.xz" nasm.tar.xz "$NASM_SHA256"
    rm -rf "$DEPS/src-nasm" && mkdir -p "$DEPS/src-nasm"
    tar -xJf "$DL/nasm.tar.xz" -C "$DEPS/src-nasm" --strip-components=1
    (cd "$DEPS/src-nasm" && ./configure -q && make -j"$JOBS" nasm >/dev/null)
    mkdir -p "$DEPS/bin" && cp "$DEPS/src-nasm/nasm" "$DEPS/bin/nasm"
    rm -rf "$DEPS/src-nasm"
    mark nasm "$NASM_VER"
fi
export PATH=$DEPS/bin:$PATH

# trim_llvm <LLVM release folder> <out>: what a build of the game uses of it, nothing else (build-compile's toolchain.rs):
#   bin/clang (the release's clang-<n>: C++ is --driver-mode=g++), bin/ld.lld (its lld, under the name clang's -fuse-ld=lld
#   runs), stripped with the release's own llvm-objcopy: no links;
#   lib/clang/<n>/include (clang's own headers); lib/clang/<n>/lib/x86_64-unknown-linux-gnu/: libclang_rt.builtins.a,
#   libclang_rt.profile.a (RX_VK_PGO=gen's counters, a developer's), clang_rt.crtbegin.o and crtend.o; LICENSE.TXT.
#   No sanitizers, other tools (llvm-nm, llvm-profdata, clangd...), libLLVM or libclang (both are static in clang-<n>).
trim_llvm() {
    local x=$1 out=$2 major=${LLVM_VER%%.*}
    rm -rf "$out" && mkdir -p "$out/bin" "$out/lib/clang/$major/lib/x86_64-unknown-linux-gnu"
    "$x/bin/llvm-objcopy" --strip-all "$x/bin/clang-$major" "$out/bin/clang"
    "$x/bin/llvm-objcopy" --strip-all "$x/bin/lld" "$out/bin/ld.lld"
    cp -a "$x/lib/clang/$major/include" "$out/lib/clang/$major/"
    for f in libclang_rt.builtins.a libclang_rt.profile.a clang_rt.crtbegin.o clang_rt.crtend.o; do
        cp "$x/lib/clang/$major/lib/x86_64-unknown-linux-gnu/$f" "$out/lib/clang/$major/lib/x86_64-unknown-linux-gnu/"
    done
    cp "$x/LICENSE.TXT" "$out/LICENSE.TXT" 2>/dev/null || "${CURL[@]}" -sS -o "$out/LICENSE.TXT" \
        "https://raw.githubusercontent.com/llvm/llvm-project/llvmorg-$LLVM_VER/llvm/LICENSE.TXT"
    "$out/bin/clang" --version | head -1
    [ -f "$out/lib/clang/$major/include/stddef.h" ] || { echo "clang's own headers are missing"; exit 1; }
}

# ---- LLVM: trimmed (trim_llvm) ----
# (in the background, beside the parts below, which do not use it: unpacking its archive is one xz thread for about three
# minutes, while the others build with every core. Its output is printed when it is done; a failure stops the script there)
LLVM_JOB=
if wanted llvm && ! done_for llvm "$LLVM_VER-x64-$LLVM_TRIM"; then
  (
    fetch "https://github.com/llvm/llvm-project/releases/download/llvmorg-$LLVM_VER/LLVM-$LLVM_VER-Linux-X64.tar.xz" llvm.tar.xz "$LLVM_SHA256"
    rm -rf "$DEPS/emsdk" "$DEPS/llvm-x"
    mkdir -p "$DEPS/llvm-x"
    tar -xJf "$DL/llvm.tar.xz" -C "$DEPS/llvm-x" --strip-components=1 --wildcards \
        '*/bin/clang-[0-9]*' '*/bin/lld' '*/bin/llvm-objcopy' '*/lib/clang/*' '*/LICENSE.TXT'
    trim_llvm "$DEPS/llvm-x" "$DEPS/llvm"
    rm -rf "$DEPS/llvm-x"
    mark llvm "$LLVM_VER-x64-$LLVM_TRIM"
  ) > "$DEPS/llvm.log" 2>&1 &
    LLVM_JOB=$!
fi

# ---- dav1d and FFmpeg (static, position independent: linked into the game's executable) ----
P=$DEPS/ffmpeg
if wanted ffmpeg && ! done_for ffmpeg "$FFMPEG_VER-$DAV1D_VER"; then
    rm -rf "$P" "$DEPS/src-dav1d" "$DEPS/src-ffmpeg"
    fetch "https://code.videolan.org/videolan/dav1d/-/archive/$DAV1D_VER/dav1d-$DAV1D_VER.tar.gz" dav1d.tar.gz
    mkdir -p "$DEPS/src-dav1d" && tar -xzf "$DL/dav1d.tar.gz" -C "$DEPS/src-dav1d" --strip-components=1
    tree_is "$DEPS/src-dav1d" "$DAV1D_TREE" dav1d.tar.gz
    (cd "$DEPS/src-dav1d" && meson setup build --prefix="$P" --libdir=lib --buildtype=release --default-library=static \
        -Db_staticpic=true -Denable_tools=false -Denable_tests=false -Denable_examples=false && ninja -C build install)
    fetch "https://ffmpeg.org/releases/ffmpeg-$FFMPEG_VER.tar.xz" ffmpeg.tar.xz "$FFMPEG_SHA256"
    mkdir -p "$DEPS/src-ffmpeg" && tar -xJf "$DL/ffmpeg.tar.xz" -C "$DEPS/src-ffmpeg" --strip-components=1
    (cd "$DEPS/src-ffmpeg" && PKG_CONFIG_PATH="$P/lib/pkgconfig" ./configure --prefix="$P" --pkg-config-flags=--static \
        --enable-static --disable-shared --enable-pic --disable-programs --disable-doc --disable-network --disable-autodetect \
        --disable-everything --disable-avformat --disable-avfilter --disable-avdevice \
        --enable-avcodec --enable-swscale --enable-swresample --enable-avutil \
        --enable-libdav1d --enable-decoder=vp8,vp9,libdav1d --enable-parser=vp8,vp9,av1 \
        && make -j"$JOBS" && make install)
    rm -rf "$DEPS/src-dav1d" "$DEPS/src-ffmpeg" "$P/share" "$P/lib/pkgconfig"
    mark ffmpeg "$FFMPEG_VER-$DAV1D_VER"
fi

# ---- SDL2 (its X11, Wayland and sound back ends load their libraries at run time) ----
if wanted sdl2 && ! done_for sdl2 "$SDL_VER"; then
    fetch "https://github.com/libsdl-org/SDL/releases/download/release-$SDL_VER/SDL2-$SDL_VER.tar.gz" sdl2.tar.gz "$SDL_SHA256"
    rm -rf "$DEPS/src-sdl2" "$DEPS/sdl2"
    mkdir -p "$DEPS/src-sdl2" && tar -xzf "$DL/sdl2.tar.gz" -C "$DEPS/src-sdl2" --strip-components=1
    cmake -S "$DEPS/src-sdl2" -B "$DEPS/src-sdl2/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DSDL_SHARED=ON -DSDL_STATIC=OFF \
        -DSDL_TEST=OFF -DSDL_X11=ON -DSDL_WAYLAND=ON -DSDL_PULSEAUDIO=ON -DSDL_PIPEWIRE=ON -DSDL_ALSA=ON
    ninja -C "$DEPS/src-sdl2/build"
    mkdir -p "$DEPS/sdl2"
    cp -L "$DEPS/src-sdl2/build/libSDL2-2.0.so.0" "$DEPS/sdl2/libSDL2-2.0.so.0"
    strip "$DEPS/sdl2/libSDL2-2.0.so.0"
    cp "$DEPS/src-sdl2/LICENSE.txt" "$DEPS/sdl2/LICENSE.txt"
    rm -rf "$DEPS/src-sdl2"
    mark sdl2 "$SDL_VER"
fi

# ---- the Vulkan back end's headers ----
if wanted cpm && ! done_for cpm "$VK_HEADERS-$SPIRV_HEADERS-$VMA"; then
    rm -rf "$DEPS/cpm"
    get_headers() {   # repo tag name tree
        fetch "https://github.com/$1/archive/refs/tags/$2.tar.gz" "$3-$2.tar.gz"
        mkdir -p "$DEPS/cpm/$3/$2"
        tar -xzf "$DL/$3-$2.tar.gz" -C "$DEPS/cpm/$3/$2" --strip-components=1
        tree_is "$DEPS/cpm/$3/$2" "$4" "$3-$2.tar.gz"
    }
    get_headers KhronosGroup/Vulkan-Headers "$VK_HEADERS" vulkanheaders "$VK_HEADERS_TREE"
    get_headers KhronosGroup/SPIRV-Headers "$SPIRV_HEADERS" spirv-headers "$SPIRV_HEADERS_TREE"
    get_headers GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator "$VMA" vulkanmemoryallocator "$VMA_TREE"
    mark cpm "$VK_HEADERS-$SPIRV_HEADERS-$VMA"
fi

if [ -n "$LLVM_JOB" ]; then
    llvm_status=0
    wait "$LLVM_JOB" || llvm_status=$?
    cat "$DEPS/llvm.log"
    rm -f "$DEPS/llvm.log"
    [ "$llvm_status" = 0 ] || { echo "LLVM: failed (exit $llvm_status)"; exit 1; }
fi

if [ "$WHAT" = tools ]; then
  GV=$(basename "$(ls -d /usr/lib/gcc/x86_64-linux-gnu/*/ 2>/dev/null | sort -V | tail -1)" 2>/dev/null || true)
  if wanted sysroot; then
    # ---- the sysroot (made again each time: it is this system's files, which its packages' updates change) ----
    S=$DEPS/sysroot
    rm -rf "$S"
    mkdir -p "$S/usr/lib/x86_64-linux-gnu" "$S/usr/lib/gcc/x86_64-linux-gnu" "$S/lib64"
    ln -s usr/lib "$S/lib"
    cp -a /usr/include "$S/usr/"
    rm -rf "$S/usr/include/c++" "$S/usr/include/x86_64-linux-gnu/c++" "$S/usr/include/llvm"* "$S/usr/include/clang"*
    M=/usr/lib/x86_64-linux-gnu
    for f in crt1.o crti.o crtn.o Scrt1.o rcrt1.o libc.so libc.so.6 libc_nonshared.a libm.so libm.so.6 libm.a libmvec.so libmvec.so.1 \
             libmvec.a libpthread.so.0 libpthread.a libdl.so.2 libdl.a librt.so.1 librt.a libutil.a libgcc_s.so.1 ld-linux-x86-64.so.2; do
        # System aliases can have absolute targets (e.g. libmvec.so). Carry their bytes: an archive holds relative
        # links only (`longshot-builder dev tools make`), and the game must not link against the player's own libraries.
        [ -e "$M/$f" ] && cp -aL "$M/$f" "$S/usr/lib/x86_64-linux-gnu/" || true
    done
    cp -aL /lib64/ld-linux-x86-64.so.2 "$S/lib64/"
    GCC=$(ls -d /usr/lib/gcc/x86_64-linux-gnu/*/ | sort -V | tail -1)
    GV=$(basename "$GCC")
    G=$S/usr/lib/gcc/x86_64-linux-gnu/$GV
    mkdir -p "$G" "$S/usr/include/c++" "$S/usr/include/x86_64-linux-gnu/c++"
    cp -aL "/usr/include/c++/$GV" "$S/usr/include/c++/"
    cp -aL "/usr/include/x86_64-linux-gnu/c++/$GV" "$S/usr/include/x86_64-linux-gnu/c++/"
    for f in crtbegin.o crtbeginS.o crtbeginT.o crtend.o crtendS.o libgcc.a libgcc_eh.a libgcc_s.so libstdc++.a libstdc++fs.a libstdc++exp.a; do
        [ -e "$GCC/$f" ] && cp -aL "$GCC/$f" "$G/" || true
    done
    # (libgcc_s.so is a linker script naming /lib/x86_64-linux-gnu/libgcc_s.so.1: found in the sysroot through lib -> usr/lib)

  fi

    # ---- each tool's licenses in its own folder, then the archives tools.lock names ----
    # (lic <url> <download name> <sha256> <into>: fetched and checked by its SHA-256 like every other download, so the
    # archive is the same each time)
    lic() { fetch "$1" "$2" "$3" && cp "$DL/$2" "$4"; }
    if wanted ffmpeg; then
        lic "https://raw.githubusercontent.com/FFmpeg/FFmpeg/n$FFMPEG_VER/COPYING.LGPLv2.1" "ffmpeg-$FFMPEG_VER-COPYING.LGPLv2.1" \
            "$FFMPEG_LGPL_SHA256" "$DEPS/ffmpeg/FFmpeg-COPYING.LGPLv2.1"
        lic "https://raw.githubusercontent.com/FFmpeg/FFmpeg/n$FFMPEG_VER/LICENSE.md" "ffmpeg-$FFMPEG_VER-LICENSE.md" \
            "$FFMPEG_LICENSE_SHA256" "$DEPS/ffmpeg/FFmpeg-LICENSE.md"
        lic "https://code.videolan.org/videolan/dav1d/-/raw/$DAV1D_VER/COPYING" "dav1d-$DAV1D_VER-COPYING" \
            "$DAV1D_COPYING_SHA256" "$DEPS/ffmpeg/dav1d-COPYING"
    fi
    # (the headers' include/ folders, with their licenses: nothing else of them is compiled)
    STAGE=$DEPS/tools-stage
    rm -rf "$STAGE" && mkdir -p "$STAGE/cpm"
    if wanted cpm; then
        for d in "$DEPS"/cpm/*/*; do
            r=${d#"$DEPS/cpm/"}
            mkdir -p "$STAGE/cpm/$r"
            cp -a "$d/include" "$STAGE/cpm/$r/"
            for f in "$d"/LICENSE*; do [ -f "$f" ] && cp "$f" "$STAGE/cpm/$r/"; done
        done
    fi
    OUT=$DEPS/tools
    rm -rf "$OUT" && mkdir -p "$OUT"
    for t in "$DEPS/llvm" "$DEPS/ffmpeg" "$DEPS/sdl2" "$DEPS/sysroot" "$STAGE/cpm"; do
        ! wanted "$(basename "$t")" || builder dev tools make "$t" --out "$OUT/$(basename "$t").tar.zst"
    done
    # (the lines that write their tools.lock lines; the release's tools-make and tools-publish upload them: docs/dev/
    # reference/releases.md, "Bumping a tool". The sysroot is this system's files of the day, never made the same twice:
    # a new one is uploaded by hand, `dev tools add` without --no-upload)
    {
        echo "# scripts/linux/deps.sh tools: each archive's line into tools.lock (the release uploads what its store lacks)"
        add() { ! wanted "$1" || echo "cargo run --release --locked -q -p longshot-builder -- dev tools add $1 $2 \"${OUT#"$PWD/"}/$1.tar.zst\" --system linux-x64 --no-upload"; }
        add llvm "$LLVM_VER-x64-$LLVM_TRIM"
        add ffmpeg "$FFMPEG_VER-dav1d-$DAV1D_VER"
        add sdl2 "$SDL_VER"
        add sysroot "ubuntu22.04-gcc$GV-$(date -u +%Y%m%d)"
        add cpm "$VK_HEADERS-$SPIRV_HEADERS-$VMA"
    } > "$OUT/add.sh"
    cat "$OUT/add.sh"
fi
echo "deps in $DEPS: $(du -sh --exclude=downloads "$DEPS" | cut -f1)"
