#!/bin/sh
# Global illumination's trace pass with the hit's colour and our lights (rt_gi_trace.comp -DGIHIT, rt_gi_hit.glsl, rt_refl_buf_hit.glsl; vk_rt_gi_hit.cpp, RX_VK_RT_GI_HIT) into its headers
# (run in this folder after changing one of them):
#   sh rt_gi_hit_build.sh [path to glslangValidator]
# Headers of their own, ours: #727's committed ones (rt_gi_build.sh) and the ALPHA ones (rt_alpha_build.sh, rt_alpha_exact_build.sh) are never made again. One for each build the scene
# needs: the plain top level (no micromaps, no ALPHA), FULL (micromaps and position fetch), ALPHA and ALPHA with position fetch, ALPHA with the exact test and the same with position fetch,
# and the last without the recipe (-DGIHIT_LITE: the one texture, the cards and the ground; RX_VK_RT_GI_HIT=lite), for the cost's comparison on the device that has this build.
G="${1:-G:/VulkanSDK/Bin/glslangValidator.exe}"

# build <header's name before _spv.h> <variable> <defines...>
build() {
    header="$1"; var="$2"; shift 2
    "$G" -V --quiet --target-env vulkan1.3 -DTLAS -DGIHIT "$@" --vn "$var" -o "${header}_spv.h" rt_gi_trace.comp || exit 1
    sed -i 's/\r$//' "${header}_spv.h"   # (a header made on Windows has CRLF line ends: the repository's are LF)
}

build rt_gi_trace_hit_rq_comp RT_GI_TRACE_HIT_RQ_COMP_SPV
build rt_gi_trace_hit_full_comp RT_GI_TRACE_HIT_FULL_COMP_SPV -DFULL
build rt_gi_trace_hit_alpha_comp RT_GI_TRACE_HIT_ALPHA_COMP_SPV -DALPHA
build rt_gi_trace_hit_alpha_fetch_comp RT_GI_TRACE_HIT_ALPHA_FETCH_COMP_SPV -DALPHA -DFETCH
build rt_gi_trace_hit_alpha_exact_comp RT_GI_TRACE_HIT_ALPHA_EXACT_COMP_SPV -DALPHA -DEXACT
build rt_gi_trace_hit_alpha_exact_fetch_comp RT_GI_TRACE_HIT_ALPHA_EXACT_FETCH_COMP_SPV -DALPHA -DEXACT -DFETCH
build rt_gi_trace_hit_alpha_exact_fetch_lite_comp RT_GI_TRACE_HIT_ALPHA_EXACT_FETCH_LITE_COMP_SPV -DALPHA -DEXACT -DFETCH -DGIHIT_LITE
