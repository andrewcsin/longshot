#!/bin/bash
# The Linux AppImage: longshot-build (rust/README.md, "longshot-build": one static program, no Python) and the sources it
# builds the game from. No game data and nothing made from it is in it: the game is built from the player's own copy, as on
# Windows. Its build tools (the compiler, the sysroot, FFmpeg, SDL2, the Vulkan headers) are not in it either: they are
# tools.lock's linux-x64 lines, which the Longshot Launcher installs beside it, or the AppImage itself at its first start
# (builder/linux/tools.sh; docs/dev/reference/releases.md, "tools.lock").
#
#   scripts/linux/deps.sh        (first: the AppImage packer, into build-linux/deps)
#   scripts/linux/appimage.sh    -> build-linux/Longshot-<version>-x86_64.AppImage: the Linux builder a release ships, which
#                                   the Longshot Launcher installs (docs/dev/reference/releases.md)
# The same image builds the game and, with --play, starts the one it saved.
#
# The image's layout: usr/share/longshot ($T) is the tree longshot-build reads (its program in $T/bin, which finds the tree
# above it: build-driver's layout.rs tree_root), with the sources every player's build compiles (host/, gpu/, the
# third_party it compiles), the assets it reads (assets/profiles, assets/pipeline_states, the prompts' faces, the logo),
# builder/linux, tools.lock, VERSION and the licences; and the third-party objects, compiled here with the build tools a
# player's build uses, so a player's build links them instead of compiling them.
#
# longshot-build: LONGSHOT_BUILD_BIN when set (the workflow's), else built here with the pinned Rust
# (scripts/longshot_build.py, the dist profile). The build tools this script itself uses are tools.lock's, installed into
# build-linux/tools ($TOOLS) by scripts/tools.py install, as the builder installs them. Python runs those scripts on the PC
# that makes the image; none goes into it.
set -euo pipefail
cd "$(dirname "$0")/../.."
ROOT=$PWD
B=$ROOT/build-linux
DEPS=${DEPS:-$B/deps}
APPDIR=$B/AppDir
# (a release's tag, or the nightly's name nightly-<count>-<commit>, from the release workflow; a build of a checkout is named by git
# describe --long, which is on no channel: the launcher installs only released versions, docs/dev/reference/releases.md)
VERSION=${LONGSHOT_VERSION:-$(git describe --tags --long --always --match "v[0-9]*" 2>/dev/null || echo dev)}
# ---- the build tools, tools.lock's linux-x64 lines, at their places under $TOOLS (as in an installed builder) ----
TOOLS=${TOOLS:-$B/tools}
python3 -I scripts/tools.py install "$TOOLS" --system linux-x64 --cache "${TOOLS_CACHE:-$B/tools-cache}"
export EMSDK=$TOOLS/usr/lib/longshot/emsdk RX_CPM=$TOOLS/usr/share/longshot/cpm
S=$TOOLS/usr/lib/longshot/sysroot

# ---- longshot-build ----
BUILDER=${LONGSHOT_BUILD_BIN:-}
if [ -z "$BUILDER" ]; then
    BUILDER=$B/longshot-build
    python3 -I scripts/longshot_build.py build --target linux --profile dist --cache "${RUST_CACHE:-$B/longshot-build-rust}" \
        --out "$BUILDER"
fi
python3 -I scripts/longshot_build.py check "$BUILDER" --target linux

rm -rf "$APPDIR"
mkdir -p "$APPDIR/usr/share/longshot"
T=$APPDIR/usr/share/longshot

