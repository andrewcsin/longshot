#!/bin/sh
# The lantern lights' passes (rt_di.comp, rt_di_up.comp: vk_rt_di.cpp) into their committed headers (run in this folder after changing a shader or rt_alpha.glsl or rt_lights.glsl):
#   sh rt_di_build.sh [path to glslangValidator]
# Headers of their own, apart from the other parts' (rt_show_build.sh, rt_gi_build.sh, rt_alpha_build.sh ..., which this does not touch: the committed ones are not made again).
# The first pass has three builds, as the Lamps view's has: as it is, OMM (a device with opacity micromaps) and ALPHA (no micromaps and RX_VK_RT_ALPHA=1: the cut-outs' baked
# bits are tested in the ray's loop, rt_alpha.glsl); vk_rt_di.cpp picks. The second has one.
G="${1:-glslangValidator}"

# build <source> <header's name before _spv.h> <variable> <defines...>
build() {
    src="$1"; header="$2"; var="$3"; shift 3
    "$G" -V --quiet --target-env vulkan1.3 "$@" --vn "$var" -o "${header}_spv.h" "$src" || exit 1
    sed -i 's/\r$//' "${header}_spv.h"   # (a header made on Windows has CRLF line ends: the repository's are LF)
}

build rt_di.comp rt_di_comp RT_DI_COMP_SPV
build rt_di.comp rt_di_omm_comp RT_DI_OMM_COMP_SPV -DOMM
build rt_di.comp rt_di_alpha_comp RT_DI_ALPHA_COMP_SPV -DALPHA
build rt_di_up.comp rt_di_up_comp RT_DI_UP_COMP_SPV
