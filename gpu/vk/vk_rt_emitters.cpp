// Emitter lights (vk_rt_emitters.h, rt_emitters_policy.h): the hooks read the game's state and tell the policy's rules about it. draw (a draw into the
// scene's colour) finds the lanterns' bulbs, camera (the scene's camera each frame) says when another area is loaded, pick (the passes' list) hands out the
// lights. Nothing here runs unless RX_VK_RT_EMITTERS (on with the lamp list, RX_VK_RT_LIGHTS) says so: the callers ask wanted(), one load.
#include "vk_rt_emitters.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "rt_emit_evidence.h"
#include "rt_emit_islands.h"
#include "rt_sunpass.h"
#include "rt_look.h"
#include "rt_emitters_report.h"
#include "rt_flame_census.h"
#include "rt_flame_mesh.h"
#include "rt_flame_sprite.h"
#include "rt_light_grid.h"
#include "vk_menu.h"   // (opts.rt_look: the look settings, rt_look.h)
#include "vk_rt_cost.h"   // (RX_VK_RT_COST: the emitters' inner timers)
#include "vk_rt_census.h"   // (a program's textures, for the list of a light made by a program we cannot place: probe_of)
#include "vk_rt_emit.h"
#include "vk_rt_glass.h"   // (window glass that lets rays through: the programs that draw windows)
#include "vk_shader.h"
#include "vk_texture.h"

