#!/bin/bash
# The Windows builder's build tools (tools.lock's windows-x64 lines but llvm-mingw, an upstream archive), made from pinned
# sources and releases on Linux, and packed as tools.lock archives into build-windows/deps/tools/ (or $DEPS/tools): a
# maintainer's step when one changes (docs/dev/reference/releases.md, "Bumping a tool"). Run it in the Linux build's
# container, after scripts/linux/deps.sh (its Python's pip fetches the Windows wheels):
#
#   scripts/linux/docker.sh windows-tools
#
# What it makes (add.sh there holds the tools.py add lines that write their tools.lock lines; the release workflow makes
# them again from the same pins, checks each is the archive its line names, and uploads it: release.yml, tools):
#   python/   CPython (python-build-standalone, the version and release scripts/linux/deps.sh pins for the AppImage) with
#             requirements.txt's packages (and nx2/prompt_requirements.txt's) for win_amd64: the builder's Python, which
#             runs nx2/make_game.py. Without Tcl/Tk, tkinter and the test suite: the builder has no window of Python's
#   cpm/      the CPM cache nx2/build.py reads (RX_CPM): tools.lock's Linux cpm (the Vulkan, SPIR-V and VMA headers, the same
#             for both systems), dav1d (scripts/windows/dav1d.sh) and FFmpeg's libavcodec, libswscale, libswresample and
#             libavutil, static and LGPL, VP8 and VP9 (AV1 is dav1d's, host/dav1d_av1.c), built here with llvm-mingw for
#             the GNU ABI the game links with: no MSVC runtime asked for
#   sdl/      SDL3.dll and SDL2.dll (sdl2-compat), libsdl's own win32-x64 releases, as third_party/sdl2/VERSION.txt names
#             them: placed beside the game for its controllers (host/hos_sdl.c)
# a64emit, zbic and lld-link are no tools: a player's build makes them from third_party on first use.
#
# The same pins, llvm-mingw and nasm give the same archives (scripts/tools.py pack is deterministic, dav1d.sh's and FFmpeg's
# objects carry no time stamps). Needs meson, ninja, nasm, make (the container has them) and the network.
set -euo pipefail
cd "$(dirname "$0")/../.."
LINUX_DEPS=${LINUX_DEPS:-${DEPS:-$PWD/build-linux/deps}}
DEPS=${WINDOWS_DEPS:-$PWD/build-windows/deps}
DL=$DEPS/downloads
mkdir -p "$DEPS" "$DL"
# (Python's pins, the FFmpeg release and its SHA-256, and fetch: scripts/linux/deps.sh's, one copy of each)
eval "$(grep -E '^(PY_TAG|PY_VER|FFMPEG_VER|FFMPEG_SHA256)=' scripts/linux/deps.sh)"
eval "$(sed -n '/^CURL=(/p' scripts/linux/deps.sh)"
eval "$(sed -n '/^fetch_github_api() {/,/^}$/p; /^fetch() {/,/^}$/p' scripts/linux/deps.sh)"
declare -F fetch >/dev/null || { echo "windows/deps.sh: no fetch in scripts/linux/deps.sh"; exit 1; }
# (the Windows build of deps.sh's Python release: its SHA-256 as the release lists it)
WIN_PY_SHA256=1f2ab53880fc67ea323398c6388e05af28addc99a8e389209f08a51fdff4b149
SDL3_VER=3.4.20
SDL3_SHA256=368bed8b24e44ad9ea372990814f2343fcfb9e468abb7f8f4a3bc146c7304752
SDL2_COMPAT_VER=2.32.74
SDL2_COMPAT_SHA256=94a0184bc2d0670151a023656fb58e8f722fc001bda3a6a424234c88c5501cc0
JOBS=${JOBS:-$(nproc)}

