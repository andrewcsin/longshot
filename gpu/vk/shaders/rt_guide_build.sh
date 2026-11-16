#!/bin/sh
# The guide buffers' debug pictures (rt_guide_view.comp: vk_rt_show.cpp) into their committed header (run in this folder after changing the shader):
#   sh rt_guide_build.sh [path to glslangValidator]
# A header of its own, apart from the other parts' (rt_show_build.sh, rt_di_build.sh, rt_gi_build.sh ..., which this does not touch: the committed ones are not made again).
G="${1:-glslangValidator}"

# build <source> <header's name before _spv.h> <variable> <defines...>
build() {
    src="$1"; header="$2"; var="$3"; shift 3
    "$G" -V --quiet --target-env vulkan1.3 "$@" --vn "$var" -o "${header}_spv.h" "$src" || exit 1
    sed -i 's/\r$//' "${header}_spv.h"   # (a header made on Windows has CRLF line ends: the repository's are LF)
}

build rt_guide_view.comp rt_guide_view_comp RT_GUIDE_VIEW_COMP_SPV
