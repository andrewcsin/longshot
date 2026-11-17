#!/bin/sh
# The path-traced mode's shaders (rt_pt.comp, rt_pt_median.comp, rt_pt_luma.comp: vk_rt_path.cpp) into their committed headers (run in this folder after changing one or rt_alpha.glsl):
#   sh rt_pt_build.sh [path to glslangValidator]
# Headers of their own, apart from the other parts' (the committed ones are not made again). rt_pt.comp has three builds: as it is, OMM (a device with opacity micromaps) and ALPHA (no micromaps and
# RX_VK_RT_ALPHA=1: the cut-outs' baked bits are tested in the ray's loop, rt_alpha.glsl); vk_rt_path.cpp picks as vk_rt_di_def.cpp does.
G="${1:-glslangValidator}"

# build <source> <header's name before _spv.h> <variable> <defines...>
build() {
    src="$1"; header="$2"; var="$3"; shift 3
    "$G" -V --quiet --target-env vulkan1.3 "$@" --vn "$var" -o "${header}_spv.h" "$src" || exit 1
    sed -i 's/\r$//' "${header}_spv.h"   # (a header made on Windows has CRLF line ends: the repository's are LF)
}

build rt_pt.comp rt_pt_comp RT_PT_COMP_SPV
build rt_pt.comp rt_pt_omm_comp RT_PT_OMM_COMP_SPV -DOMM
build rt_pt.comp rt_pt_alpha_comp RT_PT_ALPHA_COMP_SPV -DALPHA
build rt_pt_median.comp rt_pt_median_comp RT_PT_MEDIAN_COMP_SPV
build rt_pt_luma.comp rt_pt_luma_comp RT_PT_LUMA_COMP_SPV
# P3, the bounce (-DBOUNCE: a surface the sky term's ray meets is lit and sends its light back; -DFETCH gives it its triangle's normal): as the reflection buffer's pass has them, FULL (micromaps and position fetch), plain,
# ALPHA with and without position fetch; and each with the hit's colour from the game's textures (-DHIT: rt_refl_buf_hit.glsl, the bindless table in set 1)
build rt_pt.comp rt_pt_bounce_comp RT_PT_BOUNCE_COMP_SPV -DBOUNCE
build rt_pt.comp rt_pt_bounce_full_comp RT_PT_BOUNCE_FULL_COMP_SPV -DBOUNCE -DFULL
build rt_pt.comp rt_pt_bounce_alpha_comp RT_PT_BOUNCE_ALPHA_COMP_SPV -DBOUNCE -DALPHA
build rt_pt.comp rt_pt_bounce_alpha_fetch_comp RT_PT_BOUNCE_ALPHA_FETCH_COMP_SPV -DBOUNCE -DALPHA -DFETCH
build rt_pt.comp rt_pt_hit_comp RT_PT_HIT_COMP_SPV -DBOUNCE -DHIT
build rt_pt.comp rt_pt_hit_full_comp RT_PT_HIT_FULL_COMP_SPV -DBOUNCE -DHIT -DFULL
build rt_pt.comp rt_pt_hit_alpha_comp RT_PT_HIT_ALPHA_COMP_SPV -DBOUNCE -DHIT -DALPHA
build rt_pt.comp rt_pt_hit_alpha_fetch_comp RT_PT_HIT_ALPHA_FETCH_COMP_SPV -DBOUNCE -DHIT -DALPHA -DFETCH
# the late layers' marker: the guide's flags taken out under the pixels a blended lit draw touched (latekeep=1)
build rt_pt_mark.comp rt_pt_mark_comp RT_PT_MARK_COMP_SPV
# the late layers: the scene's colour copied before the first late draw and before the pass, and the last pass that takes a late draw's change over into the mode's colour (latecopy)
build rt_pt_copy.comp rt_pt_copy_comp RT_PT_COPY_COMP_SPV
build rt_pt_copy_guide.comp rt_pt_copy_guide_comp RT_PT_COPY_GUIDE_COMP_SPV
build rt_pt_pixel.comp rt_pt_pixel_comp RT_PT_PIXEL_COMP_SPV
build rt_pt_albedo.comp rt_pt_albedo_comp RT_PT_ALBEDO_COMP_SPV
build rt_pt_late.comp rt_pt_late_comp RT_PT_LATE_COMP_SPV
# the exact test of the cut-outs' candidates in the game's texture (sunalpha=exact), the hit's builds with it: rt_alpha_exact_build.sh's way, the bindless table as set 1
build rt_pt.comp rt_pt_hit_alpha_exact_comp RT_PT_HIT_ALPHA_EXACT_COMP_SPV -DBOUNCE -DHIT -DALPHA -DEXACT
build rt_pt.comp rt_pt_hit_alpha_exact_fetch_comp RT_PT_HIT_ALPHA_EXACT_FETCH_COMP_SPV -DBOUNCE -DHIT -DALPHA -DEXACT -DFETCH
# the measured emission: the slots' sums folded into their running means, one thread a slot, after the pass (emismeasure)
build rt_pt_slots.comp rt_pt_slots_comp RT_PT_SLOTS_COMP_SPV
