#!/bin/sh
# The path-traced mode's shaders (rt_pt.comp, rt_pt_median.comp, rt_pt_luma.comp: vk_rt_path.cpp) into their committed headers (run in this folder after changing one or rt_alpha.glsl):
#   sh rt_pt_build.sh [path to glslangValidator]
# Headers of their own, apart from the other parts' (the committed ones are not made again). rt_pt.comp has three builds: as it is, OMM (a device with opacity micromaps) and ALPHA (no micromaps and
# RX_VK_RT_ALPHA=1: the cut-outs' baked bits are tested in the ray's loop, rt_alpha.glsl); vk_rt_path.cpp picks as vk_rt_di_def.cpp does.
G="${1:-glslangValidator}"

# build <source> <header's name before _spv.h> <variable> <defines...>
build() {
    src="$1"; header="$2"; var="$3"; shift 3
    "$G" -V --quiet --target-env vulkan1.3 "$@" --vn "$var" -o "${header}_spv.h" "$src" || exit 1
    sed -i 's/\r$//' "${header}_spv.h"   # (a header made on Windows has CRLF line ends: the repository's are LF)
}

build rt_pt.comp rt_pt_comp RT_PT_COMP_SPV
build rt_pt.comp rt_pt_omm_comp RT_PT_OMM_COMP_SPV -DOMM
build rt_pt.comp rt_pt_alpha_comp RT_PT_ALPHA_COMP_SPV -DALPHA
build rt_pt_median.comp rt_pt_median_comp RT_PT_MEDIAN_COMP_SPV
build rt_pt_luma.comp rt_pt_luma_comp RT_PT_LUMA_COMP_SPV
