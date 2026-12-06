"""RX_VK_PICK_ONCE: a draw's program checks the variant it picked against the textures bound now with each handle read once, a
plain driver bank 2 handle read in place (gpu/vk/vk_shader.cpp pick_recheck_once), and answers as before: answer_handles, then
on a difference still_valid, each handle read again (pick_recheck_twice, =0).

Checked with vk_shader.cpp's own stage_cbuf_word, descriptor_handle, handle_bank2_offset, answer_handle, answer_of,
canonical_answer, still_valid, Pick, answer_handles and the rechecks, and vk_bank.cpp's driver_bank2_slot, cut out of the sources
and built over the real Program, Stage and descriptor types (only the texture pool, the storage buffer handles, uniform buffer
reads and the host are stubbed):
- driver_bank2_slot is the bank's map as driver_bank_word had it (each stage, each byte offset to past the bank's end), and
  driver_bank_word's bank 2 reads through it;
- for programs of every kind of descriptor (plain bank 2 words, other banks, word pairs, shifted words, handle programs,
  misaligned and out-of-range offsets, stages out of range), a handle read in place is answer_handle's;
- over random changes of the bound state, the texture pool's slots and their types, the once, twice and =check ways answer the
  same (the same handles, other textures of the same types, other types) and keep the same handles, the check finding nothing;
- a slot unbound when checked and bound to slot 0 of the pool later, with another answer changed: other types (every answer is
  checked on a difference, not only those that differ); a slot's version alone changed: checked;
- places are offsets into whichever state is checked: rechecks against a copy of the state, the first one scrambled;
- =check, where the two ways differ (places found for another word), says so and answers as before;
- the switch's values (unset 1, 0/off 0, 1, check/2 2), read by a thread with no recording begun, and HOS_AB read at each
  recording's start; program_for takes the recheck, keeps the variant on Valid, finds a newly picked program's places anew, and
  draw_begin_recording reads the switch;
- each of BROKEN's changes to the sources makes the fixture fail.

No Vulkan, GPU or game. python -I -B tests/test_pick_once.py --headers <Vulkan-Headers/include> [--cxx clang++]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block, between   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"
ENV_ON_H = str(VK / "compat" / "longshot_env.h")

# (each must make the fixture fail: (why, file, text, replaced by))
BROKEN = [
    ("a word pair read in place", "shader", "!d.has_secondary && ", ""),
    ("another bank's word read in place", "shader", "!d.shift_single_word && d.cbuf_index == 2 ?", "!d.shift_single_word ?"),
    ("an image's handle program read in place", "shader",
     "return d.handle_program == ~0U && d.cbuf_index == 2 ? d.cbuf_offset : ~0u;", "return d.cbuf_index == 2 ? d.cbuf_offset : ~0u;"),
    ("only the answers that differ checked", "shader",
     "        if (raw[i] && canonical_answer(p, a, answer_of(raw[i], a.image)) != canonical_answer(p, a, a.type)) return Recheck::Invalid;",
     "        if (pk.handles.size() == 2 * na && pk.handles[2 * i] == now[2 * i] && pk.handles[2 * i + 1] == now[2 * i + 1]) continue;\n"
     "        if (raw[i] && canonical_answer(p, a, answer_of(raw[i], a.image)) != canonical_answer(p, a, a.type)) return Recheck::Invalid;"),
    ("a slot's version left out of the same handles", "shader",
     "same = same && pk.handles[2 * i] == id && pk.handles[2 * i + 1] == version;", "same = same && pk.handles[2 * i] == id;"),
    ("the word's high half read", "shader", "h = (uint32_t)w;   // (driver_bank_word's word: the low half)", "h = (uint32_t)(w >> 32);"),
    ("a 4-byte aligned bank 2 offset given a slot", "bank", "|| (offset & 7)) return nullptr;", "|| (offset & 3)) return nullptr;"),
    ("HOS_AB not read at a recording's start", "shader",
     'const int v = host && host->ab_value ? host->ab_value("RX_VK_PICK_ONCE", env) : env;', "const int v = env;"),
    ("a shifted word read in place", "shader", "!d.shift_single_word && ", ""),
    ("a texture's handle program read in place", "shader",
     "return d.handle_program == ~0U && !d.has_secondary", "return !d.has_secondary"),
    ("=check answering the new way", "shader", "    return twice;\n}", "    return once;\n}"),
    ("a thread with no recording begun left at -1 (=check)", "shader",
     "if (pick_once_mode < 0) [[unlikely]] pick_once_mode = pick_once_env();", ""),
    ("the places read from the first state seen", "shader",
     "const uint8_t* const base = reinterpret_cast<const uint8_t*>(&s);",
     "static const uint8_t* const base = reinterpret_cast<const uint8_t*>(&s);"),
]

FIXTURE = r"""
#include <array>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>
#include "vk_shader.h"
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)
namespace mkwvk {
// ---- stubs: driver bank 0, a stage's handle programs, uniform buffer reads, the texture pool's slots, the log, the host ----
uint32_t g_bank0[kNvnStages][0xA00 / 4];
uint32_t g_handle_prog[64];
uint64_t g_ub_epoch = 1;
std::vector<uint8_t> g_answer(1u << 20, 2);
std::vector<uint32_t> g_version(1u << 20, 1);
@BANK2_SLOT@
uint32_t driver_bank_word(const NvnState& s, int bank, int stage, uint32_t offset) {
    if (stage < 0 || stage >= kNvnStages || offset + 4 > 0xA00 || (offset & 3)) return 0;
    if (bank == 2) {   // (vk_bank.cpp's own branch, held to it by its text)
        const uint64_t* w = driver_bank2_slot(s, stage, offset);
        return w ? (uint32_t)*w : 0;
    }
    return bank == 0 ? g_bank0[stage][offset / 4] : 0;
}
uint32_t stage_handle(const NvnState&, const Stage&, uint32_t program, uint32_t element) { return g_handle_prog[(program + element) % 64]; }
bool ub_read(uint64_t addr, void* dst, uint64_t n) {
    const uint64_t z = (addr ^ g_ub_epoch) * 0x9E3779B97F4A7C15ull;
    const uint32_t v = (uint32_t)(z >> 40) & 0x3000FF;   // (a handle: a texture slot under 256, a sampler)
    std::memcpy(dst, &v, n < 4 ? (size_t)n : 4);
    return true;
}
uint8_t texture_answer(uint32_t h) { return h ? g_answer[h & 0xFFFFF] : 0xFF; }
uint32_t texture_slot_version(int id) { return g_version[(size_t)id]; }
int g_differ_lines = 0;
void logf(const char* f, ...) {
    va_list a;
    va_start(a, f);
    std::vfprintf(stderr, f, a);
    va_end(a);
    std::fputc('\n', stderr);
    if (std::strstr(f, "RX_VK_PICK_ONCE=check: program")) g_differ_lines++;
}
int g_ab = -1, g_ab_reads = 0;
int fake_ab(const char* name, int normal) {
    g_ab_reads++;
    CHECK(std::strcmp(name, "RX_VK_PICK_ONCE") == 0);
    return g_ab >= 0 ? g_ab : normal;
}
MkwVkHost g_host_v = [] { MkwVkHost h{}; h.ab_value = fake_ab; return h; }();
const MkwVkHost* host = &g_host_v;
// ---- vk_shader.cpp's own ----
@SHADER@
}   // namespace mkwvk

