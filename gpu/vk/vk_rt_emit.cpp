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
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

#include "rt_emit_eval.h"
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
};

struct State {
    std::mutex mu;
    std::unordered_map<uint64_t, std::unique_ptr<Program_>> programs;
    rt_emit::Report report;
    std::unordered_set<uint64_t> programs_told;   // (the report's programs, each counted once)
    std::atomic<uint64_t> open_frame{0};
    uint64_t read_frame = ~0ull;   // (the frame lit_of's reads are counted for)
    uint32_t read_now = 0;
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
    pg.read = true;
    pg.ms = static_cast<double>(prof_now() - t0) / 1.0e6;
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

void roll(State& S, uint64_t frame) {
    if (S.report.open && S.report.frame != frame) {
        logf("%s", rt_emit::format_summary(S.report, kVerdicts).c_str());
        S.report.open = false;
        S.open_frame = 0;
    }
}

}  // namespace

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
    for (uint32_t i = 0; i < count; i += step) {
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
    for (int k = 0; k < 3; k++) b.centre[k] = 0.5f * (lo[k] + hi[k]);
    for (const auto& p : pts)
        b.radius = std::max(b.radius, std::sqrt((p[0] - b.centre[0]) * (p[0] - b.centre[0]) + (p[1] - b.centre[1]) * (p[1] - b.centre[1]) + (p[2] - b.centre[2]) * (p[2] - b.centre[2])));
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
        std::vector<uint32_t> code;
        if (read_code(*fs, code)) analyse(*pg, code);
        it = S.programs.emplace(p.key, std::move(pg)).first;
    }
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

LitAnswer lit_of(const NvnState& s, const Program& p, Lit& out) {
    const Stage* fs = fragment_of(p);
    if (!fs || !fs->info.constant_buffer_used_sizes[5]) return LitAnswer::kNo;   // (a glow gated by a material word has the material block)
    State& S = st();
    std::lock_guard lk(S.mu);
    auto it = S.programs.find(p.key);
    if (it == S.programs.end()) {
        const uint64_t frame = texture_frame_no();
        if (S.read_frame != frame) S.read_frame = frame, S.read_now = 0;
        if (S.read_now >= kReadsAFrame || S.programs.size() >= kProgramsMax) return LitAnswer::kPending;
        S.read_now++;
        auto pg = std::make_unique<Program_>();
        std::vector<uint32_t> code;
        if (read_code(*fs, code)) analyse(*pg, code);
        it = S.programs.emplace(p.key, std::move(pg)).first;
    }
    const Program_& pg = *it->second;
    if (!pg.read || pg.e.verdict != re::Verdict::kEmits || pg.e.cls != re::Cls::kSolid || pg.e.dep != re::Dep::kSolid) return LitAnswer::kNo;
    const re::Folded f = fold_for(s, *fs, pg.e);
    out = {};
    for (int c = 0; c < 3; c++) out.rgb[c] = f.v[c];
    out.exact = f.exact, out.shape = pg.e.shape;
    return LitAnswer::kYes;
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
        std::vector<uint32_t> code;
        if (read_code(*fs, code)) analyse(*pg, code);
        it = S.programs.emplace(p.key, std::move(pg)).first;
        if (it->second->read && it->second->ms > 200)
            logf("vk: rt emit: program %016llx took %.0f ms to read", static_cast<unsigned long long>(p.key), it->second->ms);
    }
    const Program_& pg = *it->second;
    const int verdict = pg.read ? static_cast<int>(pg.e.verdict) : kUnread;
    if (S.programs_told.insert(p.key).second) S.report.programs++, S.report.verdicts[verdict]++;
    const bool emits = pg.read && pg.e.verdict == re::Verdict::kEmits, unlit = pg.read && pg.e.verdict == re::Verdict::kUnlit;
    if (!emits && !unlit) return;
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
    l.tris = static_cast<uint32_t>(d.count / 3), l.instances = static_cast<uint32_t>(d.instances);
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