PIP_PY=$LINUX_DEPS/python/bin/python3
[ -x "$PIP_PY" ] || { echo "windows/deps.sh: run scripts/linux/deps.sh first (its Python fetches the Windows wheels)"; exit 1; }
# (llvm-mingw's Linux build, the same release as tools.lock's: scripts/builder_package.py LINUX_LLVM_MINGW)
MINGW=$("$PIP_PY" -I scripts/builder_package.py llvm-mingw "$DEPS/llvm-mingw" --host linux)
export LONGSHOT_MINGW=$MINGW
# (the Windows tools' versions: README of what this run made, and the names of the archives' package versions)
eval "$(grep -E '^DAV1D_VER=' scripts/linux/deps.sh)"
STAGE=$DEPS/stage
rm -rf "$STAGE" && mkdir -p "$STAGE"

# ---- Python ----
fetch "https://github.com/astral-sh/python-build-standalone/releases/download/$PY_TAG/cpython-$PY_VER+$PY_TAG-x86_64-pc-windows-msvc-install_only_stripped.tar.gz" \
    python-windows.tar.gz "$WIN_PY_SHA256"
tar -xzf "$DL/python-windows.tar.gz" -C "$STAGE"
P=$STAGE/python
[ -f "$P/python.exe" ] && [ -d "$P/Lib" ] || { echo "windows/deps.sh: not a Windows Python in the archive"; exit 1; }
# (every package pinned in requirements.txt and nx2/prompt_requirements.txt, so --no-deps: the same files on every run)
"$PIP_PY" -m pip install --no-cache-dir --disable-pip-version-check -q --no-deps --only-binary :all: --no-compile \
    --platform win_amd64 --python-version "${PY_VER%.*}" --implementation cp --target "$P/Lib/site-packages" -r requirements.txt
rm -rf "$P/Lib/test" "$P/Lib/idlelib" "$P/Lib/ensurepip" "$P/Lib/tkinter" "$P/Lib/turtle.py" "$P/Lib/turtledemo" "$P/tcl" \
    "$P/DLLs/"_tkinter.pyd "$P/DLLs/"tcl*.dll "$P/DLLs/"tk*.dll "$P/Lib/site-packages/bin"
find "$P" -name __pycache__ -prune -exec rm -rf {} +

# ---- the CPM cache: the headers, dav1d, FFmpeg ----
C=$STAGE/cpm
"$PIP_PY" -I scripts/tools.py install "$DEPS/linux-cpm" --system linux-x64 --only cpm --cache "$DEPS/tools-cache"
cp -a "$DEPS/linux-cpm/usr/share/longshot/cpm" "$C"
scripts/windows/dav1d.sh "$C"
F=$C/ffmpeg/$FFMPEG_VER-windows-mingw
fetch "https://ffmpeg.org/releases/ffmpeg-$FFMPEG_VER.tar.xz" ffmpeg.tar.xz "$FFMPEG_SHA256"
rm -rf "$DEPS/src-ffmpeg" && mkdir -p "$DEPS/src-ffmpeg"
tar -xJf "$DL/ffmpeg.tar.xz" -C "$DEPS/src-ffmpeg" --strip-components=1
# (nasm through a wrapper with --reproducible: its COFF objects' time stamps, else each build's libraries differ)
printf '#!/bin/sh\nexec "%s" --reproducible "$@"\n' "$(command -v nasm)" > "$DEPS/nasm"
chmod +x "$DEPS/nasm"
# (as scripts/linux/deps.sh's, for x86_64-w64-mingw32: the decoders the game uses and nothing that finds a library by itself;
# w32threads named, as --disable-autodetect drops it, so VP9 decodes on several threads)
(cd "$DEPS/src-ffmpeg" && ./configure --prefix="$F" --target-os=mingw32 --arch=x86_64 --enable-cross-compile \
    --cc="$MINGW/bin/x86_64-w64-mingw32-clang" --cxx="$MINGW/bin/x86_64-w64-mingw32-clang++" --ar="$MINGW/bin/llvm-ar" \
    --ranlib="$MINGW/bin/llvm-ranlib" --nm="$MINGW/bin/llvm-nm" --strip="$MINGW/bin/llvm-strip" \
    --extra-cflags=-mno-incremental-linker-compatible --x86asmexe="$DEPS/nasm" \
    --enable-static --disable-shared --disable-programs --disable-doc --disable-network --disable-autodetect \
    --disable-everything --disable-avformat --disable-avfilter --disable-avdevice \
    --enable-avcodec --enable-swscale --enable-swresample --enable-avutil --enable-w32threads \
    --enable-decoder=vp8,vp9 --enable-parser=vp8,vp9,av1 \
    && make -j"$JOBS" && make install)
