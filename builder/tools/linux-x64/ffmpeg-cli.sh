# shellcheck shell=bash disable=SC2034   # (PACK and VERSION: make.sh reads them)
# linux-x64/ffmpeg-cli (builder/tools/make.sh): the ffmpeg program the finish's banner step decodes one frame of the
# player's own movie with: dav1d and FFmpeg, static, LGPL, matroska (webm) in and one raw rgb24 frame out, and nothing
# else (no network, no encoder but rawvideo, no filter the step does not name). A player's PC is not asked for one: a
# Windows PC has no ffmpeg at all, a Steam Deck's is whatever its system image ships that month, and a build should not
# depend on either. Static, so it runs whatever the player's C library is.
P=$DEPS/ffmpeg-cli
rm -rf "$P" "$DEPS/src-dav1d" "$DEPS/src-ffmpeg"
fetch "https://code.videolan.org/videolan/dav1d/-/archive/$DAV1D_VER/dav1d-$DAV1D_VER.tar.gz" dav1d.tar.gz
mkdir -p "$DEPS/src-dav1d" && tar -xzf "$DL/dav1d.tar.gz" -C "$DEPS/src-dav1d" --strip-components=1
tree_is "$DEPS/src-dav1d" "$DAV1D_TREE" dav1d.tar.gz
(cd "$DEPS/src-dav1d" && meson setup build --prefix="$P" --libdir=lib --buildtype=release --default-library=static \
    -Db_staticpic=true -Denable_tools=false -Denable_tests=false -Denable_examples=false && ninja -C build install)
fetch "https://ffmpeg.org/releases/ffmpeg-$FFMPEG_VER.tar.xz" ffmpeg.tar.xz "$FFMPEG_SHA256"
mkdir -p "$DEPS/src-ffmpeg" && tar -xJf "$DL/ffmpeg.tar.xz" -C "$DEPS/src-ffmpeg" --strip-components=1
# (the same decoders the game uses, the same dav1d release, and the two filters a one-frame decode needs: select for the
#  frame's number, scale/format for yuv to rgb24. --disable-network: it reads a file and nothing else)
(cd "$DEPS/src-ffmpeg" && PKG_CONFIG_PATH="$P/lib/pkgconfig" ./configure --prefix="$P" --pkg-config-flags=--static \
    --enable-static --disable-shared --enable-pic --disable-doc --disable-network --disable-autodetect \
    --enable-ffmpeg --disable-ffprobe --disable-ffplay --enable-pthreads \
    --disable-everything \
    --enable-avcodec --enable-avformat --enable-avfilter --enable-avutil --enable-swscale \
    --enable-libdav1d --enable-decoder=vp8,vp9,libdav1d --enable-parser=vp8,vp9,av1 \
    --enable-demuxer=matroska --enable-muxer=rawvideo --enable-encoder=rawvideo --enable-protocol=file,pipe \
    --enable-filter=select,scale,format \
    --extra-ldflags=-static \
    && make -j"$JOBS" && make install)
rm -rf "$DEPS/src-dav1d" "$DEPS/src-ffmpeg" "$P/include" "$P/lib" "$P/share"
# (one program, and the licences it is distributed under: files of the archives tools.lock names, fetched by their
# SHA-256 like every download)
[ -x "$P/bin/ffmpeg" ] || { echo "linux-x64/ffmpeg-cli: FFmpeg made no bin/ffmpeg"; exit 1; }
fetch "https://raw.githubusercontent.com/FFmpeg/FFmpeg/n$FFMPEG_VER/COPYING.LGPLv2.1" "ffmpeg-$FFMPEG_VER-COPYING.LGPLv2.1" \
    "$FFMPEG_LGPL_SHA256"
fetch "https://raw.githubusercontent.com/FFmpeg/FFmpeg/n$FFMPEG_VER/LICENSE.md" "ffmpeg-$FFMPEG_VER-LICENSE.md" \
    "$FFMPEG_LICENSE_SHA256"
fetch "https://code.videolan.org/videolan/dav1d/-/raw/$DAV1D_VER/COPYING" "dav1d-$DAV1D_VER-COPYING" "$DAV1D_COPYING_SHA256"
cp "$DL/ffmpeg-$FFMPEG_VER-COPYING.LGPLv2.1" "$P/FFmpeg-COPYING.LGPLv2.1"
cp "$DL/ffmpeg-$FFMPEG_VER-LICENSE.md" "$P/FFmpeg-LICENSE.md"
cp "$DL/dav1d-$DAV1D_VER-COPYING" "$P/dav1d-COPYING"
PACK=$P
VERSION=$FFMPEG_VER-dav1d-$DAV1D_VER
