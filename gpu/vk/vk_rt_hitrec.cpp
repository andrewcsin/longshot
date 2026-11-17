// Textured ray hits (vk_rt_hitrec.h): the per-instance records, their buffer, and the debug picture over them.
#include "vk_rt_hitrec.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "rt_addr_guard.h"   // (ours, not #727's: the game's buffers the replay gave back, and the records that name them)
#include "vk_rt_bindless.h"
#include "vk_rt_inst.h"   // (ours, not #727's: the rows the instance store keeps from frame to frame)
#include "vk_rt_hit.h"
#include "vk_rt_recipe.h"
#include "vk_texture.h"

#include "shaders/rt_hit_debug_alpha_comp_spv.h"
#include "shaders/rt_hit_debug_comp_spv.h"
#include "vk_work.h"   // (after the others: counts the commands that do GPU work, for full_barrier)

namespace mkwvk {
uint32_t stage_cbuf_word(const NvnState& s, const Stage& st, uint32_t index, uint32_t offset);   // (vk_shader.cpp)
}

namespace mkwvk::rt::hrec {
namespace {

int env_int(const char* name, int unset, int low, int high) {
    const char* e = getenv(name);
    return e && *e ? std::clamp(atoi(e), low, high) : unset;
}

constexpr uint32_t kRecordsMin = 1024;                                           // (records a new table is sized for at least)
constexpr uint32_t kRecordsPerUpdate = 65536 / sizeof(rt_hitrec::Rec);          // (vkCmdUpdateBuffer takes 65536 bytes at most)
constexpr uint32_t kResidsPerUpdate = 65536 / sizeof(rt_hitrec::Resid);
constexpr uint64_t kGroundReread = 60;   // (frames a ground patch's table of materials is trusted before its uniform words are read again)
constexpr uint64_t kDeadFrames = 8;      // (frames a buffer is kept after it was let go: the recordings that named it are done)
constexpr uint32_t kProbesMax = 8, kProbeWords = 8, kCounters = 16 + kProbesMax * kProbeWords;   // (the counters, then what each probe's pixel hit)

struct Dead {
    uint64_t frame;
    VkBuffer buffer;
    VmaAllocation memory;
};
struct Cached {
    uint64_t gpu = 0, size = 0, address = 0;
};

/// A height-field ground patch's material as its lit draw has it (ground_of): the map's matrix, the handles of the map and the albedo array, and the table of the map's
/// ids in an entry of the table of residuals (rt_hitrec_math.h's ground_pack)
struct Ground {
    bool ok = false;
    float m[6] = {1, 0, 0, 1, 0, 0};
    uint32_t map_handle = 0, albedo_handle = 0, entry = rt_hitrec::kNoResid, gen = 0;
    uint64_t read = 0;       // (the frame its words were read: the table is read again after kGroundReread frames)
    // (why it is not ok, for the log of a terrain instance that found none: the first test that failed and what the fragment stage has)
    uint32_t why = 0, mask = 0, used8 = 0, used9 = 0, ntex = 0;
    uint32_t desc[6] = {};   // (the stage's first texture descriptors: type << 24 | constant block << 16 | offset)
};
constexpr const char* kGroundWhy[] = {"matched", "no fragment stage", "its fragment stage does not use constant blocks 8 and 9", "block 9 is used under 144 bytes",
                                      "no array texture at constant block 2's 0x20 and 0x40", "the map's matrix is not finite or is flat", "the residuals' table is full"};
/// What a geometry's lit draw told (lit_draw): the program, and the frame it was seen
struct Lit {
    uint64_t program = 0, frame = 0;
    Uv uv, vcol;                 // (attribute 12, an RGBA8 colour, when the draw has one and its fragment stage loads three components of it: else format 0)
    float m[6] = {1, 0, 0, 1, 0, 0};
    bool m_ok = false;       // (m is the vertex stage's uniform words 0 to 5, and a usable matrix)
    recipe::Use use;         // (the recipe of the program: its residual, textures' handles and the attributes it reads)
    Uv streams[4];           // (the lit draw's own streams of those attributes, by recipe::Use::stream_loc: format 0 when it has none a record can read)
    Ground ground;           // (a height-field ground patch's material, where the lit program is of the ground's family)
    uint32_t ntex = 0;       // (the fragment stage's texture descriptors, and the first four's types (Shader::TextureType): the log of the records with no colour)
    uint8_t types[4] = {};
    uint64_t sig = 0;        // (ours, not #727's: a hash of what a record is made of: the instance store writes a geometry's kept records again when it changes)
};
/// A program's records that have a coordinate and no colour texture (the yellow ones of hitc), for the log's top ten
struct NoColour {
    uint64_t n = 0;
    uint32_t state = 0, why = 0, ntex = 0;
    bool lit_seen = false, unlit = false;
    uint8_t types[4] = {};
    uint32_t masks = 0;      // (the instance masks seen, ORed)
    uint64_t geo = 0;        // (the last record's geometry hash)
};
/// A game texture borrowed for a recipe's sample: the copies the bindless table's slot_for is asked by (the table keeps what it was asked by the address, for the frame)
struct TexCopy {
    nvn_tex tex;
    nvn_view view;
    bool has_view = false, ok = false;
    uint32_t slot = rt_hitrec::kNoSlot;
};

struct State {
    std::mutex mu;
    std::unordered_map<uint64_t, Lit> lit;   // (by geometry hash)
    std::unordered_set<uint64_t> told;       // (programs whose values were logged)
    uint64_t frame = 0;
    std::vector<rt_hitrec::Rec> records;
    struct RowMeta {   // (a record of a kept instance and what it was made from: the residual entry's generation, the pools' generation at that time)
        uint32_t gen = 0, entry = rt_hitrec::kNoResid;
        uint64_t pools = 0, geo = 0;   // (the pools' generation; the geometry's hash, whose lit draw's values the record was made from: kept in use while the record is)
        uint32_t slots[8] = {};       // (how many times each bindless slot the record names had been given when it was made, see keep_row)
    };
    std::vector<RowMeta> meta;   // (by row, as `records`)
    bool table_new = false;      // (the table was made new this frame: every row is written)
    uint64_t given_seen = 0, st_withdrawn = 0, st_looks = 0, st_ranges_tested = 0, st_rows_tested = 0, st_lost = 0;   // (the last of the replay's given-back ranges looked at; records written as "in no buffer" because their buffer was given back, since the last line)
    std::unordered_map<uint64_t, Cached> addresses;   // (this frame's: a range of guest memory as this recording binds it)
    VkBuffer table = VK_NULL_HANDLE;
    VmaAllocation table_memory = nullptr;
    uint32_t table_capacity = 0;
    std::vector<Dead> dead;
    std::unordered_map<uint32_t, TexCopy> textures;   // (this frame's: a texture's bindless slot by its id; node-based, so the copies' addresses stay)
    VkBuffer resids = VK_NULL_HANDLE;                 // (the residuals' table: recipe::kTableEntries of rt_hitrec::Resid)
    VmaAllocation resids_memory = nullptr;
    bool resids_tried = false;
    bool prepared_asked = false;
    // the debug picture
    bool tried = false, ready = false, told_refused = false;
    VkDescriptorSetLayout set = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkBuffer counters = VK_NULL_HANDLE;
    VmaAllocation counters_memory = nullptr;
    uint32_t* counters_map = nullptr;
    uint32_t counters_last[kCounters]{};
    uint64_t debug_frames = 0;
    // the log: records made since the last line
    uint64_t st_vcol_told = 0, st_vcol_other = 0, st_frames = 0, st_records[4]{}, st_why[rt_hitrec::kWhys]{}, st_class[5]{}, st_mesh_kind[3]{};
    std::unordered_map<uint64_t, std::vector<std::pair<uint64_t, uint32_t>>> geo_programs;   // (by geometry: the lit programs that drew it, and whether ground_of took each: its why, 0 taken)
    std::unordered_set<uint64_t> order_told;   // (terrain patches' (note program, lit programs) pairs the log has told)
    std::unordered_set<uint64_t> ground_told;       // (programs of terrain instances whose lack of a ground record the log has told)
    std::unordered_map<uint64_t, NoColour> no_colour;   // (this window's, by program)
};
State& st() {
    static State& s = *new State;   // (never destroyed: the process leaves with the device alive)
    return s;
}

/// RX_VK_RT_HIT_PROBES=x,y;x,y;... (the picture's points, 0 to 1, eight at most): the pixels whose hit the log tells in full, packed as the shader's pc.point
const std::vector<uint32_t>& probes() {
    static const std::vector<uint32_t> list = [] {
        std::vector<uint32_t> v;
        const char* e = getenv("RX_VK_RT_HIT_PROBES");
        while (e && *e && v.size() < kProbesMax) {
            float x = 0, y = 0;
            int used = 0;
            if (sscanf(e, "%f,%f%n", &x, &y, &used) < 2) break;
            v.push_back(static_cast<uint32_t>(std::clamp(x, 0.0f, 1.0f) * 65535.0f) | static_cast<uint32_t>(std::clamp(y, 0.0f, 1.0f) * 65535.0f) << 16);
            e += used;
            if (*e == ';') e++;
        }
        return v;
    }();
    return list;
}

uint64_t address_of(VkBuffer b) {
    VkBufferDeviceAddressInfo da{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    da.buffer = b;
    return vkGetBufferDeviceAddress(dev.device, &da);
}

/// A range of guest memory as this recording binds it, by its device address (the answer kept for the frame); 0: in no buffer, or in one whose
/// address is not a multiple of 4 (rt_hitrec_math.h: the shader reads words)
uint64_t guest_address(State& S, uint64_t gpu, uint64_t size) {
    if (!gpu || !size) return 0;
    const uint64_t key = rt_hitrec::words_end(gpu, 1) * 0x9e3779b97f4a7c15ull ^ size;
    Cached& c = S.addresses[key];
    if (c.gpu == gpu && c.size == size && c.address) return c.address;
    c = {gpu, size, 0};
    const BufferRef r = gpu_buffer_bind(gpu, size, false);
    if (!r) return 0;
    const uint64_t base = address_of(r.buffer);
    if (!base || (base & 3)) return 0;
    return c.address = base + r.offset;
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

/// The bindless slot of the game texture a handle names, borrowed once a frame (kNoSlot: it cannot be)
uint32_t slot_of(State& S, uint32_t handle) {
    const uint32_t id = handle & 0xFFFFF;
    if (!id || !bindless::ready()) return rt_hitrec::kNoSlot;
    const auto [it, fresh] = S.textures.try_emplace(id);
    TexCopy& t = it->second;
    if (fresh) {
        t.ok = texture_of(static_cast<int>(id), &t.tex, &t.view, &t.has_view);
        if (t.ok) t.slot = bindless::slot_for(&t.tex, &t.view, t.has_view, S.frame);
        static std::unordered_set<uint32_t> told;   // (a handle that got no slot by a way bindless::slot_for does not tell: once each)
        if (t.slot == rt_hitrec::kNoSlot && told.size() < 100 && told.insert(id).second)
            logf("vk: rt hit: texture handle #%u got no slot: %s", id, !t.ok ? "texture_of finds no texture of that handle (not registered yet, or its view is not known)" : "the table refused it (told above by rt bindless, or the table is not prepared yet)");
    }
    return t.slot;
}

void set_record(State& S, uint32_t instance, const rt_hitrec::Rec& r) {
    recipe::note_record(rt_hitrec::rstate_of(r), rt_hitrec::rwhy_of(r), (r.rflags & rt_hitrec::kRUnlit) != 0);
    if (S.records.size() <= instance) S.records.resize(static_cast<size_t>(instance) + 1, rt_hitrec::no_texture(rt_hitrec::kWhyNoRecord, 0));
    S.records[instance] = r;
    S.st_records[std::min(rt_hitrec::kind_of(r), 3u)]++;   // (kinds 3 and 4, the cards' and the ground's, are counted together)
    if (rt_hitrec::kind_of(r) < rt_hitrec::kKindCard && rt_hitrec::kind_of(r) != rt_hitrec::kKindTextured) S.st_why[rt_hitrec::why_of(r) % rt_hitrec::kWhys]++;
    S.st_class[std::min(rt_hitrec::class_of(r), 4u)]++;
}

}   // namespace

bool wanted() {
    // (the path-traced mode (RX_VK_RT bit 64, the menu's row) brings the records with it unless RX_VK_RT_HIT says otherwise: its bounce takes the hit's colour from the game's textures)
    static const bool on = [] {
        const char* e = getenv("RX_VK_RT_HIT");
        return e && *e ? env_int("RX_VK_RT_HIT", 0, 0, 1) != 0 : rt::pt_on();
    }();
    return on;
}

bool cards_wanted() { return wanted() || hit::exact_wanted(); }

int mode_of(const char* view) {
    static const char* const views[] = {"hitc", "hitu", "hitp", "hitc0", "hitv", "hitb", "hita"};   // (debug_mode numbers 12 to 18)
    for (int i = 0; wanted() && i < 7; i++)
        if (!strcmp(view, views[i])) return 12 + i;
    return 0;
}

/// A draw's colour stream (vertex attribute 12 when it is RGBA8: vertex colours of the game's lit programs), format 0 when it has none
static Uv vcol_of(const NvnState& s) {
    Uv u;
    if (s.nvattr <= 12) return u;
    const nvn_va_st a = *reinterpret_cast<const nvn_va_st*>(&s.vattr[12]);
    const uint32_t stream = a.stream & 15;
    if (a.fmt != NVN_FORMAT_RGBA8 || !s.vbuf[stream].address || !s.vstream[stream].stride || s.vstream[stream].divisor || s.vbuf[stream].size < static_cast<uint64_t>(a.offset) + 4)
        return u;
    u.buffer = s.vbuf[stream].address, u.size = s.vbuf[stream].size, u.stride = s.vstream[stream].stride, u.offset = a.offset, u.format = a.fmt;
    return u;
}

/// A draw's stream of any vertex attribute whose format a recipe's residual reads (a coordinate's or an RGBA8 colour), format 0 when it has none
static Uv stream_of(const NvnState& s, uint32_t loc) {
    Uv u;
    if (s.nvattr <= static_cast<int>(loc) || loc >= 32) return u;
    const nvn_va_st a = *reinterpret_cast<const nvn_va_st*>(&s.vattr[loc]);
    const uint32_t stream = a.stream & 15;
    if (!rt_hitrec::stream_format_ok(a.fmt) || !s.vbuf[stream].address || !s.vstream[stream].stride || s.vstream[stream].divisor ||
        s.vbuf[stream].size < static_cast<uint64_t>(a.offset) + rt_hitrec::uv_bytes(a.fmt))
        return u;
    u.buffer = s.vbuf[stream].address, u.size = s.vbuf[stream].size, u.stride = s.vstream[stream].stride, u.offset = a.offset, u.format = a.fmt;
    return u;
}

Uv uv_of(const NvnState& s) {
    Uv u;
    if (s.nvattr <= 8) return u;
    const nvn_va_st a = *reinterpret_cast<const nvn_va_st*>(&s.vattr[8]);
    const uint32_t stream = a.stream & 15;
    if (!rt_hitrec::uv_format_ok(a.fmt) || !s.vbuf[stream].address || !s.vstream[stream].stride || s.vstream[stream].divisor ||
        s.vbuf[stream].size < static_cast<uint64_t>(a.offset) + rt_hitrec::uv_bytes(a.fmt))
        return u;
    u.buffer = s.vbuf[stream].address, u.size = s.vbuf[stream].size, u.stride = s.vstream[stream].stride, u.offset = a.offset, u.format = a.fmt;
    return u;
}

void begin(uint64_t frame) {
    State& S = st();
    std::lock_guard lk(S.mu);
    S.frame = frame;
    S.records.resize(std::min<size_t>(S.records.size(), inst::kept_rows()));   // (the instance store's rows stay; the frame's placed ones are made again)
    S.addresses.clear(), S.textures.clear();
    recipe::begin(frame);
    cards_begin(frame);
    for (auto it = S.lit.begin(); it != S.lit.end();) {   // (a geometry no lit draw has been seen of for 600 frames is let go)
        if (frame - it->second.frame <= 600) {
            ++it;
            continue;
        }
        inst::store().material_changed(it->first);   // (ours, not #727's: the instance store's records of it are made again, without the lit draw's values, as the old rules make them)
        it = S.lit.erase(it);
    }
    free_dead(S);
    if (bindless::ready()) bindless::frame(frame);
}

/// The height-field ground's material from a lit draw of its program family (c47fca91e9571382, de97d1daff5eb7a7: shaders/rt_scene_mean_ground.comp has their rule): the
/// fragment stage's array textures at constant buffer 2's 0x40 (the patch's map: red a material id, 128 and over a hole) and 0x20 (the ground's albedo array), the map's
/// matrix in block 9 (floats 20, 22, 23 and 32, 34, 35, as holes_note has them), and the albedo layer and planar scale of each id in block 8 (floats at byte 168, 160 and 164
/// + 16 id). The words are read when the patch is new and every kGroundReread frames, else the entry is asked to stay. A program that has not these is no ground: ok false
static void ground_of(const NvnState& s, const Program& p, uint64_t frame, Ground& g) {
    if (g.ok && frame - g.read < kGroundReread && recipe::use_raw(g.entry, g.gen, frame)) return;
    g.ok = false;
    g.why = 1;
    const Stage* fs = nullptr;
    for (const Stage& st : p.stages)
        if (st.nvn_stage == 1) fs = &st;
    if (!fs) return;
    g.mask = fs->info.constant_buffer_mask, g.used8 = fs->info.constant_buffer_used_sizes[8], g.used9 = fs->info.constant_buffer_used_sizes[9], g.ntex = static_cast<uint32_t>(fs->info.texture_descriptors.size());
    for (uint32_t i = 0; i < 6; i++) {
        const auto& td = fs->info.texture_descriptors;
        g.desc[i] = i < td.size() ? static_cast<uint32_t>(td[i].type) << 24 | (td[i].cbuf_index & 0xff) << 16 | (td[i].cbuf_offset & 0xffff) : 0xffffffffu;
    }
    g.why = 2;
    if (!(g.mask & (1u << 8)) || !(g.mask & (1u << 9))) return;
    g.why = 3;
    if (g.used9 < 36 * 4) return;
    uint32_t albedo = 0, map = 0;
    for (const auto& td : fs->info.texture_descriptors) {
        if (td.type != Shader::TextureType::ColorArray2D || td.cbuf_index != 2) continue;
        if (td.cbuf_offset == 0x20) albedo = stage_cbuf_word(s, *fs, td.cbuf_index, td.cbuf_offset);
        if (td.cbuf_offset == 0x40) map = stage_cbuf_word(s, *fs, td.cbuf_index, td.cbuf_offset);
    }
    g.why = 4;
    if (!(albedo & 0xFFFFF) || !(map & 0xFFFFF)) return;
    g.why = 5;
    float f[36] = {};
    for (uint32_t i : {20u, 22u, 23u, 32u, 34u, 35u}) {
        f[i] = rt_hitrec::bits_to_float(stage_cbuf_word(s, *fs, 9, i * 4));
        if (!std::isfinite(f[i])) return;
    }
    if (f[20] * f[32] == 0.0f) return;
    const float a = f[20] * f[32];
    const float m[6] = {a, 0.0f, 0.0f, a, f[22] * f[32] + f[34], f[23] * f[32] + f[35]};
    uint8_t layer[rt_hitrec::kGroundIds] = {};
    float scale[rt_hitrec::kGroundIds][2] = {};
    const uint32_t used = g.used8;
    for (uint32_t id = 0; id < rt_hitrec::kGroundIds && 168 + 16 * id + 4 <= used; id++) {   // (an id past the block's use has no layer: scale 0, the coordinate 0)
        const float l = rt_hitrec::bits_to_float(stage_cbuf_word(s, *fs, 8, 168 + 16 * id));
        scale[id][0] = rt_hitrec::bits_to_float(stage_cbuf_word(s, *fs, 8, 160 + 16 * id));
        scale[id][1] = rt_hitrec::bits_to_float(stage_cbuf_word(s, *fs, 8, 164 + 16 * id));
        if (!std::isfinite(scale[id][0]) || !std::isfinite(scale[id][1])) scale[id][0] = scale[id][1] = 0.0f;
        layer[id] = std::isfinite(l) ? static_cast<uint8_t>(std::clamp(std::nearbyint(l), 0.0f, 255.0f)) : 0;   // (as the game rounds it: to even)
    }
    uint32_t words[rt_hitrec::kGroundWords];
    rt_hitrec::ground_pack(layer, scale, words);
    g.why = 6;
    g.entry = recipe::put_raw(words, frame, &g.gen);
    if (g.entry == rt_hitrec::kNoResid) return;
    g.why = 0;
    std::memcpy(g.m, m, sizeof g.m);
    g.map_handle = map, g.albedo_handle = albedo, g.read = frame, g.ok = true;
    static std::atomic<int> told{0};
    if (told++ < 6) {   // (what the first patches' words were, to read beside the program's SPIR-V)
        char line[700];
        int n = snprintf(line, sizeof line, "vk: rt hit: ground program %016llx: map texture #%u, albedo array #%u, map matrix %g %g %g %g %g %g, block 8 used %u bytes; layer and scale of ids 0-5:",
                         static_cast<unsigned long long>(p.key), map & 0xFFFFF, albedo & 0xFFFFF, static_cast<double>(m[0]), static_cast<double>(m[1]), static_cast<double>(m[2]),
                         static_cast<double>(m[3]), static_cast<double>(m[4]), static_cast<double>(m[5]), used);
        for (uint32_t id = 0; id < 6 && n < 640; id++)
            n += snprintf(line + n, sizeof line - n, " %u:%u/%g,%g", id, layer[id], static_cast<double>(scale[id][0]), static_cast<double>(scale[id][1]));
        logf("%s", line);
    }
}

void lit_draw(uint64_t geo, const NvnState& s, const Program& p) {
    State& S = st();
    std::lock_guard lk(S.mu);
    // (a lit draw whose fragment stage samples nothing is a depth-only draw of the geometry: it does not take the place of the one that has the material)
    bool textured = false;
    for (const Stage& st : p.stages) textured = textured || (st.nvn_stage == 1 && !st.info.texture_descriptors.empty());
    if (textured || !S.lit.count(geo)) {
        Lit l;
        l.program = p.key, l.frame = S.frame, l.uv = uv_of(s);
        for (const Stage& st : p.stages) {
            // (the fixed rules, each checked at the draw from what the program's stages declare: attribute 12 is the lit draw's RGBA8 stream and its fragment stage loads
            // its x, y and z; the coordinate's matrix is the vertex stage's uniform block 5, words 0 to 5, where that block is read at all. That the fragment stage
            // multiplies the texture by the colour, and that the colour texture's coordinate is built from that matrix, is not checked: docs/ray-tracing.md)
            if (st.nvn_stage == 1 && st.info.loads.Generic(12, 0) && st.info.loads.Generic(12, 1) && st.info.loads.Generic(12, 2)) l.vcol = vcol_of(s);
            if (st.nvn_stage == 0 && st.info.constant_buffer_used_sizes[5] >= sizeof l.m) {
                for (uint32_t i = 0; i < 6; i++) l.m[i] = rt_hitrec::bits_to_float(stage_cbuf_word(s, st, 5, i * 4));
                l.m_ok = rt_hitrec::matrix_usable(l.m);
            }
        }
        const auto before = S.lit.find(geo);
        if (before != S.lit.end()) l.ground = before->second.ground;
        for (const Stage& st : p.stages)
            if (st.nvn_stage == 1) {
                l.ntex = static_cast<uint32_t>(st.info.texture_descriptors.size());
                for (uint32_t i = 0; i < 4 && i < l.ntex; i++) l.types[i] = static_cast<uint8_t>(st.info.texture_descriptors[i].type);
            }
        const Ground kept = l.ground;
        ground_of(s, p, S.frame, l.ground);
        // (a patch is drawn again with other programs, the holes' stage of Kokiri's among them, which has the map and no albedo: it must not take the lit program's material away)
        if (!l.ground.ok && kept.ok && recipe::use_raw(kept.entry, kept.gen, S.frame)) l.ground = kept;
        if (S.geo_programs.size() < 8192) {   // (which programs draw this geometry lit, for the log of a terrain patch)
            auto& v = S.geo_programs[geo];
            bool known = false;
            for (const auto& e : v) known = known || e.first == p.key;
            if (!known && v.size() < 6) v.push_back({p.key, l.ground.ok ? 0u : l.ground.why});
        }   // (the ground's own material: its lit programs have no recipe a hit can run, the layer is read from the map per pixel)
        l.use = recipe::use_of(s, p, S.frame);   // (the program's recipe, folded with this draw's words)
        for (uint32_t k = 0; k < l.use.nstreams; k++) l.streams[k] = stream_of(s, l.use.stream_loc[k]);
        // (ours, not #727's: what a record of this geometry is made from, hashed: when it differs from the lit draw before's, the instance store writes the geometry's records again)
        uint64_t sig = 0x6c697473ull;
        const auto mixw = [&](uint64_t v) { sig = (sig ^ (v + 0x9e3779b97f4a7c15ull + (sig << 6) + (sig >> 2))) * 0xff51afd7ed558ccdull; };
        const auto mixuv = [&](const Uv& u) { mixw(u.buffer), mixw(u.size), mixw(u.stride), mixw(u.offset), mixw(u.format); };
        mixw(l.program), mixuv(l.uv), mixuv(l.vcol), mixw(l.m_ok);
        for (float f : l.m) mixw(std::bit_cast<uint32_t>(f));
        mixw(l.use.state), mixw(l.use.resid), mixw(l.use.gen), mixw(l.use.nsamples), mixw(l.use.nstreams), mixw(l.use.alpha), mixw(l.use.alpha_handle);
        for (uint32_t h : l.use.handle) mixw(h);
        for (uint32_t k = 0; k < l.use.nstreams; k++) mixuv(l.streams[k]);
        mixw(l.ground.ok), mixw(l.ground.entry), mixw(l.ground.gen);
        l.sig = sig;
        if (before == S.lit.end() || before->second.sig != sig) inst::store().material_changed(geo);
        S.lit[geo] = l;
    }
    if (S.told.size() >= 400 || !S.told.insert(p.key).second) return;
    // (RX_VK_RT_HIT's log: a program's uniform words as its first lit draw had them, the nonzero ones, to read beside its SPIR-V)
    char line[3000];
    int n = snprintf(line, sizeof line, "vk: rt hit: lit program %016llx", static_cast<unsigned long long>(p.key));
    for (const Stage& st : p.stages) {
        if (st.nvn_stage != 0 && st.nvn_stage != 1) continue;
        const uint32_t used = st.info.constant_buffer_used_sizes[5];
        n += snprintf(line + n, sizeof line - n, " | %s c5 %u bytes:", st.nvn_stage ? "fs" : "vs", used);
        for (uint32_t w = 0; w < std::min<uint32_t>(used / 4, 128) && n < 2900; w++) {
            const uint32_t u = stage_cbuf_word(s, st, 5, w * 4);
            if (u) n += snprintf(line + n, sizeof line - n, " %u:%g", w, static_cast<double>(rt_hitrec::bits_to_float(u)));
        }
    }
    logf("%s", line);
}

/// A record as the old rules make it from the draw: written to the table (place), or only made, with no log and no count (expected: RX_VK_RT_PERSIST=check's comparison). Locks S.mu
static void make_row(uint32_t instance, const Draw& d, bool quiet, rt_hitrec::Rec* out) {
    State& S = st();
    std::lock_guard lk(S.mu);
    uint32_t gen = 0, entry = rt_hitrec::kNoResid;   // (the residual's table entry the record was made from, and its generation: what keep_row asks back. Not the record's own `resid`: a record whose recipe fell back for a stream it cannot read has none, and its reason (rflags bits 8 to 15) turns to "stale" when the entry goes to another)
    rt_hitrec::Inputs in;
    in.cls = d.cls;
    const auto lit = S.lit.find(d.geo);
    in.program = lit != S.lit.end() ? lit->second.program : d.program;
    const Lit* l = lit != S.lit.end() ? &lit->second : nullptr;
    if (d.cls == rt_hitrec::kTerrain && l && l->ground.ok && recipe::use_raw(l->ground.entry, l->ground.gen, S.frame)) {   // (the ground: its patch's table, the map's and the albedo's slots)
        const Ground& g = l->ground;
        in.ground = {true, g.entry, slot_of(S, g.albedo_handle), slot_of(S, g.map_handle), {}};
        gen = g.gen, entry = g.entry;
        std::memcpy(in.ground.m, g.m, sizeof in.ground.m);
        static std::atomic<int> told{0};
        if (!quiet && told++ < 8)   // (whether the two textures could be borrowed: kNoSlot is 65535)
            logf("vk: rt hit: ground patch instance %u: albedo array #%u slot %u, map #%u slot %u, table entry %u", instance, g.albedo_handle & 0xFFFFF, in.ground.albedo_slot, g.map_handle & 0xFFFFF,
                 in.ground.map_slot, g.entry);
    }
    if (d.cls == rt_hitrec::kTerrain && !quiet) {   // (once for each pair of the instance's program and the lit programs seen for its geometry: the order a patch is drawn in, and what ground_of said)
        uint64_t pair = d.program * 0x9e3779b97f4a7c15ull ^ d.mask;
        const auto progs = S.geo_programs.find(d.geo);
        if (progs != S.geo_programs.end())
            for (const auto& e : progs->second) pair = (pair ^ e.first) * 0xbf58476d1ce4e5b9ull + e.second;
        if (S.order_told.size() < 60 && S.order_told.insert(pair).second) {
            char list[400] = "";
            int n = 0;
            if (progs != S.geo_programs.end())
                for (const auto& e : progs->second)
                    n += snprintf(list + n, sizeof list - n, " %016llx (%s)", static_cast<unsigned long long>(e.first), e.second ? kGroundWhy[e.second % 7] : "taken");
            logf("vk: rt hit: terrain patch geometry %016llx: placed from the draw of program %016llx (instance mask %#x: %s), lit draws seen:%s", static_cast<unsigned long long>(d.geo),
                 static_cast<unsigned long long>(d.program), d.mask, d.mask & 0xc8 ? "a shadow cascade's or a caster" : "the camera's pre-pass", n ? list : " none yet (the lit program's pipeline is not built: such a draw is left out before the scene sees it)");
        }
    }
    if (d.cls == rt_hitrec::kTerrain && !quiet && !in.ground.ok && S.ground_told.size() < 40 && S.ground_told.insert(in.program ? in.program : d.program).second) {   // (once a program: why no ground record)
        if (!l) {
            logf("vk: rt hit: terrain instance %u (program %016llx) has no ground record: no lit draw of its geometry was seen (%zu geometries have one)", instance,
                 static_cast<unsigned long long>(d.program), S.lit.size());
        } else {
            const Ground& g = l->ground;
            logf("vk: rt hit: terrain instance %u (program %016llx, lit program %016llx) has no ground record: %s; its fragment stage: constant blocks %#x, block 8 used %u and block 9 used %u "
                 "bytes, %u textures, the first of them type/block/offset %u/%u/%#x %u/%u/%#x %u/%u/%#x %u/%u/%#x", instance, static_cast<unsigned long long>(d.program),
                 static_cast<unsigned long long>(l->program), g.ok ? "the table's entry was reclaimed" : kGroundWhy[g.why], g.mask, g.used8, g.used9, g.ntex, g.desc[0] >> 24, (g.desc[0] >> 16) & 0xff,
                 g.desc[0] & 0xffff, g.desc[1] >> 24, (g.desc[1] >> 16) & 0xff, g.desc[1] & 0xffff, g.desc[2] >> 24, (g.desc[2] >> 16) & 0xff, g.desc[2] & 0xffff, g.desc[3] >> 24,
                 (g.desc[3] >> 16) & 0xff, g.desc[3] & 0xffff);
        }
    }
    in.has_uv = d.uv.format != 0 && d.count > 0 && (d.itype == 1 || d.itype == 2);
    if (in.has_uv) {
        in.index_unit = 1u << d.itype, in.count = static_cast<uint32_t>(d.count), in.base_vertex = static_cast<uint32_t>(std::max(d.base_vertex, 0));
        in.index_address = guest_address(S, d.ibuf, static_cast<uint64_t>(d.count) * in.index_unit);
        in.vertex_address = guest_address(S, d.uv.buffer, d.uv.size);
        in.vertex_bytes = d.uv.size, in.stride = d.uv.stride, in.offset = d.uv.offset, in.format = d.uv.format;
        if (d.colour.tex && d.colour.view) {
            in.has_colour = true;
            if (bindless::ready()) in.slot = bindless::slot_for(d.colour.tex, d.colour.view, d.colour.has_view, S.frame);
        }
        if (d.m) std::memcpy(in.m, d.m, sizeof in.m);
        if (l && l->m_ok && d.cls == rt_hitrec::kStatic) std::memcpy(in.m, l->m, sizeof in.m), in.matrix_from_lit = true;   // (a character's colour texture is read as the stream has it: its programs pass the coordinate on)
        // (the colour is read with the coordinate's vertex numbering: from the same stream. A lit draw may take its vertices from another buffer than the depth draw's)
        if (!quiet && l && l->vcol.format && S.st_vcol_told++ < 30)
            logf("vk: rt hit: instance %u program %016llx: colour stream %#llx stride %u offset %u (%llu bytes), lit coordinate stream %#llx stride %u offset %u, the instance's %#llx stride %u offset %u",
                 instance, static_cast<unsigned long long>(in.program), static_cast<unsigned long long>(l->vcol.buffer), l->vcol.stride, l->vcol.offset,
                 static_cast<unsigned long long>(l->vcol.size), static_cast<unsigned long long>(l->uv.buffer), l->uv.stride, l->uv.offset,
                 static_cast<unsigned long long>(d.uv.buffer), d.uv.stride, d.uv.offset);
        if (!quiet && l && l->vcol.format && l->vcol.buffer != d.uv.buffer) S.st_vcol_other++;
        if (l && l->vcol.format && l->vcol.buffer == d.uv.buffer) {
            in.has_vcol = true, in.vcol_bytes = l->vcol.size, in.vcol_stride = l->vcol.stride, in.vcol_offset = l->vcol.offset;
            in.vcol_address = guest_address(S, l->vcol.buffer, l->vcol.size);
        }
    }
    if (in.has_uv && l) {   // (the recipe: its textures' slots, its attributes' streams in the buffer the coordinate's is, as this recording binds them, and the discard's compare)
        const recipe::Use& u = l->use;
        rt_hitrec::Inputs::Recipe& k = in.recipe;
        k.state = u.state, k.why = u.why, k.resid = u.resid, k.guess = u.guess, k.unlit = u.unlit, k.nsamples = u.nsamples, k.nstreams = u.nstreams;
        if (u.resid != rt_hitrec::kNoResid && !recipe::current(u)) k.state = rt_hitrec::kRFallback, k.why = rt_recipe::kPlStale, k.resid = rt_hitrec::kNoResid;
        for (uint32_t i = 0; i < u.nsamples; i++) k.slot[i] = slot_of(S, u.handle[i]);
        for (uint32_t i = 0; i < u.nstreams; i++) {
            const Uv& st = l->streams[i];
            if (st.format && st.buffer == d.uv.buffer) k.stream[i] = {guest_address(S, st.buffer, st.size), st.size, st.stride, st.offset, st.format};
        }
        if (!quiet && u.state == rt_hitrec::kRApprox) recipe::note_approx(u.kinds);
        if (k.resid != rt_hitrec::kNoResid) gen = u.gen, entry = k.resid;
        if (u.alpha) k.alpha = true, k.alpha_slot = slot_of(S, u.alpha_handle), k.alpha_chan = u.alpha_chan, k.alpha_cmp = u.alpha_cmp, k.alpha_desc = u.alpha_desc, k.alpha_ref = u.alpha_ref;
    }
    const rt_hitrec::Rec made = rt_hitrec::make(in);
    if (!quiet && rt_hitrec::kind_of(made) == rt_hitrec::kKindUvOnly && rt_hitrec::why_of(made) == rt_hitrec::kWhyNoColour && S.no_colour.size() < 4096) {   // (yellow in hitc)
        NoColour& n = S.no_colour[in.program];
        n.n++, n.masks |= d.mask, n.geo = d.geo, n.state = rt_hitrec::rstate_of(made), n.why = rt_hitrec::rwhy_of(made), n.lit_seen = l != nullptr, n.unlit = l && l->use.unlit, n.ntex = l ? l->ntex : 0;
        if (l) std::memcpy(n.types, l->types, sizeof n.types);
    }
    if (quiet) {
        *out = made;
        return;
    }
    set_record(S, instance, made);
    if (S.meta.size() <= instance) S.meta.resize(static_cast<size_t>(instance) + 1);
    State::RowMeta& meta = S.meta[instance];
    meta = {gen, entry, gpu_pools_generation(), d.geo, {}};
    const uint32_t slots[8] = {made.slot, made.rslot[0], made.rslot[1], made.rslot[2], made.rslot[3], made.rslot45 & 0xffffu, made.rslot45 >> 16, made.alpha_slot};
    for (int i = 0; i < 8; i++)
        if (slots[i] != rt_hitrec::kNoSlot) meta.slots[i] = bindless::incarnation(slots[i]);
}

void place(uint32_t instance, const Draw& d) { make_row(instance, d, false, nullptr); }
rt_hitrec::Rec expected(const Draw& d) {
    rt_hitrec::Rec r = rt_hitrec::no_texture(rt_hitrec::kWhyNoRecord, 0);
    make_row(0, d, true, &r);
    return r;
}

bool keep_row(uint32_t row, uint64_t frame) {
    State& S = st();
    std::lock_guard lk(S.mu);
    if (row >= S.records.size() || row >= S.meta.size()) return true;   // (a row nothing of ours was written to)
    const rt_hitrec::Rec& r = S.records[row];
    const State::RowMeta& m = S.meta[row];
    // (a pool was made, replaced or let go since the record was made: the addresses of the game's streams it names may be another's. Rewritten at its next look)
    if (m.pools != gpu_pools_generation()) return false;
    // (the textures' slots in the bindless table: kept in use as long as the record names them, where a slot nothing used for 8 frames is let go and given again. False: no key holds the slot any more, or
    // its texture or view is not the one it was given for)
    const uint32_t slots[8] = {r.slot, r.rslot[0], r.rslot[1], r.rslot[2], r.rslot[3], r.rslot45 & 0xffffu, r.rslot45 >> 16, r.alpha_slot};
    for (int i = 0; i < 8; i++)
        if (slots[i] != rt_hitrec::kNoSlot && !bindless::touch(slots[i], frame, m.slots[i] ? m.slots[i] : 0xffffffffu)) return false;
    // (the lit draw's values the record was made from stay while the record does: the age that lets a geometry's go, 600 frames, is not run against a kept record)
    if (const auto lit = S.lit.find(m.geo); lit != S.lit.end()) lit->second.frame = frame;
    // (the residual's entry of the table: kept as long as the record names it, an entry nothing used for 2 frames is given to another residual when the table is full)
    if (m.entry != rt_hitrec::kNoResid && !recipe::use_raw(m.entry, m.gen, frame)) return false;
    return true;
}

Residuals residuals_state(uint64_t frame) {
    const recipe::TableState t = recipe::table_state(frame);
    return {t.capacity, t.entries, t.held, t.held_by_records, t.refused};
}

bool row_of(uint32_t row, rt_hitrec::Rec* out) {
    State& S = st();
    std::lock_guard lk(S.mu);
    if (row >= S.records.size()) return false;
    *out = S.records[row];
    return true;
}

void mesh(uint32_t instance, uint64_t key) {
    State& S = st();
    std::lock_guard lk(S.mu);
    rt_hitrec::Inputs in;
    in.cls = rt_hitrec::kMesh;
    Card c;
    if (card_of(key, &c)) {   // (a card draw: its soup of coordinates and its card array)
        in.card = {c.address, c.prims, slot_of(S, c.handle)};
        static std::atomic<int> told{0};
        if (told++ < 8) logf("vk: rt hit: mesh card instance %u: %u triangles, card array #%u slot %u", instance, c.prims, c.handle & 0xFFFFF, in.card.slot);
    } else {   // (which it was: solid draws have no coordinate word, the large leaves no texture, the rest were not captured here: transform feedback, or a capture that was dropped)
        uint64_t program = 0;
        const CardKind kind = card_kind(key, &program);
        S.st_mesh_kind[kind]++;
        static const char* const names[] = {"a solid mesh draw (no coordinate word in its records: trunks, rocks)", "a leaf shape (coordinates, no texture)",
                                            "not captured here (a transform-feedback capture, or its capture was dropped)"};
        static std::atomic<int> told_none{0};
        if (told_none++ < 12) logf("vk: rt hit: mesh instance %u: no card coordinates kept for draw %016llx (program %016llx): %s", instance, static_cast<unsigned long long>(key), static_cast<unsigned long long>(program), names[kind]);
    }
    set_record(S, instance, rt_hitrec::make(in));
}

void flush(VkCommandBuffer cmd, uint32_t instances) {
    State& S = st();
    std::lock_guard lk(S.mu);
    if (bindless::ready()) bindless::prepare(cmd);
    if (!instances) return;
    if (instances > S.table_capacity) {   // (grown: the old one is let go when the frames that read it are done)
        const uint32_t capacity = std::max<uint32_t>(kRecordsMin, instances + instances / 2);
        VkBuffer table = VK_NULL_HANDLE;
        VmaAllocation memory = nullptr;
        if (!create_device_buffer(static_cast<uint64_t>(capacity) * sizeof(rt_hitrec::Rec), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                  table, memory)) {
            logf("vk: rt hit: the instances' records were not made for %u instances", instances);
            return;
        }
        if (S.table) S.dead.push_back({S.frame, S.table, S.table_memory});
        S.table = table, S.table_memory = memory, S.table_capacity = capacity;
        S.table_new = true;
    }
    S.records.resize(instances, rt_hitrec::no_texture(rt_hitrec::kWhyNoRecord, 0));
    // (the game's buffers the replay gave back since the last look: a record that names one is written as "in no buffer", whatever its turn. Its rows stay on the
    // GPU for the frames after this one, and the buffer is destroyed once the GPU is past the recording it was given back in: docs/ray-tracing.md, "A record never names memory that is gone")
    std::vector<addr_guard::Range> given_back;
    bool given_lost = false;
    S.given_seen = gpu_given_back_since(S.given_seen, &given_back, &given_lost);
    bool withdrawn = false;
    if (given_lost || !given_back.empty()) {
        S.st_looks++, S.st_ranges_tested += given_back.size(), S.st_lost += given_lost;
        for (size_t i = 0; i < S.records.size(); i++) {
            S.st_rows_tested += addr_guard::names_address(S.records[i]);
            if (addr_guard::names_gone(S.records[i], given_back, given_lost)) S.records[i] = addr_guard::withdrawn(S.records[i]), S.st_withdrawn++, withdrawn = true;
        }
    }
    full_barrier(cmd, "barrier (rt hit: before the instances' records)");   // (the rays of the frames before have read them)
    const auto write = [&](uint32_t first, uint32_t count) {
        for (uint32_t at = first; at < first + count; at += kRecordsPerUpdate) {   // (65536 bytes an update at most)
            const uint32_t n = std::min<uint32_t>(kRecordsPerUpdate, first + count - at);
            vkCmdUpdateBuffer(cmd, S.table, static_cast<uint64_t>(at) * sizeof(rt_hitrec::Rec), static_cast<uint64_t>(n) * sizeof(rt_hitrec::Rec), &S.records[at]);
        }
    };
    if (const uint32_t stable = inst::stable(); stable) {   // (ours, not #727's: the instance store's rows that changed, and the frame's placed instances after them)
        bool all = false;
        const std::vector<inst::Run>& runs = inst::table_runs(&all);
        if (all || withdrawn || S.table_new || runs.size() > 256) write(0, std::min(stable, instances));
        else
            for (const inst::Run& r : runs) write(r.first, std::min(r.second + 1, std::min(stable, instances)) - r.first);
        if (instances > stable) write(stable, instances - stable);
    } else {
        write(0, instances);
    }
    S.table_new = false;
    if (!S.resids_tried) {   // (the residuals' table: made once, at its full size, so that its binding never changes)
        S.resids_tried = true;
        if (!create_device_buffer(static_cast<uint64_t>(recipe::kTableEntries) * sizeof(rt_hitrec::Resid), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, S.resids,
                                  S.resids_memory))
            S.resids = VK_NULL_HANDLE, logf("vk: rt hit: the residuals' table was not made: the recipes are not drawn");
    }
    if (S.resids) {   // (the entries made or changed since: after the barrier above, as the records are)
        const recipe::Dirty d = recipe::take_dirty();
        for (uint32_t at = d.first; at < d.last; at += kResidsPerUpdate) {
            const uint32_t n = std::min<uint32_t>(kResidsPerUpdate, d.last - at);
            vkCmdUpdateBuffer(cmd, S.resids, static_cast<uint64_t>(at) * sizeof(rt_hitrec::Resid), static_cast<uint64_t>(n) * sizeof(rt_hitrec::Resid), d.table + at);
        }
    }
    if (++S.st_frames % 600 == 0) {
        const bindless::Stats b = bindless::stats();
        logf("vk: rt hit: in the last 600 frames %llu instance records (%llu textured, %llu with the coordinate alone, %llu mesh cards or ground with a texture of their own, %llu with none: terrain %llu, "
             "mesh %llu, no coordinate %llu, no colour %llu, texture not borrowable %llu, address %llu, none made %llu), static %llu, characters %llu; bindless table: %u of %u "
             "slots, %llu given, %llu let go, %llu textures looked at (%llu refused, %llu while full)",
             static_cast<unsigned long long>(S.st_records[0] + S.st_records[1] + S.st_records[2] + S.st_records[3]), static_cast<unsigned long long>(S.st_records[1]),
             static_cast<unsigned long long>(S.st_records[2]), static_cast<unsigned long long>(S.st_records[3]), static_cast<unsigned long long>(S.st_records[0]),
             static_cast<unsigned long long>(S.st_why[rt_hitrec::kWhyTerrain]), static_cast<unsigned long long>(S.st_why[rt_hitrec::kWhyMesh]),
             static_cast<unsigned long long>(S.st_why[rt_hitrec::kWhyNoUv]), static_cast<unsigned long long>(S.st_why[rt_hitrec::kWhyNoColour]),
             static_cast<unsigned long long>(S.st_why[rt_hitrec::kWhyNoSlot]), static_cast<unsigned long long>(S.st_why[rt_hitrec::kWhyAddress]),
             static_cast<unsigned long long>(S.st_why[rt_hitrec::kWhyNoRecord]), static_cast<unsigned long long>(S.st_class[rt_hitrec::kStatic]),
             static_cast<unsigned long long>(S.st_class[rt_hitrec::kSkinned]), b.used, bindless::capacity(), static_cast<unsigned long long>(b.given),
             static_cast<unsigned long long>(b.expired), static_cast<unsigned long long>(b.resolved), static_cast<unsigned long long>(b.refused),
             static_cast<unsigned long long>(b.full));
        logf("vk: rt hit: mesh instances with no card coordinates in the last 600 frames: %llu solid draws, %llu leaf shapes, %llu not captured here", static_cast<unsigned long long>(S.st_mesh_kind[kSolid]),
             static_cast<unsigned long long>(S.st_mesh_kind[kShape]), static_cast<unsigned long long>(S.st_mesh_kind[kUnseen]));
        std::memset(S.st_mesh_kind, 0, sizeof S.st_mesh_kind);
        uint64_t holding = 0;
        for (const rt_hitrec::Rec& r : S.records) holding += addr_guard::names_address(r);
        logf("vk: rt hit: %llu records withdrawn in the last 600 frames (they named a buffer the replay gave back; written as in no buffer until their slot is made again); the guard looked %llu times "
             "(%llu ranges tested, %llu rows with an address tested, %llu overruns of the ring), %llu given-back ranges seen in all; %zu rows now, %llu of them name an address",
             static_cast<unsigned long long>(S.st_withdrawn), static_cast<unsigned long long>(S.st_looks), static_cast<unsigned long long>(S.st_ranges_tested), static_cast<unsigned long long>(S.st_rows_tested),
             static_cast<unsigned long long>(S.st_lost), static_cast<unsigned long long>(S.given_seen), S.records.size(), static_cast<unsigned long long>(holding));
        S.st_withdrawn = S.st_looks = S.st_ranges_tested = S.st_rows_tested = S.st_lost = 0;
        logf("vk: rt hit: %llu instances had a vertex colour stream in another buffer than their coordinate's, left out", static_cast<unsigned long long>(S.st_vcol_other));
        S.st_vcol_other = 0;
        std::vector<std::pair<uint64_t, NoColour>> top(S.no_colour.begin(), S.no_colour.end());
        std::sort(top.begin(), top.end(), [](const auto& a, const auto& b) { return a.second.n > b.second.n; });
        for (size_t i = 0; i < top.size() && i < 10; i++) {   // (the programs of the records with a coordinate and no colour texture, which hitc draws yellow)
            const NoColour& n = top[i].second;
            logf("vk: rt hit: no colour texture, #%zu: program %016llx (geometry %016llx, instance masks %#x), %llu records in 600 frames; recipe state %u (%s), %s; %s, %u fragment textures, types of the first %u %u %u %u", i + 1,
                 static_cast<unsigned long long>(top[i].first), static_cast<unsigned long long>(n.geo), n.masks, static_cast<unsigned long long>(n.n), n.state,
                 n.state == rt_hitrec::kRFallback || n.state == rt_hitrec::kRRefused ? rt_recipe::why_text(n.why) : "no recipe made", n.unlit ? "unlit" : "lit",
                 n.lit_seen ? "a lit draw of its geometry was seen" : "no lit draw of its geometry was seen", n.ntex, n.types[0], n.types[1], n.types[2], n.types[3]);
        }
        S.no_colour.clear();
        recipe::log_stats();
        std::memset(S.st_records, 0, sizeof S.st_records), std::memset(S.st_why, 0, sizeof S.st_why), std::memset(S.st_class, 0, sizeof S.st_class);
    }
}

namespace {

/// The debug picture's pipeline, counters (S.mu held). False: not made (said once)
bool make_debug(State& S) {
    if (S.tried) return S.ready;
    S.tried = true;
    if (!dev.push_descriptor || !vkCmdPushDescriptorSetKHR || !bindless::ready()) {
        logf("vk: rt hit: no textured hit picture (%s)", !dev.push_descriptor ? "no push descriptors" : bindless::missing());
        return false;
    }
    const bool alpha = scene_alpha();
    // (0 to 4: the picture's; 7: the residuals' table, always; 5 and 6 only with scene_alpha(): rt::hit's table and bits. The layout lists them in this order)
    VkDescriptorSetLayoutBinding b[8] = {{0, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                         {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                         {2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                         {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                         {4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                         {7, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                         {5, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                         {6, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
    li.bindingCount = alpha ? 8 : 6, li.pBindings = b;
    if (vkCreateDescriptorSetLayout(dev.device, &li, nullptr, &S.set) != VK_SUCCESS) return false;
    const VkDescriptorSetLayout sets[2] = {S.set, bindless::layout()};
    const VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, 128};
    VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pi.setLayoutCount = 2, pi.pSetLayouts = sets, pi.pushConstantRangeCount = 1, pi.pPushConstantRanges = &pr;
    if (vkCreatePipelineLayout(dev.device, &pi, nullptr, &S.layout) != VK_SUCCESS) return false;
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.codeSize = alpha ? sizeof RT_HIT_DEBUG_ALPHA_COMP_SPV : sizeof RT_HIT_DEBUG_COMP_SPV;
    mi.pCode = alpha ? RT_HIT_DEBUG_ALPHA_COMP_SPV : RT_HIT_DEBUG_COMP_SPV;
    VkShaderModule m{};
    if (vkCreateShaderModule(dev.device, &mi, nullptr, &m) != VK_SUCCESS) return false;
    // (the specialisation constants: 0 the shader's kSlots, it refuses a slot at or past it; 1 the probes' number, 2 to 9 the probes)
    uint32_t constants[2 + kProbesMax] = {bindless::capacity(), static_cast<uint32_t>(probes().size())};
    const uint32_t slots = constants[0];
    VkSpecializationMapEntry entries[2 + kProbesMax];
    for (uint32_t i = 0; i < 2 + kProbesMax; i++) {
        if (i >= 2) constants[i] = i - 2 < probes().size() ? probes()[i - 2] : 0u;
        entries[i] = {i, i * 4, 4};
    }
    const VkSpecializationInfo spec{2 + kProbesMax, entries, sizeof constants, constants};
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, m, "main", &spec};
    ci.layout = S.layout;
    if (vkCreateComputePipelines(dev.device, VK_NULL_HANDLE, 1, &ci, nullptr, &S.pipeline) != VK_SUCCESS) S.pipeline = VK_NULL_HANDLE;
    vkDestroyShaderModule(dev.device, m, nullptr);
    void* map = nullptr;
    if (create_buffer(kCounters * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, S.counters, S.counters_memory, &map) && map) {
        S.counters_map = static_cast<uint32_t*>(map);
        std::memset(map, 0, kCounters * 4);
        flush_mapped(S.counters_memory, kCounters * 4);
    }
    S.ready = S.pipeline && S.counters_map;
    logf("vk: rt hit: the textured hit picture (RX_VK_RT_DEBUG=hitc | hitu | hitp | hitc0 | hitv | hitb | hita, texture level 0, %u slots, %s) %s", slots, alpha ? "cut-outs tested in the loop" : "whole triangles",
         S.ready ? "ready" : "not made");
    return S.ready;
}

void log_counters(State& S) {
    invalidate_mapped(S.counters_memory, kCounters * 4);
    uint32_t now[kCounters], d[kCounters];
    std::memcpy(now, S.counters_map, sizeof now);
    for (uint32_t i = 0; i < 16; i++) d[i] = now[i] - S.counters_last[i];
    std::memcpy(S.counters_last, now, sizeof now);
    for (uint32_t i = 0; i < probes().size(); i++) {   // (what the probes' pixels hit last, as the shader wrote it)
        const uint32_t* w = now + 16 + i * kProbeWords;
        logf("vk: rt hit: probe %u at %.3f,%.3f: %s, instance %u, triangle %u, program %08x%08x, flags %#x, slot %d, why %u, vertex colour (abgr) %08x", i,
             static_cast<float>(probes()[i] & 0xffffu) / 65535.0f, static_cast<float>(probes()[i] >> 16) / 65535.0f, w[0] ? "hit" : "no hit", w[0] ? w[0] - 1 : 0, w[1], w[3], w[2], w[4],
             static_cast<int>(w[5]), w[6], w[7]);
    }
    const double hits = static_cast<double>(d[3]) + d[4] + d[5] + d[6] + d[7] + d[8] + d[9] + d[10] + d[11];
    if (!d[0] || hits <= 0) return;
    const auto pct = [&](uint32_t n) { return 100.0 * n / hits; };
    logf("vk: rt hit: primary rays, %.1f M pixels of 120 frames: %.1f M hit, of which %.2f%% with a texture (static %.2f%%, characters %.2f%%) and %.2f%% without "
         "(terrain %.2f%%, mesh cards %.2f%%, no coordinate %.2f%%, no colour texture %.2f%%, texture not borrowable %.2f%%, stream unreadable %.2f%%, coordinate out of "
         "range %.2f%%, no record %.2f%%); %.2f%% of all pixels missed where the game drew, %.2f%% sky",
         d[0] / 1e6, hits / 1e6, pct(d[3]), pct(d[12]), pct(d[13]), 100.0 - pct(d[3]), pct(d[5]), pct(d[6]), pct(d[7]), pct(d[8]), pct(d[9]), pct(d[10]), pct(d[11]),
         pct(d[4]), 100.0 * d[2] / d[0], 100.0 * d[1] / d[0]);
    logf("vk: rt hit: of those hits %.2f%% have a vertex colour in the record and %.2f%% a coordinate matrix that is not the identity", pct(d[14]), pct(d[15]));
}

}   // namespace

VkBuffer table() {
    State& S = st();
    std::lock_guard lk(S.mu);
    return S.table;
}
VkBuffer resids() {
    State& S = st();
    std::lock_guard lk(S.mu);
    return S.resids;
}

void debug(VkCommandBuffer cmd, VkAccelerationStructureKHR tlas, VkSampler point, VkImageView depth, VkImageView color, const void* pc, uint32_t width,
           uint32_t height) {
    State& S = st();
    std::lock_guard lk(S.mu);
    if (!make_debug(S) || !bindless::usable() || !S.table || !S.resids || !tlas || !point || !depth || !color) return;
    const bool alpha = scene_alpha();
    const VkDescriptorImageInfo di{point, depth, VK_IMAGE_LAYOUT_GENERAL}, ci{VK_NULL_HANDLE, color, VK_IMAGE_LAYOUT_GENERAL};
    const VkDescriptorBufferInfo bi[5] = {{S.counters, 0, kCounters * 4}, {S.table, 0, VK_WHOLE_SIZE}, {hit::table(), 0, VK_WHOLE_SIZE}, {hit::bits(), 0, VK_WHOLE_SIZE},
                                          {S.resids, 0, VK_WHOLE_SIZE}};
    VkWriteDescriptorSetAccelerationStructureKHR wa{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
    wa.accelerationStructureCount = 1, wa.pAccelerationStructures = &tlas;
    // (the writes in the layout's order: bindings 0 to 4, 7, then 5 and 6 with scene_alpha())
    const uint32_t order[8] = {0, 1, 2, 3, 4, 7, 5, 6};
    const uint32_t count = alpha ? 8 : 6;
    VkWriteDescriptorSet w[8]{};
    for (uint32_t i = 0; i < count; i++) w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, w[i].dstBinding = order[i], w[i].descriptorCount = 1;
    w[0].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, w[0].pNext = &wa;
    w[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, w[1].pImageInfo = &di;
    w[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, w[2].pImageInfo = &ci;
    const uint32_t buffer_of[8] = {0, 0, 0, 0, 1, 4, 2, 3};   // (the writes' buffers: counters, records, the residuals' table, rt::hit's table and bits)
    for (uint32_t i = 3; i < count; i++) w[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, w[i].pBufferInfo = &bi[buffer_of[i]];
    VkDescriptorSet set = bindless::set();
    full_barrier(cmd, "barrier (rt hit: before the textured hit picture)");   // (the scene's colour and depth, the records, drawn before)
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, S.pipeline);
    vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, S.layout, 0, count, w);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, S.layout, 1, 1, &set, 0, nullptr);
    descriptors_disturbed();   // (the next dispatch pushes and binds all of its own again)
    vkCmdPushConstants(cmd, S.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 128, pc);
    vkCmdDispatch(cmd, (width + 7) / 8, (height + 7) / 8, 1);
    full_barrier(cmd, "barrier (rt hit: the textured hit picture drawn)");
    if (++S.debug_frames % 120 == 0) log_counters(S);
}

}   // namespace mkwvk::rt::hrec
