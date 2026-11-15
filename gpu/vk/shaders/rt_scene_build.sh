#!/bin/sh
# The scene part's shaders compiled to their committed headers (run in gpu/vk/shaders; GLSLANG: glslangValidator)
G="${GLSLANG:-/g/VulkanSDK/Bin/glslangValidator.exe}"
set -e
"$G" -V --target-env vulkan1.3 --vn RT_SCENE_CUT_COMP_SPV -o rt_scene_cut_comp_spv.h rt_scene_cut.comp
"$G" -V --target-env vulkan1.3 -DHOLES --vn RT_SCENE_CUT_HOLES_COMP_SPV -o rt_scene_cut_holes_comp_spv.h rt_scene_cut.comp
"$G" -V --target-env vulkan1.3 --vn RT_SCENE_DEBUG_COMP_SPV -o rt_scene_debug_comp_spv.h rt_scene_debug.comp
"$G" -V --target-env vulkan1.3 -DFULL --vn RT_SCENE_DEBUG_FULL_COMP_SPV -o rt_scene_debug_full_comp_spv.h rt_scene_debug.comp
"$G" -V --target-env vulkan1.3 --vn RT_SCENE_EMISSION_COMP_SPV -o rt_scene_emission_comp_spv.h rt_scene_emission.comp
"$G" -V --target-env vulkan1.3 --vn RT_SCENE_MEAN_COMP_SPV -o rt_scene_mean_comp_spv.h rt_scene_mean.comp
"$G" -V --target-env vulkan1.3 --vn RT_SCENE_MEAN_ARRAY_COMP_SPV -o rt_scene_mean_array_comp_spv.h rt_scene_mean_array.comp
"$G" -V --target-env vulkan1.3 --vn RT_SCENE_MEAN_GROUND_COMP_SPV -o rt_scene_mean_ground_comp_spv.h rt_scene_mean_ground.comp
"$G" -V --target-env vulkan1.3 --vn RT_SCENE_MESH_COMP_SPV -o rt_scene_mesh_comp_spv.h rt_scene_mesh.comp
"$G" -V --target-env vulkan1.3 --vn RT_SCENE_OMM_COMP_SPV -o rt_scene_omm_comp_spv.h rt_scene_omm.comp
"$G" -V --target-env vulkan1.3 -DSHAPE --vn RT_SCENE_OMM_SHAPE_COMP_SPV -o rt_scene_omm_shape_comp_spv.h rt_scene_omm.comp
"$G" -V --target-env vulkan1.3 --vn RT_SCENE_SKIN_COMP_SPV -o rt_scene_skin_comp_spv.h rt_scene_skin.comp
"$G" -V --target-env vulkan1.3 --vn RT_SCENE_TERRAIN_COMP_SPV -o rt_scene_terrain_comp_spv.h rt_scene_terrain.comp
