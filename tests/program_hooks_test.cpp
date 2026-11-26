// The mods' program hooks as the renderer takes and matches them (gpu/vk/program_hooks.h): game-free, no Vulkan.
// tests/test_program_hooks.py builds and runs it.
#include "../gpu/vk/program_hooks.h"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

using program_hooks::Bias;
using program_hooks::Targets;

namespace {

GameTargetShape any_shape() { return {GAME_HOOK_ANY, GAME_HOOK_ANY, GAME_HOOK_ANY, 0, 0}; }

GameProgramHook hook(uint32_t kind, uint64_t program) {
    GameProgramHook h{};
    h.id = program ^ kind;
    h.kind = kind;
    h.program = program;
    h.shape = any_shape();
    h.factor = 1.0f;
    h.power = 1;
    return h;
}

GameProgramHook constant(uint64_t program, uint32_t buffer, uint32_t word, float factor, int32_t power) {
    GameProgramHook h = hook(GAME_HOOK_CONSTANT, program);
    h.buffer = buffer, h.word = word, h.factor = factor, h.power = power;
    return h;
}

std::shared_ptr<const program_hooks::Table> table(const std::vector<GameProgramHook>& hooks, uint64_t gen = 1) {
    const GameProgramHookList l{gen, (uint32_t)hooks.size(), hooks.data()};
    return program_hooks::take(&l);
}

void no_list_is_an_empty_table() {
    assert(program_hooks::take(nullptr)->empty());
    assert(table({})->empty());
}

void a_constant_word_is_scaled_where_it_is_positive() {
    constexpr uint64_t radius = 0x1111, fade = 0x2222, other = 0x3333;
    const auto t = table({constant(radius, 3, 75, 4.0f, 1), constant(fade, 3, 46, 4.0f, -1), constant(fade, 3, 47, 4.0f, -1)});
    assert(t->has_constants(radius) && t->has_constants(fade) && !t->has_constants(other));
    for (uint64_t key : {radius, fade, other}) {
        float data[100];
        for (float& v : data) v = 12.0f;
        int told = 0;
        const int n = t->patch(key, 3, data, sizeof data, [&](uint32_t, float, float) { told++; });
        for (unsigned i = 0; i < 100; i++) {
            const float want = key == radius && i == 75 ? 48.0f : key == fade && (i == 46 || i == 47) ? 3.0f : 12.0f;
            assert(data[i] == want);
        }
        assert(n == told && n == (key == radius ? 1 : key == fade ? 2 : 0));
    }
    // (another buffer, a word past the upload, a value not positive or not finite: left as they are)
    float data[100] = {};
    data[46] = -4.0f, data[47] = 8.0f, data[75] = 8.0f;
    auto never = [](uint32_t, float, float) { assert(false); };
    assert(t->patch(radius, 4, data, sizeof data, never) == 0);
    assert(t->patch(fade, 3, data, 47 * sizeof(float), never) == 0);
    assert(data[46] == -4.0f && data[47] == 8.0f && data[75] == 8.0f);
    data[75] = INFINITY;
    assert(t->patch(radius, 3, data, sizeof data, never) == 0);
}

void two_hooks_on_a_word_both_apply_in_order() {
    const auto t = table({constant(7, 5, 2, 2.0f, 1), constant(7, 5, 2, 3.0f, 1)});
    float data[4] = {1, 1, 1, 1};
    assert(t->patch(7, 5, data, sizeof data, [](uint32_t, float, float) {}) == 2);
    assert(data[2] == 6.0f);
}

void bad_hooks_are_refused_with_a_reason() {
    GameProgramHook nan_bias = hook(GAME_HOOK_PIPELINE, 9);
    nan_bias.bias_constant = NAN;
    const uint32_t not_spirv[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    GameProgramHook frag = hook(GAME_HOOK_FRAGMENT, 9);
    frag.spirv = not_spirv, frag.spirv_words = 8;
    const std::vector<GameProgramHook> bad = {
        hook(GAME_HOOK_WATCH, 0),             // no program
        constant(9, 2, 0, 2.0f, 1),           // a driver bank, not a uniform buffer
        constant(9, 19, 0, 2.0f, 1),          // past the 16 uniform buffers
        constant(9, 3, 16384, 2.0f, 1),       // past 64 KiB
        constant(9, 3, 0, 0.0f, 1),           // factor 0
        constant(9, 3, 0, 1e9f, 1),           // factor out of range
        constant(9, 3, 0, 2.0f, 2),           // power neither 1 nor -1
        nan_bias,
        frag,                                 // no SPIR-V header
        hook(99, 9),                          // unknown kind
    };
    for (const GameProgramHook& h : bad) assert(program_hooks::refuse(h) != nullptr);
    const auto t = table(bad);
    assert(t->empty());
    assert(t->refused.size() == bad.size());
}

void watched_programs_are_sorted_once() {
    const auto t = table({hook(GAME_HOOK_WATCH, 30), hook(GAME_HOOK_WATCH, 10), hook(GAME_HOOK_WATCH, 30)});
    assert((t->watched == std::vector<uint64_t>{10, 30}));
    assert(t->is_watched(10) && t->is_watched(30) && !t->is_watched(20));
}

void depth_bias_by_program_and_by_shape() {
    GameProgramHook by_prog = hook(GAME_HOOK_PIPELINE, 0xabc);
    by_prog.bias_constant = 3, by_prog.bias_slope = 4;
    GameProgramHook square_small = hook(GAME_HOOK_PIPELINE, 0);   // (the characters' maps: square, depth only, up to 768)
    square_small.by_shape = 1;
    square_small.shape = {0, 1, 1, 0, 768};
    square_small.bias_constant = 250000;
    GameProgramHook replace = hook(GAME_HOOK_PIPELINE, 0xdef);
    replace.bias_replace = 1;   // (no bias at all for it)
    const auto t = table({by_prog, square_small, replace});
    const Targets map512{0, true, 512, 512}, map2048{0, true, 2048, 2048}, scene{1, true, 1920, 1080};
    Bias b{1, 0, 1, true};
    assert(t->bias(0xabc, scene, b));
    assert(b.constant == 4 && b.slope == 5 && b.on);
    b = {};
    assert(t->bias(0x123, map512, b));
    assert(b.constant == 250000 && b.slope == 0 && b.on);
    b = {};
    assert(!t->bias(0x123, map2048, b) && !b.on);
    b = {};
    assert(t->bias(0xabc, map512, b));   // (both: the program's, then the shape's)
    assert(b.constant == 250003 && b.slope == 4);
    b = {5, 1, 5, true};
    assert(t->bias(0xdef, scene, b));
    assert(!b.on && b.constant == 0 && b.slope == 0 && b.clamp == 0);
}

void shapes_match_field_by_field() {
    GameTargetShape s = any_shape();
    assert(program_hooks::shape_matches(s, {3, false, 10, 20}));
    s.colors = 0;
    assert(!program_hooks::shape_matches(s, {1, true, 10, 10}));
    s = any_shape(), s.depth = 0;
    assert(!program_hooks::shape_matches(s, {0, true, 10, 10}) && program_hooks::shape_matches(s, {0, false, 10, 10}));
    s = any_shape(), s.square = 0;
    assert(!program_hooks::shape_matches(s, {0, true, 10, 10}) && program_hooks::shape_matches(s, {0, true, 10, 11}));
    s = any_shape(), s.min_side = 769;
    assert(!program_hooks::shape_matches(s, {0, true, 768, 768}) && program_hooks::shape_matches(s, {0, true, 769, 769}));
}

void one_fragment_replacement_a_program() {
    std::vector<uint32_t> a = {0x07230203u, 0x10000, 0, 1, 0}, b = {0x07230203u, 0x10000, 0, 2, 0};
    GameProgramHook first = hook(GAME_HOOK_FRAGMENT, 5), second = hook(GAME_HOOK_FRAGMENT, 5);
    first.spirv = a.data(), first.spirv_words = (uint32_t)a.size();
    second.spirv = b.data(), second.spirv_words = (uint32_t)b.size();
    const auto t = table({first, second});
    const program_hooks::Fragment* f = t->fragment(5);
    assert(f && f->words == a && f->id == first.id);
    assert(!t->fragment(6));
    assert(t->refused.size() == 1);
    a[3] = 99;   // (a copy: the game side's list may go)
    assert(f->words[3] == 1);
}

void seen_counts_presents_and_carries_over() {
    program_hooks::Seen s({10, 20});
    int64_t ago[2];
    s.ago(5, ago);
    assert(ago[0] == -1 && ago[1] == -1);
    s.mark(10, 3);
    s.mark(15, 3);   // (not watched: nothing)
    s.ago(5, ago);
    assert(ago[0] == 2 && ago[1] == -1);
    s.mark(20, 5);
    s.ago(5, ago);
    assert(ago[1] == 0);
    program_hooks::Seen next({20, 30});
    next.carry(s);
    next.ago(6, ago);
    assert(ago[0] == 1 && ago[1] == -1);
}

} // namespace

int main() {
    no_list_is_an_empty_table();
    a_constant_word_is_scaled_where_it_is_positive();
    two_hooks_on_a_word_both_apply_in_order();
    bad_hooks_are_refused_with_a_reason();
    watched_programs_are_sorted_once();
    depth_bias_by_program_and_by_shape();
    shapes_match_field_by_field();
    one_fragment_replacement_a_program();
    seen_counts_presents_and_carries_over();
    return 0;
}
