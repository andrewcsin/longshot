#!/bin/sh
# The path-traced mode's denoiser plug-in's two passes (rt_nrd_front.comp, rt_nrd_back.comp: vk_rt_nrd.cpp, rt_nrd_policy.h) into their committed headers (run in this folder after changing them):
#   sh rt_nrd_build.sh [path to glslangValidator]
# Headers of their own, apart from the other parts'.
G="${1:-glslangValidator}"

build() {
    header="$1"; var="$2"; src="$3"
    "$G" -V --quiet --target-env vulkan1.3 --vn "$var" -o "${header}_spv.h" "$src" || exit 1
    sed -i 's/\r$//' "${header}_spv.h"   # (a header made on Windows has CRLF line ends: the repository's are LF)
}

build rt_nrd_front_comp RT_NRD_FRONT_COMP_SPV rt_nrd_front.comp
build rt_nrd_back_comp RT_NRD_BACK_COMP_SPV rt_nrd_back.comp
