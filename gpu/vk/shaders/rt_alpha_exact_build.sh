#!/bin/sh
# The ray tracing shaders' ALPHA + EXACT variants into their headers (run in this folder after changing rt_alpha.glsl or the shaders' EXACT parts):
#   sh rt_alpha_exact_build.sh [path to glslangValidator]
# EXACT: a candidate in a cell the cut-outs' baked bits cover is looked at in the game's texture (rt_alpha_exact_math.h, vk_rt_alphax.cpp). Headers of their own: rt_alpha_build.sh's
# are not made again (the shaders without EXACT are what they were).
G="${1:-G:/VulkanSDK/Bin/glslangValidator.exe}"

# build <source> <header's name before _spv.h> <variable> <defines...>
build() {
    src="$1"; header="$2"; var="$3"; shift 3
    "$G" -V --quiet --target-env vulkan1.3 "$@" --vn "$var" -o "${header}_spv.h" "$src" || exit 1
    sed -i 's/\r$//' "${header}_spv.h"   # (a header made on Windows has CRLF line ends: the repository's are LF)
}

build rt_ao_trace.comp rt_ao_trace_rq_alpha_drop_comp RT_AO_TRACE_RQ_ALPHA_DROP_COMP_SPV -DRAY_QUERY -DALPHA -DSUNDROP
build rt_ao_trace.comp rt_ao_trace_rq_alpha_exact_comp RT_AO_TRACE_RQ_ALPHA_EXACT_COMP_SPV -DRAY_QUERY -DALPHA -DEXACT
build rt_gi_trace.comp rt_gi_trace_alpha_exact_comp RT_GI_TRACE_ALPHA_EXACT_COMP_SPV -DTLAS -DALPHA -DEXACT
build rt_gi_trace.comp rt_gi_trace_alpha_exact_fetch_comp RT_GI_TRACE_ALPHA_EXACT_FETCH_COMP_SPV -DTLAS -DALPHA -DEXACT -DFETCH
