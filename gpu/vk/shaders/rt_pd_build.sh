#!/bin/sh
# The path-traced mode's denoiser (rt_pd.comp: vk_rt_path.cpp, rt_pd_policy.h) into its committed headers (run in this folder after changing it):
#   sh rt_pd_build.sh [path to glslangValidator]
# Headers of their own, apart from the other parts'. Three builds of the one file: the temporal pass, one step of the filter, the composition.
G="${1:-glslangValidator}"

build() {
    header="$1"; var="$2"; shift 2
    "$G" -V --quiet --target-env vulkan1.3 "$@" --vn "$var" -o "${header}_spv.h" rt_pd.comp || exit 1
    sed -i 's/\r$//' "${header}_spv.h"   # (a header made on Windows has CRLF line ends: the repository's are LF)
}

build rt_pd_temporal_comp RT_PD_TEMPORAL_COMP_SPV -DTEMPORAL
build rt_pd_atrous_comp RT_PD_ATROUS_COMP_SPV -DATROUS
build rt_pd_compose_comp RT_PD_COMPOSE_COMP_SPV -DCOMPOSE