using namespace mkwvk;
struct Rng {
    uint64_t s;
    uint64_t operator()() { s += 0x9e3779b97f4a7c15ull; uint64_t z = s; z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
                            z = (z ^ (z >> 27)) * 0x94d049bb133111ebull; return z ^ (z >> 31); }
};
uint32_t a_handle(Rng& r) { return r() % 7 == 0 ? 0 : (uint32_t)(r() % 256) | (uint32_t)(r() % 4) << 20; }   // (none, or a slot and a sampler)
uint64_t a_word(Rng& r) { return (r() & 0xFFFFFFFF00000000ull) | a_handle(r); }
uint8_t a_type(Rng& r) { return (uint8_t)((r() % 9) | (r() % 4 == 0 ? 0x80 : 0)); }
uint32_t an_offset(Rng& r) {   // (a bank 2 offset: in its ranges mostly, some misaligned, between or past them)
    switch (r() % 8) {
    case 0: return 0x20 + 8 * (uint32_t)(r() % 32);
    case 1: case 2: return 0x168 + 8 * (uint32_t)(r() % 128);
    case 3: return 0x568 + 8 * (uint32_t)(r() % 128);
    case 4: return 0x120 + 8 * (uint32_t)(r() % 9);
    case 5: return (0x20 + 8 * (uint32_t)(r() % 300)) + 4;
    case 6: return (uint32_t)(r() % 0xA10);
    default: return 0x9F8 + 8 * (uint32_t)(r() % 4);
    }
}
uint32_t a_bank(Rng& r) { const uint32_t b[] = {2, 2, 2, 2, 0, 1, 3, 9}; return b[r() % 8]; }
void fill(NvnState& s, Rng& r) {
    for (int k = 0; k < kNvnStages; k++) {
        for (auto& w : s.tex[k]) w = a_word(r);
        for (auto& w : s.samp[k]) w = a_word(r);
        for (auto& w : s.img[k]) w = a_word(r);
        for (auto& u : s.ubo[k]) u.addr = r() % 3 ? 0x80000000ull + (r() % 4096) * 64 : 0, u.size = (uint32_t)(r() % 4 ? 0 : 64 + r() % 4096);
        for (auto& w : g_bank0[k]) w = a_handle(r);
    }
    for (auto& h : g_handle_prog) h = a_handle(r);
    for (size_t id = 0; id < 256; id++) g_answer[id] = a_type(r), g_version[id] = 1 + (uint32_t)(r() % 3);
}
std::unique_ptr<Program> a_program(const NvnState& s, Rng& r) {
    auto p = std::make_unique<Program>();
    p->key = r();
    const int nst = 1 + (int)(r() % 3);
    for (int k = 0; k < nst; k++) {
        p->stages.emplace_back();
        Stage& st = p->stages.back();
        st.nvn_stage = (int)(r() % 10) - 1;   // (-1 and 8: out of range)
        st.c1.resize(256);
        for (auto& b : st.c1) b = (uint8_t)r();
        for (int i = 0, n = (int)(r() % 7); i < n; i++) {
            Shader::TextureDescriptor d{};
            const Shader::TextureType types[] = {Shader::TextureType::Color2D, Shader::TextureType::ColorArray2D,
                                                 Shader::TextureType::Color3D, Shader::TextureType::ColorCube,
                                                 Shader::TextureType::Buffer, Shader::TextureType::Color2DRect};
            d.type = types[r() % 6], d.count = 1, d.is_depth = r() % 5 == 0, d.is_integer = r() % 5 == 0, d.type_fixed = r() % 3 == 0;
            d.cbuf_index = a_bank(r), d.cbuf_offset = an_offset(r);
            if (r() % 6 == 0) d.has_secondary = true, d.shift_left = (uint32_t)(r() % 9), d.secondary_cbuf_index = a_bank(r),
                              d.secondary_cbuf_offset = an_offset(r), d.secondary_shift_left = (uint32_t)(r() % 9);
            else if (r() % 8 == 0) d.shift_single_word = true, d.shift_left = (uint32_t)(r() % 9);
            if (r() % 8 == 0) d.handle_program = (uint32_t)(r() % 8);
            st.info.texture_descriptors.push_back(d);
            p->answers.push_back({(uint16_t)k, (uint16_t)i, 0, false});
        }
        for (int i = 0, n = (int)(r() % 3); i < n; i++) {
            Shader::ImageDescriptor d{};
            const Shader::ImageFormat formats[] = {Shader::ImageFormat::Typeless, Shader::ImageFormat::R32_UINT,
                                                   Shader::ImageFormat::R8_UINT, Shader::ImageFormat::R16_SINT};
            d.type = Shader::TextureType::Color2D, d.format = formats[r() % 4], d.is_integer = r() % 2, d.count = 1;
            d.cbuf_index = a_bank(r), d.cbuf_offset = an_offset(r);
            if (r() % 6 == 0) d.handle_program = (uint32_t)(r() % 8);
            st.info.image_descriptors.push_back(d);
            p->answers.push_back({(uint16_t)k, (uint16_t)i, 0, true});
        }
    }
    for (Program::Answer& a : p->answers)   // (as record_answers: what the bound textures answer at the pick)
        a.type = canonical_answer(*p, a, answer_of(answer_handle(s, *p, a), a.image));
    return p;
}
void picked(const NvnState& s, const Program& p, Pick& pk) {   // (program_for, a program picked)
    pk.p = &p;
    pk.places_for = nullptr;
    answer_handles(s, p, pk.handles);
}
void places_read(const NvnState& s, const Program& p, const Pick& pk) {   // (each place's word is answer_handle's)
    CHECK(pk.places_for == &p && pk.places.size() == p.answers.size());
    for (size_t i = 0; i < p.answers.size(); i++) {
        if (pk.places[i] == ~0u) continue;
        CHECK(pk.places[i] + 8 <= sizeof(NvnState));
        uint64_t w;
        std::memcpy(&w, reinterpret_cast<const uint8_t*>(&s) + pk.places[i], 8);
        CHECK((uint32_t)w == answer_handle(s, p, p.answers[i]));
    }
}

