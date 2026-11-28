# shellcheck shell=bash disable=SC2034   # (PACK and VERSION: make.sh reads them)
# windows-x64/ffmpeg-cli (builder/tools/make.sh): linux-x64/ffmpeg-cli's program for the Windows builder, cross-built
# with llvm-mingw (the same release, pin and unpacking as windows-x64/cpm): static, one bin/ffmpeg.exe the finish's
# banner step runs, its only DLLs Windows' own (KERNEL32, SHELL32, bcrypt and the UCRT, all in Windows 10 and newer).
# A player's Windows PC has no ffmpeg to fall back on, so this is the one that makes the banner there. dav1d is
# windows-x64/dav1d.sh's library, the same release as the game's.
W=$WINDOWS_DEPS
fetch "https://github.com/mstorsjo/llvm-mingw/releases/download/$LLVM_MINGW_VER/llvm-mingw-$LLVM_MINGW_VER-ucrt-ubuntu-22.04-x86_64.tar.xz" \
    llvm-mingw-linux.tar.xz "$LLVM_MINGW_LINUX_SHA256"
MINGW=$W/llvm-mingw-linux
# (an earlier run's unpacked tree reused only when it is this pin's whole: the stamp, written last, names the archive
# it came from)
if [ "$(cat "$MINGW/.from-sha256" 2>/dev/null)" != "$LLVM_MINGW_LINUX_SHA256" ] || [ ! -x "$MINGW/bin/clang" ]; then
    rm -rf "$MINGW" && mkdir -p "$MINGW"
    tar -xJf "$DL/llvm-mingw-linux.tar.xz" -C "$MINGW" --strip-components=1
    echo "$LLVM_MINGW_LINUX_SHA256" > "$MINGW/.from-sha256"
fi
D=$W/ffmpeg-cli-dav1d
rm -rf "$D" && mkdir -p "$D"
LONGSHOT_MINGW=$MINGW "$TOOLS/windows-x64/dav1d.sh" "$D"
# (dav1d.sh leaves the CPM layout (include/, lib/libdav1d.a) and no .pc, and FFmpeg finds a library only through
#  pkg-config: the check gets one written here, its Libs.private the threads dav1d is built on)
mkdir -p "$D/pkgconfig"
cat > "$D/pkgconfig/dav1d.pc" <<PC
prefix=$D/dav1d/$DAV1D_VER
includedir=\${prefix}/include
libdir=\${prefix}/lib

Name: dav1d
Description: dav1d is a BSD-licensed AV1 decoder
Version: $DAV1D_VER
Libs: -L\${libdir} -ldav1d
Libs.private: -lpthread
Cflags: -I\${includedir}
PC
F=$W/ffmpeg-cli
rm -rf "$F" && mkdir -p "$F"
fetch "https://ffmpeg.org/releases/ffmpeg-$FFMPEG_VER.tar.xz" ffmpeg.tar.xz "$FFMPEG_SHA256"
rm -rf "$W/src-ffmpeg" && mkdir -p "$W/src-ffmpeg"
tar -xJf "$DL/ffmpeg.tar.xz" -C "$W/src-ffmpeg" --strip-components=1
# (nasm through a wrapper with --reproducible: its COFF objects' time stamps, else each build's program differs)
printf '#!/bin/sh\nexec "%s" --reproducible "$@"\n' "$(command -v nasm)" > "$W/nasm"
chmod +x "$W/nasm"
# (as linux-x64/ffmpeg-cli's, for x86_64-w64-mingw32: --no-insert-timestamp keeps the PE header's clock out, so the
# same pins give the same program. No stripping: llvm-strip -x takes the global symbols from a win64 nasm object, as
# windows-x64/cpm's comment says)
(cd "$W/src-ffmpeg" && PKG_CONFIG_PATH="$D/pkgconfig" ./configure --prefix="$F" --pkg-config-flags=--static \
    --target-os=mingw32 --arch=x86_64 --enable-cross-compile \
    --cc="$MINGW/bin/x86_64-w64-mingw32-clang" --cxx="$MINGW/bin/x86_64-w64-mingw32-clang++" --ar="$MINGW/bin/llvm-ar" \
    --ranlib="$MINGW/bin/llvm-ranlib" --nm="$MINGW/bin/llvm-nm" --disable-stripping \
    --extra-cflags="-mno-incremental-linker-compatible -I$D/dav1d/$DAV1D_VER/include" --x86asmexe="$W/nasm" \
    --extra-ldflags="-L$D/dav1d/$DAV1D_VER/lib -static -Wl,--no-insert-timestamp" \
    --enable-static --disable-shared --disable-doc --disable-network --disable-autodetect \
    --enable-ffmpeg --disable-ffprobe --disable-ffplay --enable-w32threads \
    --disable-everything \
    --enable-avcodec --enable-avformat --enable-avfilter --enable-avutil --enable-swscale \
    --enable-libdav1d --enable-decoder=vp8,vp9,libdav1d --enable-parser=vp8,vp9,av1 \
    --enable-demuxer=matroska --enable-muxer=rawvideo --enable-encoder=rawvideo --enable-protocol=file,pipe \
    --enable-filter=select,scale,format \
    && make -j"$JOBS" && make install)
rm -rf "$F/include" "$F/lib" "$F/share" "$W/src-ffmpeg"
[ -f "$F/bin/ffmpeg.exe" ] || { echo "windows-x64/ffmpeg-cli: FFmpeg made no bin/ffmpeg.exe"; exit 1; }
# (the licences it is distributed under: the same files linux-x64/ffmpeg fetches, pins.sh's SHA-256s)
fetch "https://raw.githubusercontent.com/FFmpeg/FFmpeg/n$FFMPEG_VER/COPYING.LGPLv2.1" "ffmpeg-$FFMPEG_VER-COPYING.LGPLv2.1" \
    "$FFMPEG_LGPL_SHA256"
fetch "https://raw.githubusercontent.com/FFmpeg/FFmpeg/n$FFMPEG_VER/LICENSE.md" "ffmpeg-$FFMPEG_VER-LICENSE.md" \
    "$FFMPEG_LICENSE_SHA256"
fetch "https://code.videolan.org/videolan/dav1d/-/raw/$DAV1D_VER/COPYING" "dav1d-$DAV1D_VER-COPYING" "$DAV1D_COPYING_SHA256"
cp "$DL/ffmpeg-$FFMPEG_VER-COPYING.LGPLv2.1" "$F/FFmpeg-COPYING.LGPLv2.1"
cp "$DL/ffmpeg-$FFMPEG_VER-LICENSE.md" "$F/FFmpeg-LICENSE.md"
cp "$DL/dav1d-$DAV1D_VER-COPYING" "$F/dav1d-COPYING"
PACK=$F
VERSION=$FFMPEG_VER-dav1d-$DAV1D_VER