# ---- the tools (the sources the player's build compiles, and what it reads) ----
# (host/ with the hook site tables, host/game/sites/, which the lift reads)
cp -a host LICENSE README.md tools.lock "$T/"
printf '%s\n' "$VERSION" > "$T/VERSION"   # (no git history in here: the release name is read from it, build-compile's version.rs)
mkdir -p "$T/assets" "$T/builder" "$T/gpu" "$T/third_party"
# (the committed play profiles, the pipeline state list's sources, the button prompts' faces, the logo the renderer compiles in)
cp -a assets/profiles assets/pipeline_states assets/prompt_faces assets/longshot.png "$T/assets/"
cp -a builder/linux "$T/builder/"
# (the Vulkan back end's sources, which every player's build compiles, with NVIDIA DLSS when the player gives its SDK)
cp -a gpu/vk gpu/compat gpu/third_party gpu/render "$T/gpu/"
# (RenHDrum's C header: host/rumble_renhdrum.c, which every player's build compiles, includes it)
mkdir -p "$T/third_party/renhdrum/include"
cp third_party/renhdrum/include/renhdrum.h "$T/third_party/renhdrum/include/"
cp -a third_party/opus "$T/third_party/"
# (RenHDrum, which some controllers' vibration plays through (host/rumble_renhdrum.c): renhdrum.so, built by the workflow
# (scripts/renhdrum.py build --target linux) and named by RENHDRUM_SO; a player's build puts it beside the game. Without it
# every controller keeps its motors or its own HD rumble)
if [ -n "${RENHDRUM_SO:-}" ]; then
    mkdir -p "$T/licenses/renhdrum"
    cp "$RENHDRUM_SO" "$T/third_party/renhdrum/renhdrum.so"
    cp third_party/renhdrum/LICENSE-MIT third_party/renhdrum/LICENSE-APACHE third_party/renhdrum/NOTICE \
       third_party/renhdrum/PROVENANCE.md "$T/licenses/renhdrum/"
    cp third_party/opus/COPYING "$T/licenses/renhdrum/opus-COPYING"   # (libopus, built into it since RenHDrum 0.5)
fi
cp -a third_party/kenney_input "$T/third_party/"
cp -a third_party/kenney_input_keyboard "$T/third_party/"
cp -a third_party/imgui third_party/zstd third_party/fonts "$T/third_party/"
cp -a third_party/reshade_fx third_party/stb_image "$T/third_party/"
# (AMD FSR 4, when chosen: AMD's MIT FSR API headers, which the player's Vulkan back end builds with (--upscaler fsr4). AMD's
# runtime is not among them: on Linux the player's own amd_fidelityfx_upscaler_vk.so, the readme)
cp -a third_party/fidelityfx "$T/third_party/"
# (zbic's single-file zstd: the player's Vulkan back end builds zstd.c and includes zstd.h)
mkdir -p "$T/third_party/zbic"
cp -a third_party/zbic/zstd.c third_party/zbic/zstd.h third_party/zbic/zstd_errors.h \
      third_party/zbic/LICENSE third_party/zbic/PROVENANCE.md "$T/third_party/zbic/"
# (the pipeline state list's sources, assets/pipeline_states/, are required: longshot-build ships them beside the game, and
# without them a new install's first field load is drawn white for seconds while its pipelines compile)
[ -n "$(find "$T/assets/pipeline_states" -name "*.bin.xz" 2>/dev/null)" ] || { echo "assets/pipeline_states/ holds no pipeline state list: a release ships them (docs/dev/reference/pipeline-states.md)"; exit 1; }
mkdir -p "$T/bin"
cp "$BUILDER" "$T/bin/longshot-build"
chmod 755 "$T/bin/longshot-build"
# ---- the licences of the third-party parts compiled into longshot_vk.so (tests/test_appimage_licenses.py) ----
mkdir -p "$T/licenses/imgui" "$T/licenses/zstd" "$T/licenses/libertinus" "$T/licenses/fidelityfx" "$T/licenses/fidelityfx-sdk"
cp third_party/imgui/LICENSE.txt third_party/imgui/PROVENANCE.md "$T/licenses/imgui/"
cp third_party/zstd/LICENSE third_party/zstd/PROVENANCE.md "$T/licenses/zstd/"
cp third_party/fonts/libertinus/OFL.txt third_party/fonts/PROVENANCE.md "$T/licenses/libertinus/"
cp third_party/fidelityfx/LICENSE.md third_party/fidelityfx/PROVENANCE.md "$T/licenses/fidelityfx/"   # (with AMD FSR 4)
# (AMD's FidelityFX SDK shaders, compiled into gpu/vk/shaders' FSR 3.1 headers that every build has: scripts/shaders.py fsr3)
cp third_party/fidelityfx-sdk/LICENSE.txt third_party/fidelityfx-sdk/PROVENANCE.md "$T/licenses/fidelityfx-sdk/"
mkdir -p "$T/licenses/reshade_fx" "$T/licenses/stb_image"
cp third_party/reshade_fx/LICENSE.md third_party/reshade_fx/PROVENANCE.md "$T/licenses/reshade_fx/"
cp third_party/stb_image/LICENSE third_party/stb_image/PROVENANCE.md "$T/licenses/stb_image/"
# ---- end of the licences ----

