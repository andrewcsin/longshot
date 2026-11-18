#!/bin/sh
# The fog volume's store fill pass into its header (run in this folder after changing rt_volume_fill.comp): sh rt_volume_build.sh [path to glslangValidator]
G="${1:-glslangValidator}"
"$G" -V --quiet --target-env vulkan1.3 --vn RT_VOLUME_FILL_COMP_SPV -o rt_volume_fill_comp_spv.h rt_volume_fill.comp || exit 1
sed -i 's/\r$//' rt_volume_fill_comp_spv.h
"$G" -V --quiet --target-env vulkan1.3 --vn RT_VOLUME_CHECK_COMP_SPV -o rt_volume_check_comp_spv.h rt_volume_check.comp || exit 1
sed -i 's/\r$//' rt_volume_check_comp_spv.h
"$G" -V --quiet --target-env vulkan1.3 --vn RT_VOLUME_CAL_COMP_SPV -o rt_volume_cal_comp_spv.h rt_volume_cal.comp || exit 1
sed -i 's/\r$//' rt_volume_cal_comp_spv.h
