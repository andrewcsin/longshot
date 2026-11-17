#!/bin/sh
# The flip-book flame sprites' emission job (rt_flame_emit.comp: vk_rt_scene.cpp) into its committed header (run in this folder after changing it):
#   sh rt_flame_emit_build.sh [path to glslangValidator]
G="${1:-glslangValidator}"
"$G" -V --quiet --target-env vulkan1.3 --vn RT_FLAME_EMIT_COMP_SPV -o rt_flame_emit_comp_spv.h rt_flame_emit.comp || exit 1
sed -i 's/\r$//' rt_flame_emit_comp_spv.h   # (a header made on Windows has CRLF line ends: the repository's are LF)
