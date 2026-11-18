// The casters' census and what each instance of the top level was made from, for the path mode's probe (docs/ray-tracing.md, "The casters' census"; RX_VK_RT_CASTER_CENSUS=1). No behaviour:
// the scene tells it what it places, it counts and answers. The comparison is rt_caster_census.h's.
#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "rt_caster_census.h"
#include "rt_kept_policy.h"

namespace mkwvk::rt::casters {

/// RX_VK_RT_CASTER_CENSUS=1: the census is on (every 600 presents one frame has every kept caster looked at again, and the tally is logged)
bool on();
/// Whether the scene should tell what it places: the census is on or the path mode's probe is (vk_rt_glass.h probing)
bool wanted();
/// The scene, once a frame: whether the path-traced mode runs (the kept-class status is kept and logged while it does)
void set_status(bool path_mode);
/// The live words keptclass=0|1 and keepall=1|0 (rt_kept_policy.h): the path mode's control file (RX_VK_RT_PT_CTL) is read every 30 presents, the environment (RX_VK_RT_KEPTCLASS) at the start. Returns true when
/// keptclass changed (the store's rows are written again)
bool poll(uint64_t presents);
bool keptclass();
/// The live word cloth=0|1 (the same file): -1 when it was not said
int cloth_word();
/// The live word clothscan=0|1 (the same file): -1 when it was not said
int clothscan_word();
/// The live word warpfree=0|1 (the same file): -1 when it was not said
int warpfree_word();
int clothkeep_word();
int jumpclear_word();
int idlekeep_word();
int vramline_word();
int glassintake_word();
int budgetkeep_word();
int hulls_word();
int clothkey_word();
int roomrule_word();
int blascompact_word();
int cascut_word();
int preupgrade_word();   // (-1 when not said)
/// The live word keptgone=0|1: -1 when it was not said
int keptgone_word();
/// The live word keptswap=0|1: -1 when it was not said
int keptswap_word();
/// A keepall word written since the last call: 1 mark every remembered model as the preload set, 0 put them back, -1 nothing new
int take_keepall();
/// The scene, at the start of a frame's top level: the frame is a collecting one (the store writes every row again this frame: one frame of 600)
bool begin(uint64_t presents);
/// The scene, for each instance that is the camera's (a static or cut-out draw of the pre-pass) or a caster of `source` (-1: the camera's). `seen`: the frame the camera last drew it (a remembered model's age)
void note(uint32_t row, int source, const Item& item, uint64_t seen, bool shown = false);
/// A mesh-shader draw's instance (a cascade's cards or solid draw, or the camera's: source -1): it has no object block or matrix
void note_mesh(uint32_t row, int source, uint32_t triangles, uint32_t mask, uint64_t program);
/// The scene, right after it placed a swaying-cloth draw taken by transform feedback as instance `row`: the probe says so
void mark_captured(uint32_t row, int cut = 0);   // (cut: 0 solid note, 1 a cut-out with its bits, 2 a cut-out without bits, 3 kept from its last capture)
/// The scene, in a collecting frame: one of the static shadow map's casters (placed or not), by kind (rt_caster_census.h StaticKind), its triangles, whether a material slot is known for its geometry and
/// whether it carries a cut-out's records
void note_static(int kind, uint32_t triangles, bool material, bool cut);
/// And the camera's static models in the remembered set: how many, how many whose geometry at that place is not among the static map's, how many whose geometry is not
void note_camera_models(uint64_t models, uint64_t missing_place, uint64_t missing_geometry);
/// Every 600 presents: the instances by "real, drawn now", "real, kept" and "shadow-only" (rt_kept_policy.h Real) among those the scene has now: the camera's draws of this frame, the stored rows `store_live`
/// says are live, and with them the preload set's size and cap
void report_kept(uint64_t presents, uint32_t inst_base, const std::function<bool(uint32_t)>& store_live, uint32_t preloaded, uint32_t preload_cap);
/// The scene, at the end of a frame's top level: the frame's tally is added when it was a collecting one, the camera's instances become what the probe asks against, the line is logged every 600
void end(uint64_t presents);
/// What the probe says of an instance (its number in the top level): the source that placed it, its remembered age, its object block, and the camera instances that share the block or the
/// matrix. Empty when nothing was kept of it (placed before the probe was on)
std::string describe(uint32_t row, uint64_t now, bool brief = false);

}  // namespace mkwvk::rt::casters
