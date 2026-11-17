#!/bin/sh
# The flame meshes' colour measurement (rt_flame_measure.comp: vk_rt_path.cpp flame_measure_hook) into its committed headers (run in this folder after changing it):
#   sh rt_flame_measure_build.sh [path to glslangValidator]
# Two: for a scene colour of 10 + 11 + 11 bits and, with -DRGBA16F, for a particle layer of half floats.
G="${1:-glslangValidator}"
"$G" -V --quiet --target-env vulkan1.3 --vn RT_FLAME_MEASURE_COMP_SPV -o rt_flame_measure_comp_spv.h rt_flame_measure.comp || exit 1
"$G" -V --quiet --target-env vulkan1.3 -DRGBA16F --vn RT_FLAME_MEASURE16_COMP_SPV -o rt_flame_measure16_comp_spv.h rt_flame_measure.comp || exit 1
sed -i 's/\r$//' rt_flame_measure_comp_spv.h rt_flame_measure16_comp_spv.h   # (a header made on Windows has CRLF line ends: the repository's are LF)