# ---- the third-party code's objects, compiled here with the build tools every player's build uses (tools.lock's clang,
# sysroot and CPM headers), so a player's build links them instead of compiling them: Eden's shader recompiler, sirit, Dear
# ImGui, zstd, libopus. Their sources are in the image too (above); nothing of the game's, and none of the renderer's own
# files, which every build compiles. A build whose keys differ (another compiler, other headers) compiles them as before
# (build-compile's prebuilt.rs); scripts/linux/check_player_build.sh checks that a player's build finds them all ----
rm -rf "$B/third-party-work"
LONGSHOT_SYSROOT=$S "$T/bin/longshot-build" compile --work "$B/third-party-work" --store "$B/third-party-work/store" \
    --root "$T" --jobs "$(nproc)" --third-party-objects "$T/third_party_objects"
rm -rf "$B/third-party-work"

# ---- check: tools.lock's compiler builds and links a program against its sysroot, and it runs ----
cat > "$B/t.c" <<'EOT'
#include <pthread.h>
#include <stdio.h>
#include <math.h>
static void *f(void *p) { return p; }
int main(void) { pthread_t t; pthread_create(&t, 0, f, 0); pthread_join(t, 0); printf("ok %g\n", sqrt(2.0)); return 0; }
EOT
"$EMSDK/upstream/bin/clang" --sysroot="$S" -fuse-ld=lld -O2 -march=x86-64-v3 "$B/t.c" -o "$B/t" -lpthread -lm
"$B/t"
cat > "$B/t.cpp" <<'EOT'
#include <algorithm>
#include <filesystem>
#include <format>
#include <string>
extern "C" int t_cpp(int v) { return (int)std::format("{}", v).size(); }
EOT
"$EMSDK/upstream/bin/clang++" --sysroot="$S" -fuse-ld=lld -std=c++20 -O2 -march=x86-64-v3 -shared -fPIC -static-libstdc++ -static-libgcc \
    "$B/t.cpp" -o "$B/t.so" -ldl -lpthread -lm

# ---- the AppDir's own files ----
cp builder/linux/AppRun "$APPDIR/AppRun"
cp builder/linux/longshot-builder.desktop "$APPDIR/"
# (RecompLauncher reads this from inside the AppImage, at /recomplauncher.json: docs/dev/reference/releases.md, "Update channels".
# It ships as it is: RecompLauncher builds the game again whenever the release it installed changes)
cp recomplauncher.json "$APPDIR/recomplauncher.json"
cp assets/longshot.png "$APPDIR/longshot.png"
mkdir -p "$APPDIR/usr/share/icons/hicolor/256x256/apps"
cp assets/longshot.png "$APPDIR/usr/share/icons/hicolor/256x256/apps/longshot.png"

# (no update information: players get the Longshot Launcher, which installs this AppImage from a release and checks it
# against the release's signed SHA256SUMS; on its own it is a way to try a build on this PC)
OUT=$B/Longshot-$VERSION-x86_64.AppImage
rm -f "$OUT"
ARCH=x86_64 APPIMAGE_EXTRACT_AND_RUN=1 "$DEPS/appimagetool" --runtime-file "$DEPS/runtime-x86_64" --comp zstd "$APPDIR" "$OUT"
echo "$OUT: $(du -h "$OUT" | cut -f1)"
