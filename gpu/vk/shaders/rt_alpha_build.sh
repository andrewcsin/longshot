#!/bin/sh
# The ray tracing shaders' ALPHA variants into their headers (run in this folder after changing rt_alpha.glsl or the shaders' ALPHA parts):
#   sh rt_alpha_build.sh [path to glslangValidator]
# ALPHA is the build for a device with no opacity micromaps: the cut-outs' baked bits are tested in the ray's loop (rt_alpha.glsl,
# vk_rt_hit.cpp). FETCH adds the hit's triangle (VK_KHR_ray_tracing_position_fetch). They are headers of their own, apart from the
# other parts' (rt_ao_build.sh, rt_gi_build.sh, rt_refl_build.sh, which this does not touch: the committed ones are not made again).
# rt_refl_lookup.frag is linked into the game's lit modules (rt_refl_spirv.h): compiled as rt_refl_build.sh does, its names kept.
G="${1:-G:/VulkanSDK/Bin/glslangValidator.exe}"

# build <source> <header's name before _spv.h> <variable> <defines...>
build() {
    src="$1"; header="$2"; var="$3"; shift 3
    "$G" -V --quiet --target-env vulkan1.3 "$@" --vn "$var" -o "${header}_spv.h" "$src" || exit 1
    sed -i 's/\r$//' "${header}_spv.h"   # (a header made on Windows has CRLF line ends: the repository's are LF)
}

build rt_ao_trace.comp rt_ao_trace_rq_alpha_comp RT_AO_TRACE_RQ_ALPHA_COMP_SPV -DRAY_QUERY -DALPHA
build rt_hit_uvhash.comp rt_hit_uvhash_comp RT_HIT_UVHASH_COMP_SPV
build rt_gi_trace.comp rt_gi_trace_alpha_comp RT_GI_TRACE_ALPHA_COMP_SPV -DTLAS -DALPHA
build rt_gi_trace.comp rt_gi_trace_alpha_fetch_comp RT_GI_TRACE_ALPHA_FETCH_COMP_SPV -DTLAS -DALPHA -DFETCH
build rt_scene_debug.comp rt_scene_debug_alpha_comp RT_SCENE_DEBUG_ALPHA_COMP_SPV -DALPHA
build rt_scene_debug.comp rt_scene_debug_alpha_fetch_comp RT_SCENE_DEBUG_ALPHA_FETCH_COMP_SPV -DALPHA -DFETCH
build rt_refl_lookup.frag rt_refl_lookup_alpha_frag RT_REFL_LOOKUP_ALPHA_FRAG_SPV -DALPHA
build rt_refl_lookup.frag rt_refl_lookup_alpha_views_frag RT_REFL_LOOKUP_ALPHA_VIEWS_FRAG_SPV -DALPHA -DVIEWS
build rt_refl_lookup.frag rt_refl_lookup_alpha_fetch_frag RT_REFL_LOOKUP_ALPHA_FETCH_FRAG_SPV -DALPHA -DFETCH
build rt_refl_lookup.frag rt_refl_lookup_alpha_fetch_views_frag RT_REFL_LOOKUP_ALPHA_FETCH_VIEWS_FRAG_SPV -DALPHA -DFETCH -DVIEWS