// (main's bank 2 map, driver_bank_word's before driver_bank2_slot)
const uint64_t* old_bank2(const NvnState& s, int stage, uint32_t offset) {
    if (stage < 0 || stage >= kNvnStages || offset + 4 > 0xA00 || (offset & 3)) return nullptr;
    if (offset & 7) return nullptr;
    if (offset >= 0x568 && offset < 0x568 + 8 * 128) return &s.samp[stage][(offset - 0x568) / 8];
    if (offset >= 0x168 && offset < 0x168 + 8 * 128) return &s.tex[stage][(offset - 0x168) / 8];
    if (offset >= 0x120 && offset < 0x120 + 8 * 9) return &s.img[stage][(offset - 0x120) / 8];
    if (offset >= 0x20 && offset < 0x20 + 8 * 32) return &s.tex[stage][(offset - 0x20) / 8];
    return nullptr;
}

int main(int argc, char** argv) {
    if (argc > 1 && !std::strcmp(argv[1], "env")) {
        std::printf("ENV %d\n", pick_once_env());
        return 0;
    }
    auto sp = std::make_unique<NvnState>(), s2p = std::make_unique<NvnState>();
    NvnState& s = *sp;
    {   // (a thread with no recording begun: the variable's value, at its first recheck)
        Rng r0{5};
        fill(s, r0);
        std::unique_ptr<Program> p = a_program(s, r0);
        Pick pk;
        picked(s, *p, pk);
        CHECK(pick_once_mode == -1);
        pick_recheck(s, *p, pk);
        CHECK(pick_once_mode == pick_once_env());
    }
    // (the bank's map)
    for (int stage = -2; stage < kNvnStages + 2; stage++)
        for (uint32_t offset = 0; offset < 0xA10; offset++) CHECK(driver_bank2_slot(s, stage, offset) == old_bank2(s, stage, offset));
    // (random programs over random states: the three ways side by side)
    Rng r{7};
    uint64_t rechecks = 0, same = 0, valid = 0, invalid = 0, in_place = 0, places = 0;
    for (int prog = 0; prog < 400; prog++) {
        fill(s, r);
        std::unique_ptr<Program> p = a_program(s, r);
        if (p->answers.empty()) continue;
        Pick once, twice, check;
        picked(s, *p, once), picked(s, *p, twice), picked(s, *p, check);
        for (int step = 0; step < 300; step++) {
            for (int k = 0, n = 1 + (int)(r() % 3); k < n; k++) {
                const Program::Answer& a = p->answers[r() % p->answers.size()];
                const Stage& st = p->stages[a.stage];
                const uint32_t off = a.image ? st.info.image_descriptors[a.desc].cbuf_offset : st.info.texture_descriptors[a.desc].cbuf_offset;
                switch (r() % 9) {
                case 0: case 1: {   // (the word an answer reads, rebound: another texture, none, or slot 0 under a sampler)
                    if (const uint64_t* w = driver_bank2_slot(s, st.nvn_stage, off))
                        *const_cast<uint64_t*>(w) = r() % 5 ? a_word(r) : (r() % 2 ? 0 : (r() & 0xFFFFFFFF00000000ull) | 1u << 20);
                    break;
                }
                case 2: s.tex[r() % kNvnStages][r() % 128] = a_word(r); break;
                case 3: s.samp[r() % kNvnStages][r() % 128] = a_word(r); break;
                case 4: g_version[r() % 256]++; break;   // (a slot registered anew)
                case 5: g_answer[r() % 256] = a_type(r); break;   // (and its type)
                case 6: g_bank0[r() % kNvnStages][r() % (0xA00 / 4)] = a_handle(r); break;
                case 7: g_handle_prog[r() % 64] = a_handle(r); break;
                default: g_ub_epoch++; break;
                }
            }
            // (a recheck against a copy of the state, now and then, the first one scrambled: places are offsets, for any state)
            const bool alt = r() % 4 == 0;
            if (alt) {
                *s2p = s;
                for (int k = 0; k < kNvnStages; k++) {
                    for (auto& w : s.tex[k]) w = a_word(r);
                    for (auto& w : s.samp[k]) w = a_word(r);
                    for (auto& w : s.img[k]) w = a_word(r);
                }
            }
            const NvnState& cur = alt ? *s2p : s;
            const Recheck a = pick_recheck_once(cur, *p, once);
            const Recheck b = pick_recheck_twice(cur, *p, twice);
            pick_once_mode = 2;
            const Recheck c = pick_recheck(cur, *p, check);
            CHECK(a == b && c == b && once.handles == twice.handles && check.handles == twice.handles);
            places_read(cur, *p, once);
            if (alt) s = *s2p;
            for (uint32_t at : once.places) in_place += at != ~0u, places++;
            rechecks++, same += a == Recheck::Same, valid += a == Recheck::Valid, invalid += a == Recheck::Invalid;
            if (a == Recheck::Invalid) {   // (program_for picks again: here a variant for what is bound now, at the same address)
                for (Program::Answer& x : p->answers) x.type = canonical_answer(*p, x, answer_of(answer_handle(s, *p, x), x.image));
                picked(s, *p, once), picked(s, *p, twice), picked(s, *p, check);
            }
        }
    }
    std::printf("RECHECKS %llu: %llu the same, %llu other textures of the same types, %llu other types; %llu of %llu answers read in place\n",
                (unsigned long long)rechecks, (unsigned long long)same, (unsigned long long)valid, (unsigned long long)invalid,
                (unsigned long long)in_place, (unsigned long long)places);
    CHECK(rechecks > 50000 && same > 5000 && valid > 1000 && invalid > 1000 && in_place > places / 8 && in_place < places);
    CHECK(pick_once_checked > 50000 && pick_once_differ == 0 && g_differ_lines == 0);
    {   // (a slot unbound when checked, bound later to slot 0 of the pool, of other types; and another answer that differs)
        NvnState& z = s;
        fill(z, r);
        auto p = std::make_unique<Program>();
        p->stages.emplace_back();
        p->stages[0].nvn_stage = 1;
        for (uint32_t i = 0; i < 2; i++) {
            Shader::TextureDescriptor d{};
            d.type = Shader::TextureType::Color2D, d.count = 1, d.cbuf_index = 2, d.cbuf_offset = 0x168 + 8 * i;
            p->stages[0].info.texture_descriptors.push_back(d);
            p->answers.push_back({0, (uint16_t)i, 2, false});
        }
        z.tex[1][0] = 0, z.tex[1][1] = 5;
        g_answer[5] = 2, g_answer[6] = 2, g_answer[0] = 4;   // (slot 0: another type)
        Pick a, b;
        picked(z, *p, a), picked(z, *p, b);
        CHECK(pick_recheck_once(z, *p, a) == Recheck::Same);
        z.tex[1][0] = 1u << 20, z.tex[1][1] = 6;   // (slot 0 under sampler 1: compares as the unbound slot did)
        CHECK(pick_recheck_twice(z, *p, b) == Recheck::Invalid);
        CHECK(pick_recheck_once(z, *p, a) == Recheck::Invalid);
        g_answer[0] = 2;   // (slot 0 of the answer's type now: picked again)
        picked(z, *p, a);
        g_version[6]++;   // (slot 6 registered anew, of the same type: checked, kept)
        CHECK(pick_recheck_once(z, *p, a) == Recheck::Valid);
        g_version[6]++, g_answer[6] = 3;   // (and of another type)
        CHECK(pick_recheck_once(z, *p, a) == Recheck::Invalid);
        // (=check where the two ways differ: places found for another word, of a slot of another type. It says so, once, and
        // answers as before, the handles kept as before)
        g_answer[0] = 2, g_answer[6] = 2, g_answer[9] = 4;
        z.tex[1][0] = 5, z.tex[1][1] = 6, z.tex[1][3] = 9;
        picked(z, *p, a);
        const std::vector<uint32_t> kept = a.handles;
        const auto at = [&](const uint64_t& w) { return (uint32_t)(reinterpret_cast<const uint8_t*>(&w) - reinterpret_cast<const uint8_t*>(&z)); };
        a.places = {at(z.tex[1][3]), at(z.tex[1][1])};
        a.places_for = p.get();
        pick_once_mode = 2;
        const uint64_t differ = pick_once_differ;
        const int lines = g_differ_lines;
        CHECK(pick_recheck(z, *p, a) == Recheck::Same && a.handles == kept);
        CHECK(pick_once_differ == differ + 1 && g_differ_lines == lines + 1);
    }
    {   // (HOS_AB, read at each recording's start)
        g_ab = 0, g_ab_reads = 0;
        pick_begin_recording();
        CHECK(pick_once_mode == 0);
        g_ab = 2;
        pick_begin_recording();
        CHECK(pick_once_mode == 2);
        g_ab = -1;
        pick_begin_recording();
        CHECK(pick_once_mode == pick_once_env() && g_ab_reads == 3);
    }
    std::printf("PASS: a pick's handles read once, the same answers as before\n");
    return 0;
}
"""


def pieces(shader, bank):
    cut = [
        block(shader, "uint32_t stage_cbuf_word("),
        block(shader, "uint32_t descriptor_handle(const NvnState& s, const Stage& st, const Shader::TextureDescriptor& d)"),
        block(shader, "uint32_t descriptor_handle(const NvnState& s, const Stage& st, const Shader::ImageDescriptor& d)"),
        block(shader, "uint32_t handle_bank2_offset(const Shader::TextureDescriptor& d)"),
        block(shader, "uint32_t handle_bank2_offset(const Shader::ImageDescriptor& d)"),
        block(shader, "uint32_t answer_handle("),
        block(shader, "uint8_t answer_of("),
        block(shader, "uint8_t canonical_answer("),
        block(shader, "bool still_valid("),
        block(shader, "struct Pick {") + ";",
        between(shader, "void answer_handles(", "} // namespace\n\nvoid pick_begin_recording() {"),
        block(shader, "void pick_begin_recording() {"),
    ]
    return {"@BANK2_SLOT@": block(bank, "const uint64_t* driver_bank2_slot("), "@SHADER@": "\n\n".join(cut)}


def source_checks(shader, bank, draw):
    fails = []
    word = block(bank, "uint32_t driver_bank_word(const NvnState& s, int bank, int stage, uint32_t offset) {")
    if "if (bank == 2) {\n        const uint64_t* w = driver_bank2_slot(s, stage, offset);\n        return w ? lo(*w) : 0;\n    }" not in word:
        fails.append("vk_bank.cpp driver_bank_word: bank 2 is not read through driver_bank2_slot")
    pick = block(shader, "const Program* program_for(")
    if "const Recheck r = pick_recheck(s, *pk.p, pk);" not in pick:
        fails.append("vk_shader.cpp program_for: the variant is not rechecked by pick_recheck")
    if "if (r == Recheck::Valid) return keep(pk.p);" not in pick:
        fails.append("vk_shader.cpp program_for: other textures of the same types do not keep the variant")
    if "pk.p = picked;\n        pk.places_for = nullptr;" not in pick:
        fails.append("vk_shader.cpp program_for: a program picked keeps the places of the one before")
    if "pick_begin_recording();" not in block(draw, "void draw_begin_recording("):
        fails.append("vk_draw.cpp draw_begin_recording: RX_VK_PICK_ONCE is not read at a recording's start")
    return fails


def build(a, tmp, name, shader, bank):
    text = FIXTURE
    for key, piece in pieces(shader, bank).items():
        text = text.replace(key, piece)
    flags = ["-std=c++20", "-include", ENV_ON_H, "-O1", "-w", "-DNDEBUG", "-DVK_NO_PROTOTYPES", "-DMKWVK_INCLUDES=2"]
    for header in ("algorithm", "cstdio", "cstdlib", "cstring", "functional", "string", "vector"):
        flags += ["-include", header]
    includes = [VK, VK / "compat", ROOT / "gpu/compat", VK / "eden", ROOT / "gpu/third_party/suyu", a.headers]
    if os.name != "nt":
        includes.insert(0, ROOT / "host/posix")
    flags += ["-I" + str(Path(p).resolve()) for p in includes]
    src, exe = Path(tmp) / (name + ".cpp"), Path(tmp) / (name + ".exe")
    src.write_text(text, encoding="utf-8")
    r = subprocess.run([a.cxx, *flags, str(src), "-o", str(exe)], cwd=tmp, capture_output=True, text=True, timeout=600)
    if r.returncode:
        print(r.stdout + r.stderr)
        raise SystemExit("FAIL: the fixture %s did not compile" % name)
    return exe


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--cxx", default="clang++")
    ap.add_argument("--headers", type=Path, required=True, help="the Vulkan headers' include folder")
    a = ap.parse_args()
    shader = (VK / "vk_shader.cpp").read_text(encoding="utf-8")
    bank = (VK / "vk_bank.cpp").read_text(encoding="utf-8")
    draw = (VK / "vk_draw.cpp").read_text(encoding="utf-8")
    fails = source_checks(shader, bank, draw)
    env = {k: v for k, v in os.environ.items() if k not in ("RX_VK_PICK_ONCE", "RX_VK_CAPTURE")}
    with tempfile.TemporaryDirectory(prefix="pick-once-") as tmp:
        exe = build(a, tmp, "fixture", shader, bank)
        for value, want in ((None, 1), ("0", 0), ("off", 0), ("1", 1), ("check", 2), ("2", 2)):
            e = dict(env, **({"RX_VK_PICK_ONCE": value} if value is not None else {}))
            got = subprocess.run([str(exe), "env"], capture_output=True, text=True, timeout=60, env=e).stdout.strip()
            if got != "ENV %d" % want:
                fails.append("RX_VK_PICK_ONCE=%s reads as %r, not %d" % (value, got, want))
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=600, env=env)
        print(r.stdout, end="")
        if r.returncode or "PASS:" not in r.stdout:
            fails.append("the fixture failed: " + r.stderr.strip()[-2000:])
        for k, (why, where, old, new) in enumerate(BROKEN):
            text = shader if where == "shader" else bank
            if text.count(old) != 1:
                fails.append("BROKEN %r: its text is not once in the source: update it" % why)
                continue
            broken = text.replace(old, new)
            exe_b = build(a, tmp, "broken%d" % k, broken if where == "shader" else shader, broken if where == "bank" else bank)
            r = subprocess.run([str(exe_b)], capture_output=True, text=True, timeout=600, env=env)
            if r.returncode == 0:
                fails.append("BROKEN %r: the fixture still passes" % why)
    if fails:
        for f in fails:
            print("FAIL: " + f)
        sys.exit(1)
    print("PASS: a pick's handles read once; %d broken versions caught" % len(BROKEN))


if __name__ == "__main__":
    main()
