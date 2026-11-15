#!/bin/sh
# (longshot-rt) The reflections' shaders into their committed headers (run in this folder after changing one):
#   sh rt_refl_build.sh [path to glslangValidator]
# rt_refl_lookup.frag is not a program of its own: rt_refl_spirv.h links it into the game's lit fragment modules, so it is
# compiled for the same SPIR-V they are (1.6), with its names kept (the linker finds its entry and globals by name).
G="${1:-G:/VulkanSDK/Bin/glslangValidator.exe}"
# (four builds: FULL with the opacity micromap and position fetch extensions, for a device that has both; VIEWS with the
# stores of the debug pictures)
"$G" -V --quiet --target-env vulkan1.3 -DFULL --vn RT_REFL_LOOKUP_FRAG_SPV -o rt_refl_lookup_frag_spv.h rt_refl_lookup.frag || exit 1
"$G" -V --quiet --target-env vulkan1.3 -DFULL -DVIEWS --vn RT_REFL_LOOKUP_VIEWS_FRAG_SPV -o rt_refl_lookup_views_frag_spv.h rt_refl_lookup.frag || exit 1
"$G" -V --quiet --target-env vulkan1.3 --vn RT_REFL_LOOKUP_BASIC_FRAG_SPV -o rt_refl_lookup_basic_frag_spv.h rt_refl_lookup.frag || exit 1
"$G" -V --quiet --target-env vulkan1.3 -DVIEWS --vn RT_REFL_LOOKUP_BASIC_VIEWS_FRAG_SPV -o rt_refl_lookup_basic_views_frag_spv.h rt_refl_lookup.frag || exit 1
for n in capture debug; do
    U=$(echo "RT_REFL_${n}_COMP_SPV" | tr a-z A-Z)
    "$G" -V --quiet --target-env vulkan1.3 --vn "$U" -o "rt_refl_${n}_comp_spv.h" "rt_refl_${n}.comp" || exit 1
done
