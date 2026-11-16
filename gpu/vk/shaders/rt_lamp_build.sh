#!/bin/sh
# The lamp shadows' shader into its committed headers (run in this folder after changing it):
#   sh rt_lamp_build.sh [path to glslangValidator]
# rt_lamp_visibility.frag is not a program of its own: rt_lamp_spirv.h links it into the game's lit fragment modules, so it is
# compiled for the same SPIR-V they are (1.6), with its names kept (the linker finds its entry and globals by name). Two builds:
# FULL with the opacity micromap extension (a device that has it: vk_rt_lamps.cpp picks), and the basic one without.
G="${1:-glslangValidator}"
"$G" -V --quiet --target-env vulkan1.3 -DFULL --vn RT_LAMP_VISIBILITY_FRAG_SPV -o rt_lamp_visibility_frag_spv.h rt_lamp_visibility.frag || exit 1
"$G" -V --quiet --target-env vulkan1.3 --vn RT_LAMP_VISIBILITY_BASIC_FRAG_SPV -o rt_lamp_visibility_basic_frag_spv.h rt_lamp_visibility.frag || exit 1
