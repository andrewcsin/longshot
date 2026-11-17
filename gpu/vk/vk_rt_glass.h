// Window glass that lets rays through (vk_rt_glass.cpp, rt_glass_policy.h, docs/ray-tracing.md, Emission and openings). The scene makes an instance of a window program with instance mask 0
// while the live word `glasspass=all` says so; the emitters tell which programs are windows.
#pragma once

#include <cstdint>

namespace mkwvk::rt::glass {

/// The emitters (vk_rt_emitters.cpp pane_draw): a program whose flat panes are windows (a lit draw whose colour depends on the view), glowing now or not
void note_program(uint64_t program);
/// The scene, once a frame (vk_rt_scene.cpp scene_tlas): the control file's words are read; whether anything that sets an instance's mask changed since the frame before (the word, the
/// extra programs, a window program found), so that the instance store writes its rows again
bool poll();
/// The scene, for each instance it makes: it has mask 0 (the glass of a window program, under `glasspass=all`). Counted for the status line
bool passes(uint64_t program);
/// The status line, every 600 presents: `vk: rt glass: ...`
void report();

}  // namespace mkwvk::rt::glass