namespace mkwvk::rt::emitters {
namespace {

/// The grid's switches (RX_VK_RT_GRID_CELL, _PER_CELL, _LIGHTS, RX_VK_RT_LIGHT_FADE), read once
const rt_grid::Params& grid_params() {
    static const rt_grid::Params p = rt_grid::params_from(getenv("RX_VK_RT_GRID_CELL"), getenv("RX_VK_RT_GRID_PER_CELL"), getenv("RX_VK_RT_GRID_LIGHTS"), getenv("RX_VK_RT_LIGHT_FADE"));
    return p;
}

constexpr size_t kIslandCacheMax = 32768;   // (geometries whose shapes are kept: a temple's models are some thousands, and a cache that empties at 512 reads every one of them again every frame)
constexpr uint64_t kIslandBudgetNs = 4000000;
constexpr uint32_t kBehindTinyRun = 6;       // (measurements in a row that found no pixel the draw wrote)
constexpr uint64_t kBehindTinyRetry = 300;  // (frames such a candidate is left alone)
constexpr uint64_t kCardBigSkip = 600;   // (frames a screen-sized unlit draw is left alone)
constexpr uint64_t kGuidedZeroSkip = 120;   // (frames a geometry whose guide read nothing in three measurements is left alone: a web that catches fire is looked at again within two seconds)

struct State {
    State() { list.cap = grid_params().capacity; }
    std::mutex mu;
    rt_emitters::List list;
    rt_flame_census::Census census;       // (`flamecensus=1`: the programs of the interval)
    // (the flip-book flames' sprites: the pool of material slots, a lane's slot by (anchor, lane), the lanes each anchor has used, and the sums of the status line)
    uint32_t pool_first = 0, pool_count = 0, pool_next = 0;
    struct LaneSlot {
        uint32_t slot = 0;
        uint64_t frame = 0;
    };
    std::unordered_map<uint64_t, LaneSlot> lane_slots;
    std::unordered_map<uint64_t, uint32_t> anchor_lanes;   // (anchor -> mask of the lanes it has made lights)
    struct SpriteStats {
        uint64_t draws = 0, read = 0, quads = 0, refused[static_cast<size_t>(rt_flame_sprite::Why::kCount)]{};
        double power_frame = 0, power_min = 1e300, power_max = 0, power_sum = 0;
        uint64_t frames = 0, quads_frame = 0, quads_max = 0, uncovered = 0;
        std::string vm_why;
    } sp;
    // (the flames drawn as meshes: the program's route by its fragment stage, what the pass measured for each slot, and the counts of the status line)
    std::unordered_map<uint64_t, bool> mesh_route;
    struct MeasureCtx {   // (a measured draw's projected area and the pixels it needed, by frame: read back with its result)
        uint64_t frame = 0;
        float area = 0;
        uint32_t need = 0;
    };
    std::unordered_map<uint32_t, std::array<MeasureCtx, 16>> measure_ctx;
    struct Refusal {   // (a program the evidence refused: no rise, too faint; asked again after kRefuseFrames)
        uint64_t until = 0;
        std::string why;
        uint64_t draws = 0;
    };
    struct Behind {   // (a glass pane draw's sky: the mean colour that was behind it, measured from the picture, by the draw's geometry)
        float rgb[3]{};
        uint32_t pixels = 0;
        uint64_t frame = 0;
    };
    std::unordered_map<uint64_t, Behind> behind;
    struct Open {   // (the opening evidence, emitauto: a lit draw with no ordinary instance is an opening when the colour behind it was the sky's: the draws asked, measurements scheduled, of them no lane, results, too few pixels, and the verdicts)
        uint64_t asked = 0, scheduled = 0, no_lane = 0, results = 0, tiny = 0, taken = 0, unmeasured = 0, not_sky = 0, no_rect = 0, no_island = 0, too_big = 0, skipped = 0, deferred = 0, island_not_sky = 0, large_taken = 0, released = 0;
    } open;
    // (ours, sunpass: the confirmed openings' object blocks and footprints, their life, and what the status line counts)
    rt_sunpass::Set sun_set;
    struct SunStats {
        uint64_t confirmed = 0, expired = 0, cleared = 0, panes_flagged = 0;
    } sunpass;
    // (ours, the emission guide: per guided program this interval: its results, the pixels they counted, the sum of colour x pixels, the brightest draw's mean)
    struct GuidedStat {
        uint64_t results = 0, pixels = 0;
        double sum[3]{};
        float peak_luma = 0.0f, peak[3]{};
    };
    std::unordered_map<uint64_t, GuidedStat> gstats;
    rt_evidence::Table evidence;   // (the opening evidence's table, rt_emit_evidence.h: which draws are looked at)
    uint64_t glass_epoch = 0;                          // (vk_rt_glass.h epoch(): the cache of islands is of this)
    float picture_level = 0.2f;   // (the game's mean luminance over the covered pixels: what "brighter than the room" is measured against)
    std::unordered_map<uint64_t, uint32_t> behind_tiny;   // (a candidate geometry -> its measurements in a row with no pixel)
    std::unordered_map<uint32_t, uint64_t> behind_slot;   // (the lane slot that stands for a pane draw's measurement -> its geometry)
    std::unordered_map<uint64_t, Refusal> refused;
    uint32_t candidates_frame = 0;   // (measured draws made this frame: the cap)
    uint64_t candidates_for = ~0ull;
    struct CensusLine {   // (`emitcensus=`: a draw the rule took or refused, by program, route and reason)
        uint64_t program = 0, draws = 0;
        std::string route, reason;
        bool taken = false;
        uint32_t tris = 0, tw = 0, th = 0, tf = 0;
        float area = 0, rgb[3]{}, place[3]{};
    };
    std::map<std::string, CensusLine> census_lines;
    int census_left = 0, census_asked = 0;
    uint64_t census_empty = 0;   // (taken draws with no triangle or no power: not listed)
    uint64_t census_frames = 0;
    struct Measured {
        uint64_t program = 0, key = 0;   // (the program and the light's key this slot belongs to)
        float mesh_area = 0, last_luma = 0;
        uint32_t results_seen = 0;
        uint32_t faint_run = 0, norise_run = 0, steady_run = 0;
        bool steady = false;             // (its mean has not moved for kSteadyRun measurements: measured every kSteadyEvery frames, the record held between)
        bool ever_full = false;   // (a frame has seen it in full)
        bool partial = false;   // (the last measurement did not see the flame in full: the record is an older one)
        float rho = 0;   // (the pixels a fully visible flame changes per pixel of its projected area, smoothed over the full frames)
        float rgb[3]{};
        uint32_t pixels = 0;
        uint64_t frame = 0;
    };
    std::unordered_map<uint32_t, Measured> measured;
    // (ours, the EMISSION GUIDE: a lit program whose module stores its own emission term (vk_rt_guides.cpp guides_emission_program) is measured on the guide image: its geometry's lane, what the draws asked and measured)
    rt_evidence::Table guided_t{rt_evidence::Limits{3 * 6000, 24, 32}};
    std::unordered_map<uint32_t, uint64_t> guided_slot;   // (the lane slot -> the geometry)
    struct Guide {
        uint64_t asked = 0, scheduled = 0, no_lane = 0, no_rect = 0, results = 0, tiny = 0, lights = 0, zero = 0, no_island = 0;
    } guide;
    struct Card {   // (the unlit card route: draws asked, refused by the cheap tests, screen-sized)
        uint64_t asked = 0, refused = 0, screen_sized = 0, pending = 0;
    } card;
    struct CardTrace {   // (the unlit card gate by program: the draws that came to it and the reason of the last refusal)
        uint64_t draws = 0;
        const char* why = "";
    };
    std::unordered_map<uint64_t, CardTrace> card_trace;
    std::unordered_map<uint64_t, int8_t> card_prog;   // (a program -> whether it has no lighting loop and a colour that does not depend on the screen: 1, 0)
    std::unordered_set<uint64_t> lit_blocks_now, lit_blocks_prev;   // (the object blocks of this frame's and the last frame's lit draws: an unlit draw of the same object is its pre-pass)
    uint64_t lit_blocks_frame = 0;
    struct MeshStats {
        uint64_t draws = 0, lights = 0, refused[static_cast<size_t>(rt_flame_mesh::Why::kCount)]{}, no_slot = 0, results = 0, off = 0;
        float last_rgb[3]{};
        uint32_t last_pixels = 0, last_tris = 0, loc = 0;
        double last_area = 0;
        std::string why;
    } mesh;
    struct Orphan {   // (`glasspanes=3`: the lit draws the intake holds no ordinary instance of, this interval)
        uint64_t draws = 0, islands = 0, large = 0;
        std::unordered_set<uint64_t> geoms;
    } orphan;
    uint32_t flames_told = 0;             // (flame candidates told in full while `flames=0`)
    rt_grid::Book book{grid_params()};   // (the lights the grid holds, with their fades)
    uint64_t grid_frame = ~0ull;          // (the frame the book was last updated for: the passes ask more than once a frame)
    std::chrono::steady_clock::time_point grid_time{};
    rt_emitters::Stats stats;
    std::vector<std::pair<uint64_t, uint64_t>> by_program;   // (bulb draws seen since the last status line, by program)
    uint64_t frame = ~0ull, frames = 0;                       // (the frame of the last hook call; frames seen since the last status line)
    uint64_t last_camera_frame = 0;
    float last_eye[3]{};
    uint32_t told_new = 0, lamped = 0;
    rt_emitters::ProgramTable table;   // (the programs looked at since the last status line, and what came of their draws)
    std::unordered_map<uint64_t, std::vector<rt_emitters::PaneDraw>> islands;   // (a draw's islands by its geometry's key: the triangles of a static draw are read once)
    rt_emitters::Rank last_rank;       // (what the last grid update did: in the grid, with a game lamp, merged)
    uint64_t cache_hits = 0, cache_misses = 0, cache_ns = 0, cache_evictions = 0, budget_skips = 0, budget_frame = 0, budget_used_ns = 0, loop_ns = 0, loop_draws = 0;   // (the islands' cache since the last status line: the misses cost their time)
    // (the control file's words that are the lights': rt_emitters::Live; the scene's light now for `relcut=`; what a program's draw looked like the first time it made a pane)
    rt_emitters::Live live;
    std::string last_ctl;
    float scene_light = 0;
    uint64_t light_frame = ~0ull;
    std::unordered_map<uint64_t, std::string> probes;
    // (the draws withheld from the path mode's emission records, by program: what the first one looked like, for the status line)
    std::unordered_map<uint64_t, std::string> withheld;
};
/// What the draw just looked at made of it, for the path mode's emission record (vk_rt_scene.cpp window_emission asks window_state right after emitters::draw, on the same thread): the panes the draw
/// gave (the window class) and whether it also gave a lantern's glass, the most planar pane's flatness, the folded colour's peak and bound, and whether any pane is lit now
struct DrawWindow {
    uint64_t program = 0;
    bool glass_pane = false;   // (this draw made opaque glass panes of the glass set: their slot is in the emissive list with no record of its own, note_draw_slot)
    uint32_t windows = 0, glass = 0, panes = 0, shapes = 0;
    bool on = false, family = false;
    float bound[3]{}, flat = 0.0f, peak = 0.0f, area = 0.0f;
    float estimate[3]{};   // (the surface's emission value: the folded colour times the pane share, per channel the largest of the draw's taken shapes; a lantern's glass with its bulb inside: the bulb's power spread over it)
    uint64_t keys[32]{};   // (the lights this draw made: the scene tells their material slot after it, note_draw_slot)
    uint32_t nkeys = 0;
};
thread_local DrawWindow t_window;
thread_local uint64_t t_sprite_program = 0;
thread_local bool t_guide_taken = false, t_after_taken = false;   // (ours, the EMISSION GUIDE: the draw measure_take just handed out is measured on the guide image, not on the scene's colour)
thread_local struct { uint64_t program = 0; uint32_t slot = 0, need = 0; float rect[4]{}, area = 0; bool behind = false, guide = false, after = false; } t_measure;   // (this draw's measured flame light: measure_take)
thread_local std::vector<SpriteJob> t_sprites;   // (this draw's sprites' jobs for the scene: sprite_jobs)
std::atomic<bool> g_pane_lights{true}, g_point{false}, g_block{false}, g_path_mode{false};
std::atomic<bool> g_census{[] {
    const char* e = getenv("RX_VK_RT_FLAME_CENSUS");
    return e && *e && std::atoi(e) != 0;
}()};   // (`flamecensus=` of the control file, or RX_VK_RT_FLAME_CENSUS: off by default)
std::atomic<uint64_t> g_stand_in_pixels{0};   // (pixels lit by a light that is no emissive-list entry, summed over the census)
std::atomic<bool> g_emit_census{false};   // (`emitcensus=`: a census is running)
std::atomic<bool> g_emit_auto{false};
std::atomic<bool> g_sunpass{false}, g_guide_on{true};   // (ours: `sunpass=0|1` (the emitters' word); the path's `emitguide=0|1`, set each frame)
std::atomic<uint64_t> g_sun_instances{0};          // (the instances the intake gave the pass mask since the last status line)
// (ours: the rule's BUDGETS a frame, on the thread that notes the draws: the offscreen look (the draws into particle layers and the like: with emitauto every blended one is looked at) and the emitters' look at the scene's draws. Past a budget
// the rest of the frame's draws are left alone, and counted)
constexpr int64_t kOffscreenBudgetNs = 3000000, kRuleBudgetNs = 8000000;
thread_local uint64_t t_off_frame = ~0ull, t_rule_frame = ~0ull;
thread_local int64_t t_off_ns = 0, t_rule_ns = 0;
thread_local bool t_rule_off = false;
std::atomic<uint64_t> g_off_looked{0}, g_off_skipped{0}, g_off_ns{0}, g_rule_hits{0}, g_rule_skipped{0};
inline bool rule_on() { return g_emit_auto.load() && !t_rule_off; }   // (`emitauto=0|1`: the general rule: off until the census has been looked at)
std::atomic<bool> g_flame_hold{true};   // (`flamehold=0|1`, on by default)
std::atomic<int> g_glass_panes{1};   // (`glasspanes=0|1|2|3`: 1 by default: 2 the camera-only trial, 3 the lit draws the scene's intake holds no ordinary instance of)
std::atomic<bool> g_census_all{false};   // (`flamecensus=2`: every blended draw)
std::atomic<int> g_flames{-1};   // (`flames=` of the control file: 0 the candidates are counted and not lights, 1 the warm ones, 2 every hue)
/// The flames' mode now: the control file's `flames=` when asked, else 1 in the path-traced mode (the game's lamps are not used in it: a dungeon is black without its torches) and 0 outside it
int flames_mode() {
    const int v = g_flames.load();
    return v >= 0 ? v : g_path_mode.load() ? 1 : 0;
}
std::atomic<uint64_t> g_order{0}, g_order_frame{~0ull};   // (the scene draws of the frame so far: where a program's draw stood in it)   // (live: the draws and the passes read them without the lock)
std::atomic<uint32_t>& list_every() {   // (RX_VK_RT_EMITTER_LIST, or the control file's `list=`: every n-th frame the full list is told; 0 never)
    static std::atomic<uint32_t> n{rt_emitters::list_every_from(getenv("RX_VK_RT_EMITTER_LIST"))};
    return n;
}
State& st() {
    static State& s = *new State;   // (never destroyed: draws may come while the process leaves)
    return s;
}

/// The draws withheld so far, one per program with the numbers of the first (S.mu held)
std::string withheld_text(const State& S) {
    std::string out;
    for (const auto& kv : S.withheld) {
        char b[360];
        std::snprintf(b, sizeof b, "%s%016llx (%s)", out.empty() ? "" : "; ", static_cast<unsigned long long>(kv.first), kv.second.c_str());
        out += b;
    }
    return out;
}

/// The flames' status line, and the census' lines when it is on (S.mu held)
void tell_flames(State& S) {
    {
        std::vector<rt_emitters::List::FlameRow> rows;
        S.list.flame_rows(rows);
        uint32_t moving = 0;
        const uint32_t held = S.list.count_flames(&moving);
        std::string by;
        for (size_t i = 0; i < rows.size() && i < 8; i++) {
            char b[120];
            std::snprintf(b, sizeof b, " %016llx: %u (%u moving) power %.3g;", static_cast<unsigned long long>(rows[i].program), rows[i].n, rows[i].moving, static_cast<double>(rows[i].power));
            by += b;
        }
        logf("vk: rt emitters: flames (flames=%d, kept beside a game lamp %d): %u held, %u of them moved (%llu moves followed), %llu let go because their draw stopped, %u candidates told while off; textured additive world sprites the program refused: %llu "
             "with storage blocks (particles), %llu lit, %llu screen-dependent; by program:%s",
             flames_mode(), S.list.flames_beside_lamps ? 1 : 0, held, moving, static_cast<unsigned long long>(S.stats.flame_follows), static_cast<unsigned long long>(S.stats.flames_gone), S.flames_told,
             static_cast<unsigned long long>(S.stats.flame_refused[static_cast<size_t>(emit::SpriteAnswer::kStorage)]), static_cast<unsigned long long>(S.stats.flame_refused[static_cast<size_t>(emit::SpriteAnswer::kLit)]),
             static_cast<unsigned long long>(S.stats.flame_refused[static_cast<size_t>(emit::SpriteAnswer::kScreen)]), by.empty() ? " none" : by.c_str());
    }
    {
        const State::SpriteStats& sp = S.sp;
        std::string why;
        for (size_t k = 1; k < static_cast<size_t>(rt_flame_sprite::Why::kCount); k++)
            if (sp.refused[k]) why += std::string(why.empty() ? "" : ", ") + rt_flame_sprite::why_name(static_cast<rt_flame_sprite::Why>(k)) + " " + std::to_string(sp.refused[k]);
        logf("vk: rt emitters: flame sprites (the flip-book family, code %016llx; the vertex stage run on the CPU, the emission evaluated on the GPU every frame): %llu flame draws, %llu sprites read, %llu quads made lights "
             "(at most %llu in a frame); refused: %s; the flames' power by the sprites' upper bound (the texture taken as 1: luminance x area x pi, summed over a frame's quads) over %llu frames: least %.4g, mean %.4g, "
             "greatest %.4g; the evaluated mean of each sprite is on the GPU and is not read back here, and the measured radiance of the drawn pixels is not built: the first look at the torch is the check; %s",
             static_cast<unsigned long long>(rt_emitters::kFlipbookHash), static_cast<unsigned long long>(sp.draws), static_cast<unsigned long long>(sp.read), static_cast<unsigned long long>(sp.quads),
             static_cast<unsigned long long>(sp.quads_max), why.empty() ? "none" : why.c_str(), static_cast<unsigned long long>(sp.frames), sp.frames ? sp.power_min : 0.0, sp.frames ? sp.power_sum / static_cast<double>(sp.frames) : 0.0,
             sp.power_max, sp.vm_why.empty() ? "the interpreter ran" : ("the interpreter stopped: " + sp.vm_why).c_str());
        S.sp.draws = S.sp.read = S.sp.quads = 0, S.sp.frames = 0, S.sp.quads_max = 0;
        S.sp.power_min = 1e300, S.sp.power_max = 0, S.sp.power_sum = 0;
        std::fill(std::begin(S.sp.refused), std::end(S.sp.refused), 0ull);
    }
    if (!S.behind.empty()) {   // (the opaque glass panes' sky: the colour that was behind each pane draw, measured from the picture, and how old it is)
        const State::Behind* hi = nullptr;
        const State::Behind* lo = nullptr;
        uint64_t oldest = 0;
        const auto lum = [](const State::Behind& b) { return 0.2126f * b.rgb[0] + 0.7152f * b.rgb[1] + 0.0722f * b.rgb[2]; };
        for (const auto& kv : S.behind) {
            if (!hi || lum(kv.second) > lum(*hi)) hi = &kv.second;
            if (!lo || lum(kv.second) < lum(*lo)) lo = &kv.second;
            oldest = std::max(oldest, texture_frame_no() - std::min(texture_frame_no(), kv.second.frame));
        }
        logf("vk: rt emitters: opaque glass panes' sky, MEASURED (the colour behind each pane draw, from the picture: a pane draw every 30th frame): %zu pane draws; the brightest %.2f %.2f %.2f, the dimmest %.2f %.2f %.2f, the oldest %llu frames old; "
             "the mode's own cube value for the same pane is not printed here (it only exists in the pass): the census line of a pane says which it uses",
             S.behind.size(), static_cast<double>(hi->rgb[0]), static_cast<double>(hi->rgb[1]), static_cast<double>(hi->rgb[2]), static_cast<double>(lo->rgb[0]), static_cast<double>(lo->rgb[1]), static_cast<double>(lo->rgb[2]), static_cast<unsigned long long>(oldest));
    }
    logf("vk: rt emitters: sprite lights dropped with their draw (a bulb drawn in fewer than %u distinct frames is a particle's and has no light when its draw ends; anchored bulbs are kept while unseen): %llu", rt_emitters::kAnchorFrames, static_cast<unsigned long long>(S.stats.sprites_dropped));
    S.stats.sprites_dropped = 0;
    if (g_emit_auto.load()) {
        const uint64_t looked = g_off_looked.exchange(0), skipped = g_off_skipped.exchange(0), ns = g_off_ns.exchange(0), hits = g_rule_hits.exchange(0), rule_skipped = g_rule_skipped.exchange(0);
        logf("vk: rt emitters: the rule's budgets a frame (emitauto): the offscreen look (blended draws into particle layers and the like) looked at %llu draws in %.2f ms, %llu left alone for want of its %.0f ms a frame; the emitters' look at the scene's draws passed its %.0f ms in %llu frames (%llu draws then looked at without the rule)",
             static_cast<unsigned long long>(looked), static_cast<double>(ns) / 1.0e6, static_cast<unsigned long long>(skipped), static_cast<double>(kOffscreenBudgetNs) / 1.0e6, static_cast<double>(kRuleBudgetNs) / 1.0e6, static_cast<unsigned long long>(hits), static_cast<unsigned long long>(rule_skipped));
    }
    if (g_sunpass.load() || S.sunpass.confirmed || S.sun_set.size()) {
        logf("vk: rt emitters: the sun through confirmed openings (sunpass=%d): %zu openings' object blocks hold (confirmed %llu, let go unseen %llu, cleared with the area %llu this interval), %llu instances were given the pass mask (counted as the intake places them each frame), %llu pane lights flagged to drop the sun's part",
             g_sunpass.load() ? 1 : 0, S.sun_set.size(), static_cast<unsigned long long>(S.sunpass.confirmed), static_cast<unsigned long long>(S.sunpass.expired), static_cast<unsigned long long>(S.sunpass.cleared), static_cast<unsigned long long>(g_sun_instances.exchange(0)), static_cast<unsigned long long>(S.sunpass.panes_flagged));
        S.sunpass = {};
    }
    if (S.card.asked || S.card.refused || S.card.pending) {
        std::vector<std::pair<uint64_t, uint64_t>> order;   // (draws, program)
        for (const auto& kv : S.card_trace) order.emplace_back(kv.second.draws, kv.first);
        std::sort(order.begin(), order.end(), [](const auto& x, const auto& y) { return x.first > y.first; });
        std::string by_program;
        for (size_t i = 0; i < order.size() && i < 10; i++) {
            char t[400];
            std::snprintf(t, sizeof t, "%s%016llx %llu draws: %s", i ? "; " : "", static_cast<unsigned long long>(order[i].second), static_cast<unsigned long long>(order[i].first), S.card_trace[order[i].second].why);
            by_program += t;
        }
        logf("vk: rt emitters: the unlit card route (emitauto: an opaque world draw whose program has no lighting loop and writes a colour of its own): %llu draws asked, %llu refused by the cheap tests, %llu waiting for the program to be read, %llu screen-sized; the draws that came to the gate by program, with the last test that turned each away (the ten with most): %s",
             static_cast<unsigned long long>(S.card.asked), static_cast<unsigned long long>(S.card.refused), static_cast<unsigned long long>(S.card.pending), static_cast<unsigned long long>(S.card.screen_sized), by_program.empty() ? "none" : by_program.c_str());
        S.card = {};
        S.card_trace.clear();
    }
    if (S.guide.asked) {
        logf("vk: rt emitters: the emission guide's draws (a lit program that stores its own emission term, emitauto): %llu asked (a geometry the table knows to be of no use costs a lookup), measurements scheduled %llu (no lane %llu, no rectangle on the picture %llu, no island %llu), results %llu (%llu with no pixel of the draw holding an emission), lights made %llu, draws with a zero or faint mean %llu; %s",
             static_cast<unsigned long long>(S.guide.asked), static_cast<unsigned long long>(S.guide.scheduled), static_cast<unsigned long long>(S.guide.no_lane), static_cast<unsigned long long>(S.guide.no_rect), static_cast<unsigned long long>(S.guide.no_island),
             static_cast<unsigned long long>(S.guide.results), static_cast<unsigned long long>(S.guide.tiny), static_cast<unsigned long long>(S.guide.lights), static_cast<unsigned long long>(S.guide.zero), guides_emission_summary().c_str());
        {
            std::vector<std::pair<uint64_t, uint64_t>> order;   // (pixels, program)
            for (const auto& kv : S.gstats) order.emplace_back(kv.second.pixels, kv.first);
            std::sort(order.begin(), order.end(), [](const auto& x, const auto& y) { return x.first > y.first; });
            std::string list;
            const auto add = [&](uint64_t key) {
                const auto it = S.gstats.find(key);
                char t[300];
                if (it == S.gstats.end()) std::snprintf(t, sizeof t, "%s%016llx not measured this interval", list.empty() ? "" : "; ", static_cast<unsigned long long>(key));
                else {
                    const State::GuidedStat& g = it->second;
                    const double px = g.pixels ? static_cast<double>(g.pixels) : 1.0;
                    std::snprintf(t, sizeof t, "%s%016llx %llu results %llu pixels, mean %.3f %.3f %.3f, brightest draw %.3f %.3f %.3f", list.empty() ? "" : "; ", static_cast<unsigned long long>(key), static_cast<unsigned long long>(g.results), static_cast<unsigned long long>(g.pixels),
                                  g.sum[0] / px, g.sum[1] / px, g.sum[2] / px, static_cast<double>(g.peak[0]), static_cast<double>(g.peak[1]), static_cast<double>(g.peak[2]));
                }
                list += t;
            };
            for (const uint64_t watched : {0x927f31eddda79218ull, 0x39088edc226f40a5ull, 0x34c2e1017db6282dull}) add(watched);   // (the hall's two large windows and the web: always named)
            for (size_t i = 0; i < order.size() && i < 10; i++)
                if (order[i].second != 0x927f31eddda79218ull && order[i].second != 0x39088edc226f40a5ull && order[i].second != 0x34c2e1017db6282dull) add(order[i].second);
            logf("vk: rt emitters: the emission guide per program this interval (the pixels its draws changed in the guide, the mean over them, the brightest draw's mean; the hall's windows 927f31eddda79218 and 39088edc226f40a5 and the web 34c2e1017db6282d always, then the ten with most pixels): %s", list.c_str());
            S.gstats.clear();
        }
        S.guide = {};
    }
    if (S.open.asked || S.open.large_taken) {
        logf("vk: rt emitters: openings by the picture (emitauto: a lit draw with no ordinary instance is a window when the colour behind it was the sky's, the pixels it drew over): %llu draws asked, measurements scheduled %llu (no lane for %llu, no rectangle on the picture for %llu; %llu draws had no flat window-sized island; islands taken that are larger than a pane, on the sky's evidence %llu, islands refused with stone behind %llu; left alone by the rule's own table %llu, of more than 1200 triangles %llu, deferred by the per-frame bound %llu), results %llu (%llu with too few pixels; %llu candidates let go for six in a row); verdicts of the draws: taken %llu, waiting for a first measurement %llu, refused: not the sky behind them %llu",
             static_cast<unsigned long long>(S.open.asked), static_cast<unsigned long long>(S.open.scheduled), static_cast<unsigned long long>(S.open.no_lane), static_cast<unsigned long long>(S.open.no_rect), static_cast<unsigned long long>(S.open.no_island), static_cast<unsigned long long>(S.open.large_taken), static_cast<unsigned long long>(S.open.island_not_sky), static_cast<unsigned long long>(S.open.skipped), static_cast<unsigned long long>(S.open.too_big), static_cast<unsigned long long>(S.open.deferred), static_cast<unsigned long long>(S.open.results),
             static_cast<unsigned long long>(S.open.tiny), static_cast<unsigned long long>(S.open.released), static_cast<unsigned long long>(S.open.taken), static_cast<unsigned long long>(S.open.unmeasured), static_cast<unsigned long long>(S.open.not_sky));
        S.open = {};
    }
    if (g_glass_panes.load() >= 3) {
        logf("vk: rt emitters: glass panes by the intake's account (glasspanes=3): %llu lit draws into the scene whose geometry the scene holds no ordinary instance of (%zu geometries), %llu islands taken as panes, %llu refused as larger than a pane (%.0f m2 or %u triangles); a draw pick (glassdraw=x,y in the path's control file) says what the intake did with a drawn surface",
             static_cast<unsigned long long>(S.orphan.draws), S.orphan.geoms.size(), static_cast<unsigned long long>(S.orphan.islands), static_cast<unsigned long long>(S.orphan.large), static_cast<double>(rt_emitters::kGlassPaneAreaMax), rt_emitters::kGlassPaneTrisMax);
        S.orphan = State::Orphan{};
    }
    if (S.mesh.draws || S.mesh.results || S.stats.hold_unseen) {
        const State::MeshStats& ms = S.mesh;
        std::string why;
        for (size_t k = 1; k < static_cast<size_t>(rt_flame_mesh::Why::kCount); k++)
            if (ms.refused[k]) why += std::string(why.empty() ? "" : ", ") + rt_flame_mesh::why_name(static_cast<rt_flame_mesh::Why>(k)) + " " + std::to_string(ms.refused[k]);
        logf("vk: rt emitters: flame meshes (flameprog= programs not of the flip-book family; the vertex stage run on the CPU for the triangles, the world place at location %u; the colour measured from the picture by the "
             "path pass): %llu draws, %llu made lights (the last: %u triangles, %.4f m2); refused: %s; %llu measurements read back, %llu with too few pixels (no record); the last: mean rise %.4f %.4f %.4f over %u pixels; %s",
             ms.loc, static_cast<unsigned long long>(ms.draws), static_cast<unsigned long long>(ms.lights), ms.last_tris, ms.last_area, why.empty() ? "none" : why.c_str(), static_cast<unsigned long long>(ms.results),
             static_cast<unsigned long long>(ms.off), static_cast<double>(ms.last_rgb[0]), static_cast<double>(ms.last_rgb[1]), static_cast<double>(ms.last_rgb[2]), ms.last_pixels,
             ms.why.empty() ? "the interpreter ran" : ("the interpreter stopped: " + ms.why).c_str());
        {   // (what a receiver can get from the flame lights this frame, by state: in the list the path mode samples, with triangles, and the record's state)
            const uint64_t now_frame = texture_frame_no();
            uint32_t drawn = 0, unseen = 0, tris_drawn = 0, tris_unseen = 0, none_in_grid = 0, partial_rec = 0, no_tris_ptr = 0;
            S.list.for_each_hold([&](const rt_emitters::Emitter& e) {
                const bool is_drawn = now_frame <= e.seen + 1;
                const uint32_t n = S.book.emissive_triangles_of(e.key);
                (is_drawn ? drawn : unseen)++;
                if (n == ~0u) none_in_grid++;
                else if (n > 0) (is_drawn ? tris_drawn : tris_unseen)++;
                if (!e.tris) no_tris_ptr++;
                const auto mm = S.measured.find(e.slot);
                if (mm != S.measured.end() && mm->second.partial) partial_rec++;
            });
            logf("vk: rt emitters: flame lights in the emissive list now (the list the path mode samples): drawn this or the last frame %u (%u with triangles in the list), held while unseen %u (%u with triangles in the list); %u not in the grid at all, %u with no triangles kept, %u whose last measurement was partial (an older record stands)",
                 drawn, tris_drawn, unseen, tris_unseen, none_in_grid, no_tris_ptr, partial_rec);
        }
        logf("vk: rt emitters: flame holding (flamehold=%d): held while covered (the draw was made and fewer than %u pixels changed: the last record stands) %llu measurements; held while PARTLY covered (fewer than %.0f %% of the pixels a fully seen flame changes: the few left are its dim edge, the last full record stands) %llu; held while unseen (the draw was not made: the last triangles and record stand) %llu light-frames, of which %llu with a game lamp where the flame stood; let go because their place was in view for %u frames with no flame drawn there and no lamp: %llu; copies of the same flame merged into one (a new anchor each time it was seen again): %llu",
             g_flame_hold.load() ? 1 : 0, rt_flame_mesh::kMinPixels, static_cast<unsigned long long>(S.stats.hold_covered), static_cast<double>(rt_emitters::kPartial * 100.0f), static_cast<unsigned long long>(S.stats.hold_partial), static_cast<unsigned long long>(S.stats.hold_unseen), static_cast<unsigned long long>(S.stats.hold_lamp), rt_emitters::kHoldAbsent,
             static_cast<unsigned long long>(S.stats.hold_released), static_cast<unsigned long long>(S.stats.hold_merged));
        S.stats.hold_covered = S.stats.hold_unseen = S.stats.hold_released = S.stats.hold_partial = S.stats.hold_lamp = S.stats.hold_merged = 0;
        S.mesh.draws = S.mesh.lights = 0, S.mesh.results = S.mesh.off = 0, S.mesh.no_slot = 0;
        std::fill(std::begin(S.mesh.refused), std::end(S.mesh.refused), 0ull);
    }
    for (const rt_flame_census::Row& r : S.census.rows()) {
        logf("%s", rt_flame_census::format_row(r, rt_emitters::kLogEvery).c_str());
        for (uint32_t k = 0; k < r.records.size(); k++) logf("%s", rt_flame_census::format_record(r.program, k, r.records[k]).c_str());
        for (const std::string& line : r.sprites) logf("%s", line.c_str());
    }
    S.census.clear();
}

/// The status line, every kLogEvery frames with a hook call: the bulb draws by program, the lights made, merged, dropped by reason, held, the brightest
void tell(State& S, uint64_t frame) {
    const rt_emitters::Stats& n = S.stats;
    char line[1500];
    int at = std::snprintf(line, sizeof line, "vk: rt emitters: frame %llu: %llu unlit blended draws and %llu glowing lit draws looked at; draws by program:",
                           static_cast<unsigned long long>(frame), static_cast<unsigned long long>(n.draws), static_cast<unsigned long long>(n.pane_draws));
    for (const auto& kv : S.by_program)
        if (at > 0 && static_cast<size_t>(at) < sizeof line)
            at += std::snprintf(line + at, sizeof line - static_cast<size_t>(at), " %016llx x%llu", static_cast<unsigned long long>(kv.first),
                                static_cast<unsigned long long>(kv.second));
    if (at > 0 && static_cast<size_t>(at) < sizeof line)
        at += std::snprintf(line + at, sizeof line - static_cast<size_t>(at), "; %llu new lights, %llu merged, %llu dropped (switched off); not made:", static_cast<unsigned long long>(n.created),
                            static_cast<unsigned long long>(n.merged), static_cast<unsigned long long>(n.dropped));
    for (uint32_t v = 1; v < rt_emitters::kVerdicts && at > 0 && static_cast<size_t>(at) < sizeof line; v++)
        if (n.verdicts[v] && v != rt_emitters::kNotBulb)
            at += std::snprintf(line + at, sizeof line - static_cast<size_t>(at), " %s %llu", rt_emitters::verdict_name(v), static_cast<unsigned long long>(n.verdicts[v]));
    if (at > 0 && static_cast<size_t>(at) < sizeof line)
        at += std::snprintf(line + at, sizeof line - static_cast<size_t>(at), "; windows (view-dependent panes, lit head-on): %llu shapes made a light (%llu new), %u held; windows not made:",
                            static_cast<unsigned long long>(n.window_shapes), static_cast<unsigned long long>(n.window_new), S.list.count_kind(rt_emitters::kWindow));
    bool window_none = true;
    for (uint32_t v = 1; v < rt_emitters::kVerdicts && at > 0 && static_cast<size_t>(at) < sizeof line; v++)
        if (n.window_refused[v]) {
            at += std::snprintf(line + at, sizeof line - static_cast<size_t>(at), " %s %llu", rt_emitters::verdict_name(v), static_cast<unsigned long long>(n.window_refused[v]));
            window_none = false;
        }
    if (window_none && at > 0 && static_cast<size_t>(at) < sizeof line) at += std::snprintf(line + at, sizeof line - static_cast<size_t>(at), " none");
    if (at > 0 && static_cast<size_t>(at) < sizeof line)
        at += std::snprintf(line + at, sizeof line - static_cast<size_t>(at), "; %zu lights held (cap %u; %llu aged out, %llu let go with an area), %u of them have a game lamp",
                            S.list.size(), grid_params().capacity, static_cast<unsigned long long>(n.aged), static_cast<unsigned long long>(n.cleared), S.lamped);
    if (const rt_emitters::Emitter* b = S.list.brightest(); b && at > 0 && static_cast<size_t>(at) < sizeof line)
        std::snprintf(line + at, sizeof line - static_cast<size_t>(at), "; brightest colour %.4g %.4g %.4g at %.2f %.2f %.2f radius %.3f range %.2f (program %016llx)",
                      static_cast<double>(b->colour[0]), static_cast<double>(b->colour[1]), static_cast<double>(b->colour[2]), static_cast<double>(b->place[0]),
                      static_cast<double>(b->place[1]), static_cast<double>(b->place[2]), static_cast<double>(b->radius), static_cast<double>(b->range),
                      static_cast<unsigned long long>(b->program));
    logf("%s", line);
    const rt_emitters::Rank& r = S.last_rank;
    const rt_grid::Stats& g = S.book.grid().stats;
    const rt_grid::BookStats b = S.book.take_stats();
    logf("vk: rt emitters: the light grid: %zu lights held, %u in the grid (%u with a game lamp of their own and %u merged are not; %u fading, %u over the capacity %u), %u cells of %.1f m used, the most "
         "lights in one cell %u (a cell holds %u), %u cells overflowed and dropped %u entries, table %u buckets (load %.2f, up to %u probes), %u indices, buffer %.2f MB; %u rebuilds since the last line, "
         "%.3f ms in all (the last %.3f ms)",
         S.list.size(), g.lights, r.lamped, r.merged, b.fading, S.book.over_capacity(), grid_params().capacity, g.cells, static_cast<double>(grid_params().cell), g.most, grid_params().per_cell, g.overflowed,
         g.dropped, g.table, g.table ? static_cast<double>(g.cells) / static_cast<double>(g.table) : 0.0, g.probes, g.indices, static_cast<double>(g.bytes) / 1048576.0, b.rebuilds, b.rebuild_ms, b.last_ms);
    {
        const rt_emissive::Built& em = S.book.emissive();
        static const char* const kinds[4] = {"bulbs", "panes", "glass", "windows"};
        std::string by_kind;
        for (int k = 0; k < 4; k++) {
            char b[120];
            std::snprintf(b, sizeof b, "%s%s %u lights %u triangles %.2f m2", by_kind.empty() ? "" : "; ", kinds[k], em.lights_by_kind[k], em.tris_by_kind[k], static_cast<double>(em.area_by_kind[k]));
            by_kind += b;
        }
        logf("vk: rt emitters: the emissive list (what the path mode aims rays at): %u lights, %u triangles, %.2f m2 (%s); %u with a material slot (%u by a record that is a texture's mean, %u by an estimate: the folded colour times the pane share), %u bulbs by their drawn colour, %u flame quads (evaluated every frame), %u surfaces with no record (not in the list); %u triangles left out past the pool of %u; %.2f KB; "
             "re-reads a frame are the islands line's misses; draws withheld: %s",
             em.lights, em.triangles, static_cast<double>(em.area), by_kind.c_str(), em.with_slot, em.with_mean, em.with_estimate, em.bulbs, em.sprites, em.no_record, em.left_out, rt_emissive::kTrisMax, static_cast<double>(em.words.size() * 4) / 1024.0,
             withheld_text(S).empty() ? "none" : withheld_text(S).c_str());
        std::string hist;
        for (uint32_t k = 0; k <= rt_emissive::kCellMax; k++) hist += (k ? " " : "") + std::to_string(em.cells_hist[k]);
        logf("vk: rt emitters: the emissive cell lists (a few draws find the lights that matter): %u cells, mean %.2f lights, capped at %u (%u cells were cut, %llu candidates left out by the cap, by record power over the squared distance); cells with 0..%u lights: %s", em.cells,
             static_cast<double>(em.cells_mean), rt_emissive::kCellMax, em.cells_capped, static_cast<unsigned long long>(em.cells_cut), rt_emissive::kCellMax, hist.c_str());
    }
    tell_flames(S);
    logf("vk: rt emitters: islands: %llu draws' shapes taken from the cache, %llu made (%.2f ms in all, the vertices read once); the cache emptied %llu times (it holds %zu geometries); %llu draws left for a later frame by the budget of %.1f ms a frame; the pane draws' bookkeeping after the cache %.2f ms in %llu draws",
         static_cast<unsigned long long>(S.cache_hits), static_cast<unsigned long long>(S.cache_misses), static_cast<double>(S.cache_ns) / 1.0e6, static_cast<unsigned long long>(S.cache_evictions), S.islands.size(),
         static_cast<unsigned long long>(S.budget_skips), static_cast<double>(kIslandBudgetNs) / 1.0e6, static_cast<double>(S.loop_ns) / 1.0e6, static_cast<unsigned long long>(S.loop_draws));
    S.cache_hits = S.cache_misses = S.cache_ns = S.cache_evictions = S.budget_skips = S.loop_ns = S.loop_draws = 0;
    for (const rt_emitters::ProgramRow& row : S.table.rows()) logf("%s", rt_emitters::format_program(row).c_str());
    if (S.table.dropped()) logf("vk: rt emitters: %llu draws of programs beyond the table's %zu rows not listed", static_cast<unsigned long long>(S.table.dropped()), rt_emitters::ProgramTable::kRows);
    S.stats = {};
    S.by_program.clear();
    S.table.clear();
}

/// The islands the draws' shapes were read into, and what the opening evidence knows of them: all made again (the area, the island gap or what is glass changed)
void clear_islands(State& S) {
    S.islands.clear(), S.evidence.clear();
}

/// A new frame: old lights go (with RX_VK_RT_EMITTER_KEEP), the status line comes (S.mu held)
void census_tell(State& S);
struct CensusFacts {   // (what a census line says of a draw: its route and the reason it was refused (null: taken), the mesh, the record, the place and the target)
    const char* route = "";
    const char* reason = nullptr;
    uint32_t tris = 0, tw = 0, th = 0, tf = 0;
    float area = 0.0f;
    const float* rgb = nullptr;
    const float* place = nullptr;
};
void census_note(State& S, uint64_t program, const CensusFacts& f);

void frame_begin(State& S, uint64_t frame) {
    if (frame == S.frame) return;
    if (const size_t gone = S.sun_set.expire(frame)) S.sunpass.expired += gone, glass::rules_changed();   // (ours, sunpass: an opening unseen for kKeep frames is let go)
    if (S.sp.quads_frame > 0) {   // (the frame that ended: the flames' power in it (the sprites' upper bound), for the interval's least and greatest)
        S.sp.power_min = std::min(S.sp.power_min, S.sp.power_frame), S.sp.power_max = std::max(S.sp.power_max, S.sp.power_frame);
        S.sp.power_sum += S.sp.power_frame, S.sp.frames++, S.sp.quads_max = std::max(S.sp.quads_max, S.sp.quads_frame);
    }
    S.sp.power_frame = 0, S.sp.quads_frame = 0;
    S.frame = frame;
    if (S.census_left > 0) {   // (`emitcensus=`: a frame of the census; the last one tells)
        S.census_frames++;
        if (--S.census_left == 0) census_tell(S), g_emit_census.store(false);
    }
    // (`keep=` live: a light not drawn for that many frames fades out over the next quarter and is let go after it; else RX_VK_RT_EMITTER_KEEP's at once)
    S.stats.aged += S.live.keep >= 0 ? S.list.age(frame, S.live.keep > 0 ? rt_emitters::keep_gone(static_cast<uint32_t>(S.live.keep)) : 0u) : S.list.age(frame, tuning().keep);
    if (++S.frames >= rt_emitters::kLogEvery) S.frames = 0, tell(S, frame);
}

/// The island gap now (`islandgap=` over RX_VK_RT_ISLAND_GAP)
float gap_now(const State& S) { return S.live.island_gap >= 0.0f ? S.live.island_gap : tuning().island_gap; }

/// RX_VK_RT_LAMPS_CTL's words that are the lights' (rt_emitters::Live), read once a frame (S.mu held). Nothing is read without the file. A change is logged; a new island gap makes the panes
/// again from their draws (the cache of islands is cleared and the held panes are let go: the ones out of view come back when they are seen), `relcut=` asks for the light block's reading
void poll_ctl(State& S) {
    static const char* const path = getenv("RX_VK_RT_LAMPS_CTL");
    if (!path || !*path) return;
    char text[256]{};
    FILE* f = fopen(path, "rb");
    if (!f) return;
    const size_t n = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    if (S.last_ctl == std::string(text, n)) return;
    S.last_ctl.assign(text, n);
    const float gap_before = gap_now(S);
    rt_emitters::Live now = S.live;
    if (!rt_emitters::apply_live_text(text, now)) return;
    S.live = now;
    if (S.live.emit_census != S.census_asked) {   // (a new `emitcensus=` word: the census starts again)
        S.census_asked = S.live.emit_census, S.census_left = S.live.emit_census, S.census_frames = 0, S.census_lines.clear(), g_stand_in_pixels.store(0);
        g_emit_census.store(S.census_left > 0);
    }
    g_pane_lights.store(S.live.pane_lights), g_point.store(S.live.point), g_block.store(S.live.relcut > 0.0f), g_flames.store(S.live.flames), g_census_all.store(S.live.flame_census_all), g_glass_panes.store(S.live.glass_panes < 0 ? 1 : S.live.glass_panes), g_flame_hold.store(S.live.flame_hold != 0), g_emit_auto.store(S.live.emit_auto > 0), S.book.set_flame_gain(S.live.flame_gain), g_census.store(S.live.flame_census || (getenv("RX_VK_RT_FLAME_CENSUS") && std::atoi(getenv("RX_VK_RT_FLAME_CENSUS")) != 0));
    S.list.flames_beside_lamps = S.live.flame_lamp || g_path_mode.load();
    S.book.set_window_share(S.live.window_share);
    g_sunpass.store(S.live.sun_pass != 0);
    if (S.live.sun_pass == 0 && S.sun_set.clear()) glass::rules_changed();   // (sunpass=0: the instances have their masks again, the rows are written again)
    if (gap_now(S) != gap_before) {
        clear_islands(S);
        const uint32_t gone = S.list.drop_panes();
        logf("vk: rt emitters: the island gap is now %.2f: %u panes let go, they are made again from their draws", static_cast<double>(gap_now(S)), gone);
    }
    logf("vk: rt emitters: live words now: panes=%s panelights=%d islandgap=%s relcut=%g (scene light %g) keep=%s paneflat=%g panemax=%g flames=%d flamelamp=%d flamecensus=%d windowshare=%g glasspanes=%d flamehold=%d flamegain=%g flameprog=%016llx,%016llx,%016llx,%016llx", S.live.point ? "point" : "centre", S.live.pane_lights ? 1 : 0,
         S.live.island_gap >= 0.0f ? std::to_string(static_cast<double>(S.live.island_gap)).c_str() : "env", static_cast<double>(S.live.relcut), static_cast<double>(S.scene_light),
         S.live.keep >= 0 ? std::to_string(S.live.keep).c_str() : "env", static_cast<double>(S.live.pane_flat), static_cast<double>(S.live.pane_max), flames_mode(),
         S.live.flame_lamp ? 1 : 0, S.live.flame_census_all ? 2 : S.live.flame_census ? 1 : 0, static_cast<double>(S.live.window_share), S.live.glass_panes < 0 ? 1 : S.live.glass_panes, g_flame_hold.load() ? 1 : 0, static_cast<double>(S.live.flame_gain), static_cast<unsigned long long>(S.live.flame_prog[0]), static_cast<unsigned long long>(S.live.flame_prog[1]), static_cast<unsigned long long>(S.live.flame_prog[2]),
         static_cast<unsigned long long>(S.live.flame_prog[3]));
}

/// The lights as grid_frame gives them with the live words applied: no pane under `panelights=0`, `paneflat=` and `panemax=`, and `keep=`'s fade of a light whose draw has not come for a while
void apply_live(const State& S, uint64_t frame, std::vector<rt_emitters::Emitter>& lights) {
    const rt_emitters::Live& v = S.live;
    if (v.pane_lights && v.pane_flat <= 0.0f && v.pane_max <= 0.0f && v.keep <= 0) return;
    std::vector<rt_emitters::Emitter> out;
    out.reserve(lights.size());
    for (rt_emitters::Emitter e : lights) {
        if (rt_emitters::is_pane(e) && !v.pane_lights) continue;
        if (!rt_emitters::pane_allowed(e, v)) continue;
        if (v.keep > 0) {
            const float fade = rt_emitters::keep_fade(frame > e.seen ? frame - e.seen : 0, static_cast<uint32_t>(v.keep));
            if (!(fade > 0.0f)) continue;
            for (float& c : e.colour) c *= fade;
        }
        out.push_back(e);
    }
    lights.swap(out);
}

/// A program's draw, as it looked the first time it made a pane: told with the list (`list=1`), for a program we cannot name (7b79f7353d5c033d: constant 47 / 24 / 1.5 by day and night)
std::string probe_of(const NvnState& s, const Program& p, const DrawArgs& d, const emit::Lit& lit, uint64_t order, const rt_emitters::PaneDraw& pd) {
    char b[1500];
    const int n = std::snprintf(b, sizeof b,
                                "draw %llu of the frame's scene draws before it: %d %s (%d triangles), %d instance(s), instanced %d; blend %s (src %d dst %d), depth test %d write %d; class %s dependence %s, the colour %.4g %.4g %.4g "
                                "(%s); the shape: %.2f m2, %u triangles, %u islands, bounds radius %.2f m; textures: ",
                                static_cast<unsigned long long>(order), d.count, d.indexed ? "indices" : "vertices", d.count / 3, d.instances, d.instances > 1 ? 1 : 0, (s.color.blend_en & 1) ? "on" : "off",
                                static_cast<int>(s.blend[0].src_rgb), static_cast<int>(s.blend[0].dst_rgb), static_cast<int>(s.ds.dt), static_cast<int>(s.ds.dw), lit.cls, lit.dep,
                                static_cast<double>(lit.rgb[0]), static_cast<double>(lit.rgb[1]), static_cast<double>(lit.rgb[2]), lit.exact ? "exact" : "texture taken as 1",
                                static_cast<double>(pd.surface.area), pd.surface.tris, pd.pieces, static_cast<double>(pd.bound_radius));
    std::string out(b, n > 0 ? static_cast<size_t>(std::min<int>(n, sizeof b - 1)) : 0);
    out += census::fragment_textures(s, p);
    return out;
}

void count_program(State& S, uint64_t key) {
    for (auto& kv : S.by_program)
        if (kv.first == key) return void(kv.second++);
    if (S.by_program.size() < 8) S.by_program.emplace_back(key, 1);
}

}  // namespace

const rt_emitters::Tuning& tuning() {
    // (its gain is not the lights': they are made at 1 and the look settings (rt_look.h) are applied when they are given to the passes, so a change needs no relight; the switch is the lantern light row's start)
    static const rt_emitters::Tuning t = rt_emitters::tuning_from(lights_on(), getenv("RX_VK_RT_EMITTERS"), getenv("RX_VK_RT_EMITTER_GAIN"), getenv("RX_VK_RT_EMITTER_CUTOFF"),
                                                            getenv("RX_VK_RT_EMITTER_RANGE"), getenv("RX_VK_RT_EMITTER_KEEP"), getenv("RX_VK_RT_EMITTER_MAX"),
                                                            getenv("RX_VK_RT_BULB_RADIUS"), getenv("RX_VK_RT_PANE_SHARE"), getenv("RX_VK_RT_PANES"), getenv("RX_VK_RT_GLOW"), getenv("RX_VK_RT_ISLAND_GAP"));
    return t;
}

namespace {

/// A light made (S.mu held): into the list, counted for its program, told when it is one of the first kLogNew new ones
void keep_light(State& S, uint64_t frame, const rt_emitters::Emitter& e, const char* what, const char* detail) {
    bool is_new = false;
    const uint64_t merged_before = S.stats.merged;
    const rt_emitters::Verdict r = S.list.note(frame, e, S.stats, &is_new);
    S.table.add(e.program, e.kind == rt_emitters::kBulb ? "bulb" : e.kind == rt_emitters::kWindow ? "window" : "glow", r, is_new, S.stats.merged != merged_before);
    if (r != rt_emitters::kTaken) return void(S.stats.verdicts[r]++);
    if (S.census_left > 0) {   // (the evidence that took the light, and what a run needs to read of it)
        char evidence[300];
        if (e.withheld) {   // (in the list's pool no triangle: it radiates nothing; told as a refusal, with why)
            census_note(S, e.program, {"program (emission term)", "withheld from the emission records: its folded colour (the draw's words with the texture taken as 1: an upper bound, not the picture's emission) is above the bound, or its shape is not planar enough", 0, 0, 0, 0, e.area, nullptr, e.place});
        } else {
            if (e.glass)
                std::snprintf(evidence, sizeof evidence, "program (opening, %s): glass pane, radiates to the face the receiver is on (both faces), its shadow ray ends 30 cm out, sky %s %.2f %.2f %.2f, holds while unseen (kept for the area); far-side verdict: the path status line's near side outdoors / closed in / undecided", what,
                              e.glass_sky ? "MEASURED behind the draw" : "from the mode's cube (not measured yet)", static_cast<double>(e.record[0]), static_cast<double>(e.record[1]), static_cast<double>(e.record[2]));
            else
                std::snprintf(evidence, sizeof evidence, "program (emission term): %s, holds while unseen (kept for the area)", what);
            const float ball = 4.0f * 3.14159265f * e.drawn_radius * e.drawn_radius;   // (a bulb is a ball, no triangles: its drawn colour over the ball's area)
            census_note(S, e.program, {evidence, nullptr, e.tris ? static_cast<uint32_t>(e.tris->size() / 9) : 0u, 0, 0, 0, e.kind == rt_emitters::kBulb && !e.tris ? ball : e.area, e.kind == rt_emitters::kBulb && !e.tris ? e.shown : e.record, e.place});
        }
    }
    if (is_new && e.kind == rt_emitters::kWindow) S.stats.window_new++;
    if (!is_new || S.told_new >= rt_emitters::kLogNew) return;
    S.told_new++;
    logf("vk: rt emitters: new light %u (%s of program %016llx) at %.2f %.2f %.2f: drawn colour %.4g %.4g %.4g, light colour %.4g %.4g %.4g, radius %.3f m, range %.2f m; %s",
         S.told_new, what, static_cast<unsigned long long>(e.program), static_cast<double>(e.place[0]), static_cast<double>(e.place[1]), static_cast<double>(e.place[2]),
         static_cast<double>(e.shown[0]), static_cast<double>(e.shown[1]), static_cast<double>(e.shown[2]), static_cast<double>(e.colour[0]), static_cast<double>(e.colour[1]),
         static_cast<double>(e.colour[2]), static_cast<double>(e.radius), static_cast<double>(e.range), detail);
}

/// A blended draw that tests depth and does not write it, whose program reads storage blocks (a particle system's: a flame is one): counted by program, and once an interval each program's folded colour, its
/// blocks and the first records of the draw decoded (`flamecensus=1`; rt_flame_census.h). Costs a read of the program and of a few records, once a program an interval
void census_draw(const NvnState& s, const Program& p, const DrawArgs& d, uint32_t width = 0, uint32_t height = 0, uint32_t format = 0) {
    const bool all = g_census_all.load();   // (`flamecensus=2`: no filter on depth or storage blocks)
    if (!all && !(s.ds.dt && !s.ds.dw)) return;
    State& S = st();
    if (!all && !emit::reads_storage(p)) return;
    bool look = false;
    {
        std::lock_guard lk(S.mu);
        frame_begin(S, texture_frame_no());
        rt_flame_census::Row* r = S.census.row(p.key);
        if (!r) return;
        rt_flame_census::Census::add(*r, d.count > 0 ? static_cast<uint32_t>(d.count) : 0u, d.instances > 0 ? static_cast<uint32_t>(d.instances) : 0u, d.indexed, d.indirect != 0);
        r->src = static_cast<int>(s.blend[0].src_rgb), r->dst = static_cast<int>(s.blend[0].dst_rgb), r->src_a = static_cast<int>(s.blend[0].src_a), r->dst_a = static_cast<int>(s.blend[0].dst_a);
        r->depth_test = s.ds.dt != 0, r->depth_write = s.ds.dw != 0;
        if (width) r->offscreen = true, r->target_w = width, r->target_h = height, r->target_format = format;
        look = !r->looked;
        r->looked = true;
    }
    if (!look) return;
    rt_flame_census::Row mine;
    emit::Unlit u;
    const emit::SpriteAnswer census_answer = emit::sprite_of(s, p, u, true);
    mine.frag_hash = u.frag_hash;
    switch (census_answer) {
        case emit::SpriteAnswer::kYes: mine.fragment = "unlit with textures", mine.folded = true, std::memcpy(mine.rgb, u.rgb, sizeof mine.rgb), mine.alpha = u.alpha; break;
        case emit::SpriteAnswer::kLit: mine.fragment = "lit (a lighting loop)"; break;
        case emit::SpriteAnswer::kScreen: mine.fragment = "unlit but screen-dependent", mine.folded = true, std::memcpy(mine.rgb, u.rgb, sizeof mine.rgb), mine.alpha = u.alpha; break;
        case emit::SpriteAnswer::kPending: mine.fragment = "not read yet"; break;
        default: mine.fragment = "without textures"; break;
    }
    const emit::Bounds bounds = emit::bounds_of(s, d, false);
    if (bounds.ok) {
        mine.placed = true, mine.radius = bounds.radius;
        for (int r = 0; r < 3; r++) mine.centre[r] = bounds.m[4 * r] * bounds.centre[0] + bounds.m[4 * r + 1] * bounds.centre[1] + bounds.m[4 * r + 2] * bounds.centre[2] + bounds.m[4 * r + 3];
    }
    emit::ParticleLook pl;
    emit::particle_look(s, p, d, rt_flame_census::kRecordsMax, pl);
    std::lock_guard lk(S.mu);
    rt_flame_census::Row* r = S.census.row(p.key);
    if (!r) return;
    if (mine.fragment == "not read yet") r->looked = false;   // (the program was not read this frame: asked again with the next draw)
    r->fragment = mine.fragment, r->folded = mine.folded, r->alpha = mine.alpha, r->placed = mine.placed, r->radius = mine.radius;
    std::memcpy(r->rgb, mine.rgb, sizeof r->rgb), std::memcpy(r->centre, mine.centre, sizeof r->centre);
    r->vs_blocks = pl.vs_blocks, r->fs_blocks = pl.fs_blocks, r->record_stride = pl.record_stride, r->table_stride = pl.table_stride;
    std::memcpy(r->vs_bytes, pl.vs_bytes, sizeof r->vs_bytes), std::memcpy(r->fs_bytes, pl.fs_bytes, sizeof r->fs_bytes);
    r->map = pl.map, r->records = pl.records, r->frag_hash = mine.frag_hash;
    if (mine.frag_hash == rt_emitters::kFlipbookHash) {   // (the flip-book family: the vertex stage's own run, a few sprites as it puts them in the world this frame)
        emit::FlipRead fr;
        const bool ran = emit::flip_sprites(s, p, d, rt_flame_census::kRecordsMax, fr);
        r->sprites.clear();
        if (!ran) r->sprites.push_back("vk: rt emitters: flame census: program " + std::string(rt_flame_census::hex16(p.key)) + ": the vertex stage was not run: " + fr.why);
        for (uint32_t k = 0; k < fr.sprites.size(); k++) {
            const emit::FlipSprite& sp = fr.sprites[k];
            rt_flame_census::SpriteLine line;
            line.instance = sp.instance, line.corners = sp.corners, line.layer = sp.layer, line.opacity = sp.opacity, line.size = sp.size;
            std::memcpy(line.corner, sp.corner, sizeof line.corner), std::memcpy(line.uv, sp.uv, sizeof line.uv);
            std::memcpy(line.in4, sp.in4, sizeof line.in4), std::memcpy(line.in5, sp.in5, sizeof line.in5), std::memcpy(line.in12, sp.in12, sizeof line.in12);
            r->sprites.push_back(rt_flame_census::format_sprite(p.key, k, line));
        }
        if (ran && fr.sprites.empty()) r->sprites.push_back("vk: rt emitters: flame census: program " + std::string(rt_flame_census::hex16(p.key)) + ": no live sprite among the instances read");
    }
    if (pl.records.empty() && pl.map_ok) r->records.push_back("(the draw has no instance to read)");
}

/// The sprites a flip-book flame draw makes this frame, each checked (rt_flame_sprite.h): `ok` the ones that may be lights with their records' numbers `ids`, `refused` the others counted by reason, `why` the reason
/// the vertex stage could not be run when it could not. S.mu is not held
struct FlameSprites {
    std::vector<rt_flame_sprite::Sprite> ok;
    std::vector<uint32_t> ids;
    uint64_t refused[static_cast<size_t>(rt_flame_sprite::Why::kCount)]{};
    uint64_t read = 0;
    bool ran = false;
    std::string why;
};
FlameSprites read_flame_sprites(const NvnState& s, const Program& p, const DrawArgs& d) {
    FlameSprites out;
    emit::FlipRead fr;
    emit::ParticleRead got;
    out.ran = emit::flip_sprites(s, p, d, rt_flame_sprite::kLanes * 2, fr), out.why = fr.why, out.read = fr.sprites.size();
    emit::particle_places(s, p, d, rt_flame_sprite::kLanes * 2, got);
    for (const emit::FlipSprite& fs : fr.sprites) {
        rt_flame_sprite::Sprite sp;
        std::memcpy(sp.corner, fs.corner, sizeof sp.corner), std::memcpy(sp.uv, fs.uv, sizeof sp.uv);
        std::memcpy(sp.in4, fs.in4, sizeof sp.in4), std::memcpy(sp.in5, fs.in5, sizeof sp.in5), std::memcpy(sp.in12, fs.in12, sizeof sp.in12);
        sp.layer = fs.layer, sp.opacity = fs.opacity, sp.size = fs.size;
        uint32_t id = fs.instance;
        for (const emit::ParticleState& ps : got.live)
            if (ps.instance == fs.instance) std::memcpy(sp.origin, ps.origin, sizeof sp.origin), sp.has_origin = true, id = ps.index;
        const rt_flame_sprite::Why why = rt_flame_sprite::check(sp);
        out.refused[static_cast<size_t>(why)]++;
        if (why != rt_flame_sprite::Why::kOk) continue;
        out.ok.push_back(sp), out.ids.push_back(id);
    }
    return out;
}

/// The material slot of a lane (the pool's: a lane keeps its slot; when the pool is full a slot nobody used for 120 frames is taken over), 0 when there is none. S.mu held
uint32_t lane_slot(State& S, uint64_t lane_key, uint64_t frame) {
    State::LaneSlot& ls = S.lane_slots[lane_key];
    if (!ls.slot) {
        if (S.pool_next < S.pool_count) ls.slot = S.pool_first + S.pool_next++;
        else
            for (auto& kv : S.lane_slots)
                if (kv.second.slot && kv.first != lane_key && frame > kv.second.frame + 120) {
                    ls.slot = kv.second.slot, kv.second.slot = 0;
                    break;
                }
    }
    if (ls.slot) ls.frame = frame;
    return ls.slot;
}

/// A lane's light for the sprite `sp` (null: an empty lane, no triangle), with the job that evaluates its record this frame and the sprite's upper bound for the cells' ranking and the status. S.mu held
rt_emitters::Emitter make_lane(State& S, const Program& p, uint64_t lane_key, uint32_t lane, uint32_t slot, const float origin[3], const rt_flame_sprite::Sprite* sp, float transmit, uint64_t frame) {
    rt_emitters::Emitter e;
    e.kind = rt_emitters::kBulb, e.flame = e.sprite = e.particle = true, e.lane = lane, e.key = lane_key, e.program = p.key, e.mesh = p.key, e.seen = frame;
    std::memcpy(e.place, origin, 3 * sizeof(float));
    e.slot = slot, e.slot_has_record = true;
    e.colour[0] = e.colour[1] = e.colour[2] = 0.0f;   // (no stand-in light: the flame is its quads)
    if (!sp) return e;
    auto tris = std::make_shared<std::vector<float>>(18);
    rt_flame_sprite::triangles(*sp, tris->data());
    e.tris = tris, e.area = rt_flame_sprite::area(*sp), e.drawn_radius = 0.5f * sp->size, e.radius = std::max(0.15f, 0.5f * sp->size);
    // (the host's upper bound of the sprite, the texture taken as 1: for the cells' ranking and the status; the GPU evaluates the real record)
    const float a = rt_flame_sprite::opacity_bound(*sp) * transmit;
    for (int c = 0; c < 3; c++) e.radiance[c] = e.record[c] = std::max(sp->in4[c], 0.0f) * sp->in12[c] * a;
    e.sprite_power = 3.14159265f * e.area * (0.2126f * e.radiance[0] + 0.7152f * e.radiance[1] + 0.0722f * e.radiance[2]);
    S.sp.power_frame += e.sprite_power, S.sp.quads++, S.sp.quads_frame++;
    SpriteJob job;
    job.slot = slot, job.layer = sp->layer, job.opacity = sp->opacity, job.gain = transmit;
    std::memcpy(job.in4, sp->in4, sizeof job.in4), std::memcpy(job.in5, sp->in5, sizeof job.in5), std::memcpy(job.in12, sp->in12, sizeof job.in12);
    float lo[2] = {1e30f, 1e30f}, hi[2] = {-1e30f, -1e30f};
    for (int k = 0; k < 4; k++)
        for (int c = 0; c < 2; c++) lo[c] = std::min(lo[c], sp->uv[k][c]), hi[c] = std::max(hi[c], sp->uv[k][c]);
    job.uv[0] = lo[0], job.uv[1] = lo[1], job.uv[2] = hi[0], job.uv[3] = hi[1];
    t_sprites.push_back(job), t_sprite_program = p.key;
    return e;
}

/// A flip-book flame draw: its sprites, as the vertex stage puts them in the world this frame, each checked (a wrong reading is no light and is counted by reason), then one quad each in the emitter list, in a lane of
/// the flame (the particle's record number modulo the lanes: a lane keeps its entry while the flame lives, so a quad that moves every frame changes no light's number and the cells are not made again), with a record
/// of its own that the scene's job evaluates this frame (SpriteJob). `flames=0` makes none of it. S.mu is not held
void flipbook_draw(const NvnState& s, const Program& p, const DrawArgs& d, const View& v) {
    State& S = st();
    const FlameSprites fsp = read_flame_sprites(s, p, d);
    std::lock_guard lk(S.mu);
    const uint64_t frame = texture_frame_no();
    frame_begin(S, frame);
    State::SpriteStats& st = S.sp;
    st.draws++, st.read += fsp.read;
    if (!fsp.ran && st.vm_why.empty()) st.vm_why = fsp.why, logf("vk: rt emitters: flame sprites: the vertex stage of program %016llx could not be run: %s", static_cast<unsigned long long>(p.key), fsp.why.c_str());
    for (size_t k = 1; k < static_cast<size_t>(rt_flame_sprite::Why::kCount); k++) st.refused[k] += fsp.refused[k];
    if (fsp.ok.empty()) return;
    if (S.pool_count == 0) return void(st.refused[static_cast<size_t>(rt_flame_sprite::Why::kNoSlot)] += fsp.ok.size());
    // (the flame's anchor: the mean of its sprites' record origins, on a half metre: one flame of one program is one anchor, the lanes' entries stand at it while the quads move)
    float origin[3] = {0, 0, 0};
    for (const rt_flame_sprite::Sprite& sp : fsp.ok)
        for (int c = 0; c < 3; c++) origin[c] += sp.origin[c] / static_cast<float>(fsp.ok.size());
    uint64_t anchor = p.key * 0x9e3779b97f4a7c15ull;
    for (int c = 0; c < 3; c++) anchor = (anchor ^ static_cast<uint64_t>(static_cast<int64_t>(std::llround(origin[c] * 2.0f)))) * 0x100000001b3ull;
    const std::vector<float> transmit = v.valid ? rt_flame_sprite::transmittance(fsp.ok, v.eye) : std::vector<float>(fsp.ok.size(), 1.0f);
    int pick[rt_flame_sprite::kLanes];   // (a lane for each sprite by its record's number; two sprites of a lane: the larger stands)
    std::fill(std::begin(pick), std::end(pick), -1);
    for (size_t k = 0; k < fsp.ok.size(); k++) {
        int& at = pick[fsp.ids[k] % rt_flame_sprite::kLanes];
        if (at < 0 || fsp.ok[k].size > fsp.ok[static_cast<size_t>(at)].size) at = static_cast<int>(k);
    }
    uint32_t& used = S.anchor_lanes[anchor];
    for (uint32_t lane = 0; lane < rt_flame_sprite::kLanes; lane++) {
        if (pick[lane] >= 0) used |= 1u << lane;
        if (!(used & (1u << lane))) continue;
        const uint64_t lane_key = (anchor ^ (0x51ed270b2ull + lane)) * 0x9e3779b97f4a7c15ull;
        const uint32_t slot = lane_slot(S, lane_key, frame);
        if (!slot) {
            st.refused[static_cast<size_t>(rt_flame_sprite::Why::kNoSlot)]++;
            continue;
        }
        const size_t k = pick[lane] >= 0 ? static_cast<size_t>(pick[lane]) : 0;
        const rt_emitters::Emitter e = make_lane(S, p, lane_key, lane, slot, origin, pick[lane] >= 0 ? &fsp.ok[k] : nullptr, pick[lane] >= 0 ? transmit[k] : 1.0f, frame);
        bool is_new = false;
        S.stats.draws++;
        S.table.add(p.key, "flame", S.list.note(frame, e, S.stats, &is_new), is_new, false);
    }
}

/// The programs taken as flames without a word (the control file's `flameprog=` adds to them): the torch's, `a2debe06673a442c`, a mesh whose colour is a ramp over a density from screen-space buffers; and, of the stick's census
/// (the particle layer, 640 x 360 half floats), the two programs of the same family (272-byte records in a block of 17408 bytes, a mesh of 72 or 252 indices, unlit, depth tested, not written) that stand at the stick's tip: `c9e980fbc3f581c6`
/// (blend src alpha, one minus src alpha: the body) and `ba32962d41ba50fa` (src one, dst one: the glow) By a list and
/// not by a rule: what sets it apart (a blended draw of 90 indices that reads one 272-byte record, a fragment stage with a refraction buffer and a ramp) is the torch's alone among the programs read so far
constexpr uint64_t kBuiltinMeshFlames[] = {0xa2debe06673a442cull, 0xc9e980fbc3f581c6ull, 0xba32962d41ba50faull};

/// A program the control file's `flameprog=<key>` names: treated as the flip-book family (the next check run's pixel history names the draws that make the flames; this wires one in at once)
/// `emitcensus=`: a draw the rule took (`reason` empty) or refused, by program, route and reason (S.mu held; only while a census runs)
void census_note(State& S, uint64_t program, const CensusFacts& f) {
    if (S.census_left <= 0) return;
    if (!f.reason && f.rgb && (f.area <= 0.0f || 0.2126f * f.rgb[0] + 0.7152f * f.rgb[1] + 0.0722f * f.rgb[2] <= 1e-4f)) return void(S.census_empty++);   // (a light with nothing in it radiates nothing: counted, not listed)
    char key[96];
    std::snprintf(key, sizeof key, "%016llx|%s|%s", static_cast<unsigned long long>(program), f.route, f.reason ? f.reason : "");
    State::CensusLine& l = S.census_lines[key];
    l.program = program, l.route = f.route, l.reason = f.reason ? f.reason : "", l.taken = !f.reason || !*f.reason;
    l.draws++, l.tris = f.tris, l.area = f.area, l.tw = f.tw, l.th = f.th, l.tf = f.tf;
    if (f.rgb) std::memcpy(l.rgb, f.rgb, sizeof l.rgb);
    if (f.place) std::memcpy(l.place, f.place, sizeof l.place);
}
/// The census's end: the lights taken, strongest first, then the draws refused by their number of draws, one line each, and the totals
void census_tell(State& S) {
    // (the list's lights that have no triangle in the emissive list give no light in the path-traced mode: told as refusals, by program)
    S.list.for_each([&](const rt_emitters::Emitter& e) {
        if (e.hold) return;
        const uint32_t n = S.book.emissive_triangles_of(e.key);
        if (n == ~0u) census_note(S, e.program, {"program (emission term)", "not in the grid (over its capacity): gives no light in the path-traced mode", 0, 0, 0, 0, e.area, nullptr, e.place});
        else if (n == 0 && !e.withheld) census_note(S, e.program, {"program (emission term)", "no triangle in the emissive list (no material slot or no record): gives no light in the path-traced mode: there is no stand-in light", 0, 0, 0, 0, e.area, nullptr, e.place});
    });
    std::vector<const State::CensusLine*> taken, refused;
    uint64_t taken_draws = 0, refused_draws = 0;
    for (const auto& kv : S.census_lines) (kv.second.taken ? taken : refused).push_back(&kv.second), (kv.second.taken ? taken_draws : refused_draws) += kv.second.draws;
    const auto power = [](const State::CensusLine* l) { return 3.14159265f * l->area * (0.2126f * l->rgb[0] + 0.7152f * l->rgb[1] + 0.0722f * l->rgb[2]); };
    std::sort(taken.begin(), taken.end(), [&](const State::CensusLine* a, const State::CensusLine* b) { return power(a) > power(b); });
    std::sort(refused.begin(), refused.end(), [](const State::CensusLine* a, const State::CensusLine* b) { return a->draws > b->draws; });
    logf("vk: rt emit census (%llu frames): %zu emitters taken in %llu draws, %zu refusals in %llu draws; taken first (route, program, triangles, area, the record's colour, the power pi x area x luminance, the target), then refused by draws",
         static_cast<unsigned long long>(S.census_frames), taken.size(), static_cast<unsigned long long>(taken_draws), refused.size(), static_cast<unsigned long long>(refused_draws));
    for (size_t i = 0; i < taken.size() && i < 40; i++) {
        const State::CensusLine& l = *taken[i];
        logf("vk: rt emit census:   TAKEN  %-26s program %016llx: %llu draws, %u triangles, %.3f m2, record %.3f %.3f %.3f, power %.3f, target %ux%u format %u, at %.2f %.2f %.2f", l.route.c_str(), static_cast<unsigned long long>(l.program),
             static_cast<unsigned long long>(l.draws), l.tris, static_cast<double>(l.area), static_cast<double>(l.rgb[0]), static_cast<double>(l.rgb[1]), static_cast<double>(l.rgb[2]), static_cast<double>(power(&l)), l.tw, l.th, l.tf,
             static_cast<double>(l.place[0]), static_cast<double>(l.place[1]), static_cast<double>(l.place[2]));
    }
    for (size_t i = 0; i < refused.size() && i < 40; i++) {
        const State::CensusLine& l = *refused[i];
        logf("vk: rt emit census:   REFUSED %-25s program %016llx: %llu draws, target %ux%u format %u: %s", l.route.c_str(), static_cast<unsigned long long>(l.program), static_cast<unsigned long long>(l.draws), l.tw, l.th, l.tf, l.reason.c_str());
    }
    logf("vk: rt emit census: pixels lit this census by a light that is NOT an emissive-list entry (the grid's stand-in lights, the game's lamps, the lantern lights' pass): %llu (it must read 0 in the path-traced mode)", static_cast<unsigned long long>(g_stand_in_pixels.load()));
    if (S.census_empty) logf("vk: rt emit census: %llu draws of lights with nothing in them (no triangle, or no power) are not listed", static_cast<unsigned long long>(S.census_empty));
    S.census_empty = 0, S.census_lines.clear();
}

/// A program the control file's `flameprog=<key>` names, or (while the general rule is off) the built-in list's: taken as a flame mesh whatever the rule says, for the next run to look at; a diagnostic
bool named_flame(uint64_t key) {
    if (!g_emit_auto.load())
        for (const uint64_t k : kBuiltinMeshFlames)
            if (k == key) return true;
    State& S = st();
    std::lock_guard lk(S.mu);
    for (const uint64_t k : S.live.flame_prog)
        if (k && k == key) return true;
    return false;
}

/// The general rule's way to the picture (`emitauto=1`) for the draws of a program that are not the flip-book family's and not a bulb: a blended draw, depth tested and not written, of a fragment program with NO lighting
/// loop (it writes a colour of its own: a flame, a glow, a halo), not a character's, into the scene's colour or a half-float particle layer, whose mesh the vertex stage can place. The evidence then decides: what the draw adds
/// to the picture is its record, and a program whose draws add nothing (a shadow, a haze) or next to nothing is refused for a while. `layer` is the target's account: false when it is neither. S.mu not held
struct TargetFacts {   // (the draw's target: whether the measurement works on it, its size and format)
    bool ok = false;
    uint32_t w = 0, h = 0, f = 0;
};
bool mesh_flame_program(const NvnState& s, const Program& p, const DrawArgs& d, bool skinned, const TargetFacts& tg) {
    const bool target_ok = tg.ok;
    const uint32_t tw = tg.w, th = tg.h, tf = tg.f;
    if (flames_mode() == 0) return false;
    const bool forced = named_flame(p.key), autom = g_emit_auto.load();
    if (!forced && !autom) return false;
    State& S = st();
    const uint64_t frame = texture_frame_no();
    const auto refuse = [&](const char* why) {
        std::lock_guard lk(S.mu);
        census_note(S, p.key, {"picture", why, 0, tw, th, tf});
        return false;
    };
    if (!forced) {
        if ((s.color.blend_en & 1) == 0) return false;   // (an opaque draw: the program's own route, or none)
        if (skinned) return refuse("skinned: a character's layer (an eye, a glint) is no light");
        if (!s.ds.dt) return refuse("no depth test: the interface or a screen effect");
        if (s.ds.dw) return refuse("writes depth: not a layer over the world");
        if (d.mesh || d.instances < 1 || d.count < 3) return refuse("not a mesh draw");
        if (!target_ok) return refuse("target neither the scene's colour nor a half-float layer: the interface");
        std::lock_guard lk(S.mu);
        const auto it = S.refused.find(p.key);
        if (it != S.refused.end() && it->second.until > frame) {
            it->second.draws++;
            census_note(S, p.key, {"picture", it->second.why.c_str(), 0, tw, th, tf});
            return false;
        }
    }
    {
        std::lock_guard lk(S.mu);
        const auto it = S.mesh_route.find(p.key);
        if (it != S.mesh_route.end()) return it->second || forced ? it->second : (census_note(S, p.key, {"picture", "lit (a lighting loop) or a bulb evaluated from its words: their own routes", 0, tw, th, tf}), false);
    }
    emit::Unlit u;
    const emit::SpriteAnswer answer = emit::sprite_of(s, p, u, true);
    if (answer == emit::SpriteAnswer::kPending) return false;
    emit::Unlit bulb;
    const bool evaluated = !forced && (answer == emit::SpriteAnswer::kLit || emit::unlit_of(s, p, bulb));
    const bool mesh = !evaluated && u.frag_hash != rt_emitters::kFlipbookHash;
    std::lock_guard lk(S.mu);
    S.mesh_route[p.key] = mesh;
    if (!mesh && autom && !forced) census_note(S, p.key, {"picture", answer == emit::SpriteAnswer::kLit ? "lit (a lighting loop): its emission, if it has a term, is the program route's" : "a bulb or a flip-book flame: evaluated from its words", 0, tw, th, tf});
    return mesh;
}

/// The radiance a measured flame's light is ranked by until the first measurement is read back (about six frames): only the range and the cells it is listed in come of it; the record the sampler reads is
/// the measurement itself, written by the pass from the draw's first frame. A tenth of the torch's measured mean (0.73 0.18 0.04 in the pixel history of the Deku Tree), warm
constexpr float kMeasuredStart[3] = {0.1f, 0.05f, 0.01f};

/// A flame the game draws as a mesh: its triangles in the world this frame (the draw's vertex stage in the interpreter, the stage's world place: location 15, else 12), checked, as one light of the list in a
/// lane of its own (a slot of the records' pool, kept while the flame stands: its anchor is the record's own origin on a half metre, the mesh's centre when the record is not read), both sides radiating, no
/// cosine at the emitter. The light's colour is not known here: the path pass measures what the draw adds to the picture (measure_take, vk_rt_path.cpp) and writes it into the slot. `flames=0` makes none of it
void measured_flame_draw(const NvnState& s, const Program& p, const DrawArgs& d, const View& v) {
    State& S = st();
    {   // (the draws measured in a frame are capped: the vertex stage's run and the measurement are not free)
        std::lock_guard lk(S.mu);
        const uint64_t f = texture_frame_no();
        if (S.candidates_for != f) S.candidates_for = f, S.candidates_frame = 0;
        if (S.candidates_frame >= rt_emitters::kCandidatesMax) return census_note(S, p.key, {"picture", "capped: more measured draws than a frame measures (16)"});
    }
    emit::MeshRead mr;
    const bool ran = emit::flame_mesh(s, p, d, 0, rt_flame_mesh::kTrisMax * 3, mr);
    rt_flame_mesh::Mesh mesh;
    const rt_flame_mesh::Why why = ran ? rt_flame_mesh::build(mr.places, mr.vertices, mr.strip, mesh) : rt_flame_mesh::Why::kNoVertices;
    emit::ParticleRead got;
    if (why == rt_flame_mesh::Why::kOk) emit::particle_places(s, p, d, 1, got);
    std::lock_guard lk(S.mu);
    const uint64_t frame = texture_frame_no();
    frame_begin(S, frame);
    State::MeshStats& ms = S.mesh;
    ms.draws++;
    if (!ran && ms.why.empty()) ms.why = mr.why, logf("vk: rt emitters: flame mesh: the vertex stage of program %016llx could not be run: %s", static_cast<unsigned long long>(p.key), mr.why.c_str());
    if (why != rt_flame_mesh::Why::kOk) {
        ms.refused[static_cast<size_t>(why)]++;
        if (!ran) S.refused[p.key] = {frame + rt_emitters::kRefuseFrames * 20, std::string("no world place: ") + mr.why, 0};   // (a program whose vertex stage the interpreter cannot place is not asked again for a long while)
        census_note(S, p.key, {"picture", ran ? rt_flame_mesh::why_name(why) : "the vertex stage gives no world place the interpreter can read"});
        return;
    }
    ms.loc = mr.location;
    if (!got.live.empty() && rt_flame_sprite::finite3(got.live[0].origin)) {   // (the mesh's place against the record's own origin: a program whose location 12 or 15 is the camera's space, not the world's (a place of a few metres in front of the camera wherever it is), is no light there)
        const float dx = mesh.centre[0] - got.live[0].origin[0], dy = mesh.centre[1] - got.live[0].origin[1], dz = mesh.centre[2] - got.live[0].origin[2];
        if (dx * dx + dy * dy + dz * dz > rt_flame_sprite::kOriginBound * rt_flame_sprite::kOriginBound * 4.0f) {
            S.refused[p.key] = {frame + rt_emitters::kRefuseFrames * 20, "its vertex stage's place is not the world's: the mesh stands far from its record's own origin (the camera's space, not the world's)", 0};
            census_note(S, p.key, {"picture", "its vertex stage's place is not the world's: the mesh stands far from its record's own origin (the camera's space, not the world's)"});
            return;
        }
    }
    if (S.pool_count == 0) return void(ms.no_slot++);
    float origin[3] = {mesh.centre[0], mesh.centre[1], mesh.centre[2]};
    if (!got.live.empty() && rt_flame_sprite::finite3(got.live[0].origin)) std::memcpy(origin, got.live[0].origin, sizeof origin);
    uint64_t anchor = p.key * 0x9e3779b97f4a7c15ull;
    for (int c = 0; c < 3; c++) anchor = (anchor ^ static_cast<uint64_t>(static_cast<int64_t>(std::llround(origin[c] * 2.0f)))) * 0x100000001b3ull;
    uint64_t lane_key = (anchor ^ 0x4d455348ull) * 0x9e3779b97f4a7c15ull;
    uint32_t merged = 0;
    if (g_flame_hold.load() && S.list.claim_held(p.key, mesh.centre, 0.8f, &lane_key, &merged)) S.stats.hold_merged += merged;   // (the same flame as a held one: its key, its slot; the stacked copies are let go)
    const uint32_t slot = lane_slot(S, lane_key, frame);
    if (!slot) return void(ms.no_slot++);
    {
        State::Measured& mm = S.measured[slot];
        mm.program = p.key, mm.key = lane_key, mm.mesh_area = mesh.area;
    }
    rt_emitters::Emitter e;
    e.kind = rt_emitters::kBulb, e.flame = e.sprite = e.particle = true, e.lane = 0, e.key = lane_key, e.program = p.key, e.mesh = p.key, e.seen = frame;
    std::memcpy(e.place, mesh.centre, sizeof e.place);
    e.slot = slot, e.slot_has_record = true;
    e.colour[0] = e.colour[1] = e.colour[2] = 0.0f;
    e.tris = std::make_shared<std::vector<float>>(mesh.tris);
    e.area = mesh.area, e.drawn_radius = 0.5f * mesh.extent, e.radius = std::max(0.15f, 0.5f * mesh.extent);
    const auto m = S.measured.find(slot);
    for (int c = 0; c < 3; c++) e.radiance[c] = e.record[c] = m != S.measured.end() && m->second.results_seen > 0 ? std::max(m->second.rgb[c], 0.01f) : kMeasuredStart[c];
    e.hold = g_flame_hold.load();   // (the light stands while the flame is covered or out of view: grid_frame's release_held)
    e.sprite_power = 3.14159265f * e.area * (0.2126f * e.radiance[0] + 0.7152f * e.radiance[1] + 0.0722f * e.radiance[2]);
    ms.lights++, ms.last_tris = mesh.used, ms.last_area = static_cast<double>(mesh.area);
    float area = 0.0f;
    if (v.valid) area = rt_flame_mesh::projected_area_px(mesh.tris, v.view_proj, static_cast<float>(v.width), static_cast<float>(v.height));
    const float rho = m != S.measured.end() ? m->second.rho : 0.0f;
    uint32_t need = rho > 0.0f && area > 0.0f ? static_cast<uint32_t>(rt_emitters::kPartial * rho * area) : 0u;
    need = need > 0u ? std::max(need, rt_flame_mesh::kMinPixels) : 0u;
    S.measure_ctx[slot][frame % 16] = {frame, area, need};
    S.candidates_frame++;
    const State::Measured& mnow = S.measured[slot];
    const bool steady_skip = mnow.steady && (frame % rt_emitters::kSteadyEvery) != (slot % rt_emitters::kSteadyEvery);   // (a draw whose record does not move is measured every kSteadyEvery frames, the record held between)
    const rt_flame_mesh::Rect rect = v.valid ? rt_flame_mesh::screen_rect(mesh.tris, v.view_proj, 0.01f) : rt_flame_mesh::Rect{};
    if (!steady_skip && !rect.empty() && area > 0.0f) {
        t_measure.program = p.key, t_measure.slot = slot, t_measure.need = need, t_measure.area = area;
        t_measure.rect[0] = rect.x0, t_measure.rect[1] = rect.y0, t_measure.rect[2] = rect.x1, t_measure.rect[3] = rect.y1;
    }
    float power_rgb[3] = {mnow.rgb[0], mnow.rgb[1], mnow.rgb[2]};   // (what was measured, not the floor the ranking starts from)
    census_note(S, p.key, {mnow.steady ? "picture (rise measured, steady: every 8th frame; holds while covered and unseen)" : "picture (rise measured every frame; holds while covered and unseen)", nullptr, mesh.used, 0, 0, 0, mesh.area, power_rgb, mesh.centre});
    if (m != S.measured.end() && m->second.results_seen >= 3 && 3.14159265f * mesh.area * (0.2126f * e.radiance[0] + 0.7152f * e.radiance[1] + 0.0722f * e.radiance[2]) < rt_emitters::kPowerFloor)
        return void(S.stats.below_floor++);   // (below the power floor: not listed; measured all the same, it may brighten)
    bool is_new = false;
    S.stats.draws++;
    S.table.add(p.key, "flame", S.list.note(frame, e, S.stats, &is_new), is_new, false);
}

/// A blended depth-testing draw whose program reads storage blocks: a particle system. Its fragment stage says what it is (rt_emitters::kFlipbookHash): the flip-book flame family is a flame (flipbook_draw); a
/// program that shows the scene behind it is haze, a lit one is smoke or dust: no light. `flames=0` counts the draw and does nothing else
bool particle_flame_draw(const NvnState& s, const Program& p, const DrawArgs& d, const View& v) {
    emit::Unlit u;
    const emit::SpriteAnswer answer = emit::sprite_of(s, p, u, true);
    rt_emitters::ParticleDraw pd;
    pd.blended = true, pd.depth_test = s.ds.dt != 0, pd.depth_write = s.ds.dw != 0;
    pd.fragment = answer == emit::SpriteAnswer::kYes ? 0u : answer == emit::SpriteAnswer::kScreen ? 1u : answer == emit::SpriteAnswer::kPending ? 3u : answer == emit::SpriteAnswer::kNo ? 4u : 2u;
    pd.flipbook = u.frag_hash == rt_emitters::kFlipbookHash || named_flame(p.key);
    pd.layout = true, pd.live = 1;
    rt_emitters::Emitter unused;
    const rt_emitters::Verdict verdict = rt_emitters::make_particle_flame(pd, tuning(), v.valid ? v.eye : nullptr, p.key, 1, unused);
    {
        State& S = st();
        std::lock_guard lk(S.mu);
        frame_begin(S, texture_frame_no());
        S.table.add(p.key, "flame", pd.flipbook ? rt_emitters::kTaken : verdict);
        S.stats.verdicts[pd.flipbook ? rt_emitters::kTaken : verdict]++;
    }
    if (!pd.flipbook || flames_mode() == 0 || !pd.depth_test || pd.depth_write) return true;
    flipbook_draw(s, p, d, v);
    return true;
}

/// A textured unlit additive draw that tests depth and does not write it (S.mu held): a flame, or why not. With `flames=0` it is counted, by program, and the first few are told in full: what the
/// classification finds in front of a torch, so that one run says whether to turn the word on
void flame_draw(State& S, const Program& p, const rt_emitters::BulbDraw& b, const View& v, uint64_t frame) {
    rt_emitters::Emitter e;
    const int mode = flames_mode();
    const rt_emitters::Verdict verdict = rt_emitters::make_flame(b, tuning(), v.valid ? v.eye : nullptr, p.key, mode, e);
    S.table.add(p.key, "flame", verdict);
    S.stats.verdicts[verdict]++;
    if (verdict == rt_emitters::kFlameOff && S.flames_told < rt_emitters::kFlamesTold) {
        S.flames_told++;
        logf("vk: rt emitters: flame candidate %u (flames=0, not a light) of program %016llx at %.2f %.2f %.2f: drawn colour (texture as 1) %.4g %.4g %.4g, radius %.3f m, %u triangles, blend src %d dst %d, "
             "depth test %d write %d, mesh %016llx",
             S.flames_told, static_cast<unsigned long long>(p.key), static_cast<double>(e.place[0]), static_cast<double>(e.place[1]), static_cast<double>(e.place[2]), static_cast<double>(b.rgb[0]),
             static_cast<double>(b.rgb[1]), static_cast<double>(b.rgb[2]), static_cast<double>(b.radius), b.tris, b.src, b.dst, b.depth_test ? 1 : 0, b.depth_write ? 1 : 0, static_cast<unsigned long long>(b.mesh));
        return;
    }
    (void)frame;   // (a textured unlit sprite with no storage block is counted and told, and is no light: the only flames are the flip-book family's sprites, evaluated, flipbook_draw)
}

/// An unlit blended draw: a bulb, or not
void bulb_draw(const NvnState& s, const Program& p, const DrawArgs& d, const View& v) {
    emit::Unlit u;
    bool flame = false;
    if (g_census.load()) census_draw(s, p, d);
    if (!emit::unlit_of(s, p, u)) {
        // (the draw's kind, rt_emitters::blend_kind: a particle system (it reads storage blocks) is looked at whether or not its flames are on, the textured additive sprite is counted, any other is nothing here)
        const rt_emitters::BlendKind kind = rt_emitters::blend_kind(false, emit::reads_storage(p), s.ds.dt != 0, s.ds.dw != 0, static_cast<int>(s.blend[0].dst_rgb) == rt_emitters::kBlendOne, true, 1);
        if (kind == rt_emitters::BlendKind::kParticleFlame) return void(particle_flame_draw(s, p, d, v));
        if (kind != rt_emitters::BlendKind::kSpriteCounted) return;
        const emit::SpriteAnswer answer = emit::sprite_of(s, p, u);
        if (answer == emit::SpriteAnswer::kNo || answer == emit::SpriteAnswer::kPending) return;
        if (answer != emit::SpriteAnswer::kYes) {
            State& R = st();
            std::lock_guard lk(R.mu);
            R.table.add(p.key, "flame", rt_emitters::kNotBulb);
            R.stats.flame_refused[static_cast<size_t>(answer)]++;
            return;
        }
        flame = true;
    }
    State& S = st();
    const uint64_t frame = texture_frame_no();
    rt_emitters::BulbDraw b;
    std::memcpy(b.rgb, u.rgb, sizeof b.rgb);
    b.alpha = u.alpha, b.exact = u.exact, b.alpha_exact = u.alpha_exact, b.blended = u.blended, b.src = u.src, b.dst = u.dst;
    b.tris = d.count > 0 ? static_cast<uint32_t>(d.count / 3) : 0;
    const emit::Bounds bounds = emit::bounds_of(s, d, false);   // (the bulb's own vertex stage adds no origin)
    if (bounds.ok) {
        b.placed = true, b.radius = bounds.radius;
        for (int r = 0; r < 3; r++)
            b.centre[r] = bounds.m[4 * r] * bounds.centre[0] + bounds.m[4 * r + 1] * bounds.centre[1] + bounds.m[4 * r + 2] * bounds.centre[2] + bounds.m[4 * r + 3];
        b.radius *= std::max({std::sqrt(bounds.m[0] * bounds.m[0] + bounds.m[1] * bounds.m[1] + bounds.m[2] * bounds.m[2]),
                              std::sqrt(bounds.m[4] * bounds.m[4] + bounds.m[5] * bounds.m[5] + bounds.m[6] * bounds.m[6]),
                              std::sqrt(bounds.m[8] * bounds.m[8] + bounds.m[9] * bounds.m[9] + bounds.m[10] * bounds.m[10])});
    }
    b.flame = flame, b.depth_test = s.ds.dt != 0, b.depth_write = s.ds.dw != 0, b.mesh = bounds.key;
    std::lock_guard lk(S.mu);
    frame_begin(S, frame);
    S.stats.draws++;
    count_program(S, p.key);
    rt_emitters::Emitter e;
    if (flame) return flame_draw(S, p, b, v, frame);
    const rt_emitters::Verdict verdict = rt_emitters::make_bulb(b, tuning(), v.valid ? v.eye : nullptr, p.key, e);
    if (verdict == rt_emitters::kDim) S.stats.dropped += S.list.drop(e.key) ? 1 : 0;   // (the time of day turned it out)
    if (verdict != rt_emitters::kTaken) return S.table.add(p.key, "bulb", verdict), void(S.stats.verdicts[verdict]++);
    char detail[200];
    std::snprintf(detail, sizeof detail, "alpha %.3g (blend src %d dst %d), the block's words 16-18 (not added) %g %g %g", static_cast<double>(b.alpha), b.src, b.dst,
                  static_cast<double>(bounds.origin[0]), static_cast<double>(bounds.origin[1]), static_cast<double>(bounds.origin[2]));
    keep_light(S, frame, e, "a bulb", detail);
}

/// One emission value a surface: the record this surface's slot gets, noted for the draw's window state (S.mu held): the folded colour times the pane share, an estimate (no texture's mean is read for these classes); a
/// glass with a bulb inside it (the lantern): the bulb's power, the drawn colour times the ball's area over the glass's, which is what the lantern radiates: one emitter, one value
void note_surface_value(State& S, rt_emitters::Emitter& e, const rt_emitters::PaneDraw& pd, const char* cls, bool taken) {
    for (int i = 0; i < 3; i++) e.record[i] = pd.rgb[i] * tuning().pane_share;
    float radiance[3], ball = 0;
    if (e.kind == rt_emitters::kGlass && S.list.bulb_near(e.place, e.bound + rt_emitters::kInsideSlack, radiance, &ball) && e.area > 0.0f) {
        const float share = std::min(4.0f * 3.14159265f * ball * ball / e.area, 1.0f);
        for (int i = 0; i < 3; i++) e.record[i] = radiance[i] * share;
    }
    t_window.family = t_window.family || std::strcmp(cls, "family") == 0;
    if (taken) {
        t_window.on = true;
        for (int i = 0; i < 3; i++) t_window.estimate[i] = std::max(t_window.estimate[i], e.record[i]);
    }
    if (e.kind == rt_emitters::kPane) t_window.panes++;
}

/// A lit draw that glows by its own words with nothing per pixel: a pane, or a closed glowing object (a lantern's glass)
/// The bound of an opaque glass pane's radiance for the cells' ranking (the range its light is listed to): eight units, the order of the sun's and the sky's in the game's colour (the sky dome writes 0.25 1.44 4.63, a sunlit wall is several); the value the sampler uses is the sun and the sky arriving on the pane's far face,
/// found on the GPU every frame, and nothing of this number is in it
constexpr float kGlassBound = 8.0f;

void pane_draw(const NvnState& s, const Program& p, const DrawArgs& d, const View& v, bool make_lights) {
    emit::Lit lit;
    const uint32_t accept = tuning().glow;
    // (#727's glow family first, by its c5 words as emission_note reads them; then the emission analysis' classes)
    emit::LitAnswer answer = (accept & emit::kGlowFamily) && emit::glow_family_of(s, p, d, lit) ? emit::LitAnswer::kYes : emit::LitAnswer::kNo;
    if (answer == emit::LitAnswer::kNo && (accept & ~static_cast<uint32_t>(emit::kGlowFamily))) answer = emit::lit_of(s, p, lit, accept & ~static_cast<uint32_t>(emit::kGlowFamily));
    // (THE UNLIT CARD, ours: an opaque world draw whose program has no lighting loop and writes a colour of its own (the Deku tree's mouth: a card of constant white, drawn by no lit program) is a light, its triangles the light and the colour it
    // wrote the record. The gate comes FIRST: such a program has no texture (a constant: sprite_of says "no texture: a bulb's program") and was turned away as lit; a pre-pass draw of an unlit program is neither a card nor a glass candidate.
    // What stays out, each with its line in the census and its place in the status line by program: a draw that tests no depth (the sky dome, a screen effect), writes no colour (a depth pre-pass), is not a mesh, whose object has a lit draw
    // (the card is that draw's pre-pass: a constant white too), is as big as the screen, is faint or has no place in the world)
    bool card = false;
    if (answer == emit::LitAnswer::kNo && rule_on() && (s.color.blend_en & 1) == 0 && !p.rt_guide && !p.rt_gi && !p.rt_refl && !p.rt_lamp) {
        rt_evidence::CardFacts facts;
        facts.depth_test = s.ds.dt != 0, facts.writes_colour = (s.chmask.mask & 0x7u) != 0, facts.mesh = !(d.mesh || d.count < 3);
        State& C = st();
        int8_t known = -1;
        {
            std::lock_guard lk(C.mu);
            const auto kp = C.card_prog.find(p.key);
            if (kp != C.card_prog.end()) known = kp->second;
        }
        if (known < 0) {   // (the program has no lighting loop and its colour does not depend on the screen: read once by program, not a lit program that merely has no guides)
            emit::Unlit u;
            const emit::SpriteAnswer sa = emit::sprite_of(s, p, u, true);
            if (sa == emit::SpriteAnswer::kPending) {   // (read in a later frame: counted, not silent)
                std::lock_guard lk(C.mu);
                C.card.pending++;
                return;
            }
            const rt_evidence::SpriteKind kind = sa == emit::SpriteAnswer::kYes ? rt_evidence::SpriteKind::kUnlitSolid : sa == emit::SpriteAnswer::kNo ? rt_evidence::SpriteKind::kNoTexture : rt_evidence::SpriteKind::kOther;
            known = rt_evidence::card_unlit(kind, kind == rt_evidence::SpriteKind::kNoTexture && emit::unlit_of(s, p, u)) ? 1 : 0;   // (a program with no texture is unlit_of's: a constant, or the draw's words)
            std::lock_guard lk(C.mu);
            C.card_prog[p.key] = known;
        }
        facts.lit_program = known == 0;
        std::lock_guard lk(C.mu);
        facts.lit_blocks_known = !C.lit_blocks_prev.empty();
        facts.object_has_lit_draw = C.lit_blocks_prev.count(s.ubo[0][1].addr) != 0 || C.lit_blocks_now.count(s.ubo[0][1].addr) != 0;
        const char* why = rt_evidence::card_refusal(facts);
        auto& trace = C.card_trace[p.key];
        trace.draws++;
        if (why) {
            C.card.refused++;
            trace.why = why;
            if (g_emit_census.load()) census_note(C, p.key, {"unlit card (the colour a draw with no lighting wrote)", why});
            if (known == 1) return;   // (an unlit program's draw that is no card (a pre-pass, a quad as big as the screen) is not a glass candidate either)
        } else card = true, trace.why = "taken as a card: asked";
    }
    // (an OPAQUE GLASS pane: the draw is of a program or a geometry the glass set holds (the emitters' windows, `glassprog=`, `glasspick=`, vk_rt_glass.h) and has no glow of its own: its flat islands are windows of
    // the emissive list. The game draws the glass as a lit opaque surface; what the window passes is not in its record (it has none): the shader decides by the receiver's side what arrives on its far side)
    const int glass_mode = g_glass_panes.load();
    bool glass_pane = false, by_evidence = false;
    if (answer == emit::LitAnswer::kNo && glass_mode != 0 && !card) {
        const uint64_t gh = scene_geometry_hash(s, d);
        glass_pane = glass::is_window_program(p.key) || glass::is_window_geometry(gh);
        // (mode 3, the intake's account: a lit draw into the scene whose geometry the scene holds no ORDINARY instance of (none, or a late one, class 0x20, which the rays' mask leaves out): drawn and not in the ray scene)
        if (!glass_pane && glass_mode >= 3 && gh && (s.color.blend_en & 1) == 0 && scene_instance_class(gh) != 1) {
            State& O = st();
            std::lock_guard lk(O.mu);
            const uint64_t now = texture_frame_no();
            if (rule_on()) {   // (the opening evidence: no pick, no program in the glass set: the picture says whether it is an opening, below. Only a draw of a window's size is asked; a geometry known to have no flat window-sized island, or whose colour behind was not the sky's lately, costs this one lookup; the new ones are asked at most kEvidenceAsks a frame)
                const int64_t t0 = cost::on() ? prof_now() : 0;
                switch (O.evidence.ask(gh, static_cast<uint32_t>(d.count), now)) {
                case rt_evidence::Ask::kTooBig: O.open.too_big++; break;
                case rt_evidence::Ask::kSkipped: O.open.skipped++; break;
                case rt_evidence::Ask::kDeferred: O.open.deferred++; break;
                case rt_evidence::Ask::kSearch: case rt_evidence::Ask::kKnown: glass_pane = by_evidence = true; break;
                }
                if (cost::on()) cost::add(cost::kEmAsk, prof_now() - t0);
            } else if (!g_emit_auto.load()) glass_pane = true;   // (the rule off: every orphan is a glass candidate as before; the rule over its budget: none)
            if (glass_pane) O.orphan.draws++, O.orphan.geoms.insert(gh);
        }
    }
    // (THE EMISSION GUIDE, ours: a lit program whose module stores its own emission term is looked at by the guide's rule, emitauto: one lookup of a geometry the table knows to be of no use, a bounded number of new ones a frame)
    const bool guided_prog = !glass_pane && rule_on() && g_guide_on.load() && guides_emission_program(p.key);
    const bool guided = guided_prog || card;
    uint64_t guided_geom = 0;
    if (guided) {
        guided_geom = scene_geometry_hash(s, d);
        State& G = st();
        std::lock_guard lk(G.mu);
        const rt_evidence::Ask ask = guided_geom ? G.guided_t.ask(guided_geom, static_cast<uint32_t>(d.count), texture_frame_no()) : rt_evidence::Ask::kTooBig;
        if (ask == rt_evidence::Ask::kTooBig || ask == rt_evidence::Ask::kSkipped || ask == rt_evidence::Ask::kDeferred) return;
        G.guide.asked++;
        lit = emit::Lit{}, lit.cls = card ? "card" : "guide", lit.dep = "solid", lit.assumed_textures = 0, answer = emit::LitAnswer::kYes;
        if (card) G.card.asked++;
    }
    if (glass_pane) lit = emit::Lit{}, lit.cls = "glass", lit.dep = "view", lit.assumed_textures = 1, lit.rgb[0] = lit.rgb[1] = lit.rgb[2] = kGlassBound, answer = emit::LitAnswer::kYes;
    if (answer == emit::LitAnswer::kNo) {
        if (g_emit_census.load() && (s.color.blend_en & 1) == 0) {   // (the census: a draw with no emission term of the accepted classes; the opaque ones, the others' refusals are the picture route's)
            State& C = st();
            std::lock_guard lk(C.mu);
            census_note(C, p.key, {"program (emission term)", "no emission term of the accepted classes (solid, view, glow family): lit by the lights, or fog"});
        }
        return;
    }
    if (!glass_pane && answer == emit::LitAnswer::kYes && lit.rgb[0] == 1.0f && lit.rgb[1] == 1.0f && lit.rgb[2] == 1.0f) {   // (a folded colour of exactly white is the colour table's neutral entry: no glow colour, as the window frames' (a default block), not an emitter)
        if (g_emit_census.load()) {
            State& C = st();
            std::lock_guard lk(C.mu);
            census_note(C, p.key, {"program (emission term)", "folded colour exactly white 1 1 1: the neutral entry, no glow colour (a default block)"});
        }
        return;
    }
    State& S = st();
    const uint64_t frame = texture_frame_no();
    if (answer == emit::LitAnswer::kPending) {
        std::lock_guard lk(S.mu);
        frame_begin(S, frame);
        S.stats.verdicts[rt_emitters::kPending]++;
        S.table.add(p.key, "glow", rt_emitters::kPending);
        return;
    }
    // (the draw's shapes: islands of connected triangles, those that touch grouped; kept by the draw's geometry key, so a static draw's vertices are read once, not every frame)
    const uint64_t geometry = emit::geometry_key(s, d);
    std::vector<rt_emitters::PaneDraw> built;
    bool miss = false;
    if (geometry) {
        {
            std::lock_guard lk(S.mu);
            if (S.glass_epoch != glass::epoch()) S.glass_epoch = glass::epoch(), clear_islands(S);   // (what is glass changed: a geometry searched before it was in the set is searched again)
            miss = S.islands.find(geometry) == S.islands.end();
            if (miss && (by_evidence || guided)) {   // (the budget: for the opening evidence's candidates alone, never for a draw of the glass set: the vertex stage runs on this thread; past the frame's share the draw waits for a later frame, and the status line says how many did)
                if (S.budget_frame != frame) S.budget_frame = frame, S.budget_used_ns = 0;
                if (S.budget_used_ns >= kIslandBudgetNs) return void(S.budget_skips++);
            }
            if (miss) {
                if (S.budget_frame != frame) S.budget_frame = frame, S.budget_used_ns = 0;
            }
        }
        if (miss) {
            const int64_t t0 = prof_now();
            std::vector<float> world;
            float gap;
            {
                std::lock_guard lk(S.mu);
                gap = gap_now(S);
            }
            bool read = false;
            cost::timed(cost::kEmVertex, [&] { read = emit::triangles_of(s, d, true, rt_emitters::kDrawTrisMax, world); });
            if (read) cost::timed(cost::kEmIslands, [&] { built = rt_emitters::island_shapes(world, s.poly.front == NVN_FRONT_FACE_CCW, gap); });
            const int64_t dt = prof_now() - t0;
            std::lock_guard lk(S.mu);
            if (S.islands.size() >= kIslandCacheMax) S.islands.clear(), S.cache_evictions++;
            S.budget_used_ns += static_cast<uint64_t>(dt > 0 ? dt : 0);
            S.islands[geometry] = built;   // (an empty list too: a draw that is not read is not read again)
            S.cache_misses++, S.cache_ns += static_cast<uint64_t>(dt > 0 ? dt : 0);
        }
    }
    std::lock_guard lk(S.mu);
    const int64_t loop_t0 = prof_now();
    struct LoopTimer { State& st; int64_t t0; ~LoopTimer() { const int64_t d = prof_now() - t0; st.loop_ns += static_cast<uint64_t>(d > 0 ? d : 0), st.loop_draws++; } } loop_timer{S, loop_t0};
    frame_begin(S, frame);
    S.stats.pane_draws++;
    count_program(S, p.key);
    if (!miss) S.cache_hits++;
    const auto found = geometry ? S.islands.find(geometry) : S.islands.end();
    const bool window = std::strcmp(lit.dep, "view") == 0;   // (the program's colour depends on the view: lit at its head-on value, a window where the shape is flat)
    if (found == S.islands.end() || found->second.empty()) {
        if (by_evidence && scene_geometry_hash(s, d)) S.evidence.no_window(scene_geometry_hash(s, d));
        if (guided) S.guided_t.no_window(guided_geom), S.guide.no_island++;   // (no triangles to take: not looked at again until the area changes)   // (no island at all: not asked again until the area or the glass set changes)
        if (window) S.stats.window_refused[rt_emitters::kNoPlace]++;
        return S.table.add(p.key, window ? "window" : "glow", rt_emitters::kNoPlace), void(S.stats.verdicts[rt_emitters::kNoPlace]++);
    }
    const std::vector<rt_emitters::PaneDraw>& shapes = found->second;
    // (an opaque glass pane's SKY, measured: what arrives from outside is what the game drew behind the pane, the dome's colour at the pixels the pane's draw wrote: the path pass copies the picture before the draw
    // and sums the colour that was there over the pixels the draw changed (a job of kind BEHIND). The environment cube the mode reads for the sky is the area's: indoors the interior's probe. A pane draw is
    // measured every 30th frame, and every frame until the first result)
    const uint64_t ghash = glass_pane ? scene_geometry_hash(s, d) : 0;
    State::Behind behind_now;
    bool have_behind = false;
    if (by_evidence) {
        S.open.asked++;
        // (a candidate has a flat island no larger than an opening (rt_emit_evidence.h opening_island): the lancets of the temple are tens of square metres, a wall's face is flat too and the sky decides. None: left alone at no cost, the cache says it again)
        bool opening_sized = false;
        for (const rt_emitters::PaneDraw& shape : shapes) opening_sized |= rt_evidence::opening_island({shape.surface.area, shape.surface.tris, shape.pane_flat});
        if (!opening_sized) return void(S.open.no_island++), S.evidence.no_window(ghash);
        S.evidence.window(ghash);
        if (!S.evidence.lane(ghash, frame)) return void(S.open.no_lane++);
    }
    if (glass_pane && ghash) {
        const auto bh = S.behind.find(ghash);
        if (bh != S.behind.end()) behind_now = bh->second, have_behind = true;
        const uint32_t lane = lane_slot(S, ghash ^ 0xbe41d5ull, frame);
        const bool due = !have_behind || (frame % 30) == (ghash % 30);
        if (due && !lane) S.open.no_lane++;
        if (lane && due && (s.color.blend_en & 1) == 0) {
            // (the draw's own rectangle on the picture, from its islands' triangles: a measurement over the whole picture would merge every pane draw of the frame into one group and give each the mean of all of them)
            std::vector<float> all;
            for (const rt_emitters::PaneDraw& shape : shapes)
                if (shape.tris) all.insert(all.end(), shape.tris->begin(), shape.tris->end());
            const rt_flame_mesh::Rect rect = v.valid && !all.empty() ? rt_flame_mesh::screen_rect(all, v.view_proj, 0.0f) : rt_flame_mesh::Rect{};
            const float area_px = v.valid && !all.empty() ? rt_flame_mesh::projected_area_px(all, v.view_proj, static_cast<float>(v.width), static_cast<float>(v.height)) : 0.0f;
            if (rect.empty() || !(area_px > 0.0f)) S.open.no_rect++;
            else {
                S.behind_slot[lane] = ghash;
                t_measure.program = p.key, t_measure.slot = lane, t_measure.need = 0, t_measure.area = area_px, t_measure.behind = true;
                t_measure.rect[0] = rect.x0, t_measure.rect[1] = rect.y0, t_measure.rect[2] = rect.x1, t_measure.rect[3] = rect.y1;
                S.open.scheduled++;
            }
        }
    }
    if (by_evidence) {   // (the third route: no pick and no program in the glass set; the game's own picture decides. A window shows the sky behind it where the game drew it: the pixels the draw wrote held a colour far brighter than the room's mean and not the warm red of a torch's stone. The receiver's side (a ceiling over it) is the path pass's own test, pane_final_emission)
        const bool sky = have_behind && rt_evidence::sky_like(behind_now.rgb, S.picture_level);
        if (!have_behind) {
            S.open.unmeasured++;
            census_note(S, p.key, {"program (opening evidence)", "an opening candidate (a lit draw with no ordinary instance) whose colour behind it is not measured yet"});
            return;
        }
        if (!sky) {
            S.open.not_sky++;
            S.evidence.not_sky(ghash, frame);   // (left alone for a while, its lane let go)
            S.lane_slots[ghash ^ 0xbe41d5ull].frame = 0;
            S.behind.erase(ghash);
            census_note(S, p.key, {"program (opening evidence)", "refused: what was behind it was not the sky (not far brighter than the picture's mean, or warm: a wall, a ceiling, stone)", 0, 0, 0, 0, 0.0f, behind_now.rgb});
            return;
        }
        S.open.taken++;
    }
    // (THE EMISSION GUIDE: the surface's record is the mean of the guide image over the draw's pixels, measured as a flame's rise is (the guide image is cleared each frame and holds nothing but what the program stored: the rise over the draw is
    // its own emission): a lane of its own for the geometry, the rectangle of its islands, read back a few frames later. A draw whose lane is taken, or that has nothing on the screen, is measured when it can be; the record holds while it is covered or unseen)
    float guided_rgb[3] = {0.0f, 0.0f, 0.0f};
    uint32_t guided_lane = 0;
    if (guided) {
        S.guided_t.window(guided_geom);
        if (!S.guided_t.lane(guided_geom, frame)) return void(S.guide.no_lane++);
        guided_lane = lane_slot(S, guided_geom ^ 0x677569646564ull, frame);
        if (!guided_lane) return void(S.guide.no_lane++);
        State::Measured& gm = S.measured[guided_lane];
        gm.program = p.key, gm.key = guided_geom;
        if (gm.results_seen > 0) std::memcpy(guided_rgb, gm.rgb, sizeof guided_rgb);
        S.guided_slot[guided_lane] = guided_geom;
        if ((s.color.blend_en & 1) == 0) {
            std::vector<float> all;
            for (const rt_emitters::PaneDraw& shape : shapes)
                if (shape.tris) all.insert(all.end(), shape.tris->begin(), shape.tris->end());
            const rt_flame_mesh::Rect rect = v.valid && !all.empty() ? rt_flame_mesh::screen_rect(all, v.view_proj, 0.0f) : rt_flame_mesh::Rect{};
            const float area_px = v.valid && !all.empty() ? rt_flame_mesh::projected_area_px(all, v.view_proj, static_cast<float>(v.width), static_cast<float>(v.height)) : 0.0f;
            if (card && rt_evidence::card_refusal([&] { rt_evidence::CardFacts f; f.screen_share = area_px / (static_cast<float>(v.width) * static_cast<float>(v.height)); return f; }()) != nullptr) {   // (as big as the screen: a screen effect or a backdrop, no light)
                S.card.screen_sized++;
                S.guided_t.skip_for(guided_geom, frame, kCardBigSkip);
                if (S.census_left > 0) census_note(S, p.key, {"unlit card (the colour a draw with no lighting wrote)", "screen-sized: it covers over 40 % of the picture"});
                return;
            }
            if (rect.empty() || !(area_px > 0.0f)) S.guide.no_rect++;
            else {
                t_measure.program = p.key, t_measure.slot = guided_lane, t_measure.need = 0, t_measure.area = area_px, t_measure.guide = !card, t_measure.after = card;
                t_measure.rect[0] = rect.x0, t_measure.rect[1] = rect.y0, t_measure.rect[2] = rect.x1, t_measure.rect[3] = rect.y1;
                S.guide.scheduled++;
            }
        }
    }
    const bool measured_behind = have_behind, sky_behind = have_behind && rt_evidence::sky_like(behind_now.rgb, S.picture_level);
    for (const rt_emitters::PaneDraw& shape : shapes) {
        rt_emitters::PaneDraw pd = shape;
        std::memcpy(pd.rgb, lit.rgb, sizeof pd.rgb);
        pd.textured = lit.assumed_textures > 0, pd.view = window;
        if (guided) std::memcpy(pd.rgb, guided_rgb, sizeof pd.rgb);   // (what the program's own shader gave over its pixels, measured: nothing before it is on)
        if (glass_pane) {   // (the picture decides, rt_emit_evidence.h decide: an island of any size with the sky measured behind it is an opening, stone never is; the pane's size caps are for a glass-set draw with nothing measured)
            const rt_evidence::Take take = rt_evidence::decide({pd.surface.area, pd.surface.tris, pd.pane_flat}, !by_evidence, measured_behind, sky_behind);
            if (take != rt_evidence::Take::kTaken) {
                S.table.add(p.key, "glass", take == rt_evidence::Take::kWaiting ? rt_emitters::kShapeLarge : rt_emitters::kShape), S.stats.verdicts[take == rt_evidence::Take::kWaiting ? rt_emitters::kShapeLarge : rt_emitters::kShape]++;
                if (take == rt_evidence::Take::kWaiting) S.orphan.large++;   // (more than a pane and not measured yet)
                else if (take == rt_evidence::Take::kNotSky) S.open.island_not_sky++;
                continue;
            }
            if (!by_evidence && measured_behind && (pd.surface.area > rt_evidence::kPaneAreaNoSky || pd.surface.tris > rt_evidence::kPaneTrisNoSky)) S.open.large_taken++;   // (a large island taken on the sky's evidence)
        }
        rt_emitters::Emitter e;
        const rt_emitters::Verdict verdict = rt_emitters::make_pane(pd, tuning(), v.valid ? v.eye : nullptr, p.key, e);
        if (verdict == rt_emitters::kTaken || verdict == rt_emitters::kDim) note_surface_value(S, e, pd, lit.cls, verdict == rt_emitters::kTaken);
        if (guided && verdict == rt_emitters::kTaken) {   // (the record is the measured lane's, not the scene's slot: no estimate, no texture's mean; no stand-in light)
            e.guided = true;
            e.slot = guided_lane, e.slot_has_record = true, e.slot_estimate = false, e.colour[0] = e.colour[1] = e.colour[2] = 0.0f;
            for (int i = 0; i < 3; i++) e.record[i] = e.radiance[i] = guided_rgb[i];
            S.guide.lights++;
        }
        if (guided && verdict == rt_emitters::kDim) {   // (the guide's mean is 0 or faint: no light; nothing lights before the game shows it)
            S.guide.zero++;
            if (S.census_left > 0) census_note(S, p.key, {card ? "unlit card (the colour a draw with no lighting wrote, measured from the picture)" : "guided emission (the program's own term, evaluated by the program, measured on the guide image)", card ? "the colour it wrote is 0 or too faint: no light" : "the guide's mean over its pixels is 0 or too faint: no light (a web that is not burning, a glow that is off)", 0, 0, 0, 0, 0.0f, guided_rgb});
        }
        if (glass_pane && verdict == rt_emitters::kTaken) e.colour[0] = e.colour[1] = e.colour[2] = 0.0f, e.glass = true, t_window.glass_pane = true, S.orphan.islands++;
        if (glass_pane && verdict == rt_emitters::kTaken && sky_behind && behind_now.rgb[0] + behind_now.rgb[1] + behind_now.rgb[2] > 0.0f) {   // (only a colour that is the sky's: a pane seen from outside has the room behind it, and that is no sky)   // (the sky measured behind the pane's draw: the entry's value, held while the pane is unseen)
            for (int i = 0; i < 3; i++) e.record[i] = behind_now.rgb[i];
            e.glass_sky = true;
        }   // (no stand-in light: the pane is the emissive list's alone; its `record` is the ranking bound alone: the cells list it as far as that reaches, the slot has no record and the shader decides)
        if (!glass_pane && e.kind == rt_emitters::kWindow && (verdict == rt_emitters::kTaken || verdict == rt_emitters::kDim)) {
            glass::note_program(p.key);   // (the program draws windows, lit or by day not: vk_rt_glass.h)
            // (this draw's window state for the path mode's emission record: on while the same rule that makes it a light says so, the folded colour its upper bound, the most planar pane's flatness)
            t_window.windows++, t_window.flat = std::max(t_window.flat, pd.pane_flat), t_window.area += pd.surface.area;
            for (int i = 0; i < 3; i++) t_window.peak = std::max(t_window.peak, pd.rgb[i]);
            if (verdict == rt_emitters::kTaken)
                for (int i = 0; i < 3; i++) t_window.bound[i] = std::max(t_window.bound[i], pd.rgb[i]);
        }
        if (e.kind == rt_emitters::kGlass && (verdict == rt_emitters::kTaken || verdict == rt_emitters::kDim)) t_window.glass++;   // (a lantern's glass: this draw is no window's)
        t_window.shapes++;
        if (verdict == rt_emitters::kDim && make_lights) S.stats.dropped += S.list.drop(e.key) ? 1 : 0;   // (the draw words turned it off: by day)
        if (window) {   // (the counts of the status line: a view-dependent program's shapes that became windows, and why the others did not)
            if (verdict != rt_emitters::kTaken) S.stats.window_refused[verdict]++;
            else if (e.kind == rt_emitters::kWindow) S.stats.window_shapes++;
        }
        if (verdict != rt_emitters::kTaken) {
            S.table.add(p.key, window ? "window" : "glow", verdict), S.stats.verdicts[verdict]++;
            if (verdict >= rt_emitters::kShapeArea) {   // (the numbers of the first shape refused for a program: which rule, and how near)
                char text[200];
                const float nl = std::sqrt(pd.surface.sum[0] * pd.surface.sum[0] + pd.surface.sum[1] * pd.surface.sum[1] + pd.surface.sum[2] * pd.surface.sum[2]);
                std::snprintf(text, sizeof text, "area %.4f m2, bounds radius %.3f m, %u triangles, |sum|/area %.2f, %u islands, at %.2f %.2f %.2f", static_cast<double>(pd.surface.area),
                              static_cast<double>(pd.bound_radius), pd.surface.tris, static_cast<double>(pd.surface.area > 0 ? nl / pd.surface.area : 0.0f), pd.pieces,
                              static_cast<double>(pd.bound_centre[0]), static_cast<double>(pd.bound_centre[1]), static_cast<double>(pd.bound_centre[2]));
                S.table.example(p.key, verdict, text);
            }
            continue;
        }
        e.groups = static_cast<uint32_t>(shapes.size());
        char detail[300];
        std::snprintf(detail, sizeof detail, "area %.2f m2, bounds radius %.3f m, %s, normal %.2f %.2f %.2f (|sum|/area %.2f), %u triangles of %u islands in %zu shapes, class %s/%s, colour %s",
                      static_cast<double>(e.area), static_cast<double>(pd.bound_radius), e.kind == rt_emitters::kGlass ? "a glass" : e.flat ? "a pane" : "closed", static_cast<double>(e.normal[0]),
                      static_cast<double>(e.normal[1]), static_cast<double>(e.normal[2]),
                      static_cast<double>(std::sqrt(pd.surface.sum[0] * pd.surface.sum[0] + pd.surface.sum[1] * pd.surface.sum[1] + pd.surface.sum[2] * pd.surface.sum[2]) / pd.surface.area),
                      pd.surface.tris, pd.pieces, shapes.size(), lit.cls, lit.dep, lit.exact ? "exact" : "texture taken as 1");
        // (the path mode's emissive list: a window draw that is withheld from the emission records (cloth: no plane, a folded colour above the bound) or ruled out by paneflat= / panemax= is not in it)
        e.withheld = !guided && e.kind == rt_emitters::kWindow && (!rt_emitters::window_emission_ok(pd.pane_flat, std::max({pd.rgb[0], pd.rgb[1], pd.rgb[2]})) || !rt_emitters::pane_allowed(e, S.live));
        if (!make_lights) continue;   // (panelights=0: the panes are no lights, the windows' state above is still kept)
        // (a draw WITHHELD from the emission records (its folded colour above the bound, or not planar) is no light AT ALL: it had no triangles in the emissive list but its stand-in light, the folded colour times the pane
        // share, shone over the range all the same: the Deku tree's web, whose burn colour 200 20 5 is a word its program multiplies by the burn state (a texture: the fold takes it as 1), lit the cave red while it was not burning)
        if (e.withheld) {
            if (S.census_left > 0) {
                std::string why;
                guides_emission_program(p.key, &why);   // (the emission guide's reason this program's own term was not stored: told with the refusal)
                static thread_local char text[400];
                std::snprintf(text, sizeof text, "withheld from the emission records: its folded colour (an upper bound, not what the surface puts out now) is above the bound, or its shape is not planar enough: no light, no stand-in light; the emission guide does not evaluate it: %s", why.empty() ? "the guide is off, or the program has no guides" : why.c_str());
                census_note(S, e.program, {"program (emission term)", text, 0, 0, 0, 0, e.area, nullptr, e.place});
            }
            S.stats.dropped += S.list.drop(e.key) ? 1 : 0;
            continue;
        }
        if (g_sunpass.load() && e.flat && (((by_evidence && sky_behind) || (glass_pane && !by_evidence)) || (guided_prog && guided_rgb[0] + guided_rgb[1] + guided_rgb[2] > 0.0f))) {   // (ours, sunpass: an opening is confirmed: the sky's evidence, a glass of the glass set (a pick), a pane of the glow family the guide measured: its object block and footprint)
            rt_sunpass::Footprint fp;
            for (int i = 0; i < 3; i++) fp.centre[i] = e.place[i], fp.normal[i] = e.normal[i];
            fp.radius = std::max(e.radius, e.stop);
            if (S.sun_set.confirm(s.ubo[0][1].addr, fp, frame)) S.sunpass.confirmed++, glass::rules_changed();
        }
        if (g_sunpass.load() && S.sun_set.contains(s.ubo[0][1].addr)) e.sun_passes = true, S.sunpass.panes_flagged++;   // (the light's flag: the pane's far-face term keeps no sun)
        keep_light(S, frame, e, e.kind == rt_emitters::kGlass ? "a glass" : e.flat ? "a pane" : "a glowing object", detail);
        if (guided && S.census_left > 0) census_note(S, p.key, {card ? "unlit card (the colour a draw with no lighting wrote, measured from the picture)" : "guided emission (the program's own term, evaluated by the program, measured on the guide image)", nullptr, pd.surface.tris, 0, 0, 0, e.area, guided_rgb, e.place});
        if (t_window.nkeys < 32) t_window.keys[t_window.nkeys++] = e.key;
        if (S.probes.find(p.key) == S.probes.end() && S.probes.size() < 256) S.probes[p.key] = probe_of(s, p, d, lit, g_order.load(), pd);
    }
}

}  // namespace

void draw(const NvnState& s, const Program& p, const DrawArgs& d, bool skinned) {
    // (a skinned draw (Link, the characters) has no fixed triangles: its vertices are in the model's frame, placed by the bones, and read through the object block's matrix they stand at the actor's origin. No
    // light comes of them)
    const rt_emitters::DrawPlan plan = rt_emitters::draw_plan(skinned, (s.color.blend_en & 1) != 0, tuning().panes);
    if (plan.nothing) return;
    const View& v = view();
    const uint64_t f = texture_frame_no();
    if (t_rule_frame != f) t_rule_frame = f, t_rule_ns = 0, t_rule_off = false;
    struct RuleTimer {   // (the emitters' look at this frame's scene draws is bounded: past kRuleBudgetNs the rule (the openings, the guide's lights, the cards, the offscreen look) is off for the rest of the frame)
        int64_t t0 = g_emit_auto.load() ? prof_now() : 0;
        ~RuleTimer() {
            if (!t0) return;
            t_rule_ns += prof_now() - t0;
            if (t_rule_ns > kRuleBudgetNs && !t_rule_off) t_rule_off = true, g_rule_hits.fetch_add(1, std::memory_order_relaxed);
            if (t_rule_off) g_rule_skipped.fetch_add(1, std::memory_order_relaxed);
        }
    } rule_timer;
    if (g_order_frame.exchange(f) != f) g_order.store(0);
    g_order.fetch_add(1);
    if (g_emit_auto.load() && p.rt_guide && s.ubo[0][1].addr) {   // (ours, the unlit card route: the object blocks of the lit draws, this frame's and the last: an unlit draw of one of them is its depth pre-pass)
        State& L = st();
        std::lock_guard lk(L.mu);
        if (L.lit_blocks_frame != f) L.lit_blocks_frame = f, L.lit_blocks_prev.swap(L.lit_blocks_now), L.lit_blocks_now.clear();
        if (L.lit_blocks_now.size() < 65536) L.lit_blocks_now.insert(s.ubo[0][1].addr);
    }
    t_window = {};   // (this draw's window state starts again: window_state is asked about the draw just made)
    t_sprites.clear(), t_sprite_program = 0;
    t_window.program = p.key;
    const bool panes = tuning().panes && g_pane_lights.load();   // (`panelights=0|1` live over RX_VK_RT_PANES)
    t_measure = {};
    if (plan.blend_paths && mesh_flame_program(s, p, d, skinned, TargetFacts{true, v.width, v.height, static_cast<uint32_t>(VK_FORMAT_B10G11R11_UFLOAT_PACK32)})) return measured_flame_draw(s, p, d, v);   // (a flame the game draws as a mesh: its triangles, its colour measured from the picture)
    if (plan.blend_paths) bulb_draw(s, p, d, v);   // (a bulb is blended into the scene: unlit, a colour of draw words alone; a particle system reads storage blocks)
    if (plan.pane_paths) pane_draw(s, p, d, v, panes);   // (without the panes' lights the windows are still looked at: their state is the path mode's emission record)
}

void camera(const float eye[3], uint64_t frame) {
    State& S = st();
    std::lock_guard lk(S.mu);
    if (S.last_camera_frame && rt_emitters::area_changed(eye, S.last_eye, frame, S.last_camera_frame)) {
        clear_islands(S);
        if (const size_t n = S.sun_set.clear()) S.sunpass.cleared += n, glass::rules_changed();   // (ours, sunpass: the area was left)
        const uint32_t gone = S.list.clear();
        S.stats.cleared += gone;
        S.told_new = 0;
        if (gone) logf("vk: rt emitters: another area (the camera moved, or the scene was away): %u lights let go", gone);
    }
    S.last_camera_frame = frame;
    std::memcpy(S.last_eye, eye, sizeof S.last_eye);
}

namespace {
/// The held flame meshes: let go when their place is in the camera's view and no flame is drawn there (rt_emitters::List::release_held); their lane slots stay in use while they are held. S.mu held
void release_flame_holds(State& S, uint64_t frame, const std::vector<rt_lights::Lamp>& lamps) {
    const View& hv = view();
    S.list.release_held(frame, [&hv](const float p[3]) {
        if (!hv.valid) return false;
        float c[4];
        for (int i = 0; i < 4; i++) c[i] = hv.view_proj[4 * i] * p[0] + hv.view_proj[4 * i + 1] * p[1] + hv.view_proj[4 * i + 2] * p[2] + hv.view_proj[4 * i + 3];
        return c[3] > 0.1f && std::fabs(c[0]) < 0.9f * c[3] && std::fabs(c[1]) < 0.9f * c[3] && c[2] < c[3];
    }, [&lamps](const float p[3]) { return rt_emitters::has_lamp(p, lamps, nullptr, nullptr, rt_emitters::kFlameConfirm); }, S.stats);
    S.list.held_keys([&](uint64_t key) {
        const auto ls = S.lane_slots.find(key);
        if (ls != S.lane_slots.end()) ls->second.frame = frame;
    });
}
}  // namespace

void grid_frame(const std::vector<rt_lights::Lamp>& lamps, GridFrame& io) {
    State& S = st();
    const uint64_t frame = texture_frame_no();
    std::vector<rt_emitters::Row> rows;
    bool due = false;
    {
        std::lock_guard lk(S.mu);
        if (S.grid_frame != frame) {   // (once a frame: the fades move by the time between frames, and the passes ask more than once)
            const auto now = std::chrono::steady_clock::now();
            const double dt = S.grid_frame == ~0ull ? 0.0 : std::min(std::chrono::duration<double>(now - S.grid_time).count(), 0.25);
            S.grid_frame = frame, S.grid_time = now;
            poll_ctl(S);
            std::vector<rt_emitters::Emitter> eligible;
            release_flame_holds(S, frame, lamps);   // (ours: the held flame meshes)
            S.list.drop_sprites(frame, S.stats);   // (ours: a sprite's light exists while its draw is made)
            if (!g_guide_on.load()) S.list.drop_guided();   // (ours: emitguide=0)
            S.list.age_flames(frame, lamps, S.stats);   // (a flame whose draw stopped fades and is let go; a game lamp where it stood keeps it)
            S.list.eligible(lamps, eligible, &S.last_rank);
            S.lamped = S.last_rank.lamped;
            apply_live(S, frame, eligible);   // (ours: the live words of the control file)
            cost::timed(cost::kEmList, [&] { S.book.update(eligible, look::emitter_values(opts.rt_look), dt, tuning(), rt_emitters::relative_cutoff(S.live.relcut, S.scene_light)); });
            due = rt_emitters::list_due(list_every().load(), frame);
            if (due) S.list.rank(lamps, rows);
        }
        const rt_grid::Built& g = S.book.grid();
        io.lights_changed = io.lights_version != S.book.lights_version(), io.grid_changed = io.grid_version != S.book.grid_version();
        io.lights_version = S.book.lights_version(), io.grid_version = S.book.grid_version();
        io.panes_changed = io.panes_version != S.book.panes_version(), io.panes_version = S.book.panes_version();
        if (io.panes_changed) io.panes = S.book.panes();
        io.emissive_changed = io.emissive_version != S.book.emissive_version(), io.emissive_version = S.book.emissive_version();
        if (io.emissive_changed) io.emissive = S.book.emissive().words;
        io.capacity = grid_params().capacity;
        if (io.grid_changed) io.head.assign(g.head, g.head + rt_grid::kHeadWords), io.table = g.table, io.indices = g.indices;
        if (io.lights_changed) io.lights = S.book.lights();
        io.count = S.book.count();
    }
    if (!due) return;
    logf("%s", rt_emitters::format_list_head(frame, rows.size(), S.last_rank).c_str());
    uint32_t i = 0;
    for (const rt_emitters::Row& r : rows) logf("%s", rt_emitters::format_light(i++, r).c_str());
    std::vector<uint64_t> told;   // (each program that made a light in the list, once: how its draw looked the first time, so that a program with a number and no name can be read)
    {
        std::lock_guard lk(S.mu);
        for (const rt_emitters::Row& r : rows) {
            if (std::find(told.begin(), told.end(), r.e.program) != told.end()) continue;
            told.push_back(r.e.program);
            const auto it = S.probes.find(r.e.program);
            if (it == S.probes.end()) continue;
            for (size_t at = 0, part = 1; at < it->second.size(); at += 850, part++)   // (the log cuts a line at about 1,000 characters: in pieces)
                logf("vk: rt emitters: program %016llx, its draw the first time (%zu): %s", static_cast<unsigned long long>(r.e.program), part, it->second.substr(at, 850).c_str());
        }
    }
}

uint64_t grid_bytes() { return rt_grid::buffer_bytes(grid_params()); }

void set_list_every(uint32_t frames) { list_every().store(frames); }

uint32_t held() {
    State& S = st();
    std::lock_guard lk(S.mu);
    return static_cast<uint32_t>(S.list.size());
}

uint32_t in_grid() {
    State& S = st();
    std::lock_guard lk(S.mu);
    return S.book.count();
}

bool panes_point() { return g_point.load(); }

bool sprite_jobs(uint64_t program, std::vector<SpriteJob>& out) {
    if (t_sprite_program != program || t_sprites.empty()) return false;
    out = std::move(t_sprites);
    t_sprites.clear();
    return true;
}

void set_sprite_pool(uint32_t first, uint32_t count) {
    State& S = st();
    std::lock_guard lk(S.mu);
    S.pool_first = first, S.pool_count = count, S.pool_next = 0;
}

bool sprite_pool_wanted() {
    State& S = st();
    std::lock_guard lk(S.mu);
    return S.pool_count == 0;
}

void draw_offscreen(const NvnState& s, const Program& p, const DrawArgs& d, bool skinned, uint32_t width, uint32_t height, uint32_t format) {
    t_measure = {};
    if ((s.color.blend_en & 1) == 0 || flames_mode() == 0) return;
    {   // (the budget: past kOffscreenBudgetNs in a frame the rest of its offscreen draws are not looked at; counted)
        const uint64_t f = texture_frame_no();
        if (t_off_frame != f) t_off_frame = f, t_off_ns = 0;
        if (t_off_ns >= kOffscreenBudgetNs) return void(g_off_skipped.fetch_add(1, std::memory_order_relaxed));
    }
    struct OffTimer {
        int64_t t0 = prof_now();
        ~OffTimer() {
            const int64_t dt = prof_now() - t0;
            t_off_ns += dt, g_off_ns.fetch_add(static_cast<uint64_t>(dt > 0 ? dt : 0), std::memory_order_relaxed), g_off_looked.fetch_add(1, std::memory_order_relaxed);
            if (cost::on()) cost::add(cost::kEmOffscreen, dt);
        }
    } off_timer;
    if (g_census_all.load() && g_census.load()) census_draw(s, p, d, width, height, format);
    const bool forced = named_flame(p.key);
    if (!forced && !g_emit_auto.load()) return;
    const View& v = view();
    // (the targets the measurement works on: a half-float layer, or one of the scene's colour format AND size: the interface is of the same format at twice the size)
    const bool layer = format == VK_FORMAT_R16G16B16A16_SFLOAT;
    const bool target_ok = layer || (format == VK_FORMAT_B10G11R11_UFLOAT_PACK32 && width == v.width && height == v.height);
    t_sprites.clear(), t_sprite_program = 0;
    if (mesh_flame_program(s, p, d, skinned, TargetFacts{target_ok, width, height, format})) return measured_flame_draw(s, p, d, v);
    if (target_ok) particle_flame_draw(s, p, d, v);   // (the flip-book family, by its fragment stage: its sprites, evaluated)
}

void note_picture(float level, float sun_luma, float sky_luma) {
    State& S = st();
    std::lock_guard lk(S.mu);
    if (level > 0.0f) S.picture_level = level;
    if (S.live.list_level == 0) return void(S.book.set_picture(0.2f, 0.0f));   // (listlevel=0: the lists' cut is the old one and a window is weighed by its record)
    const float share = S.live.window_share > 0.0f ? S.live.window_share : 0.5f;
    S.book.set_picture(level, share * (0.5f * sun_luma / 3.14159265f + 0.5f * sky_luma));
}

bool sun_pass_on() { return g_sunpass.load(); }

bool sun_pass_active() {
    if (!g_sunpass.load()) return false;
    State& S = st();
    std::lock_guard lk(S.mu);
    return S.sun_set.size() != 0;
}

bool sun_passes_box(uint64_t object_block, const float lo[3], const float hi[3]) {
    State& S = st();
    std::lock_guard lk(S.mu);
    return S.sun_set.passes(object_block, lo, hi);
}

void note_sun_instance() { g_sun_instances.fetch_add(1, std::memory_order_relaxed); }

void set_guide_on(bool on) {
    if (g_guide_on.exchange(on) == on) return;
    State& S = st();
    std::lock_guard lk(S.mu);
    if (!on) logf("vk: rt emitters: the emission guide is switched off (emitguide=0): its lights are let go, the mode ignores the guide's image");
    else logf("vk: rt emitters: the emission guide is switched on (emitguide=1)");
}

void note_not_scene(const Program& p, const char* why) {
    if (!g_emit_census.load()) return;
    State& S = st();
    std::lock_guard lk(S.mu);
    census_note(S, p.key, {"intake (a draw that never came to the emitters' look)", why});
}

void note_stand_in_pixels(uint64_t pixels) {
    if (g_emit_census.load()) g_stand_in_pixels += pixels;
}

bool measure_wanted() { return flames_mode() != 0 || g_glass_panes.load() > 0; }

bool flame_hold() { return g_flame_hold.load(); }

bool measure_is_guide() { return t_guide_taken; }
bool measure_is_after() { return t_after_taken; }

bool measure_take(uint64_t program, uint32_t* slot, uint32_t* need, float rect[4], float* area, bool* behind) {
    if (!t_measure.slot || t_measure.program != program) return false;
    *slot = t_measure.slot, *need = t_measure.need, *area = t_measure.area, *behind = t_measure.behind;
    t_guide_taken = t_measure.guide, t_after_taken = t_measure.after;
    std::memcpy(rect, t_measure.rect, sizeof t_measure.rect);
    t_measure = {};
    return true;
}

void measure_result(uint32_t slot, const float rgb[3], uint32_t pixels, uint64_t frame, float group_area) {
    struct MeasureSpan {   // (RX_VK_RT_COST: the measurement's bookkeeping)
        int64_t t0 = cost::on() ? prof_now() : 0;
        ~MeasureSpan() {
            if (cost::on()) cost::add(cost::kEmMeasure, prof_now() - t0);
        }
    } measure_time;
    State& S = st();
    std::lock_guard lk(S.mu);
    if (const auto gs = S.guided_slot.find(slot); gs != S.guided_slot.end()) {   // (the EMISSION GUIDE's measurement: the mean of the guide over the draw's pixels is the surface's record (written by the pass); here only the host's copy for the light's ranking)
        State::Measured& m = S.measured[slot];
        m.results_seen++, S.guide.results++;
        {   // (the status line names each guided program with pixels on the screen: its mean and its brightest draw's mean this interval)
            State::GuidedStat& gs2 = S.gstats[m.program];
            gs2.results++;
            if (pixels >= rt_flame_mesh::kMinPixels) {
                gs2.pixels += pixels;
                for (int c = 0; c < 3; c++) gs2.sum[c] += static_cast<double>(rgb[c]) * pixels;
                const float l = 0.2126f * rgb[0] + 0.7152f * rgb[1] + 0.0722f * rgb[2];
                if (l > gs2.peak_luma) gs2.peak_luma = l, std::memcpy(gs2.peak, rgb, sizeof gs2.peak);
            }
        }
        if (pixels >= rt_flame_mesh::kMinPixels) {
            std::memcpy(m.rgb, rgb, sizeof m.rgb), m.pixels = pixels, m.frame = texture_frame_no(), m.ever_full = true;
        } else {
            S.guide.tiny++;
            // (no pixel of the draw held an emission this frame: the draw is covered or unseen, or it emits nothing; the record stands. A geometry that has never shown one is left alone a while, asked again after it)
            if (!m.ever_full && m.results_seen >= 3) S.guided_t.skip_for(gs->second, texture_frame_no(), kGuidedZeroSkip), m.results_seen = 0;
        }
        return;
    }
    if (const auto bs = S.behind_slot.find(slot); bs != S.behind_slot.end()) {   // (a glass pane draw's measurement: the colour that was behind it, the sky)
        S.open.results++;
        if (pixels < rt_flame_mesh::kMinPixels) {
            S.open.tiny++;
            // (a candidate whose measurements find no pixel the draw wrote kBehindTinyRun times in a row is a draw that changes none (a depth pre-pass, hidden): its lane is let go and it is asked again later, not measured for ever)
            if (++S.behind_tiny[bs->second] >= kBehindTinyRun) {
                S.evidence.skip_for(bs->second, texture_frame_no(), kBehindTinyRetry);
                S.behind_tiny.erase(bs->second);
                S.open.released++;
            }
        } else S.behind_tiny.erase(bs->second);
        if (pixels >= rt_flame_mesh::kMinPixels) {
            State::Behind& b = S.behind[bs->second];
            std::memcpy(b.rgb, rgb, sizeof b.rgb), b.pixels = pixels, b.frame = texture_frame_no();
        }
        return;
    }
    State::Measured& m = S.measured[slot];
    State::MeasureCtx ctx;
    const auto at = S.measure_ctx.find(slot);
    if (at != S.measure_ctx.end() && at->second[frame % 16].frame == frame) ctx = at->second[frame % 16];
    const bool full = pixels >= std::max(ctx.need, rt_flame_mesh::kMinPixels);   // (the frame's mean replaced the record on the GPU: the flame was seen in full)
    m.results_seen++;
    m.partial = !full;
    if (full) {
        m.ever_full = true;
        const float luma = 0.2126f * rgb[0] + 0.7152f * rgb[1] + 0.0722f * rgb[2];
        std::memcpy(m.rgb, rgb, sizeof m.rgb), m.pixels = pixels, m.frame = texture_frame_no();
        const float garea = group_area > 0.0f ? group_area : ctx.area;
        if (garea > 0.0f) {
            const float rho_now = static_cast<float>(pixels) / garea;
            m.rho = m.rho > 0.0f ? 0.9f * m.rho + 0.1f * rho_now : rho_now;
        }
        // (the evidence: a draw that adds next to nothing for kFaintRun full frames in a row is no light; one whose record does not move for kSteadyRun measurements is steady)
        m.norise_run = 0;
        m.faint_run = luma < rt_emitters::kEmitFloor ? m.faint_run + 1 : 0;
        m.steady_run = std::fabs(luma - m.last_luma) <= 0.02f * std::max(m.last_luma, 1e-3f) ? m.steady_run + 1 : 0;
        m.steady = m.steady_run >= rt_emitters::kSteadyRun;
        m.last_luma = luma;
        if (m.faint_run >= rt_emitters::kFaintRun && g_emit_auto.load()) {
            S.refused[m.program] = {texture_frame_no() + rt_emitters::kRefuseFrames, "too faint: it adds next to nothing to the picture (a haze, a mist)", 0};
            S.list.drop(m.key);
            m.faint_run = 0;
        }
    } else if (g_flame_hold.load()) {
        if (pixels < rt_flame_mesh::kMinPixels) {
            S.stats.hold_covered++;   // (nothing of it changed: covered, or it adds nothing)
            m.norise_run++;
            if (m.norise_run >= rt_emitters::kNoRiseRun && (ctx.area >= 200.0f || !m.ever_full) && g_emit_auto.load()) {   // (a mesh of 200 pixels or more that never changes one: a shadow or a dark haze, not covered all the time)
                S.refused[m.program] = {texture_frame_no() + rt_emitters::kRefuseFrames, m.ever_full ? "no rise: its pixels never get brighter (a shadow, a dark haze)" : "never seen: its pixels never change where its mesh is placed (its place is not the world's, or it is not drawn there)", 0};
                S.list.drop(m.key);
                m.norise_run = 0;
            }
        } else {
            S.stats.hold_partial++;   // (partly covered: the few pixels left are its dim edge: the last full record stands)
        }
    }
    S.mesh.results++, S.mesh.off += pixels < rt_flame_mesh::kMinPixels ? 1 : 0, S.mesh.last_pixels = pixels;
    if (full) std::memcpy(S.mesh.last_rgb, rgb, sizeof S.mesh.last_rgb);
}

void set_path_mode(bool on) {
    State& S = st();
    std::lock_guard lk(S.mu);
    g_path_mode.store(on);
    S.list.flames_beside_lamps = S.live.flame_lamp || on;
    S.book.set_path_reach(on);
}

void note_draw_slot(uint32_t slot, bool has_record, bool estimate) {
    if (t_window.nkeys == 0) return;
    State& S = st();
    std::lock_guard lk(S.mu);
    if (t_window.glass_pane) has_record = estimate = true;   // (an opaque glass pane: in the emissive list with its slot's texture for the tint, the slot's record is none)
    S.list.set_slot(t_window.keys, t_window.nkeys, slot, has_record, estimate);
}

WindowState window_state(uint64_t program) {
    WindowState out;
    const DrawWindow& w = t_window;
    // (not this draw, or no surface light in it, or a glow-family draw (its own record stands). A window, a glass or a pane each get a record of their own now: one emission value a surface)
    if (w.program != program || w.windows + w.glass + w.panes == 0 || w.family) return out;
    out.known = true;
    out.withheld = w.windows > 0 && w.glass == 0 && w.panes == 0 && !rt_emitters::window_emission_ok(w.flat, w.peak);
    if (out.withheld) {
        State& S = st();
        std::lock_guard lk(S.mu);
        if (S.withheld.size() < 64 && S.withheld.find(program) == S.withheld.end()) {
            char text[260];
            std::snprintf(text, sizeof text, "its most planar pane has |sum|/area %.2f (needs %.2f) and its folded colour peaks at %.4g (at most %.4g): %u panes' shapes of %.1f m2", static_cast<double>(w.flat),
                          static_cast<double>(rt_emitters::kWindowFlatMin), static_cast<double>(w.peak), static_cast<double>(rt_emitters::kWindowBoundMax), w.windows, static_cast<double>(w.area));
            S.withheld[program] = text;
            logf("vk: rt emitters: window draw of program %016llx is withheld from the emission records: %s", static_cast<unsigned long long>(program), text);
        }
    }
    out.on = w.on && !out.withheld;
    for (int i = 0; i < 3; i++) out.value[i] = w.estimate[i];
    return out;
}

std::string withheld_summary() {
    State& S = st();
    std::lock_guard lk(S.mu);
    return withheld_text(S);
}

bool wants_light_block() { return g_block.load(); }

void note_light_block(const NvnState& s) {
    const uint64_t frame = texture_frame_no();
    State& S = st();
    {
        std::lock_guard lk(S.mu);
        if (S.light_frame == frame) return;
    }
    for (int i = 0; i < 8; i++) {   // (the lit programs' fragment light block: 0x4240 bytes in one of the stage's uniform buffers; vk_rt_gi.cpp probe_light_block finds it the same way)
        const nvn_p_bind_buf& b = s.ubo[1][i];
        if (!b.addr || b.size != 0x4240) continue;
        float f[0x4c0 / 4];
        if (!memory_read_as_submitted(b.addr, f, sizeof f)) return;
        // (the sun's colour c6[20..22], the hemisphere's sky c6[292..294] and ground c6[296..298], the ambient scale c6[272]: float indices, docs/ray-tracing.md, Global illumination)
        const float v = rt_emitters::scene_light_of(&f[20], &f[292], &f[296], f[272]);
        std::lock_guard lk(S.mu);
        S.light_frame = frame, S.scene_light = v;
        return;
    }
}

}   // namespace mkwvk::rt::emitters
