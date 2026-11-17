// The emission census of the ray tracing scene (vk_rt_emit.h, docs/ray-tracing.md Emission census). Each fragment program the scene's draws
// use is read once from its SPIR-V (the program cache's file, where the code is at; a program translated in this run, as it is made):
// rt_emit_spirv.h says what it emits with the lights off, rt_emit_eval.h folds that with the draw's own constant words, and a draw whose
// emission is not 0 is told, once a read frame for each place it is drawn at: the program, its family, the colour, where it is and how
// large, how many triangles. The unlit programs' draws into the scene's colour are told when they blend or are brighter than 1. It reads
// and tells only: no Vulkan call, nothing drawn, nothing written for the game.
#include "vk_rt_emit.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

#include "rt_emit_eval.h"
#include "rt_emit_near.h"
#include "rt_emit_islands.h"
#include "rt_emit_records.h"
#include "rt_spv_vm.h"
#include "rt_emitters_policy.h"
#include "rt_emit_spirv.h"
#include "vk_internal.h"
#include "vk_progcache.h"
#include "vk_texture.h"

namespace mkwvk {
uint32_t stage_cbuf_word(const NvnState& s, const Stage& st, uint32_t index, uint32_t offset);   // (vk_shader.cpp)
}

namespace mkwvk::rt::emit {
namespace {

namespace re = rt_emit_spirv;

constexpr const char* kVerdicts[6] = {"refused", "none", "literal", "emits", "unlit", "unread"};
constexpr int kUnread = 5;
constexpr uint32_t kSamples = 384;           // (vertices read of a draw to bound it)
constexpr uint32_t kProgramsMax = 6000;      // (programs kept)
constexpr uint32_t kReadsAFrame = 3;         // (programs lit_of reads a frame: each is read once, 1 to 10 ms)

struct Program_ {
    re::Emission e;
    bool read = false;       // (its code was found and read)
    double ms = 0;
    uint64_t retry = 0;      // (the frame before which a failed read of its code is not tried again)
    uint64_t hash = 0;       // (FNV-1a of the fragment stage's words: the flip-book flame family's fragment stages are one code, rt_emit::kFlipbookHash)
};

struct State {
    std::mutex mu;
    std::unordered_map<uint64_t, std::unique_ptr<Program_>> programs;
    std::unordered_map<uint64_t, uint64_t> vertex_retry;   // (a vertex stage whose code could not be read: the frame before which it is not tried again, by program)
    std::unordered_map<uint64_t, std::unique_ptr<rt_spv_vm::Vm>> vms;   // (a flip-book flame program's vertex stage, as the interpreter has it)
    rt_emit::Report report;
    std::unordered_set<uint64_t> programs_told;   // (the report's programs, each counted once)
    std::atomic<uint64_t> open_frame{0};
    uint64_t probe_frame = ~0ull;   // (RX_VK_RT_EMIT_PROBE: the read frame its hits are counted for)
    uint32_t probe_hits[8]{};
    rt_emit::NearBudget nearby;   // (the draws near the camera that the analysis refused or judged dark, told in a read frame)
    uint64_t read_frame = ~0ull;   // (the frame lit_of's reads are counted for)
    uint32_t read_now = 0;
    std::unordered_map<uint64_t, std::unique_ptr<rt_emit_records::Vertex>> vertices;   // (programs' vertex stages that read two or more storage blocks, by program; null: not read)
};
State& st() {
    static State s;
    return s;
}

const Stage* fragment_of(const Program& p) {
    for (const Stage& s : p.stages)
        if (s.nvn_stage == 1) return &s;
    return nullptr;
}

float half_to_float(uint16_t h) {
    const uint32_t sign = static_cast<uint32_t>(h >> 15) << 31, e = (h >> 10) & 31, m = h & 1023;
    uint32_t u;
    if (e == 0) {
        const float f = static_cast<float>(m) / 16777216.0f;
        std::memcpy(&u, &f, 4);
        u |= sign;
    } else if (e == 31) {
        u = sign | 0x7f800000u | (m << 13);
    } else {
        u = sign | ((e + 112) << 23) | (m << 13);
    }
    float f;
    std::memcpy(&f, &u, 4);
    return f;
}

/// The stage's SPIR-V from the program cache's file (the code's place is Stage::code_at); false when it is not in it (compressed, or made in this run)
bool read_code(const Stage& fs, std::vector<uint32_t>& out) {
    if (!fs.code_words || fs.code_at <= 0 || fs.code_words > (8u << 20) || disk_path.empty()) return false;
    FILE* f = fopen(disk_path.c_str(), "rb");
    if (!f) return false;
    out.resize(static_cast<size_t>(fs.code_words));
    const bool ok = _fseeki64(f, fs.code_at, SEEK_SET) == 0 && fread(out.data(), 4, out.size(), f) == out.size();
    fclose(f);
    return ok;
}

void analyse(Program_& pg, const std::vector<uint32_t>& code) {
    const int64_t t0 = prof_now();
    re::emit_find(code.data(), code.size(), nullptr, 0, pg.e);
    pg.hash = 0xcbf29ce484222325ull;
    for (const uint32_t w : code) pg.hash = (pg.hash ^ w) * 0x100000001b3ull;
    pg.read = true;
    pg.ms = static_cast<double>(prof_now() - t0) / 1.0e6;
}

/// A program's analysis, made when its code can be read (S.mu held). **A read that fails is tried again, not given up for good**: a program that is not in the cache file yet (a cold cache: the file is filled as the
/// game builds its programs; the first run of a new build is one) has no code to read, and an entry kept unread made every bulb, glass, pane, window and flame refuse for the rest of the run
void ensure_read(Program_& pg, const Stage& fs) {
    if (pg.read) return;
    const uint64_t frame = texture_frame_no();
    if (frame < pg.retry) return;
    std::vector<uint32_t> code;
    if (read_code(fs, code)) analyse(pg, code);
    else pg.retry = frame + 30;
}

void place(const Bounds& b, const float p[3], float out[3]) {
    for (int r = 0; r < 3; r++) out[r] = b.m[4 * r] * p[0] + b.m[4 * r + 1] * p[1] + b.m[4 * r + 2] * p[2] + b.m[4 * r + 3];
}
float scale_of(const Bounds& b) {
    float s = 0;
    for (int r = 0; r < 3; r++) s = std::max(s, std::sqrt(b.m[4 * r] * b.m[4 * r] + b.m[4 * r + 1] * b.m[4 * r + 1] + b.m[4 * r + 2] * b.m[4 * r + 2]));
    return s;
}

/// E folded with the draw's words: a word the program's block has no bytes for is missing (taken as 0, and counted)
re::Folded fold_for(const NvnState& s, const Stage& fs, const re::Emission& e) {
    const re::WordReader words = [&](uint32_t block, uint32_t word, uint32_t* bits) {
        if (block >= fs.info.constant_buffer_used_sizes.size() || !(fs.info.constant_buffer_mask & (1u << block)) || (word + 1) * 4 > fs.info.constant_buffer_used_sizes[block])
            return false;
        *bits = stage_cbuf_word(s, fs, block, word * 4);
        return true;
    };
    return re::fold(e, words);
}

std::string gate_text(const re::Emission& e) {
    std::string g;
    for (size_t i = 0; i < e.kills.size() && i < 3; i++) g += (i ? "+" : "") + std::to_string(e.kills[i].block) + ":" + std::to_string(e.kills[i].word);
    return g.empty() ? "-" : g;
}

/// The fragment stage's textures as the census of the scene names them: constant buffer place, texture, size and levels, the NVN format
std::string textures_text(const NvnState& s, const Stage& fs) {
    std::string out;
    size_t shown = 0;
    for (const auto& td : fs.info.texture_descriptors) {
        if (shown++ >= 8) {
            out += "+more";
            break;
        }
        const uint32_t handle = stage_cbuf_word(s, fs, td.cbuf_index, td.cbuf_offset);
        nvn_tex nt{};
        nvn_view nv{};
        bool has_view = false;
        char b[160];
        // (the registration as the game made it: no image is made for the census; the texture's storage address names it)
        const bool found = (handle & 0xFFFFF) && texture_of(static_cast<int>(handle & 0xFFFFF), &nt, &nv, &has_view);
        if (found)
            std::snprintf(b, sizeof b, "%s[c%u+%#x @%llx %ux%u/%u n%d]", out.empty() ? "" : " ", td.cbuf_index, td.cbuf_offset, static_cast<unsigned long long>(nt.gpu), nt.d.width, nt.d.height,
                          nt.d.levels, nt.d.format);
        else
            std::snprintf(b, sizeof b, "%s[c%u+%#x handle %#x unresolved]", out.empty() ? "" : " ", td.cbuf_index, td.cbuf_offset, handle);
        out += b;
    }
    return out.empty() ? "-" : out;
}

/// A stage's storage blocks as the draw has them bound (the address and size words the stage's constant block holds, as the descriptors are written): up to 3
struct StorageBlock {
    uint64_t addr = 0, size = 0;
};
std::vector<StorageBlock> storage_of(const NvnState& s, const Stage& st) {
    std::vector<StorageBlock> out;
    for (const auto& d : st.info.storage_buffers_descriptors)
        for (uint32_t k = 0; k < d.count && out.size() < 3; k++) {
            const uint32_t off = d.cbuf_offset + k * 16;
            out.push_back({stage_cbuf_word(s, st, d.cbuf_index, off) | static_cast<uint64_t>(stage_cbuf_word(s, st, d.cbuf_index, off + 4)) << 32, stage_cbuf_word(s, st, d.cbuf_index, off + 8)});
        }
    return out;
}
std::string storage_text(const std::vector<StorageBlock>& blocks) {
    std::string out;
    char b[80];
    for (size_t i = 0; i < blocks.size(); i++) {
        std::snprintf(b, sizeof b, "%s%zu:%llx+%llu", i ? "," : "", i, static_cast<unsigned long long>(blocks[i].addr), static_cast<unsigned long long>(blocks[i].size));
        out += b;
    }
    return out;
}

const Stage* vertex_stage(const Program& p) {
    for (const Stage& st : p.stages)
        if (st.nvn_stage == 0) return &st;
    return nullptr;
}

/// A program's vertex stage read for the records it takes from storage blocks (rt_emit_records.h; S.mu held), once: only a stage with two or more storage blocks is (an instance table
/// and the records it picks, and whatever else); null: it has too few, or its code was not found
const rt_emit_records::Vertex* vertex_of(State& S, const Program& p) {
    const Stage* vs = vertex_stage(p);
    if (!vs || vs->info.storage_buffers_descriptors.size() < 2) return nullptr;
    auto it = S.vertices.find(p.key);
    if (it == S.vertices.end()) {
        if (S.vertices.size() >= kProgramsMax) return nullptr;
        const auto wait = S.vertex_retry.find(p.key);
        if (wait != S.vertex_retry.end() && texture_frame_no() < wait->second) return nullptr;
        std::vector<uint32_t> code;
        if (!read_code(*vs, code)) return S.vertex_retry[p.key] = texture_frame_no() + 30, nullptr;   // (not readable yet: tried again, not given up for good)
        it = S.vertices.emplace(p.key, std::make_unique<rt_emit_records::Vertex>(std::move(code))).first;
    }
    return it->second.get();
}

/// The words a vertex stage reads, as the draw has them bound: the constant blocks as the stage's bank has them, a storage block's bytes from the address its descriptor gives
rt_emit_records::Env stage_env(const NvnState& s, const Stage& vs) {
    rt_emit_records::Env env;
    env.cbuf = [&s, &vs](uint32_t block, uint32_t word, uint32_t* bits) {
        if (block >= 3 && (block >= vs.info.constant_buffer_used_sizes.size() || !(vs.info.constant_buffer_mask & (1u << block)) || (word + 1) * 4 > vs.info.constant_buffer_used_sizes[block]))
            return false;
        *bits = stage_cbuf_word(s, vs, block, word * 4);
        return true;
    };
    env.storage = [&s, &vs](uint32_t ssbo, uint64_t byte, uint32_t width, uint8_t, uint32_t* out) {
        if (ssbo >= vs.info.storage_buffers_descriptors.size()) return false;
        const auto& d = vs.info.storage_buffers_descriptors[ssbo];
        const uint64_t addr = stage_cbuf_word(s, vs, d.cbuf_index, d.cbuf_offset) | static_cast<uint64_t>(stage_cbuf_word(s, vs, d.cbuf_index, d.cbuf_offset + 4)) << 32;
        const uint64_t size = stage_cbuf_word(s, vs, d.cbuf_index, d.cbuf_offset + 8);
        if (!addr || (size && byte + width > size + (addr & 15))) return false;
        return memory_read_as_submitted((addr & ~15ull) + byte, out, width);
    };
    return env;
}

/// An instanced draw whose vertex stage reads records from storage blocks (a particle system's: an instance table picks each instance's record): the layout the stage's own reads give
/// (rt_emit_records.h), then for up to kRecordInstances instances spread over the draw the record's bytes, its fields decoded as the stage reads them, and where the instance is
void records_note(State& S, const NvnState& s, const Program& p, const DrawArgs& d, uint64_t frame) {
    const Stage* vs = vertex_stage(p);
    const rt_emit_records::Vertex* v = vs ? vertex_of(S, p) : nullptr;
    if (!v || !v->map().ok || d.instances < 1 || !S.nearby.take_record(p.key)) return;
    const rt_emit_records::Map& m = v->map();
    const uint32_t instances = static_cast<uint32_t>(d.instances), base = static_cast<uint32_t>(d.base_instance);
    logf("%s", rt_emit::format_records_head(frame, p.key, instances, base, m.particle(), rt_emit_records::describe(m)).c_str());
    const rt_emit_records::Env env = stage_env(s, *vs);
    const uint32_t count = std::min(instances, rt_emit::kRecordInstances);
    for (uint32_t k = 0; k < count; k++) {
        const uint32_t instance = rt_emit::record_instance(k, count, instances);
        rt_emit_records::Trace t;
        const rt_emit_records::Access* table = nullptr;
        if (v->run(env, instance, base, t))
            for (const auto& a : t.accesses)
                if (a.tags == rt_emit_records::kInstance && a.known && !table) table = &a;
        if (!table) {
            logf("vk: rt emit: record frame=%llu prog=%016llx instance=%u index=- (the instance table could not be read)", static_cast<unsigned long long>(frame),
                 static_cast<unsigned long long>(p.key), instance);
            continue;
        }
        const uint32_t index = table->value[0];
        uint8_t rec[rt_emit::kRecordBytesMax];
        const uint32_t bytes = std::min(m.record_stride, rt_emit::kRecordBytesMax);
        const auto& rd = vs->info.storage_buffers_descriptors[m.record_ssbo];
        const uint64_t addr = stage_cbuf_word(s, *vs, rd.cbuf_index, rd.cbuf_offset) | static_cast<uint64_t>(stage_cbuf_word(s, *vs, rd.cbuf_index, rd.cbuf_offset + 4)) << 32;
        const uint64_t size = stage_cbuf_word(s, *vs, rd.cbuf_index, rd.cbuf_offset + 8), at = static_cast<uint64_t>(index) * m.record_stride;
        if ((size && at + bytes > size) || !memory_read_as_submitted(addr + at, rec, bytes)) {
            logf("vk: rt emit: record frame=%llu prog=%016llx instance=%u index=%u words=- (outside the record block)", static_cast<unsigned long long>(frame),
                 static_cast<unsigned long long>(p.key), instance, index);
            continue;
        }
        std::string text;
        char b[160];
        for (const auto& f : m.fields) {
            float x[4]{};
            std::memcpy(x, rec + f.off, std::min<size_t>(f.width, bytes > f.off ? bytes - f.off : 0));
            if (f.width == 16) std::snprintf(b, sizeof b, "%s+%u=(%.6g,%.6g,%.6g,%.6g)", text.empty() ? "" : " ", f.off, static_cast<double>(x[0]), static_cast<double>(x[1]), static_cast<double>(x[2]), static_cast<double>(x[3]));
            else std::snprintf(b, sizeof b, "%s+%u=%.8g", text.empty() ? "" : " ", f.off, static_cast<double>(x[0]));
            text += b;
        }
        for (const auto& a : t.accesses)
            if (a.known && a.tags == 0) {
                float x;
                std::memcpy(&x, &a.value[0], 4);
                std::snprintf(b, sizeof b, " all:ssbo%u+%llu=%.8g", a.ssbo, static_cast<unsigned long long>(a.byte), static_cast<double>(x));
                text += b;
            }
        float place[3];
        std::string how;
        if (rt_emit_records::place_of(m, env, rec, bytes, place, &how))
            text += " place=" + std::to_string(place[0]) + "," + std::to_string(place[1]) + "," + std::to_string(place[2]) + " (" + how + ")";
        uint32_t words[rt_emit::kRecordBytesMax / 4];
        std::memcpy(words, rec, bytes);
        logf("%s", rt_emit::format_record(frame, p.key, instance, index, words, bytes / 4, text).c_str());
    }
}

/// The draws under the picture points RX_VK_RT_EMIT_PROBE names (S.mu held): for each scene draw that is an indexed triangle list with a position, its triangles projected with the
/// frame's view-projection; a point that lies in one is told with the draw's program, its verdict, the triangle's island of the draw, and the depth there (the smallest is the
/// nearest: what a picture shows, unless the draw is blended over it). At most 8 hits a point and read frame
void probe_note(State& S, const NvnState& s, const Program& p, const DrawArgs& d, const Program_& pg, int verdict, uint64_t frame) {
    static const std::vector<rt_emit::Probe> points = rt_emit::probes_from(getenv("RX_VK_RT_EMIT_PROBE"));
    if (points.empty()) return;
    const View& v = view();
    if (!v.valid || !v.width || !v.height) return;
    if (S.probe_frame != frame) S.probe_frame = frame, std::fill(std::begin(S.probe_hits), std::end(S.probe_hits), 0u);
    const Bounds b = bounds_of(s, d, true);
    if (!b.ok) return;
    float c[3], clip[4];
    place(b, b.centre, c);
    const float r = b.radius * scale_of(b);
    for (int i = 0; i < 4; i++) clip[i] = v.view_proj[4 * i] * c[0] + v.view_proj[4 * i + 1] * c[1] + v.view_proj[4 * i + 2] * c[2] + v.view_proj[4 * i + 3];
    std::vector<size_t> near_points;
    for (size_t k = 0; k < points.size(); k++) {
        if (S.probe_hits[k] >= 8) continue;
        if (clip[3] > 1e-3f) {   // (the sphere's pixel radius at its depth, with room; a draw round the camera is not turned away)
            const float px = (clip[0] / clip[3] * 0.5f + 0.5f) * static_cast<float>(v.width), py = (0.5f - clip[1] / clip[3] * 0.5f) * static_cast<float>(v.height);
            const float rr = r / clip[3] * std::max(std::fabs(v.proj[0]) * static_cast<float>(v.width), std::fabs(v.proj[5]) * static_cast<float>(v.height)) * 0.5f * 1.5f + 3.0f;
            if (std::fabs(px - points[k].px(v.width)) > rr || std::fabs(py - points[k].py(v.height)) > rr) continue;
        }
        near_points.push_back(k);
    }
    if (near_points.empty()) return;
    std::vector<float> world;
    if (!triangles_of(s, d, true, rt_emitters::kDrawTrisMax, world)) {   // (the draw's bounds are at the point but its triangles are not read: told, so that the silence is not taken for "no draw there")
        for (const size_t k : near_points)
            logf("vk: rt emit: probe frame=%llu point=%.0f,%.0f prog=%016llx verdict=%s%s%s draw near the point, triangles not read (%u triangles, %s, instances %d)", static_cast<unsigned long long>(frame),
                 static_cast<double>(points[k].px(v.width)), static_cast<double>(points[k].py(v.height)), static_cast<unsigned long long>(p.key), kVerdicts[verdict], pg.read ? " fam=" : "",
                 pg.read ? pg.e.family.c_str() : "", static_cast<unsigned>(d.count / 3), d.indexed ? "indexed" : "not indexed", d.instances);
        return;
    }
    std::vector<uint32_t> island_of;
    const uint32_t islands = rt_emitters::split_islands(world, island_of);
    for (const size_t k : near_points) {
        for (size_t t = 0; t * 9 + 9 <= world.size() && S.probe_hits[k] < 8; t++) {
            float cl[3][4];
            for (int q = 0; q < 3; q++)
                for (int i = 0; i < 4; i++) {
                    const float* w = &world[t * 9 + static_cast<size_t>(q) * 3];
                    cl[q][i] = v.view_proj[4 * i] * w[0] + v.view_proj[4 * i + 1] * w[1] + v.view_proj[4 * i + 2] * w[2] + v.view_proj[4 * i + 3];
                }
            float z = 0;
            if (!rt_emit::probe_hits(cl[0], cl[1], cl[2], points[k].px(v.width), points[k].py(v.height), v.width, v.height, &z)) continue;
            S.probe_hits[k]++;
            logf("vk: rt emit: probe frame=%llu point=%.0f,%.0f prog=%016llx verdict=%s%s%s tris=%u tri=%zu island=%u/%u z=%.5f inst=%d blend=%d src=%d dst=%d dw=%d%s",
                 static_cast<unsigned long long>(frame), static_cast<double>(points[k].px(v.width)), static_cast<double>(points[k].py(v.height)), static_cast<unsigned long long>(p.key), kVerdicts[verdict], pg.read ? " fam=" : "",
                 pg.read ? pg.e.family.c_str() : "", static_cast<unsigned>(d.count / 3), t, island_of[t], islands, static_cast<double>(z), d.instances, (s.color.blend_en & 1) ? 1 : 0,
                 static_cast<int>(s.blend[0].src_rgb), static_cast<int>(s.blend[0].dst_rgb), s.ds.dw ? 1 : 0, pg.read && pg.e.verdict == re::Verdict::kRefused ? " (refused)" : "");
        }
    }
}

/// A draw of a program the analysis refused, judged dark or did not read, told when it is within kNearMetres of the camera (S.mu held)
void near_note(State& S, const NvnState& s, const Program& p, const DrawArgs& d, const Stage& fs, const Program_& pg, int verdict, bool particle, uint64_t frame) {
    S.nearby.begin(frame);
    const View& v = view();
    const Bounds b = bounds_of(s, d, true);
    rt_emit::NearLine l;
    l.frame = frame, l.prog = p.key, l.verdict = kVerdicts[verdict];
    uint64_t key = rt_emit::mix_key(p.key, d.instances > 1 ? 1 : 0, static_cast<uint64_t>(d.count));
    if (b.ok) {
        place(b, b.centre, l.pos);
        l.has_pos = true, l.radius = b.radius * scale_of(b);
        static const float metres = rt_emit::near_from(getenv("RX_VK_RT_EMIT_NEAR"));
        if (!rt_emit::is_near(l.pos, v.valid ? v.eye : nullptr, metres)) return void(S.report.far_dark++);   // (counted: a far draw the analysis cannot use leaves no line)
        if (v.valid) l.dist = std::sqrt((l.pos[0] - v.eye[0]) * (l.pos[0] - v.eye[0]) + (l.pos[1] - v.eye[1]) * (l.pos[1] - v.eye[1]) + (l.pos[2] - v.eye[2]) * (l.pos[2] - v.eye[2]));
        key = rt_emit::mix_key(key, b.key, static_cast<uint64_t>(std::llround(l.pos[0] * 8.0f)) ^ static_cast<uint64_t>(std::llround(l.pos[1] * 8.0f)) << 16 ^
                                                 static_cast<uint64_t>(std::llround(l.pos[2] * 8.0f)) << 32);
    }
    if (!S.nearby.take(p.key, key, b.ok)) return;
    char text[160];
    if (!pg.read) l.why = "the program's code was not found in the cache file (not read)";
    else if (pg.e.verdict == re::Verdict::kRefused) {
        std::snprintf(text, sizeof text, "%s", re::rr::reason_text(pg.e.why));
        l.why = text, l.detail = pg.e.fail.detail;
    } else {
        std::snprintf(text, sizeof text, "%s (lit %d, loops %u, accumulators %u, zero ids %u, outputs %u)", pg.e.verdict == re::Verdict::kNone ? "no emission: the colour is 0 with every light off" : "a constant of the program's own",
                      pg.e.lit ? 1 : 0, pg.e.loops, pg.e.accumulators, pg.e.zero_ids, pg.e.outputs);
        l.why = text;
    }
    l.tris = static_cast<uint32_t>(d.count > 0 ? d.count / 3 : 0), l.instances = static_cast<uint32_t>(d.instances);
    l.blend = (s.color.blend_en & 1) != 0 ? 1 : 0, l.src = static_cast<int>(s.blend[0].src_rgb), l.dst = static_cast<int>(s.blend[0].dst_rgb), l.eq = static_cast<int>(s.blend[0].eq_rgb);
    l.depth_write = s.ds.dw ? 1 : 0;
    l.textures = textures_text(s, fs);
    std::snprintf(text, sizeof text, "c5=%u cmask=%x", fs.info.constant_buffer_used_sizes[5], fs.info.constant_buffer_mask);
    l.storage = text;
    l.particle = particle;
    for (const Stage& st : p.stages)
        if (st.nvn_stage == 0 && !st.info.storage_buffers_descriptors.empty()) l.storage += " vs=" + storage_text(storage_of(s, st));
    logf("%s", rt_emit::format_near(l).c_str());
}

void roll(State& S, uint64_t frame) {
    if (S.report.open && S.report.frame != frame) {
        logf("%s", rt_emit::format_summary(S.report, kVerdicts).c_str());
        S.report.open = false;
        S.open_frame = 0;
    }
}

}  // namespace

/// A key for a draw's mesh (its index range and position stream), 0 for a draw that is not an indexed triangle list with a position of RGB32F or RGBA16F. The first, middle and last
/// index and the vertices they name are read into it (6 small reads), so that a buffer another mesh is written into gives another key: what a key stands for need not be read again
/// every frame (the bounds and the islands of a static draw, the glow's falloff)
static uint64_t mesh_key(const NvnState& s, const DrawArgs& d) {
    if (d.mesh || !d.indexed || d.count < 3 || (d.itype != 1 && d.itype != 2) || s.nvattr < 1 || !d.ibuf) return 0;
    const nvn_va_st a = *reinterpret_cast<const nvn_va_st*>(&s.vattr[0]);
    const bool half = a.fmt == NVN_FORMAT_RGBA16F;
    if (a.fmt != NVN_FORMAT_RGB32F && !half) return 0;
    const uint32_t stream = a.stream & 15, stride = s.vstream[stream].stride, unit = half ? 2 : 4;
    const uint64_t vbuf = s.vbuf[stream].address;
    if (!vbuf || !stride || a.offset + 3 * unit > stride) return 0;
    const uint32_t isz = 1u << d.itype, count = static_cast<uint32_t>(d.count);
    uint64_t k = rt_emit::mix_key(d.ibuf, static_cast<uint64_t>(count) << 32 | static_cast<uint32_t>(d.base_vertex), vbuf);
    k = rt_emit::mix_key(k, a.offset | static_cast<uint64_t>(stride) << 32, static_cast<uint64_t>(a.fmt) | static_cast<uint64_t>(d.itype) << 16);
    for (const uint32_t i : {0u, count / 2, count - 1}) {
        uint32_t index = 0;
        uint8_t v[12]{};
        if (!memory_read_as_submitted(d.ibuf + static_cast<uint64_t>(i) * isz, &index, isz)) return 0;
        if (isz == 2) index &= 0xffffu;
        if (!memory_read_as_submitted(vbuf + static_cast<uint64_t>(static_cast<int64_t>(index) + d.base_vertex) * stride + a.offset, v, 3 * unit)) return 0;
        uint64_t lo = 0, hi = 0;
        std::memcpy(&lo, v, 8), std::memcpy(&hi, v + 8, 4);
        k = rt_emit::mix_key(k, lo, hi ^ index);
    }
    return k ? k : 1;
}

/// A mesh's bounds in its own space (centre and radius of the sphere round the box of its vertices), by mesh_key: read once
struct MeshBounds {
    float centre[3], radius;
};
static std::mutex mesh_bounds_mu;
static std::unordered_map<uint64_t, MeshBounds>& mesh_bounds() {
    static auto& m = *new std::unordered_map<uint64_t, MeshBounds>;
    return m;
}

/// The draw's bounds: the object block's matrix (3 x 4, row by row, and at 0x40 the origin the lit programs' vertex stages add after it; `add_origin`
/// says whether it is added: the lit programs do, the bulbs' own does not) applied to the
/// sphere around the position stream's vertices that the index range names (up to kSamples of them, evenly). false: not an indexed draw of
/// triangles with a position attribute in RGB32F or RGBA16F, or the block is not there
Bounds bounds_of(const NvnState& s, const DrawArgs& d, bool add_origin) {
    Bounds b;
    if (d.mesh || !d.indexed || d.count < 3 || (d.itype != 1 && d.itype != 2) || s.nvattr < 1 || !d.ibuf) return b;
    const nvn_va_st a = *reinterpret_cast<const nvn_va_st*>(&s.vattr[0]);
    const bool half = a.fmt == NVN_FORMAT_RGBA16F;
    if (a.fmt != NVN_FORMAT_RGB32F && !half) return b;
    const uint32_t stream = a.stream & 15, stride = s.vstream[stream].stride, unit = half ? 2 : 4;
    const uint64_t vbuf = s.vbuf[stream].address;
    if (!vbuf || !stride || a.offset + 3 * unit > stride) return b;
    const uint32_t isz = 1u << d.itype, count = static_cast<uint32_t>(d.count);
    const uint32_t step = std::max<uint32_t>(1, count / kSamples);
    float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
    std::vector<std::array<float, 3>> pts;
    const uint64_t mk = mesh_key(s, d);
    bool cached = false;
    if (mk) {
        std::lock_guard lk(mesh_bounds_mu);
        const auto hit = mesh_bounds().find(mk);
        if (hit != mesh_bounds().end()) std::memcpy(b.centre, hit->second.centre, sizeof b.centre), b.radius = hit->second.radius, cached = true;
    }
    for (uint32_t i = 0; !cached && i < count; i += step) {
        uint32_t index = 0;
        if (!memory_read_as_submitted(d.ibuf + static_cast<uint64_t>(i) * isz, &index, isz)) return b;
        if (isz == 2) index &= 0xffffu;
        uint8_t v[12];
        if (!memory_read_as_submitted(vbuf + static_cast<uint64_t>(static_cast<int64_t>(index) + d.base_vertex) * stride + a.offset, v, 3 * unit)) return b;
        std::array<float, 3> p;
        for (int k = 0; k < 3; k++) {
            if (half) {
                uint16_t h;
                std::memcpy(&h, v + 2 * k, 2);
                p[static_cast<size_t>(k)] = half_to_float(h);
            } else {
                std::memcpy(&p[static_cast<size_t>(k)], v + 4 * k, 4);
            }
            if (!std::isfinite(p[static_cast<size_t>(k)])) return b;
            lo[k] = std::min(lo[k], p[static_cast<size_t>(k)]), hi[k] = std::max(hi[k], p[static_cast<size_t>(k)]);
        }
        pts.push_back(p);
    }
    if (!cached) {
        for (int k = 0; k < 3; k++) b.centre[k] = 0.5f * (lo[k] + hi[k]);
        for (const auto& p : pts)
            b.radius = std::max(b.radius, std::sqrt((p[0] - b.centre[0]) * (p[0] - b.centre[0]) + (p[1] - b.centre[1]) * (p[1] - b.centre[1]) + (p[2] - b.centre[2]) * (p[2] - b.centre[2])));
        if (mk) {
            std::lock_guard lk(mesh_bounds_mu);
            if (mesh_bounds().size() >= 8192) mesh_bounds().clear();
            MeshBounds mb{{b.centre[0], b.centre[1], b.centre[2]}, b.radius};
            mesh_bounds()[mk] = mb;
        }
    }
    const nvn_p_bind_buf& object = s.ubo[0][1];
    float block[19];
    if (!object.addr || object.size < sizeof block || !ub_read(object.addr, block, sizeof block)) return b;
    for (const float f : block)
        if (!std::isfinite(f)) return b;
    std::memcpy(b.m, block, sizeof b.m);
    std::memcpy(b.origin, block + 16, sizeof b.origin);
    if (add_origin) b.m[3] += block[16], b.m[7] += block[17], b.m[11] += block[18];
    b.key = rt_emit::mix_key(vbuf, count, static_cast<uint32_t>(d.base_vertex));
    b.ok = true;
    return b;
}

bool particle_places(const NvnState& s, const Program& p, const DrawArgs& d, uint32_t max, ParticleRead& out) {
    out = {};
    const Stage* vs = vertex_stage(p);
    if (!vs || d.instances < 1) return false;
    State& S = st();
    std::lock_guard lk(S.mu);
    const rt_emit_records::Vertex* v = vertex_of(S, p);
    if (!v || !v->map().ok) return false;
    const rt_emit_records::Map& m = v->map();
    out.layout = true;
    const rt_emit_records::Env env = stage_env(s, *vs);
    const uint32_t instances = static_cast<uint32_t>(d.instances), base = static_cast<uint32_t>(d.base_instance), count = std::min(instances, max);
    const auto& rd = vs->info.storage_buffers_descriptors[m.record_ssbo];
    const uint64_t addr = stage_cbuf_word(s, *vs, rd.cbuf_index, rd.cbuf_offset) | static_cast<uint64_t>(stage_cbuf_word(s, *vs, rd.cbuf_index, rd.cbuf_offset + 4)) << 32;
    const uint64_t size = stage_cbuf_word(s, *vs, rd.cbuf_index, rd.cbuf_offset + 8);
    for (uint32_t k = 0; k < count; k++) {
        const uint32_t instance = rt_emit::record_instance(k, count, instances);
        uint32_t index = 0;
        if (!env.storage(m.table_ssbo, m.table_off + static_cast<uint64_t>(base + instance) * m.table_stride, 4, 0, &index)) continue;
        out.read++;
        uint8_t rec[rt_emit::kRecordBytesMax];
        const uint32_t bytes = std::min(m.record_stride, rt_emit::kRecordBytesMax);
        const uint64_t at = static_cast<uint64_t>(index) * m.record_stride;
        if ((size && at + bytes > size) || !memory_read_as_submitted(addr + at, rec, bytes)) continue;
        ParticleState ps;
        ps.instance = instance, ps.index = index;
        if (!rt_emit_records::place_of(m, env, rec, bytes, ps.place, nullptr, ps.origin)) continue;
        bool finite = true;
        for (int k = 0; k < 3; k++) finite = finite && std::isfinite(ps.place[k]) && std::fabs(ps.place[k]) < 1.0e5f && std::isfinite(ps.origin[k]) && std::fabs(ps.origin[k]) < 1.0e5f;
        if (!finite) continue;
        for (const uint32_t off : {192u, 208u}) {
            if (off + 12 > bytes) continue;
            float f[3];
            std::memcpy(f, rec + off, sizeof f);
            const float top = std::max({f[0], f[1], f[2]});
            if (std::min({f[0], f[1], f[2]}) >= 0.001f && top <= 8.0f) {
                ps.scale = top;
                break;
            }
        }
        out.live.push_back(ps);
    }
    return !out.live.empty();
}

namespace {
/// One vertex attribute of the draw (location `loc`) for the vertex `index` of instance `instance`, four words (floats; missing components 0, 0, 0, 1): the formats the flame streams use. false: another format
bool fetch_attribute(const NvnState& s, int32_t base_vertex, uint32_t index, uint32_t instance, uint32_t loc, uint32_t out[4]) {
    if (static_cast<int>(loc) >= s.nvattr) return false;
    const nvn_va_st a = *reinterpret_cast<const nvn_va_st*>(&s.vattr[loc]);
    const uint32_t stream = a.stream & 15, stride = s.vstream[stream].stride, divisor = s.vstream[stream].divisor;
    const uint64_t vbuf = s.vbuf[stream].address;
    if (!vbuf || !stride) return false;
    const uint64_t element = divisor ? instance / divisor : static_cast<uint64_t>(static_cast<int64_t>(index) + base_vertex);
    uint32_t comps = 0, unit = 4;
    bool half = false, unorm = false;
    switch (a.fmt) {
    case NVN_FORMAT_R32F: comps = 1; break;
    case NVN_FORMAT_RG32F: comps = 2; break;
    case NVN_FORMAT_RGB32F: comps = 3; break;
    case NVN_FORMAT_RGBA32F: comps = 4; break;
    case NVN_FORMAT_R16F: comps = 1, unit = 2, half = true; break;
    case NVN_FORMAT_RG16F: comps = 2, unit = 2, half = true; break;
    case NVN_FORMAT_RGBA16F: comps = 4, unit = 2, half = true; break;
    case NVN_FORMAT_RGBA8: comps = 4, unit = 1, unorm = true; break;
    default: return false;
    }
    uint8_t raw[16]{};
    if (!memory_read_as_submitted(vbuf + element * stride + a.offset, raw, comps * unit)) return false;
    const float def[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    for (uint32_t c = 0; c < 4; c++) {
        float fv = def[c];
        if (c < comps) {
            if (half) {
                uint16_t h;
                std::memcpy(&h, raw + 2 * c, 2);
                fv = half_to_float(h);
            } else if (unorm) {
                fv = static_cast<float>(raw[c]) / 255.0f;
            } else {
                std::memcpy(&fv, raw + 4 * c, 4);
            }
        }
        std::memcpy(&out[c], &fv, 4);
    }
    return true;
}
/// The vertex `v` of an instance of the draw: its index (a strip's or an index buffer's), false when the index buffer is not readable
bool vertex_index_of(const DrawArgs& d, uint32_t v, uint32_t* index) {
    *index = static_cast<uint32_t>(d.first) + v;
    if (!d.indexed) return true;
    const uint32_t isz = 1u << d.itype;
    uint32_t raw = 0;
    if (!d.ibuf || !memory_read_as_submitted(d.ibuf + static_cast<uint64_t>(d.first + static_cast<int>(v)) * isz, &raw, isz)) return false;
    *index = isz == 2 ? raw & 0xffffu : raw;
    return true;
}
/// The words of a location's output as floats (n of them), false when the stage did not write the location
bool output_floats(const rt_spv_vm::Out& o, uint32_t loc, float* dst, uint32_t n) {
    const auto at = o.location.find(loc);
    if (at == o.location.end()) return false;
    for (uint32_t c = 0; c < n; c++) std::memcpy(&dst[c], &at->second[c], 4);
    return true;
}
}  // namespace

bool flip_sprites(const NvnState& s, const Program& p, const DrawArgs& d, uint32_t max, FlipRead& out) {
    out = {};
    const Stage* vs = vertex_stage(p);
    if (!vs || d.mesh || d.instances < 1 || d.count < 3) return out.why = "no vertex stage, a mesh draw or nothing drawn", false;
    State& S = st();
    std::lock_guard lk(S.mu);
    auto it = S.vms.find(p.key);
    if (it == S.vms.end()) {
        if (S.vms.size() >= 64) return out.why = "the interpreter's programs are full", false;
        std::vector<uint32_t> code;
        if (!read_code(*vs, code)) return out.why = "the vertex stage's code could not be read yet", false;   // (tried again at the next draw: not given up for good)
        it = S.vms.emplace(p.key, std::make_unique<rt_spv_vm::Vm>(std::move(code))).first;
    }
    const rt_spv_vm::Vm* vm = it->second.get();
    if (!vm || !vm->ok()) return out.why = "the vertex stage could not be read", false;
    const rt_emit_records::Env renv = stage_env(s, *vs);
    const uint32_t instances = static_cast<uint32_t>(d.instances);
    const uint32_t per_instance = std::min<uint32_t>(static_cast<uint32_t>(d.count), 4u);   // (a quad: four vertices of a strip or the first four of its indices)
    const uint32_t take = std::min(instances, max);
    out.ran = true, out.vertices = per_instance;
    for (uint32_t k = 0; k < take; k++) {
        FlipSprite sp;
        sp.instance = rt_emit::record_instance(k, take, instances);
        float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
        bool all_zero = true, good = true;
        for (uint32_t v = 0; v < per_instance && good; v++) {
            uint32_t index = 0;
            if (!vertex_index_of(d, v, &index)) return out.why = "the index buffer is not readable", false;
            rt_spv_vm::Env env;
            env.vertex = index, env.base_vertex = static_cast<uint32_t>(d.base_vertex), env.instance = sp.instance, env.base_instance = static_cast<uint32_t>(d.base_instance);
            env.cbuf = renv.cbuf;
            env.storage = [&renv](uint32_t ssbo, uint64_t byte, uint32_t width, uint32_t* o) { return renv.storage(ssbo, byte, width, 0, o); };
            env.attr = [&](uint32_t loc, uint32_t o[4]) { return fetch_attribute(s, d.base_vertex, index, sp.instance, loc, o); };
            rt_spv_vm::Out o;
            if (!vm->run(env, o)) return out.why = "the vertex stage's run stopped: " + o.why, false;
            float w4[4]{}, u4[4]{};
            if (!output_floats(o, 15, w4, 3) || !output_floats(o, 11, u4, 2)) return out.why = "the stage has no world place (location 15) or texture coordinates (location 11)", false;
            for (int c = 0; c < 3; c++) {
                good = good && std::isfinite(w4[c]);
                sp.corner[v][c] = w4[c], lo[c] = std::min(lo[c], w4[c]), hi[c] = std::max(hi[c], w4[c]);
                all_zero = all_zero && w4[c] == 0.0f;
            }
            sp.uv[v][0] = u4[0], sp.uv[v][1] = u4[1];
            if (v == 0) {   // (the sprite's own varyings: the same at every corner)
                float l4[4]{}, o9[4]{};
                output_floats(o, 1, l4, 1), output_floats(o, 9, o9, 1), output_floats(o, 4, sp.in4, 4), output_floats(o, 5, sp.in5, 4), output_floats(o, 12, sp.in12, 4);
                sp.layer = l4[0], sp.opacity = o9[0];
            }
        }
        sp.corners = per_instance;
        if (!good || all_zero) continue;   // (a particle the stage culled leaves its place at 0: not alive)
        sp.size = std::sqrt((hi[0] - lo[0]) * (hi[0] - lo[0]) + (hi[1] - lo[1]) * (hi[1] - lo[1]) + (hi[2] - lo[2]) * (hi[2] - lo[2]));
        out.sprites.push_back(sp);
    }
    return true;
}

bool flame_mesh(const NvnState& s, const Program& p, const DrawArgs& d, uint32_t instance, uint32_t max_vertices, MeshRead& out) {
    out = {};
    const Stage* vs = vertex_stage(p);
    if (!vs || d.mesh || d.instances < 1 || d.count < 3) return out.why = "no vertex stage, a mesh draw or nothing drawn", false;
    if (d.prim != NVN_DRAW_PRIMITIVE_TRIANGLES && d.prim != NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP) return out.why = "the primitive is not a list or a strip of triangles", false;
    out.strip = d.prim == NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP;
    State& S = st();
    std::lock_guard lk(S.mu);
    auto it = S.vms.find(p.key);
    if (it == S.vms.end()) {
        if (S.vms.size() >= 64) return out.why = "the interpreter's programs are full", false;
        std::vector<uint32_t> code;
        if (!read_code(*vs, code)) return out.why = "the vertex stage's code could not be read yet", false;
        it = S.vms.emplace(p.key, std::make_unique<rt_spv_vm::Vm>(std::move(code))).first;
    }
    const rt_spv_vm::Vm* vm = it->second.get();
    if (!vm || !vm->ok()) return out.why = "the vertex stage could not be read", false;
    const rt_emit_records::Env renv = stage_env(s, *vs);
    const uint32_t count = std::min<uint32_t>(static_cast<uint32_t>(d.count), max_vertices);
    out.ran = true;
    for (uint32_t v = 0; v < count; v++) {
        uint32_t index = 0;
        if (!vertex_index_of(d, v, &index)) return out.why = "the index buffer is not readable", false;
        rt_spv_vm::Env env;
        env.vertex = index, env.base_vertex = static_cast<uint32_t>(d.base_vertex), env.instance = instance, env.base_instance = static_cast<uint32_t>(d.base_instance);
        env.cbuf = renv.cbuf;
        env.storage = [&renv](uint32_t ssbo, uint64_t byte, uint32_t width, uint32_t* o) { return renv.storage(ssbo, byte, width, 0, o); };
        env.attr = [&](uint32_t loc, uint32_t o[4]) { return fetch_attribute(s, d.base_vertex, index, instance, loc, o); };
        rt_spv_vm::Out o;
        if (!vm->run(env, o)) return out.why = "the vertex stage's run stopped: " + o.why, false;
        float w4[4]{};
        const uint32_t loc = out.location ? out.location : (o.location.count(15) ? 15u : 12u);
        if (!output_floats(o, loc, w4, 3)) return out.why = "the stage has no world place (location 15 or 12)", false;
        out.location = loc;
        for (int c = 0; c < 3; c++) out.places.push_back(w4[c]);
        out.vertices++;
    }
    return true;
}

bool reads_storage(const Program& p) {
    const Stage* fs = fragment_of(p);
    const Stage* vs = vertex_stage(p);
    return (fs && !fs->info.storage_buffers_descriptors.empty()) || (vs && !vs->info.storage_buffers_descriptors.empty());
}

bool particle_look(const NvnState& s, const Program& p, const DrawArgs& d, uint32_t max_records, ParticleLook& out) {
    out = {};
    const Stage* vs = vertex_stage(p);
    const Stage* fs = fragment_of(p);
    const auto sizes = [&s](const Stage* st, uint32_t* n, uint64_t* bytes) {
        if (!st) return;
        *n = static_cast<uint32_t>(st->info.storage_buffers_descriptors.size());
        for (uint32_t i = 0; i < *n && i < 4; i++) {
            const auto& b = st->info.storage_buffers_descriptors[i];
            bytes[i] = stage_cbuf_word(s, *st, b.cbuf_index, b.cbuf_offset + 8);
        }
    };
    sizes(vs, &out.vs_blocks, out.vs_bytes), sizes(fs, &out.fs_blocks, out.fs_bytes);
    State& S = st();
    std::lock_guard lk(S.mu);
    const rt_emit_records::Vertex* v = vs ? vertex_of(S, p) : nullptr;
    if (!v) return out.map = vs ? "the vertex stage reads fewer than two storage blocks, or the list of programs is full" : "no vertex stage", true;
    const rt_emit_records::Map& m = v->map();
    out.map_ok = m.ok, out.particle = m.particle(), out.record_stride = m.record_stride, out.table_stride = m.table_stride;
    out.map = m.ok ? rt_emit_records::describe(m) : std::string("not found: ") + m.why;
    if (!m.ok || d.instances < 1) return true;
    const uint32_t instances = static_cast<uint32_t>(d.instances), base = static_cast<uint32_t>(d.base_instance);
    const rt_emit_records::Env env = stage_env(s, *vs);
    const uint32_t count = std::min(instances, max_records);
    for (uint32_t k = 0; k < count; k++) {
        const uint32_t instance = rt_emit::record_instance(k, count, instances);
        rt_emit_records::Trace t;
        const rt_emit_records::Access* table = nullptr;
        if (v->run(env, instance, base, t))
            for (const auto& a : t.accesses)
                if (a.tags == rt_emit_records::kInstance && a.known && !table) table = &a;
        char head[96];
        std::snprintf(head, sizeof head, "instance %u", instance);
        if (!table) {
            out.records.push_back(std::string(head) + ": the instance table could not be read");
            continue;
        }
        const uint32_t index = table->value[0];
        uint8_t rec[rt_emit::kRecordBytesMax];
        const uint32_t bytes = std::min(m.record_stride, rt_emit::kRecordBytesMax);
        const auto& rd = vs->info.storage_buffers_descriptors[m.record_ssbo];
        const uint64_t addr = stage_cbuf_word(s, *vs, rd.cbuf_index, rd.cbuf_offset) | static_cast<uint64_t>(stage_cbuf_word(s, *vs, rd.cbuf_index, rd.cbuf_offset + 4)) << 32;
        const uint64_t size = stage_cbuf_word(s, *vs, rd.cbuf_index, rd.cbuf_offset + 8), at = static_cast<uint64_t>(index) * m.record_stride;
        std::snprintf(head, sizeof head, "instance %u index %u", instance, index);
        if ((size && at + bytes > size) || !memory_read_as_submitted(addr + at, rec, bytes)) {
            out.records.push_back(std::string(head) + ": outside the record block");
            continue;
        }
        std::string text = head;
        char b[160];
        for (const auto& f : m.fields) {
            float x[4]{};
            std::memcpy(x, rec + f.off, std::min<size_t>(f.width, bytes > f.off ? bytes - f.off : 0));
            if (f.width == 16) std::snprintf(b, sizeof b, " +%u=(%.6g,%.6g,%.6g,%.6g)", f.off, static_cast<double>(x[0]), static_cast<double>(x[1]), static_cast<double>(x[2]), static_cast<double>(x[3]));
            else std::snprintf(b, sizeof b, " +%u=%.8g", f.off, static_cast<double>(x[0]));
            text += b;
        }
        for (const auto& a : t.accesses)
            if (a.known && a.tags == 0) {
                float x;
                std::memcpy(&x, &a.value[0], 4);
                std::snprintf(b, sizeof b, " all:ssbo%u+%llu=%.8g", a.ssbo, static_cast<unsigned long long>(a.byte), static_cast<double>(x));
                text += b;
            }
        float place[3];
        std::string how;
        if (rt_emit_records::place_of(m, env, rec, bytes, place, &how)) {
            std::snprintf(b, sizeof b, " place=%.3f,%.3f,%.3f (%s)", static_cast<double>(place[0]), static_cast<double>(place[1]), static_cast<double>(place[2]), how.c_str());
            text += b;
        }
        text += " words=";
        for (uint32_t w = 0; w + 4 <= bytes; w += 4) {
            uint32_t u;
            std::memcpy(&u, rec + w, 4);
            std::snprintf(b, sizeof b, "%s%x", w ? "," : "", u);
            text += b;
        }
        out.records.push_back(text);
    }
    return true;
}

bool unlit_of(const NvnState& s, const Program& p, Unlit& out) {
    const Stage* fs = fragment_of(p);
    // (a cheap test first: the programs of the lanterns' bulbs read no texture and no storage block, and none of the lit programs' blocks)
    if (!fs || !fs->info.texture_descriptors.empty() || !fs->info.storage_buffers_descriptors.empty() || fs->info.constant_buffer_used_sizes[5] ||
        fs->info.constant_buffer_used_sizes[6])
        return false;
    State& S = st();
    std::lock_guard lk(S.mu);
    auto it = S.programs.find(p.key);
    if (it == S.programs.end()) {
        if (S.programs.size() >= kProgramsMax) return false;
        auto pg = std::make_unique<Program_>();
        ensure_read(*pg, *fs);
        it = S.programs.emplace(p.key, std::move(pg)).first;
    }
    ensure_read(*it->second, *fs);   // (a program whose code could not be read before is read when it can be)
    const Program_& pg = *it->second;
    if (!pg.read || pg.e.verdict != re::Verdict::kUnlit || pg.e.dep != re::Dep::kSolid) return false;
    const re::Folded f = fold_for(s, *fs, pg.e);
    out = {};
    for (int c = 0; c < 3; c++) out.rgb[c] = f.v[c];
    out.alpha = f.alpha, out.exact = f.exact, out.alpha_exact = f.alpha_exact;
    out.src = static_cast<int>(s.blend[0].src_rgb), out.dst = static_cast<int>(s.blend[0].dst_rgb);
    out.blended = (s.color.blend_en & 1) != 0;
    out.shape = pg.e.shape;
    return true;
}

SpriteAnswer sprite_of(const NvnState& s, const Program& p, Unlit& out, bool allow_storage) {
    const Stage* fs = fragment_of(p);
    if (!fs || fs->info.texture_descriptors.empty()) return SpriteAnswer::kNo;   // (no texture: a bulb's program, unlit_of's)
    if (!allow_storage && !fs->info.storage_buffers_descriptors.empty()) return SpriteAnswer::kStorage;   // (a particle system's records)
    State& S = st();
    std::lock_guard lk(S.mu);
    auto it = S.programs.find(p.key);
    if (it == S.programs.end()) {
        const uint64_t frame = texture_frame_no();
        if (S.read_frame != frame) S.read_frame = frame, S.read_now = 0;
        if (S.read_now >= kReadsAFrame || S.programs.size() >= kProgramsMax) return SpriteAnswer::kPending;
        S.read_now++;
        auto pg = std::make_unique<Program_>();
        ensure_read(*pg, *fs);
        it = S.programs.emplace(p.key, std::move(pg)).first;
    }
    ensure_read(*it->second, *fs);   // (a program whose code could not be read before is read when it can be)
    const Program_& pg = *it->second;
    out = {};
    out.frag_hash = pg.hash;   // (told whatever the answer: the family's programs are known by it)
    if (!pg.read || pg.e.verdict != re::Verdict::kUnlit) return SpriteAnswer::kLit;
    const re::Folded f = fold_for(s, *fs, pg.e);   // (a colour that depends on the screen (a soft particle's fade of the depth) is folded with that factor taken as it is: an upper bound, told as kScreen)
    out = {};
    out.frag_hash = pg.hash;
    for (int c = 0; c < 3; c++) out.rgb[c] = f.v[c];
    out.alpha = f.alpha, out.exact = false, out.alpha_exact = false;
    out.src = static_cast<int>(s.blend[0].src_rgb), out.dst = static_cast<int>(s.blend[0].dst_rgb);
    out.blended = (s.color.blend_en & 1) != 0;
    out.shape = pg.e.shape;
    return pg.e.dep != re::Dep::kSolid ? SpriteAnswer::kScreen : SpriteAnswer::kYes;
}

LitAnswer lit_of(const NvnState& s, const Program& p, Lit& out, unsigned accept) {
    const Stage* fs = fragment_of(p);
    if (!fs) return LitAnswer::kNo;
    // (a glow gated by a material word has the material block; only a program with no gate, the experiment's, may lack it)
    if (!fs->info.constant_buffer_used_sizes[5] && !(accept & kGlowResidue)) return LitAnswer::kNo;
    State& S = st();
    std::lock_guard lk(S.mu);
    auto it = S.programs.find(p.key);
    if (it == S.programs.end()) {
        const uint64_t frame = texture_frame_no();
        if (S.read_frame != frame) S.read_frame = frame, S.read_now = 0;
        if (S.read_now >= kReadsAFrame || S.programs.size() >= kProgramsMax) return LitAnswer::kPending;
        S.read_now++;
        auto pg = std::make_unique<Program_>();
        ensure_read(*pg, *fs);
        it = S.programs.emplace(p.key, std::move(pg)).first;
    }
    ensure_read(*it->second, *fs);   // (a program whose code could not be read before is read when it can be)
    const Program_& pg = *it->second;
    if (!pg.read || pg.e.verdict != re::Verdict::kEmits) return LitAnswer::kNo;
    // (a program that flips its normal by the front-facing flag reads that flag: the analysis calls it `screen`, but the flag only turns the normal the rim takes the absolute value of, so for
    // a pane it is the view's. Any other screen leaf (the fragment position, a derivative, a screen-space texture) still is one. A lantern's glow (a point of its own) is the family's)
    const rt_emit_spirv::Leaves& lv = pg.e.leaves;
    bool screen_tex = false;
    for (const auto& t : lv.tex) screen_tex = screen_tex || t.screen;
    bool gate_intensity = false, gate_scale = false;
    for (const auto& k : pg.e.kills) gate_intensity = gate_intensity || (k.block == 5 && k.word == 106), gate_scale = gate_scale || (k.block == 6 && k.word == re::kEmissionScaleWord);
    const bool front_only = rt_emit::front_only_screen(pg.e.dep == re::Dep::kScreen, lv.front, lv.frag_coord, lv.derivatives, lv.wave, screen_tex, pg.e.point.found, gate_intensity && gate_scale);
    const bool solid = pg.e.cls == re::Cls::kSolid && pg.e.dep == re::Dep::kSolid, view = pg.e.cls == re::Cls::kPixel && (pg.e.dep == re::Dep::kView || front_only),
               residue = pg.e.cls == re::Cls::kResidue && pg.e.dep == re::Dep::kSolid;
    if (!((solid && (accept & kGlowSolid)) || (view && (accept & kGlowView)) || (residue && (accept & kGlowResidue)))) return LitAnswer::kNo;
    const re::WordReader words = [&](uint32_t block, uint32_t word, uint32_t* bits) {
        if (block >= fs->info.constant_buffer_used_sizes.size() || !(fs->info.constant_buffer_mask & (1u << block)) || (word + 1) * 4 > fs->info.constant_buffer_used_sizes[block]) return false;
        *bits = stage_cbuf_word(s, *fs, block, word * 4);
        return true;
    };
    const re::Folded f = re::fold_bound(pg.e, words);   // (an upper bound: what depends on the pixel is taken as its largest, not as a function of ones)
    out = {};
    for (int c = 0; c < 3; c++) out.rgb[c] = f.v[c];
    out.exact = f.exact, out.shape = pg.e.shape, out.cls = re::cls_text(pg.e.cls), out.dep = front_only ? "view" : re::dep_text(pg.e.dep);
    out.assumed_textures = f.assumed_textures, out.assumed_vertex = f.assumed_vertex;
    return LitAnswer::kYes;
}

/// The draw's vertices in the model's space (no matrix), up to kSamples of the index range, evenly, three floats each; false: not an indexed draw with a position stream
uint64_t geometry_key(const NvnState& s, const DrawArgs& d) {
    uint64_t k = mesh_key(s, d);
    if (!k) return 0;
    const nvn_p_bind_buf& object = s.ubo[0][1];
    float block[19];
    if (!object.addr || object.size < sizeof block || !ub_read(object.addr, block, sizeof block)) return 0;
    k = rt_emit::mix_key(k, s.poly.front ? 1u : 0u);
    for (int i = 0; i < 19; i += 3) {
        uint32_t w[3] = {0, 0, 0};
        std::memcpy(w, block + i, sizeof(float) * static_cast<size_t>(i + 3 <= 19 ? 3 : 1));
        k = rt_emit::mix_key(k, static_cast<uint64_t>(w[0]) << 32 | w[1], w[2]);
    }
    return k ? k : 1;
}

static bool model_points_of(const NvnState& s, const DrawArgs& d, std::vector<float>& out) {
    out.clear();
    if (d.mesh || !d.indexed || d.count < 3 || (d.itype != 1 && d.itype != 2) || s.nvattr < 1 || !d.ibuf) return false;
    const nvn_va_st a = *reinterpret_cast<const nvn_va_st*>(&s.vattr[0]);
    const bool half = a.fmt == NVN_FORMAT_RGBA16F;
    if (a.fmt != NVN_FORMAT_RGB32F && !half) return false;
    const uint32_t stream = a.stream & 15, stride = s.vstream[stream].stride, unit = half ? 2 : 4;
    const uint64_t vbuf = s.vbuf[stream].address;
    if (!vbuf || !stride || a.offset + 3 * unit > stride) return false;
    const uint32_t isz = 1u << d.itype, count = static_cast<uint32_t>(d.count), step = std::max<uint32_t>(1, count / kSamples);
    for (uint32_t i = 0; i < count; i += step) {
        uint32_t index = 0;
        if (!memory_read_as_submitted(d.ibuf + static_cast<uint64_t>(i) * isz, &index, isz)) return out.clear(), false;
        if (isz == 2) index &= 0xffffu;
        uint8_t v[12];
        if (!memory_read_as_submitted(vbuf + static_cast<uint64_t>(static_cast<int64_t>(index) + d.base_vertex) * stride + a.offset, v, 3 * unit)) return out.clear(), false;
        for (int k = 0; k < 3; k++) {
            float f;
            if (half) {
                uint16_t h;
                std::memcpy(&h, v + 2 * k, 2);
                f = half_to_float(h);
            } else {
                std::memcpy(&f, v + 4 * k, 4);
            }
            out.push_back(f);
        }
    }
    return true;
}

bool glow_family_of(const NvnState& s, const Program& p, const DrawArgs& d, Lit& out) {
    const Stage* fs = fragment_of(p);
    if (!fs || fs->info.constant_buffer_used_sizes[5] < 65536) return false;   // (the family's mark: the colour table is indexed at run time)
    const auto w = [&](uint32_t i) {
        const uint32_t u = stage_cbuf_word(s, *fs, 5, i * 4);
        float f;
        std::memcpy(&f, &u, 4);
        return std::isfinite(f) ? f : 0.0f;
    };
    const float kf = w(79), jf = w(78), intensity = w(106), radius = w(72), power = w(75);   // (the raw radius word, as emission_note has it)
    if (!(kf >= 0 && kf < 7 && jf >= 0 && jf < 64 && intensity > 0 && power > 0 && radius > 0.01f)) return false;
    const uint32_t j = static_cast<uint32_t>(jf);
    const float c[3] = {w(4 * j + 32), w(4 * j + 33), w(4 * j + 34)}, point[3] = {w(56), w(57), w(58)};
    if (!(c[0] > 0 || c[1] > 0 || c[2] > 0)) return false;
    if (c[0] == 1 && c[1] == 1 && c[2] == 1) return false;   // (a block whose colour is exactly white has no glow colour: a painted frame's, a wall's: the same rule as emission_note's)
    // (the falloff is the geometry's and the words': read once for a mesh, radius and point)
    uint64_t fk = mesh_key(s, d);
    if (!fk) return false;
    fk = rt_emit::mix_key(fk, static_cast<uint64_t>(std::llround(radius * 1.0e5f)), static_cast<uint64_t>(std::llround(point[0] * 1.0e4f)) * 31 + static_cast<uint64_t>(std::llround(point[1] * 1.0e4f)) * 17 +
                                                                                   static_cast<uint64_t>(std::llround(point[2] * 1.0e4f)));
    static std::mutex falloff_mu;
    static auto& falloffs = *new std::unordered_map<uint64_t, float>;
    float falloff = -2.0f;
    {
        std::lock_guard lk(falloff_mu);
        const auto hit = falloffs.find(fk);
        if (hit != falloffs.end()) falloff = hit->second;
    }
    if (falloff == -2.0f) {
        std::vector<float> pts;
        falloff = model_points_of(s, d, pts) ? rt_emitters::glow_falloff(pts, radius, point) : -1.0f;
        std::lock_guard lk(falloff_mu);
        if (falloffs.size() >= 8192) falloffs.clear();
        falloffs[fk] = falloff;
    }
    if (!(falloff > 0)) return false;
    out = {};
    for (int i = 0; i < 3; i++) out.rgb[i] = rt_emitters::glow_scale(intensity, power, radius, falloff, c[i]);
    out.exact = false, out.cls = "family", out.dep = "c5 glow", out.assumed_textures = 1;
    return true;
}

bool triangles_of(const NvnState& s, const DrawArgs& d, bool add_origin, uint32_t max_tris, std::vector<float>& out) {
    out.clear();
    if (d.mesh || !d.indexed || d.count < 3 || (d.itype != 1 && d.itype != 2) || s.nvattr < 1 || !d.ibuf || static_cast<uint32_t>(d.count) / 3 > max_tris) return false;
    const nvn_va_st a = *reinterpret_cast<const nvn_va_st*>(&s.vattr[0]);
    const bool half = a.fmt == NVN_FORMAT_RGBA16F;
    if (a.fmt != NVN_FORMAT_RGB32F && !half) return false;
    const uint32_t stream = a.stream & 15, stride = s.vstream[stream].stride, unit = half ? 2 : 4;
    const uint64_t vbuf = s.vbuf[stream].address;
    if (!vbuf || !stride || a.offset + 3 * unit > stride) return false;
    const nvn_p_bind_buf& object = s.ubo[0][1];
    float block[19];
    if (!object.addr || object.size < sizeof block || !ub_read(object.addr, block, sizeof block)) return false;
    for (const float f : block)
        if (!std::isfinite(f)) return false;
    float m[12];
    std::memcpy(m, block, sizeof m);
    if (add_origin) m[3] += block[16], m[7] += block[17], m[11] += block[18];
    const uint32_t isz = 1u << d.itype, count = static_cast<uint32_t>(d.count) / 3 * 3;
    out.reserve(count * 3);
    for (uint32_t i = 0; i < count; i++) {
        uint32_t index = 0;
        if (!memory_read_as_submitted(d.ibuf + static_cast<uint64_t>(i) * isz, &index, isz)) return out.clear(), false;
        if (isz == 2) index &= 0xffffu;
        uint8_t v[12];
        if (!memory_read_as_submitted(vbuf + static_cast<uint64_t>(static_cast<int64_t>(index) + d.base_vertex) * stride + a.offset, v, 3 * unit)) return out.clear(), false;
        float p[3];
        for (int k = 0; k < 3; k++) {
            if (half) {
                uint16_t h;
                std::memcpy(&h, v + 2 * k, 2);
                p[k] = half_to_float(h);
            } else {
                std::memcpy(&p[k], v + 4 * k, 4);
            }
            if (!std::isfinite(p[k])) return out.clear(), false;
        }
        for (int r = 0; r < 3; r++) out.push_back(m[4 * r] * p[0] + m[4 * r + 1] * p[1] + m[4 * r + 2] * p[2] + m[4 * r + 3]);
    }
    return true;
}

void program(const Program& p, const std::vector<std::vector<uint32_t>>& spirv) {
    if (!on() || spirv.size() != p.stages.size()) return;
    State& S = st();
    std::lock_guard lk(S.mu);
    for (size_t k = 0; k < p.stages.size(); k++) {
        if (p.stages[k].nvn_stage == 0 && p.stages[k].info.storage_buffers_descriptors.size() >= 2 && S.vertices.size() < kProgramsMax && !S.vertices.count(p.key))
            S.vertices[p.key] = std::make_unique<rt_emit_records::Vertex>(spirv[k]);
        if (p.stages[k].nvn_stage != 1 || S.programs.size() >= kProgramsMax) continue;
        auto pg = std::make_unique<Program_>();
        analyse(*pg, spirv[k]);
        S.programs[p.key] = std::move(pg);
    }
}

void draw(const NvnState& s, const Program& p, const DrawArgs& d, const DrawTargets& at) {
    const uint64_t frame = texture_frame_no();
    State& S = st();
    const bool sampled = frame % every() == 0;
    if (!sampled && !S.open_frame.load()) return;   // (not a read frame, and no report to close)
    std::lock_guard lk(S.mu);
    roll(S, frame);
    if (!sampled) return;
    const Stage* fs = fragment_of(p);
    if (!fs) return;
    if (!S.report.open) S.report.start(frame), S.programs_told.clear(), S.open_frame = frame;
    auto it = S.programs.find(p.key);
    if (it == S.programs.end()) {
        if (S.programs.size() >= kProgramsMax) return;
        auto pg = std::make_unique<Program_>();
        ensure_read(*pg, *fs);
        it = S.programs.emplace(p.key, std::move(pg)).first;
        if (it->second->read && it->second->ms > 200)
            logf("vk: rt emit: program %016llx took %.0f ms to read", static_cast<unsigned long long>(p.key), it->second->ms);
    }
    ensure_read(*it->second, *fs);   // (a program whose code could not be read before is read when it can be)
    const Program_& pg = *it->second;
    const int verdict = pg.read ? static_cast<int>(pg.e.verdict) : kUnread;
    const rt_emit_records::Vertex* vertex = d.mesh ? nullptr : vertex_of(S, p);
    const bool particle = vertex && vertex->map().particle();
    if (S.programs_told.insert(p.key).second) S.report.programs++, S.report.verdicts[verdict]++, S.report.particles += particle ? 1u : 0u;
    const bool emits = pg.read && pg.e.verdict == re::Verdict::kEmits, unlit = pg.read && pg.e.verdict == re::Verdict::kUnlit;
    S.nearby.begin(frame);
    probe_note(S, s, p, d, pg, verdict, frame);
    if (vertex && vertex->map().ok) records_note(S, s, p, d, frame);   // (instances picked from records in storage blocks: the layout from the stage's own reads, and some records)
    if (!emits && !unlit) return near_note(S, s, p, d, *fs, pg, verdict, particle, frame);
    const re::Folded f = fold_for(s, *fs, pg.e);
    const float top = std::max({f.v[0], f.v[1], f.v[2]});
    const bool blended = (s.color.blend_en & 1) != 0, hdr = top > 1.0f;
    if (emits ? !(top > 1.0e-4f) : !(blended || hdr)) return;
    const Bounds b = bounds_of(s, d, true);
    uint64_t key = rt_emit::mix_key(p.key, b.ok ? b.key : 0, 0);
    rt_emit::Line l;
    l.frame = frame, l.prog = p.key, l.shape = pg.e.shape, l.kind = emits ? "lit" : "unlit", l.family = pg.e.family, l.dep = re::dep_text(pg.e.dep);
    l.gate = gate_text(pg.e), l.exact = f.exact;
    for (int c = 0; c < 3; c++) l.col[c] = f.v[c];
    l.assumed[0] = f.assumed_textures, l.assumed[1] = f.assumed_vertex, l.assumed[2] = f.assumed_pixel;
    l.tris = static_cast<uint32_t>(d.count / 3), l.instances = static_cast<uint32_t>(d.instances), l.particle = particle;
    if (b.ok) {
        place(b, b.centre, l.pos);
        l.has_pos = true, l.radius = b.radius * scale_of(b);
        key = rt_emit::mix_key(key, static_cast<uint64_t>(std::llround(l.pos[0] * 8.0f)), static_cast<uint64_t>(std::llround(l.pos[1] * 8.0f)) ^ static_cast<uint64_t>(std::llround(l.pos[2] * 8.0f)) << 20);
    }
    if (emits && pg.e.point.found) {
        const uint32_t used = fs->info.constant_buffer_used_sizes[pg.e.point.block & 15];
        float o[3];
        bool have = (pg.e.point.word + 3) * 4 <= used;
        for (uint32_t k = 0; k < 3 && have; k++) {
            const uint32_t u = stage_cbuf_word(s, *fs, pg.e.point.block, (pg.e.point.word + k) * 4);
            std::memcpy(&o[k], &u, 4);
            have = std::isfinite(o[k]);
        }
        if (have && b.ok) place(b, o, l.point), l.has_point = true;
        else if (have) std::memcpy(l.point, o, sizeof o), l.has_point = true;
    }
    if (!emits) {
        l.blend = blended ? 1 : 0, l.src = static_cast<int>(s.blend[0].src_rgb), l.dst = static_cast<int>(s.blend[0].dst_rgb), l.eq = static_cast<int>(s.blend[0].eq_rgb);
        l.hdr = hdr, l.target = static_cast<int>(at.color_format[0]);
    }
    bool tell = false;
    if (S.report.add(key, std::string(l.kind) + ":" + l.family, pg.e.dep == re::Dep::kSolid && emits, &tell) && tell) logf("%s", rt_emit::format_line(l).c_str());
}

}  // namespace mkwvk::rt::emit
