#!/bin/sh
# The Ray tracing: view row's own pictures (rt_show_term.comp: AO and Sun shadows, rt_show_lamps.comp: Lamps) into their committed headers
# (run in this folder after changing a shader or rt_alpha.glsl or rt_lights.glsl):
#   sh rt_show_build.sh [path to glslangValidator]
# Headers of their own, apart from the other parts' (rt_ao_build.sh, rt_gi_build.sh, rt_refl_build.sh, rt_scene_build.sh, rt_alpha_build.sh,
# which this does not touch: the committed ones are not made again). The lamps' picture has three builds, as the AO's rays have:
# as it is, OMM (a device with opacity micromaps) and ALPHA (no micromaps and RX_VK_RT_ALPHA=1: the cut-outs' bits are tested in the ray's
# loop, rt_alpha.glsl); vk_rt_show.cpp picks.
G="${1:-glslangValidator}"

# build <source> <header's name before _spv.h> <variable> <defines...>
build() {
    src="$1"; header="$2"; var="$3"; shift 3
    "$G" -V --quiet --target-env vulkan1.3 "$@" --vn "$var" -o "${header}_spv.h" "$src" || exit 1
    sed -i 's/\r$//' "${header}_spv.h"   # (a header made on Windows has CRLF line ends: the repository's are LF)
}

build rt_show_term.comp rt_show_term_comp RT_SHOW_TERM_COMP_SPV
build rt_show_lamps.comp rt_show_lamps_comp RT_SHOW_LAMPS_COMP_SPV
build rt_show_lamps.comp rt_show_lamps_omm_comp RT_SHOW_LAMPS_OMM_COMP_SPV -DOMM
build rt_show_lamps.comp rt_show_lamps_alpha_comp RT_SHOW_LAMPS_ALPHA_COMP_SPV -DALPHA
