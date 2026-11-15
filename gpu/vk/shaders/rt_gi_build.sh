#!/bin/sh
# (longshot-rt) The global illumination's shaders into their committed headers (run in this folder after changing a .comp):
#   sh rt_gi_build.sh [path to glslangValidator]
G="${1:-G:/VulkanSDK/Bin/glslangValidator.exe}"
for n in trace temporal atrous upsample capture apply cache; do
    U=$(echo "RT_GI_${n}_COMP_SPV" | tr a-z A-Z)
    "$G" -V --quiet --target-env vulkan1.3 --vn "$U" -o "rt_gi_${n}_comp_spv.h" "rt_gi_${n}.comp" || exit 1
done
"$G" -V --quiet --target-env vulkan1.3 -DTLAS --vn RT_GI_TRACE_RQ_COMP_SPV -o rt_gi_trace_rq_comp_spv.h rt_gi_trace.comp || exit 1
"$G" -V --quiet --target-env vulkan1.3 -DTLAS -DFULL --vn RT_GI_TRACE_FULL_COMP_SPV -o rt_gi_trace_full_comp_spv.h rt_gi_trace.comp || exit 1
