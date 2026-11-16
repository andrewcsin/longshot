#!/bin/sh
# The textured hits' debug picture (rt_hit_debug.comp, RX_VK_RT_HIT=1, RX_VK_RT_DEBUG=hitc | hitu) into its headers (run in this folder after changing it):
#   sh rt_hit_build.sh [path to glslangValidator]
# ALPHA is the build for a device with no opacity micromaps and RX_VK_RT_ALPHA=1: the cut-outs' bits are tested in the ray's loop (rt_alpha.glsl).
# rt_hit_cardsuv.comp keeps a mesh draw's cards' coordinates for the hit shader (vk_rt_hitmesh.cpp).
# Headers of their own, apart from the other parts' (rt_scene_build.sh, rt_alpha_build.sh, which this does not touch).
G="${1:-G:/VulkanSDK/Bin/glslangValidator.exe}"

# build <source> <header's name before _spv.h> <variable> <defines...>
build() {
    src="$1"; header="$2"; var="$3"; shift 3
    "$G" -V --quiet --target-env vulkan1.3 "$@" --vn "$var" -o "${header}_spv.h" "$src" || exit 1
    sed -i 's/\r$//' "${header}_spv.h"   # (a header made on Windows has CRLF line ends: the repository's are LF)
}

build rt_hit_debug.comp rt_hit_debug_comp RT_HIT_DEBUG_COMP_SPV
build rt_hit_debug.comp rt_hit_debug_alpha_comp RT_HIT_DEBUG_ALPHA_COMP_SPV -DALPHA
build rt_hit_cardsuv.comp rt_hit_cardsuv_comp RT_HIT_CARDSUV_COMP_SPV
# rt_terrain_holes.comp bakes a terrain patch's holes into bits (vk_rt_holes.cpp).
build rt_terrain_holes.comp rt_terrain_holes_comp RT_TERRAIN_HOLES_COMP_SPV
