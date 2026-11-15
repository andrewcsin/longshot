#!/bin/sh
# The mask part's shaders compiled to their committed headers (run in gpu/vk/shaders; GLSLANG: glslangValidator)
G="${GLSLANG:-/g/VulkanSDK/Bin/glslangValidator.exe}"
set -e
"$G" -V --target-env vulkan1.3 --vn RT_AO_TRACE_COMP_SPV -o rt_ao_trace_comp_spv.h rt_ao_trace.comp
"$G" -V --target-env vulkan1.3 -DRAY_QUERY -DOMM --vn RT_AO_TRACE_RQ_COMP_SPV -o rt_ao_trace_rq_comp_spv.h rt_ao_trace.comp
"$G" -V --target-env vulkan1.3 -DRAY_QUERY --vn RT_AO_TRACE_RQ_PLAIN_COMP_SPV -o rt_ao_trace_rq_plain_comp_spv.h rt_ao_trace.comp
"$G" -V --target-env vulkan1.3 --vn RT_AO_TEMPORAL_COMP_SPV -o rt_ao_temporal_comp_spv.h rt_ao_temporal.comp
"$G" -V --target-env vulkan1.3 --vn RT_AO_APPLY_COMP_SPV -o rt_ao_apply_comp_spv.h rt_ao_apply.comp
"$G" -V --target-env vulkan1.3 --vn RT_AO_SSAO_COMP_SPV -o rt_ao_ssao_comp_spv.h rt_ao_ssao.comp
