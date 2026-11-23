#!/bin/bash
# Game-free: a player's build started from what the AppImage carries, not from the repository. CI's AppImage job packages
# the builder but never builds a game with it, so a file the AppImage leaves out would be found by every player instead
# (a build start that reads a folder the AppImage does not carry stops every Linux build while CI stays green).
#
#   scripts/linux/check_player_build.sh [<Longshot-...-x86_64.AppImage>]   (default: the newest in build-linux/)
#
# The image is extracted, as its runtime does, and its AppRun run in an otherwise empty environment, with the build tools
# where the builder looks for them (builder/linux/tools.sh: here tools.lock's in build-linux/tools ($TOOLS), given as the
# builder's toolchains folder for this version, so nothing is downloaded), so nothing of the checkout or of CI's caches
# stands in for what the image lacks:
#   - AppRun --cli --version: longshot-build, as --cli starts it;
#   - AppRun --cli compile --dry-run: longshot-build's compile up to where the game's lifted code is first needed. Every
#     other file the compile would read must be in the image, the Vulkan back end's sources among them (every player's
#     build compiles it: the AppImage carries no built one), and every third-party object the build would compile must be
#     in its third_party_objects (the same keys: nothing to compile). Once more with AMD FSR 4 (--upscaler fsr4), which
#     compiles it with AMD's FSR API headers too.
# Neither may write into the image's tree: on a player's PC it is read-only.
set -euo pipefail
cd "$(dirname "$0")/../.."
IMAGE=${1:-$(ls -t build-linux/Longshot-*-x86_64.AppImage 2>/dev/null | head -1 || true)}
[ -n "$IMAGE" ] && [ -f "$IMAGE" ] || { echo "no AppImage to check (scripts/linux/appimage.sh makes one)"; exit 1; }
IMAGE=$(readlink -f "$IMAGE")
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
(cd "$TMP" && "$IMAGE" --appimage-extract >/dev/null)
R=$TMP/squashfs-root
T=$R/usr/share/longshot
# (the image is the builder alone: its build tools are tools.lock's, never inside it, and it has no Python)
for d in usr/lib/longshot/emsdk usr/lib/longshot/sysroot usr/lib/longshot/ffmpeg usr/lib/longshot/sdl2 usr/share/longshot/cpm \
         usr/python usr/share/longshot/nx2 usr/share/longshot/scripts; do
    [ ! -e "$R/$d" ] || { echo "the AppImage carries $d: the build tools are tools.lock's (builder/linux/tools.sh), and it has no Python"; exit 1; }
done
if find "$R" -name 'python3*' -print -quit | grep -q .; then
    echo "the AppImage carries a Python: longshot-build is the builder, with no Python"
    exit 1
fi
[ -x "$T/bin/longshot-build" ] || { echo "the AppImage has no usr/share/longshot/bin/longshot-build"; exit 1; }
TOOLS=$(readlink -f "${TOOLS:-build-linux/tools}")
[ -d "$TOOLS/.tools" ] || { echo "no build tools in $TOOLS (scripts/tools.py install $TOOLS --system linux-x64)"; exit 1; }
mkdir -p "$TMP/home" "$TMP/builder-home/longshot/builder/toolchains"
ln -s "$TOOLS" "$TMP/builder-home/longshot/builder/toolchains/$(cat "$T/VERSION")"
in_image() {
    env -i PATH=/usr/bin:/bin HOME="$TMP/home" LANG=C.UTF-8 LONGSHOT_BUILDER_HOME="$TMP/builder-home" "$R/AppRun" --cli "$@"
}
touch "$TMP/before"
sleep 1   # (so a file written below is newer than the stamp)

echo "== the pipeline state list (assets/pipeline_states/: longshot-build ships it beside the game)"
[ -n "$(find "$T/assets/pipeline_states" -name '*.bin.xz' 2>/dev/null)" ] ||
    { echo "the AppImage carries no assets/pipeline_states/: a new install's first field load would be drawn white"; exit 1; }

echo "== AppRun --cli --version"
in_image --version > "$TMP/version.txt"
grep -q "^longshot-build " "$TMP/version.txt" || { cat "$TMP/version.txt"; echo "longshot-build did not start"; exit 1; }

echo "== longshot-build compile --dry-run (with no game)"
in_image compile --work "$TMP/work" --dry-run 2>&1 | tee "$TMP/plain.txt"
grep -q "the Vulkan back end: Vulkan " "$TMP/plain.txt" || { echo "a player's build did not compile the Vulkan back end"; exit 1; }
grep -qE "dry run: [1-9][0-9]* files to compile besides the lift's, 0 missing" "$TMP/plain.txt" ||
    { echo "a player's build reads a file the AppImage does not carry (above)"; exit 1; }
# (the third-party objects the image carries are the ones a player's build would compile: every key found, so none compiled)
grep -qE "^dry run: the third-party objects: ([1-9][0-9]*) of \1 in " "$TMP/plain.txt" ||
    { echo "a player's build would compile third-party code the AppImage carries compiled (build-compile's prebuilt.rs)"; exit 1; }
! grep -q "with AMD FSR 4" "$TMP/plain.txt" || { echo "a build without --upscaler fsr4 compiled AMD FSR 4 in"; exit 1; }
[ ! -e "$R/usr/lib/longshot/longshot_vk.so" ] || { echo "the AppImage carries a built Vulkan back end: every player's build compiles its own"; exit 1; }

echo "== the same with AMD FSR 4 (--upscaler fsr4): the Vulkan back end compiled from the image's sources and AMD's headers"
in_image compile --work "$TMP/work-fsr" --dry-run --upscaler fsr4 2>&1 | tee "$TMP/fsr.txt"
grep -q "the Vulkan back end: with AMD FSR 4" "$TMP/fsr.txt" || { echo "a build with AMD FSR 4 did not compile it into the Vulkan back end"; exit 1; }

written=$(find "$R" -newer "$TMP/before" -print)
if [ -n "$written" ]; then
    echo "a player's build wrote into the AppImage's tree, which is read-only on a player's PC:"
    echo "$written" | head -20
    exit 1
fi
echo "a player's build starts from the AppImage's tree"
