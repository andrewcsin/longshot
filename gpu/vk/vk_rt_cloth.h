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
/// The capture of the swaying cloth (docs/ray-tracing.md, "The swaying cloth"): the draws whose vertex stage moves the position by a sine of a uniform are taken by transform feedback each frame, as the falling
/// leaves are, and their bottom levels follow the game's own vertex stage. RX_VK_RT_CLOTH=0 and the live word `cloth=0` turn it off (default ON since 2026-11-17: the owner ran it for three sessions; with it off nothing of it runs: no scan, no patched vertex stage, no capture; the cascades' and the pre-pass's draws alike)
bool fix_on();
/// 1: the program's vertex stage moves the position by a sine of a uniform-fed value (scanned: the programs translated in this run, and the program cache read once on a thread); 0: it does not; -1: not known yet
int flagged(uint64_t key, uint64_t variant);
/// The frame's budget: what one frame may take, and the answer for one draw (nearest first: the radius shrinks as the budget fills). `distance` metres from the camera, `triangles` of the draw. 0 taken, 1 too far, 2 over the cap
int admit(uint64_t frame, float distance, uint32_t triangles);
/// What happened to a draw the capture wanted: not ready (its capturing vertex stage is not made yet), or taken
void fix_not_ready();
/// A cut-out the capture did not take: its cut does not go with it (bits not made yet, a micromap device, the game draws none of it): the rest shape's note stands
void fix_cut_refused();
void fix_taken(uint32_t triangles, bool cascade, bool cut_out = false, uint64_t key = 0, uint64_t variant = 0);
/// (the preparation, vk_draw.cpp precompile_run) The program cache scanned once and the capture's vertex stages made of the flagged programs among the notes' (key, variant); how many are ready. 0 with the capture off
/// clothscan=1 (live word; RX_VK_RT_CLOTH_SCAN=1): only the programs whose sine is fed by a frame word (the wind and time block, Scan::frame_word) are the swaying cloth; default 0, the loose scan
bool scan_tight();
/// The preparation's class of a program: 1 fed by the frame's wind and time words, 0 by an object's own words alone (or not known)
int prepare_class(uint64_t key, uint64_t variant);
bool prepare_on();   // (RX_VK_RT_CLOTH_PREPARE=0: the preparation leaves the capture out; play's capture is not touched)
size_t prepare_run(const std::vector<std::pair<uint64_t, uint64_t>>& note_programs);
/// The line every 600 presents
void fix_report(uint64_t presents);
/// What the probe says of a program: "its vertex stage moves the position by a sine of ..." or "it has a joint attribute the skinned test did not take" or what was found instead; "" when the probe is off or the program was not seen drawn
std::string describe(uint64_t key);

}  // namespace mkwvk::rt::cloth
