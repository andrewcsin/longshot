// The exact alpha test of the scene's rays: see vk_rt_alphax.h and rt_alpha_exact_math.h.
#include "vk_rt_alphax.h"
#include "vk_rt_inst.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "rt_addr_guard.h"   // (ours, not #727's: the game's buffers the replay gave back)
#include "rt_alpha_exact_math.h"
#include "vk_rt_bindless.h"
#include "vk_rt_hitmesh.h"
#include "vk_texture.h"

#include "shaders/rt_ao_trace_rq_alpha_drop_comp_spv.h"
#include "shaders/rt_ao_trace_rq_alpha_exact_comp_spv.h"
#include "shaders/rt_gi_trace_alpha_exact_comp_spv.h"
#include "shaders/rt_gi_trace_alpha_exact_fetch_comp_spv.h"
#include "vk_work.h"   // (after the others: counts the commands that do GPU work, for full_barrier)

namespace mkwvk::rt::alphax {
namespace {

constexpr uint64_t kDeadFrames = 8;   // (frames a buffer is kept after it was let go: the recordings that named it are done)
constexpr size_t kWhys = static_cast<size_t>(rt_alphax::Why::kCount);
const char* const kWhyNames[kWhys] = {"exact", "no texture slot", "no usable coordinates", "streams not readable", "no kept card coordinates", "outline-only cards", "not built"};

/// A game texture borrowed for a record: the copy the bindless table's slot_for is asked by (it keeps its answers by the address, for the frame)
struct TexCopy {
    nvn_tex tex;
    nvn_view view;
    bool has_view = false, ok = false;
    uint32_t slot = rt_hitrec::kNoSlot;
};
struct Made {
    rt_alphax::Rec rec;
    rt_alphax::Why why = rt_alphax::Why::kOff;
    bool skinned = false;
    uint64_t frame = ~0ull;
};
struct MadeHoles {
    float m[6] = {1, 0, 0, 1, 0, 0}, threshold = 0.5f;
    uint32_t handle = 0, prims = 0;
    uint64_t frame = ~0ull;
};
struct Dead {
    uint64_t frame;
    VkBuffer buffer;
    VmaAllocation memory;
};

struct State {
    std::mutex mu;
    bool tried = false, active = false, ctl_told = false;
    rt_alphax::Tune tune;
    const char* ctl = nullptr;
    std::string ctl_last;
    uint64_t frame = 0;
    std::unordered_map<uint64_t, Made> made;           // (by the cut-out draw's key)
    std::unordered_map<uint64_t, MadeHoles> holes;     // (by a terrain patch's key)
    std::unordered_map<uint32_t, TexCopy> textures;    // (this frame's: node-based, so the copies' addresses stay)
    std::vector<rt_alphax::Rec> recs;                  // (by instance)
    std::vector<uint32_t> words;
    VkBuffer table = VK_NULL_HANDLE;
    VmaAllocation memory = nullptr;
    uint32_t capacity = 0;
    bool table_new = false;   // (made new this frame: the instance store's rows are all written)
    uint64_t given_seen = 0;   // (the last of the replay's given-back ranges looked at)
    std::vector<Dead> dead;
    // the log: instances placed since the last line
    uint64_t st_frames = 0, st_static = 0, st_skinned = 0, st_cards = 0, st_holes = 0, st_why[kWhys]{};
};
State& st() {
    static State& s = *new State;   // (never destroyed: the process leaves with the device alive)
    return s;
}

int env_int(const char* name, int unset, int low, int high) {
    const char* e = getenv(name);
    return e && *e ? std::clamp(atoi(e), low, high) : unset;
}
float env_float(const char* name, float unset) {
    const char* e = getenv(name);
    return e && *e ? static_cast<float>(atof(e)) : unset;
}

/// Decided once, at the first ask (S.mu held): RX_VK_RT_ALPHA=1, RX_VK_RT_ALPHA_EXACT (default 1) or a control file to flip it by, and a bindless table the device can have
bool decide(State& S) {
    if (S.tried) return S.active;
    S.tried = true;
    S.ctl = getenv("RX_VK_RT_ALPHA_CTL");
    if (S.ctl && !*S.ctl) S.ctl = nullptr;
    const bool asked = env_int("RX_VK_RT_ALPHA_EXACT", 1, 0, 1) != 0;
    S.tune.on = asked;
    S.tune.holes = env_int("RX_VK_RT_TERRAIN_HOLES", 1, 0, 1) != 0;   // (the terrain patches' holes: vk_rt_holes.h; the control file's holes= is the live word)
    S.tune.lod_bias = std::clamp(env_float("RX_VK_RT_ALPHA_LOD", 0.0f), -8.0f, 12.0f);
    S.tune.lod_near = std::clamp(env_float("RX_VK_RT_ALPHA_LOD_NEAR", 24.0f), 0.1f, 100000.0f);
    S.tune.lod_max = std::clamp(env_float("RX_VK_RT_ALPHA_LOD_MAX", 6.0f), 0.0f, 16.0f);
    S.tune.fade = env_int("RX_VK_RT_ALPHA_FADE", 1, 0, 1) != 0;
    S.tune.fadeout = env_int("RX_VK_RT_ALPHA_FADEOUT", 0, 0, 1) != 0;   // (the per-program fade reader: vk_rt_fadeout.h; the control file's fadeout= is the live word)
    S.tune.blocker_near = std::clamp(env_float("RX_VK_RT_BLOCKER_NEAR", 50.0f), 0.0f, 100000.0f);
    if (!hit::wanted() || (!asked && !S.ctl && S.tune.blocker_near <= 0.0f)) return false;
    if (!bindless::ready()) return logf("vk: rt alpha exact: no bindless table (%s): the bits alone", bindless::missing()), false;
    logf("vk: rt alpha exact: on at the start: %s (RX_VK_RT_ALPHA_EXACT; a candidate in a covered cell is looked at in the game's texture), level of detail %.1f + log2(1 + distance / %.0f m), at most %.0f%s",
         S.tune.on ? "yes" : "no", S.tune.lod_bias, S.tune.lod_near, S.tune.lod_max, S.ctl ? ", live words in RX_VK_RT_ALPHA_CTL" : "");
    return S.active = true;
}

uint64_t address_of(VkBuffer b) {
    VkBufferDeviceAddressInfo da{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    da.buffer = b;
    return vkGetBufferDeviceAddress(dev.device, &da);
}
/// A range of guest memory as this recording binds it, by its device address; 0: in no buffer, or in one whose address is not a multiple of 4 (the shader reads words)
uint64_t guest_address(uint64_t gpu, uint64_t size) {
    if (!gpu || !size) return 0;
    const BufferRef r = gpu_buffer_bind(gpu, size, false);
    if (!r) return 0;
    const uint64_t base = address_of(r.buffer);
    return !base || (base & 3) ? 0 : base + r.offset;
}
/// The bindless slot of the game texture a handle names, borrowed once a frame (kNoSlot: it cannot be)
uint32_t slot_of(State& S, uint32_t handle) {
    const uint32_t id = handle & 0xFFFFF;
    if (!id) return rt_hitrec::kNoSlot;
    const auto [it, fresh] = S.textures.try_emplace(id);
    TexCopy& t = it->second;
    if (fresh) {
        t.ok = texture_of(static_cast<int>(id), &t.tex, &t.view, &t.has_view);
        if (t.ok) t.slot = bindless::slot_for(&t.tex, &t.view, t.has_view, S.frame);
    }
    return t.slot;
}

void free_dead(State& S) {
    for (size_t i = 0; i < S.dead.size();) {
        if (S.frame - S.dead[i].frame <= kDeadFrames) {
            i++;
            continue;
        }
        destroy_buffer(S.dead[i].buffer, S.dead[i].memory);
        S.dead[i] = S.dead.back();
        S.dead.pop_back();
    }
}

/// RX_VK_RT_ALPHA_CTL=<file>: its words over the switches, once a frame (the file is read again when its text changed)
void read_ctl(State& S) {
    if (!S.ctl) return;
    char text[256]{};
    FILE* f = fopen(S.ctl, "rb");
    if (!f) return;
    const size_t n = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    if (S.ctl_told && S.ctl_last == std::string(text, n)) return;
    S.ctl_told = true;
    S.ctl_last.assign(text, n);
    for (char* w = strtok(text, " \r\n\t"); w; w = strtok(nullptr, " \r\n\t"))
        if (!rt_alphax::apply_word(S.tune, w)) logf("vk: rt alpha exact: the control file's word '%s' is not one of exact=0|1, on, off, lod=, lodnear=, lodmax=, blockernear=, fade=0|1, fadeout=0|1, holes=0|1", w);
    logf("vk: rt alpha exact: terrain holes %s", S.tune.holes ? "on" : "off");
    logf("vk: rt alpha exact: switches now: %s, level of detail %.1f + log2(1 + distance / %.1f m), at most %.1f", S.tune.on ? "on" : "off", S.tune.lod_bias, S.tune.lod_near, S.tune.lod_max);
}

void count(State& S, const rt_alphax::Rec& r, rt_alphax::Why why, bool skinned) {
    S.st_why[static_cast<size_t>(why)]++;
    if (why != rt_alphax::Why::kExact) return;
    if ((r.flags & 15u) == rt_alphax::kKindCard) S.st_cards++;
    else (skinned ? S.st_skinned : S.st_static)++;
}

}   // namespace

bool variants() {
    State& S = st();
    std::lock_guard lk(S.mu);
    return decide(S);
}

void begin(uint64_t frame) {
    State& S = st();
    std::lock_guard lk(S.mu);
    if (!decide(S)) return;
    S.frame = frame;
    S.textures.clear();
    S.recs.resize(std::min<size_t>(S.recs.size(), inst::kept_rows()));   // (the instance store's rows stay, the frame's placed ones are made again)
    if (frame % 64 == 0)
        for (auto it = S.made.begin(); it != S.made.end();) it = S.frame - it->second.frame > 600 ? S.made.erase(it) : std::next(it);
    if (frame % 64 == 0)
        for (auto it = S.holes.begin(); it != S.holes.end();) it = S.frame - it->second.frame > 600 ? S.holes.erase(it) : std::next(it);
    free_dead(S);
}

void note_cut(uint64_t key, const hit::Source& s) {
    State& S = st();
    std::lock_guard lk(S.mu);
    if (!S.active) return;
    Made& m = S.made[key];
    if (m.frame == S.frame) return;
    m.frame = S.frame, m.skinned = s.skinned;
    rt_alphax::CutInputs in;
    in.index_unit = s.itype >= 1 && s.itype <= 2 ? 1u << s.itype : 0u;
    in.count = static_cast<uint32_t>(std::max(s.count, 0));
    in.base_vertex = s.base_vertex;
    in.index_address = in.index_unit ? guest_address(s.ibuf, static_cast<uint64_t>(in.count) * in.index_unit) : 0;
    in.vertex_address = s.coffset < s.csize ? guest_address(s.cbuf, s.csize) : 0;
    in.vertex_bytes = s.csize, in.stride = s.cstride, in.offset = s.coffset, in.format = s.cformat;
    in.slot = slot_of(S, s.ctexture);
    in.threshold = s.threshold;
    std::memcpy(in.m, s.m, sizeof in.m);
    m.why = rt_alphax::make_cut(in, &m.rec);
}

void clear(uint32_t instance) {
    State& S = st();
    std::lock_guard lk(S.mu);
    if (S.active && instance < S.recs.size()) S.recs[instance] = rt_alphax::none();
}

bool place_cut(uint32_t instance, uint64_t key) {
    State& S = st();
    std::lock_guard lk(S.mu);
    if (!S.active) return false;
    const auto it = S.made.find(key);
    if (it == S.made.end() || it->second.frame != S.frame) return S.st_why[static_cast<size_t>(rt_alphax::Why::kOff)]++, false;
    if (S.recs.size() <= instance) S.recs.resize(static_cast<size_t>(instance) + 1, rt_alphax::none());
    count(S, it->second.rec, it->second.why, it->second.skinned);
    if (it->second.why != rt_alphax::Why::kExact) return false;
    S.recs[instance] = it->second.rec;
    return true;
}

void note_holes(uint64_t key, const float m[6], float threshold, uint32_t map_handle, uint32_t prims) {
    State& S = st();
    std::lock_guard lk(S.mu);
    if (!S.active) return;
    MadeHoles& h = S.holes[key];
    std::memcpy(h.m, m, sizeof h.m);
    h.threshold = threshold, h.handle = map_handle, h.prims = prims, h.frame = S.frame;
}

bool place_holes(uint32_t instance, uint64_t key) {
    State& S = st();
    std::lock_guard lk(S.mu);
    if (!S.active) return false;
    const auto it = S.holes.find(key);
    if (it == S.holes.end() || it->second.frame != S.frame) return S.st_why[static_cast<size_t>(rt_alphax::Why::kOff)]++, false;
    rt_alphax::Rec r = rt_alphax::none();
    const rt_alphax::Why why = rt_alphax::make_holes(slot_of(S, it->second.handle), it->second.prims, it->second.threshold, it->second.m, &r);
    S.st_why[static_cast<size_t>(why)]++;
    if (why != rt_alphax::Why::kExact) return false;
    if (S.recs.size() <= instance) S.recs.resize(static_cast<size_t>(instance) + 1, rt_alphax::none());
    S.recs[instance] = r;
    S.st_holes++;
    return true;
}

bool holes_on() {
    State& S = st();
    std::lock_guard lk(S.mu);
    if (!decide(S)) return env_int("RX_VK_RT_TERRAIN_HOLES", 1, 0, 1) != 0;   // (no control file and no exact test: the environment's switch alone)
    return S.tune.holes;
}

bool place_card(uint32_t instance, uint64_t key, float threshold, bool outline) {
    State& S = st();
    std::lock_guard lk(S.mu);
    if (!S.active) return false;
    rt_alphax::Rec r = rt_alphax::none();
    rt_alphax::Why why = rt_alphax::Why::kOutline;
    if (!outline) {
        hrec::Card c;
        why = hrec::card_of(key, &c) ? rt_alphax::make_card(c.address, c.prims, slot_of(S, c.handle), threshold, &r) : rt_alphax::Why::kNoSoup;
    }
    count(S, r, why, false);
    if (why != rt_alphax::Why::kExact) return false;
    if (S.recs.size() <= instance) S.recs.resize(static_cast<size_t>(instance) + 1, rt_alphax::none());
    S.recs[instance] = r;
    return true;
}

void flush(VkCommandBuffer cmd, uint32_t instances) {
    State& S = st();
    std::lock_guard lk(S.mu);
    if (!S.active || !instances) return;
    read_ctl(S);
    bindless::prepare(cmd);   // (the dummy image and the first descriptors, once)
    if (instances > S.capacity) {   // (grown: the old one is let go when the frames that read it are done)
        const uint32_t capacity = std::max<uint32_t>(1024, instances + instances / 2);
        VkBuffer table = VK_NULL_HANDLE;
        VmaAllocation memory = nullptr;
        if (!create_device_buffer((rt_alphax::kHeader + static_cast<uint64_t>(capacity) * rt_alphax::kStride) * 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, table,
                                  memory)) {
            logf("vk: rt alpha exact: the records' buffer was not made for %u instances", instances);
            return;
        }
        if (S.table) S.dead.push_back({S.frame, S.table, S.memory});
        S.table = table, S.memory = memory, S.capacity = capacity;
        S.table_new = true;
    }
    S.recs.resize(instances, rt_alphax::none());
    // (the game's buffers the replay gave back since the last look: an exact record that names one is written as none, the bits alone, until its slot is made again. As
    // vk_rt_hitrec.cpp's flush does for the hit records: docs/ray-tracing.md, "A record never names memory that is gone")
    std::vector<addr_guard::Range> given_back;
    bool given_lost = false;
    S.given_seen = gpu_given_back_since(S.given_seen, &given_back, &given_lost);
    bool withdrawn = false;
    if (given_lost || !given_back.empty())
        for (rt_alphax::Rec& r : S.recs) {
            const uint32_t kind = r.flags & 15u;
            if (kind == rt_hitrec::kKindTextured && (addr_guard::gone(addr_guard::join(r.index), given_back, given_lost) || addr_guard::gone(addr_guard::join(r.vertex), given_back, given_lost)))
                r = rt_alphax::none(), withdrawn = true;
        }
    if (const uint32_t stable = inst::stable(); stable && !S.table_new) {
        // (the instance store's rows that changed, and the frame's placed instances after them: the header, then the records. Ours, not #727's)
        std::vector<uint32_t> head(static_cast<size_t>(rt_alphax::kHeader) * 4, 0u);
        rt_alphax::header_words(S.tune, bindless::usable(), head.data());
        vkCmdUpdateBuffer(cmd, S.table, 0, head.size() * 4, head.data());
        const auto write = [&](uint32_t first, uint32_t count) {
            constexpr uint32_t kPer = 65536 / sizeof(rt_alphax::Rec);
            for (uint32_t at = first; at < first + count; at += kPer) {
                const uint32_t n = std::min<uint32_t>(kPer, first + count - at);
                vkCmdUpdateBuffer(cmd, S.table, static_cast<uint64_t>(rt_alphax::kHeader) * 16 + static_cast<uint64_t>(at) * sizeof(rt_alphax::Rec),
                                  static_cast<uint64_t>(n) * sizeof(rt_alphax::Rec), &S.recs[at]);
            }
        };
        bool all = false;
        const std::vector<inst::Run>& runs = inst::table_runs(&all);
        if (all || withdrawn || runs.size() > 256) write(0, std::min(stable, instances));
        else
            for (const inst::Run& r : runs) write(r.first, std::min(r.second + 1, std::min(stable, instances)) - std::min(r.first, instances));
        if (instances > stable) write(stable, instances - stable);
    } else {
        S.words.assign(static_cast<size_t>(rt_alphax::kHeader) * 4 + static_cast<size_t>(instances) * sizeof(rt_alphax::Rec) / 4, 0u);
        rt_alphax::header_words(S.tune, bindless::usable(), S.words.data());
        std::memcpy(S.words.data() + rt_alphax::kHeader * 4, S.recs.data(), static_cast<size_t>(instances) * sizeof(rt_alphax::Rec));
        // (after the barrier hit::flush made before its own table: the rays of the frames before have read the old words)
        for (size_t at = 0; at < S.words.size(); at += 16384) {   // (65536 bytes an update at most)
            const size_t n = std::min<size_t>(16384, S.words.size() - at);
            vkCmdUpdateBuffer(cmd, S.table, static_cast<uint64_t>(at) * 4, static_cast<uint64_t>(n) * 4, &S.words[at]);
        }
    }
    S.table_new = false;
    if (++S.st_frames % 600 == 0) {
        const double f = 600.0;
        char b[1400];
        int n = snprintf(b, sizeof b, "vk: rt alpha exact: %s (bindless table %s): a frame had %.1f instances with an exact record (%.1f static, %.1f skinned, %.1f mesh cards, %.1f terrain patches)",
                         S.tune.on ? "on" : "off", bindless::usable() ? "ready" : "not ready", static_cast<double>(S.st_static + S.st_skinned + S.st_cards) / f,
                         static_cast<double>(S.st_static) / f, static_cast<double>(S.st_skinned) / f, static_cast<double>(S.st_cards) / f, static_cast<double>(S.st_holes) / f);
        n += snprintf(b + n, sizeof b - n, " and %.1f that kept the bits alone (", static_cast<double>(S.st_why[1] + S.st_why[2] + S.st_why[3] + S.st_why[4] + S.st_why[5] + S.st_why[6]) / f);
        bool first = true;
        for (size_t w = 1; w < kWhys; w++) {
            if (!S.st_why[w]) continue;
            n += snprintf(b + n, sizeof b - n, "%s%.1f %s", first ? "" : ", ", static_cast<double>(S.st_why[w]) / f, kWhyNames[w]);
            first = false;
        }
        logf("%s)", b);
        std::memset(S.st_why, 0, sizeof S.st_why);
        S.st_static = S.st_skinned = S.st_cards = S.st_holes = 0;
    }
}

bool fade_rule() {
    State& S = st();
    std::lock_guard lk(S.mu);
    decide(S);
    return S.tune.fade;
}

bool fadeout_rule() {
    State& S = st();
    std::lock_guard lk(S.mu);
    decide(S);
    return S.tune.fadeout;
}

float blocker_near() {
    State& S = st();
    std::lock_guard lk(S.mu);
    return decide(S) ? S.tune.blocker_near : 0.0f;
}

VkBuffer table() {
    State& S = st();
    std::lock_guard lk(S.mu);
    return S.table;
}
VkDescriptorSetLayout texture_layout() { return bindless::layout(); }
void bind_textures(VkCommandBuffer cmd, VkPipelineLayout layout) {
    VkDescriptorSet set = bindless::set();
    if (set) vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 1, 1, &set, 0, nullptr);
    descriptors_disturbed();   // (what the engine remembers binding is not what is bound now)
}

/// The ALPHA build of the mask part's trace with the blocker rule (sun_drop), for when the exact test is off: #727's own ALPHA header has no such rule
const uint32_t* ao_shader_plain(size_t* words) {
    *words = sizeof RT_AO_TRACE_RQ_ALPHA_DROP_COMP_SPV / 4;
    return RT_AO_TRACE_RQ_ALPHA_DROP_COMP_SPV;
}
const uint32_t* ao_shader(size_t* words) {
    if (!variants()) return nullptr;
    *words = sizeof RT_AO_TRACE_RQ_ALPHA_EXACT_COMP_SPV / 4;
    return RT_AO_TRACE_RQ_ALPHA_EXACT_COMP_SPV;
}
const uint32_t* gi_shader(bool fetch, size_t* words) {
    if (!variants()) return nullptr;
    *words = (fetch ? sizeof RT_GI_TRACE_ALPHA_EXACT_FETCH_COMP_SPV : sizeof RT_GI_TRACE_ALPHA_EXACT_COMP_SPV) / 4;
    return fetch ? RT_GI_TRACE_ALPHA_EXACT_FETCH_COMP_SPV : RT_GI_TRACE_ALPHA_EXACT_COMP_SPV;
}

}   // namespace mkwvk::rt::alphax