rm -rf "$F/share" "$F/lib/pkgconfig" "$DEPS/src-ffmpeg"
for l in avcodec swscale swresample avutil; do
    [ -f "$F/lib/lib$l.a" ] || { echo "windows/deps.sh: FFmpeg made no lib$l.a"; exit 1; }
done
lic() { [ -s "$2" ] || "${CURL[@]}" -sS -o "$2" "$1"; }
lic "https://raw.githubusercontent.com/FFmpeg/FFmpeg/n$FFMPEG_VER/COPYING.LGPLv2.1" "$F/FFmpeg-COPYING.LGPLv2.1"
lic "https://raw.githubusercontent.com/FFmpeg/FFmpeg/n$FFMPEG_VER/LICENSE.md" "$F/FFmpeg-LICENSE.md"

# ---- SDL (only the DLLs: third_party/sdl2's notices are the repository's, and the setup refuses a file both have) ----
S=$STAGE/sdl2
mkdir -p "$S" "$DEPS/sdl-x"
fetch "https://github.com/libsdl-org/SDL/releases/download/release-$SDL3_VER/SDL3-$SDL3_VER-win32-x64.zip" sdl3-win.zip "$SDL3_SHA256"
fetch "https://github.com/libsdl-org/sdl2-compat/releases/download/release-$SDL2_COMPAT_VER/sdl2-compat-$SDL2_COMPAT_VER-win32-x64.zip" \
    sdl2-compat-win.zip "$SDL2_COMPAT_SHA256"
unzip -q -o -j "$DL/sdl3-win.zip" SDL3.dll -d "$S"
unzip -q -o -j "$DL/sdl2-compat-win.zip" SDL2.dll -d "$S"
grep -q "sdl2-compat $SDL2_COMPAT_VER" third_party/sdl2/VERSION.txt && grep -q "SDL $SDL3_VER" third_party/sdl2/VERSION.txt ||
    { echo "windows/deps.sh: third_party/sdl2/VERSION.txt names other SDL versions: change it with these"; exit 1; }

# ---- the archives, and the lines that publish them as package versions and write tools.lock ----
OUT=$DEPS/tools
rm -rf "$OUT" && mkdir -p "$OUT"
"$PIP_PY" -I scripts/tools.py pack "$P" --out "$OUT/python.zip"
"$PIP_PY" -I scripts/tools.py pack "$C" --out "$OUT/cpm.zip"
"$PIP_PY" -I scripts/tools.py pack "$S" --out "$OUT/sdl.zip"
CPM_VER=$(cd "$C" && for d in */*/; do printf '%s ' "${d%/}"; done)
{
    echo "# scripts/windows/deps.sh: each archive's line into tools.lock; the release uploads it (release.yml, tools)"
    echo "# (the CPM cache: $CPM_VER)"
    echo "python3 -I scripts/tools.py add python $PY_VER-$PY_TAG \"${OUT#"$PWD/"}/python.zip\" --system windows-x64 --dest LongshotBuilder/tools/python --prefix python --no-upload"
    echo "python3 -I scripts/tools.py add cpm ffmpeg-$FFMPEG_VER-dav1d-$DAV1D_VER-vk-$(sed -n 's/^VK_HEADERS=//p' scripts/linux/deps.sh) \"${OUT#"$PWD/"}/cpm.zip\" --system windows-x64 --dest LongshotBuilder/tools/cpm --prefix cpm --no-upload"
    echo "python3 -I scripts/tools.py add sdl $SDL3_VER-compat-$SDL2_COMPAT_VER \"${OUT#"$PWD/"}/sdl.zip\" --system windows-x64 --dest LongshotBuilder/tools/third_party/sdl2 --prefix sdl2 --no-upload"
    echo "# (and the windows-x64 third-party line goes: sdl is what it carried that a build needs)"
} > "$OUT/add.sh"
cat "$OUT/add.sh"
