#!/bin/sh
# The sun probes' pass (rt_scene_who.comp: vk_rt_scene_who.cpp) into its committed header (run in this folder after changing the shader or rt_ao_common.glsl):
#   sh rt_scene_who_build.sh [path to glslangValidator]
# A header of its own, apart from the other parts' (this does not touch the committed ones).
G="${1:-glslangValidator}"
"$G" -V --quiet --target-env vulkan1.3 --vn RT_SCENE_WHO_COMP_SPV -o rt_scene_who_comp_spv.h rt_scene_who.comp || exit 1
sed -i 's/\r$//' rt_scene_who_comp_spv.h   # (a header made on Windows has CRLF line ends: the repository's are LF)
