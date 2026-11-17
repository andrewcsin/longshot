// The cloth probe (docs/ray-tracing.md, "The cloth probe"; RX_VK_RT_CLOTH_PROBE=1): why do the Market's banners, bunting and ropes stand still in the top level? Either their vertex stage moves the position
// by a sine of a time or wind word (the scene reads the vertex buffer's rest shape: rt_cloth_scan.h finds it in the SPIR-V), or they are bone-driven with a layout the skinned test did not take (an
// integer joint attribute on a draw placed as a static model). No behaviour: this only says what it finds, once per program, once in 600 presents, and for the instance under the path mode's probe.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace mkwvk::rt::cloth {

bool on();
/// What the scene knows of a draw it took as a static model (not skinned): the program, its triangles, which pass drew it, and the attributes
struct DrawFacts {
    uint64_t key = 0, variant = 0;
    uint32_t triangles = 0;
    int pass = 0;               // (0 the pre-pass, 1 a sun cascade, 2 the static shadow map)
    uint32_t nvattr = 0;        // (the draw's attributes)
    int int_attr = -1;          // (the first attribute after the position with an integer format (a joint index): its number; -1 none)
    uint32_t int_fmt = 0;
    int bone_block = -1;        // (3 or 4 where the vertex stage's uniform block there is a multiple of 48 bytes, the skinned test's palette; -1 none)
};
void note_draw(const DrawFacts& d);
/// The scene, for a program translated in this run: its vertex stage's SPIR-V
void program_translated(uint64_t key, uint64_t variant, const std::vector<uint32_t>& vertex_spirv);
/// The scene, at the end of each present: the line every 600 presents
void end_frame(uint64_t presents);
/// What the probe says of a program: "its vertex stage moves the position by a sine of ..." or "it has a joint attribute the skinned test did not take" or what was found instead; "" when the probe is off or the program was not seen drawn
std::string describe(uint64_t key);

}  // namespace mkwvk::rt::cloth
