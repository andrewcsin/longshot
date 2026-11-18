#!/bin/sh
# The reflection buffer's shaders (rt_refl_buf_lookup.frag, rt_refl_buf_count.comp, rt_refl_buf_trace.comp: vk_rt_refl_buf.cpp) into their committed headers (run in this folder after changing one):
#   sh rt_refl_buf_build.sh [path to glslangValidator]
# Headers of their own, apart from #727's (rt_refl_build.sh, rt_alpha_build.sh: the committed ones are not made again; ours is not #727's).
# rt_refl_buf_lookup.frag is not a program of its own: rt_refl_spirv.h links it into the game's lit fragment modules, so it is compiled for the same SPIR-V they are (1.6), with its names kept
# (the linker finds its entry and globals by name). It has no ray query, so one build serves every device.
G="${1:-glslangValidator}"

# build <source> <header's name before _spv.h> <variable> <defines...>
build() {
    src="$1"; header="$2"; var="$3"; shift 3
    "$G" -V --quiet --target-env vulkan1.3 "$@" --vn "$var" -o "${header}_spv.h" "$src" || exit 1
    sed -i 's/\r$//' "${header}_spv.h"   # (a header made on Windows has CRLF line ends: the repository's are LF)
}

build rt_refl_buf_lookup.frag rt_refl_buf_lookup_frag RT_REFL_BUF_LOOKUP_FRAG_SPV
build rt_refl_buf_count.comp rt_refl_buf_count_comp RT_REFL_BUF_COUNT_COMP_SPV
# The trace pass (rt_refl_buf_trace.comp), in the four builds the inline lookup has: FULL (opacity micromaps and position fetch), the plain one, ALPHA (the cut-outs' bits in the ray's loop) and ALPHA with
# position fetch; vk_rt_refl_buf.cpp picks as vk_rt_refl.cpp does (scene_alpha(), scene_cuts() with scene_position_fetch())
build rt_refl_buf_trace.comp rt_refl_buf_trace_comp RT_REFL_BUF_TRACE_COMP_SPV
build rt_refl_buf_trace.comp rt_refl_buf_trace_full_comp RT_REFL_BUF_TRACE_FULL_COMP_SPV -DFULL
build rt_refl_buf_trace.comp rt_refl_buf_trace_alpha_comp RT_REFL_BUF_TRACE_ALPHA_COMP_SPV -DALPHA
build rt_refl_buf_trace.comp rt_refl_buf_trace_alpha_fetch_comp RT_REFL_BUF_TRACE_ALPHA_FETCH_COMP_SPV -DALPHA -DFETCH
# The same with the hit's colour from the game's textures and the light grid's lights at the hit (-DHIT: rt_refl_buf_hit.glsl, rt_lights.glsl; the bindless table is set 1)
build rt_refl_buf_trace.comp rt_refl_buf_trace_hit_comp RT_REFL_BUF_TRACE_HIT_COMP_SPV -DHIT
build rt_refl_buf_trace.comp rt_refl_buf_trace_hit_full_comp RT_REFL_BUF_TRACE_HIT_FULL_COMP_SPV -DHIT -DFULL
build rt_refl_buf_trace.comp rt_refl_buf_trace_hit_alpha_comp RT_REFL_BUF_TRACE_HIT_ALPHA_COMP_SPV -DHIT -DALPHA
build rt_refl_buf_trace.comp rt_refl_buf_trace_hit_alpha_fetch_comp RT_REFL_BUF_TRACE_HIT_ALPHA_FETCH_COMP_SPV -DHIT -DALPHA -DFETCH
build rt_refl_buf_view.comp rt_refl_buf_view_comp RT_REFL_BUF_VIEW_COMP_SPV
build rt_refl_buf_weight.comp rt_refl_buf_weight_comp RT_REFL_BUF_WEIGHT_COMP_SPV
