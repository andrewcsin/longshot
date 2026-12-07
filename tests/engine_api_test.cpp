// tests/test_engine_api.py's cases: the engine API's command lists and bind state (gpu/vk/engine_api.cpp, engine_list.h),
// compiled with gpu/vk/vk_direct_ctx.cpp and gpu/vk/vk_state_apply.cpp against a fake Vulkan in the manner of
// tests/recorder_sync_test.cpp: the command pool and command buffer calls go to fakes (vk_loader.h's vkx pointers) that track
// each pool's and command buffer's state as a driver does, and the timeline is a pair of counters the case moves.
// One case a run: a thread's contexts live as long as the thread, so each case starts from a fresh process.
#include "engine_list.h"
#include "census.h"
#include "vk_draw.h"
#include "vk_internal.h"
#include "vk_state_apply.h"
#include "vk_xfer.h"

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace mkwvk {
Device dev;   // (vk_main.cpp's: a device handle and queue family the fakes are given back)
const MkwVkHost* host = nullptr;

static CensusCtx fake_ccx;
CensusCtx::CensusCtx() = default;
CensusCtx::~CensusCtx() = default;
CensusCtx& ccx() { return fake_ccx; }
void dispatch(VkCommandBuffer, NvnState&, uint32_t, uint32_t, uint32_t, uint64_t, const TurfActorSnapshot&) {}
void end_pass(VkCommandBuffer) {}
void full_barrier(VkCommandBuffer, const char*) {}
void copy_t2t(VkCommandBuffer, NvnState&, const nvn_p_copy_tt&) {}
ReplayStateScope::ReplayStateScope(NvnState&, uint64_t*) {}
ReplayStateScope::~ReplayStateScope() = default;
void report_counter_write(uint64_t, uint64_t, uint64_t, uint64_t rec[2]) { rec[0] = 0, rec[1] = 0; }
TurfActorSnapshot replay_turf_actor() { return {}; }

// (vk_replay.cpp's timeline, faked: what a submission sent last signals, and what the GPU has done)
std::atomic<uint64_t> fake_sent{0}, fake_done{0};
uint64_t vk_timeline_sent() { return fake_sent.load(); }
uint64_t vk_timeline_completed() { return fake_done.load(); }

std::mutex log_mu;
std::vector<std::string> log_lines;
void logf(const char* fmt, ...) {   // (vk_main.cpp's: kept for the case to read)
    char b[1024];
    va_list a;
    va_start(a, fmt);
    std::vsnprintf(b, sizeof b, fmt, a);
    va_end(a);
    std::lock_guard lk(log_mu);
    log_lines.emplace_back(b);
}

// (vk_replay.cpp's: the uniform buffers' generations beside a state, the replay's map. The reference states' only: a list's
// are its own, so the engine never asks the replay's map, which a game thread would race the replay on)
std::set<const NvnState*> ref_states;
std::map<const NvnState*, std::array<uint64_t, 8>> ref_ubo;
std::atomic<int> asked_for_other{0};
uint64_t* ubo_gen_for(const NvnState& s) {
    if (!ref_states.count(&s)) asked_for_other++;
    return ref_ubo[&s].data();
}
std::atomic<uint64_t> fake_state_gen_base{0};
void state_gens_fresh(NvnState& s, uint64_t* ubo_gen) {
    const uint64_t v = fake_state_gen_base.fetch_add(1ull << 32, std::memory_order_relaxed) + (1ull << 32);
    s.bind_gen = v, s.rt_serial = v;
    for (int k = 0; k < kNvnStages; k++) s.tex_gen[k] = v, s.ssbo_gen[k] = v;
    for (int k = 0; k < 8; k++) ubo_gen[k] = v;
}
struct EngDrawRes {};
EngDrawRes* eng_draw_res_new() { return new EngDrawRes(); }
void eng_draw_res_reset(EngDrawRes*) {}
EngDrawPrev eng_draw_enter(EngDrawRes*, VkCommandBuffer, uint64_t, uint64_t, bool*) { return {}; }
void eng_draw_leave(const EngDrawPrev&) {}
void eng_draw_finish_cmd(VkCommandBuffer, EngDrawRes*, bool) {}
void eng_draw_event_signal(VkCommandBuffer, uint64_t, uint32_t, uint32_t) {}
} // namespace mkwvk

namespace mkwvk::engine {
uint64_t list_submit(MkwVkEngList* h, uint64_t) {
    if (!h) return 0;
    EngList* l = eng_list(h);
    const uint64_t v = l->frame_value;
    if (l->pin) {
        ctx_list_pin_submit(l->pin, v);
        l->pin = nullptr;
    }
    if (l->pool_in_flight) l->pool_in_flight->fetch_sub(1, std::memory_order_release);
    delete l;
    return v;
}
int wait(uint64_t, uint64_t) { return 1; }
} // namespace mkwvk::engine

namespace {
using namespace mkwvk;
using namespace mkwvk::engine;

const char* running = "";
void check(bool ok, const char* what) {
    if (ok) return;
    std::printf("FAIL: %s: %s\n", running, what);
    std::exit(1);
}

// ---- the fake driver: each pool's flags and users, each command buffer's pool, level and state
enum CbState { INITIAL, RECORDING, EXECUTABLE };
struct Cb {
    uint64_t pool;
    VkCommandBufferLevel level;
    CbState state = INITIAL;
};
struct Fake {
    std::mutex mu;
    uint64_t next = 0x1000;
    std::map<uint64_t, VkCommandPoolCreateFlags> pool_flags;
    std::map<uint64_t, std::set<std::thread::id>> pool_users;   // (every thread that made a call on the pool or its buffers)
    std::map<uint64_t, Cb> cbs;
    std::map<uint64_t, int> resets;   // (pool: its resets)
    int allocated = 0;
    std::vector<std::string> violations;
    void use(uint64_t pool) { pool_users[pool].insert(std::this_thread::get_id()); }
    void violation(const std::string& v) { violations.push_back(v); }
} fake;

template <class T>
uint64_t U(T h) {
    return (uint64_t)(uintptr_t)h;
}

VKAPI_ATTR VkResult VKAPI_CALL fake_create_pool(VkDevice d, const VkCommandPoolCreateInfo* ci, const VkAllocationCallbacks*,
                                                VkCommandPool* out) {
    std::lock_guard lk(fake.mu);
    if (d != dev.device) fake.violation("vkCreateCommandPool: not the renderer's device");
    if (ci->queueFamilyIndex != dev.queue_family) fake.violation("vkCreateCommandPool: not the renderer's queue family");
    const uint64_t p = fake.next++;
    fake.pool_flags[p] = ci->flags;
    fake.use(p);
    *out = (VkCommandPool)(uintptr_t)p;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL fake_allocate(VkDevice d, const VkCommandBufferAllocateInfo* ai, VkCommandBuffer* out) {
    std::lock_guard lk(fake.mu);
    if (d != dev.device) fake.violation("vkAllocateCommandBuffers: not the renderer's device");
    const uint64_t pool = U(ai->commandPool);
    if (!fake.pool_flags.count(pool)) fake.violation("vkAllocateCommandBuffers: no such pool");
    fake.use(pool);
    for (uint32_t i = 0; i < ai->commandBufferCount; i++) {
        const uint64_t c = fake.next++;
        fake.cbs[c] = Cb{pool, ai->level};
        out[i] = (VkCommandBuffer)(uintptr_t)c;
        fake.allocated++;
    }
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL fake_begin(VkCommandBuffer cb, const VkCommandBufferBeginInfo* bi) {
    std::lock_guard lk(fake.mu);
    auto it = fake.cbs.find(U(cb));
    if (it == fake.cbs.end()) {
        fake.violation("vkBeginCommandBuffer: no such command buffer");
        return VK_SUCCESS;
    }
    Cb& c = it->second;
    fake.use(c.pool);
    // (a pool made without VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT: only a buffer in its initial state may be begun)
    const bool resets = fake.pool_flags[c.pool] & VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    if (c.state == RECORDING || (c.state == EXECUTABLE && !resets)) fake.violation("vkBeginCommandBuffer: not in its initial state");
    if (c.level == VK_COMMAND_BUFFER_LEVEL_SECONDARY && !bi->pInheritanceInfo)
        fake.violation("vkBeginCommandBuffer: a secondary without inheritance");
    c.state = RECORDING;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL fake_end(VkCommandBuffer cb) {
    std::lock_guard lk(fake.mu);
    auto it = fake.cbs.find(U(cb));
    if (it == fake.cbs.end() || it->second.state != RECORDING) {
        fake.violation("vkEndCommandBuffer: not recording");
        return VK_SUCCESS;
    }
    fake.use(it->second.pool);
    it->second.state = EXECUTABLE;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL fake_reset_pool(VkDevice d, VkCommandPool pool, VkCommandPoolResetFlags) {
    std::lock_guard lk(fake.mu);
    if (d != dev.device) fake.violation("vkResetCommandPool: not the renderer's device");
    const uint64_t p = U(pool);
    fake.use(p);
    fake.resets[p]++;
    for (auto& [h, c] : fake.cbs) {
        if (c.pool != p) continue;
        if (c.state == RECORDING) fake.violation("vkResetCommandPool: a command buffer of it is recording");
        c.state = INITIAL;
    }
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL fake_destroy_pool(VkDevice, VkCommandPool pool, const VkAllocationCallbacks*) {
    std::lock_guard lk(fake.mu);
    fake.violation("vkDestroyCommandPool: pool " + std::to_string(U(pool)) + " destroyed while the device lives");
}

void no_violations() {
    std::lock_guard lk(fake.mu);
    for (const std::string& v : fake.violations) std::printf("violation: %s\n", v.c_str());
    check(fake.violations.empty(), "the fake driver saw calls a driver refuses");
}

uint64_t pool_of(VkCommandBuffer cb) {
    std::lock_guard lk(fake.mu);
    return fake.cbs.at(U(cb)).pool;
}
CbState state_of(VkCommandBuffer cb) {
    std::lock_guard lk(fake.mu);
    return fake.cbs.at(U(cb)).state;
}
int resets_of(uint64_t pool) {
    std::lock_guard lk(fake.mu);
    return fake.resets[pool];
}
int allocated() {
    std::lock_guard lk(fake.mu);
    return fake.allocated;
}

const MkwVkEngine& table() {
    const MkwVkEngine* live = engine_table();
    check(live != nullptr, "engine_table() returns the live v2 table once every v2 entry is populated");
    return *live;
}

MkwVkEngList* begin(uint64_t site, bool secondary = false) {
    const MkwVkEngListDesc d{site, secondary ? 1u : 0u, 0};
    MkwVkEngList* l = table().list_begin(&d);
    check(l != nullptr, "list_begin gives a list");
    return l;
}

// ---- the reference: the same binds as the replay's records, through op_apply
struct Ref {
    NvnState s{};
    Ref() { ref_states.insert(&s); }
    explicit Ref(const EngList& l) {
        ref_states.insert(&s);
        s.bind_gen = l.state.bind_gen;
        s.rt_serial = l.state.rt_serial;
        std::memcpy(s.tex_gen, l.state.tex_gen, sizeof s.tex_gen);
        std::memcpy(s.ssbo_gen, l.state.ssbo_gen, sizeof s.ssbo_gen);
        std::memcpy(ref_ubo[&s].data(), l.ubo_gen, sizeof l.ubo_gen);
    }
    ~Ref() { ref_states.erase(&s); }
    void buffers(uint32_t kind, int32_t stage, int32_t first, int32_t n, const MkwVkEngRange* r) {
        nvn_p_bind_bufs p{};
        p.ssbo = kind == MKWVK_ENG_STORAGE, p.stage = stage, p.first = first, p.n = n;
        for (int i = 0; i < n && i < 16; i++) p.r[i].address = r[i].address, p.r[i].size = r[i].size;
        check(op_apply(s, NOP_BIND_BUFS, (const uint8_t*)&p, sizeof p), "op_apply takes NOP_BIND_BUFS");
    }
    void handles(uint32_t kind, int32_t stage, int32_t first, int32_t n, const uint64_t* h) {
        nvn_p_bind_handles p{};
        p.stage = stage, p.first = first, p.n = n;
        for (int i = 0; i < n && i < 32; i++) p.h[i] = h[i];
        const uint32_t op = kind == MKWVK_ENG_TEXTURE ? NOP_BIND_TEX : kind == MKWVK_ENG_IMAGE ? NOP_BIND_IMG : NOP_BIND_SAMP;
        check(op_apply(s, op, (const uint8_t*)&p, sizeof p), "op_apply takes the handles' record");
    }
};

// (the list's bind state is the reference's: every binding, bind_gen and each stage's generations, the uniform ones beside it)
void same_binds(const EngList& l, Ref& r, const char* what) {
    const NvnState& a = l.state;
    const NvnState& b = r.s;
    const bool same = !std::memcmp(a.ubo, b.ubo, sizeof a.ubo) && !std::memcmp(a.ssbo, b.ssbo, sizeof a.ssbo) &&
                      !std::memcmp(a.tex, b.tex, sizeof a.tex) && !std::memcmp(a.samp, b.samp, sizeof a.samp) &&
                      !std::memcmp(a.img, b.img, sizeof a.img) && a.bind_gen == b.bind_gen &&
                      !std::memcmp(a.tex_gen, b.tex_gen, sizeof a.tex_gen) && !std::memcmp(a.ssbo_gen, b.ssbo_gen, sizeof a.ssbo_gen) &&
                      !std::memcmp(l.ubo_gen, ubo_gen_for(b), sizeof l.ubo_gen);
    if (!same)
        std::printf("list: bind_gen %llu, reference %llu\n", (unsigned long long)a.bind_gen, (unsigned long long)b.bind_gen);
    check(same, what);
}

void binds_reach_list_state() {
    const MkwVkEngine& e = table();
    check(e.version == MKWVK_ENGINE_VERSION && e.size == sizeof(MkwVkEngine), "the table's version and size");
    {
        std::lock_guard lk(log_mu);
        check(log_lines.size() == 1 && log_lines[0] == "vk: engine: table v2, groups: compute",
              "the table's line: vk: engine: table v2, groups: compute");
    }
    check(engine_group_on(0) && !engine_group_on(1) && !engine_group_on(64), "compute group enabled by default");
    MkwVkEngList* h = begin(0x80123456);
    EngList& l = *eng_list(h);
    const uint64_t base = l.state.bind_gen;
    check(base != 0 && l.state.rt_serial == base && l.state.tex_gen[0] == base && l.state.ssbo_gen[0] == base &&
              l.ubo_gen[5] == base,
          "list_begin takes fresh state generations");
    MkwVkEngList* h2 = begin(0x80123456);
    check(eng_list(h2)->state.bind_gen != base, "consecutive list_begin calls get distinct bind_gen bases");
    e.list_discard(h2);
    check(l.census_site == 0x80123456 && !l.secondary && l.cmd && l.owner, "the list as begun");
    check(state_of(l.cmd) == RECORDING, "the list's command buffer is recording");
    Ref ref(l);

    // (the brief's binds: two uniform buffers of stage 5 from slot 2, one texture of stage 0 at slot 1)
    const MkwVkEngRange r[2] = {{0x20001000, 0x100}, {0x20002000, 0x100000000ull}};
    const uint64_t th[1] = {0x7f00000001ull};
    e.bind_buffers(h, MKWVK_ENG_UNIFORM, 5, 2, 2, r);
    ref.buffers(MKWVK_ENG_UNIFORM, 5, 2, 2, r);
    e.bind_handles(h, MKWVK_ENG_TEXTURE, 0, 1, 1, th);
    ref.handles(MKWVK_ENG_TEXTURE, 0, 1, 1, th);
    check(l.state.ubo[5][2].addr == 0x20001000 && l.state.ubo[5][2].size == 0x100 && l.state.ubo[5][2].stage == 5 &&
              l.state.ubo[5][2].index == 2 && l.state.ubo[5][3].addr == 0x20002000 && l.state.ubo[5][3].size == 0x100000000ull,
          "state.ubo[5][2..3] hold the ranges");
    check(l.state.tex[0][1] == 0x7f00000001ull, "state.tex[0][1] holds the handle");
    check(ref.s.bind_gen == base + 3 && l.state.bind_gen == base + 3 && l.state.tex_gen[0] == base + 3 && l.ubo_gen[5] == base + 2,
          "bind_gen base+3, tex_gen[0] base+3, stage 5's uniform generation base+2");
    same_binds(l, ref, "the binds leave the state op_apply leaves");

    // (the same again: nothing moves; then every kind, a slot of -1 (the call's 0xffffffff), past its kind's length, a stage
    // out of range, a run past the end, as op_apply has them)
    e.bind_buffers(h, MKWVK_ENG_UNIFORM, 5, 2, 2, r);
    e.bind_handles(h, MKWVK_ENG_TEXTURE, 0, 1, 1, th);
    check(l.state.bind_gen == base + 3, "the same binds again move nothing");
    struct B {
        bool handles;
        uint32_t kind, stage, first, n;
    };
    const B calls[] = {{false, MKWVK_ENG_STORAGE, 1, 15, 1}, {false, MKWVK_ENG_STORAGE, 1, 16, 1},
                       {false, MKWVK_ENG_UNIFORM, 0, 0xffffffffu, 1}, {false, MKWVK_ENG_UNIFORM, 0, 0xffffffffu, 3},
                       {false, MKWVK_ENG_UNIFORM, 8, 0, 1}, {false, MKWVK_ENG_STORAGE, 7, 14, 4},
                       {true, MKWVK_ENG_IMAGE, 1, 31, 2}, {true, MKWVK_ENG_IMAGE, 1, 32, 1}, {true, MKWVK_ENG_SAMPLER, 5, 0, 3},
                       {true, MKWVK_ENG_SAMPLER, 2, 0xffffffffu, 2}, {true, MKWVK_ENG_TEXTURE, 9, 0, 1},
                       {true, MKWVK_ENG_TEXTURE, 4, 126, 4}, {true, MKWVK_ENG_SAMPLER, 5, 0, 3}};
    MkwVkEngRange rr[4];
    uint64_t hh[4];
    uint64_t v = 0x40000000;
    for (const B& c : calls) {
        for (int i = 0; i < 4; i++) rr[i] = {v += 0x1000, 0x10 + (uint64_t)i}, hh[i] = v + (uint64_t)i;
        if (c.handles) {
            e.bind_handles(h, c.kind, c.stage, c.first, c.n, hh);
            ref.handles(c.kind, (int32_t)c.stage, (int32_t)c.first, (int32_t)c.n, hh);
        } else {
            e.bind_buffers(h, c.kind, c.stage, c.first, c.n, rr);
            ref.buffers(c.kind, (int32_t)c.stage, (int32_t)c.first, (int32_t)c.n, rr);
        }
        same_binds(l, ref, "every kind's bind leaves the state op_apply leaves for its record");
    }
    // (a kind that is none binds nothing)
    const uint64_t g = l.state.bind_gen;
    e.bind_buffers(h, 2, 0, 0, 1, rr);
    e.bind_handles(h, 3, 0, 0, 1, hh);
    check(l.state.bind_gen == g, "a kind that is none binds nothing");
    same_binds(l, ref, "a kind that is none binds nothing");
    // (null list handles are safe no-ops)
    e.bind_buffers(nullptr, MKWVK_ENG_UNIFORM, 5, 2, 2, r);
    e.bind_handles(nullptr, MKWVK_ENG_TEXTURE, 0, 1, 1, th);
    e.list_end(nullptr);
    e.list_discard(nullptr);
    same_binds(l, ref, "null list handles leave live list state untouched");
    check(state_of(l.cmd) == RECORDING, "null list_end/list_discard leave live list recording");
    check(asked_for_other == 0, "the list's uniform generations are its own: the replay's map is never asked");

    e.list_end(h);
    check(state_of(l.cmd) == EXECUTABLE, "list_end ends the command buffer");
    no_violations();
}

void empty_parts_same_as_unset() {
    const char* v = std::getenv("RX_VK_ENGINE_PARTS");
    check(v != nullptr && !*v, "RX_VK_ENGINE_PARTS is set to empty");
    const MkwVkEngine& e = table();
    check(e.version == MKWVK_ENGINE_VERSION && e.size == sizeof(MkwVkEngine), "the table's version and size");
    {
        std::lock_guard lk(log_mu);
        check(log_lines.size() == 1 && log_lines[0] == "vk: engine: table v2, groups: compute",
              "empty RX_VK_ENGINE_PARTS logs the same table line as unset with no ignored warning");
    }
    check(engine_group_on(0) && !engine_group_on(1) && !engine_group_on(64),
          "empty RX_VK_ENGINE_PARTS matches unset groups_on");
    MkwVkEngList* h = begin(0x80123457);
    e.list_end(h);
    no_violations();
}

// (probes of the context an entry works in: a TLS_OBJECT is the thread's engine context's, a STREAM_OBJECT the list's)
TLS_OBJECT(probe_tls, int)
STREAM_OBJECT(probe_stream, int)

void two_lists_interleaved_one_thread() {
    const MkwVkEngine& e = table();
    MkwVkEngList* ha = begin(1);
    MkwVkEngList* hb = begin(2);
    EngList& a = *eng_list(ha);
    EngList& b = *eng_list(hb);
    check(a.owner && a.owner == b.owner && a.owner->kind == CtxKind::Direct, "one engine context for the thread's lists");
    check(a.cmd != b.cmd, "each list its own command buffer");
    Ref ra(a), rb(b);
    for (int k = 0; k < 16; k++) {
        const bool to_b = k & 1;
        const MkwVkEngRange r{0x1000000ull * (to_b ? 2 : 1) + (uint64_t)k * 0x100, 0x40};
        const uint64_t hv = (to_b ? 0xb000 : 0xa000) + (uint64_t)k;
        const uint32_t stage = to_b ? 1 : 3;
        e.bind_buffers(to_b ? hb : ha, k % 3 ? MKWVK_ENG_UNIFORM : MKWVK_ENG_STORAGE, stage, (uint32_t)k / 2, 1, &r);
        (to_b ? rb : ra).buffers(k % 3 ? MKWVK_ENG_UNIFORM : MKWVK_ENG_STORAGE, (int32_t)stage, k / 2, 1, &r);
        e.bind_handles(to_b ? hb : ha, MKWVK_ENG_SAMPLER, stage, (uint32_t)k, 1, &hv);
        (to_b ? rb : ra).handles(MKWVK_ENG_SAMPLER, (int32_t)stage, k, 1, &hv);
    }
    same_binds(a, ra, "list A's state holds only A's binds");
    same_binds(b, rb, "list B's state holds only B's binds");

    int* tls_a;
    int* stream_a;
    check(engine_list_of_ctx() == nullptr, "outside EngBind, engine_list_of_ctx() is null");
    {
        EngBind bind(a);
        check(engine_list_of_ctx() == &a, "inside A's entry, engine_list_of_ctx() is A");
        check(&ctx() == a.owner, "inside an entry the thread works in its engine context");
        check(&stream() == &a.stream, "inside A's entry the context's stream is A's");
        tls_a = &probe_tls();
        stream_a = &probe_stream();
        check(a.owner->slots[probe_tls_slot] == tls_a, "a TLS_OBJECT made in an entry is the engine context's");
        check(a.stream.slots[probe_stream_slot] == stream_a, "a STREAM_OBJECT made in A's entry is A's");
        {
            EngBind inner(b);   // (an entry of B inside A's: B's stream for its scope, A's after)
            check(engine_list_of_ctx() == &b, "inside nested B entry, engine_list_of_ctx() is B");
            check(&probe_tls() == tls_a, "B's entry has the same engine context");
            check(&probe_stream() != stream_a && b.stream.slots[probe_stream_slot] == &probe_stream(),
                  "a STREAM_OBJECT made in B's entry is B's");
        }
        check(engine_list_of_ctx() == &a, "back in A's entry, engine_list_of_ctx() is A");
        check(&probe_stream() == stream_a, "back in A's entry, A's stream");
    }
    check(engine_list_of_ctx() == nullptr, "after A's entry, engine_list_of_ctx() is null");
    {
        EngBind bind(b);
        check(engine_list_of_ctx() == &b, "inside B's entry, engine_list_of_ctx() is B");
        check(&probe_tls() == tls_a && &probe_stream() != stream_a, "B's entry: the context's TLS_OBJECT, B's STREAM_OBJECT");
    }
    check(engine_list_of_ctx() == nullptr, "after B's entry, engine_list_of_ctx() is null");
    check(ctx().kind == CtxKind::Thread && &stream() == &replay_stream(), "out of the entries, the thread's own context");
    check(probe_tls_made() == nullptr, "the thread's own context made no probe");
    check(a.owner->stream != &a.stream && a.owner->stream != &b.stream, "the engine context's stream is its own again");
    e.list_end(ha);
    e.list_end(hb);
    no_violations();
}

std::atomic<int> engine_ctx_objects_gone{0};
struct Gone {
    ~Gone() { engine_ctx_objects_gone++; }
};
TLS_OBJECT(probe_gone, Gone)

struct Meet {
    std::mutex mu;
    std::condition_variable cv;
    int arrived = 0;
    void arrive(int of) {
        std::unique_lock lk(mu);
        if (++arrived == of) cv.notify_all();
        cv.wait(lk, [&] { return arrived >= of; });
    }
};

void lists_on_threads_apart() {
    constexpr int kThreads = 6, kLists = 200;
    const MkwVkEngine& e = table();
    std::vector<EngList*> lists[kThreads];
    std::vector<uint64_t> pools[kThreads];
    DirectCtx* owners[kThreads]{};
    Meet started, done;
    std::vector<std::thread> ts;
    std::atomic<int> failures{0};
    for (int t = 0; t < kThreads; t++)
        ts.emplace_back([&, t] {
            started.arrive(kThreads);   // (every thread alive at once: no pool can pass from one to another)
            for (int i = 0; i < kLists; i++) {
                MkwVkEngList* h = begin((uint64_t)t << 32 | (uint64_t)i);
                EngList& l = *eng_list(h);
                const uint32_t stage = (uint32_t)(t + i) % 8, slot = (uint32_t)i % 16;
                const MkwVkEngRange r{(uint64_t)(t + 1) << 40 | (uint64_t)i << 8, 0x100 + (uint64_t)t};
                const uint64_t hv = (uint64_t)(t + 1) << 32 | (uint64_t)i;
                e.bind_buffers(h, MKWVK_ENG_UNIFORM, stage, slot, 1, &r);
                e.bind_handles(h, MKWVK_ENG_TEXTURE, stage, (uint32_t)i % 128, 1, &hv);
                {
                    EngBind bind(l);
                    probe_gone();   // (an object in the thread's engine context: gone when the thread ends)
                }
                e.list_end(h);
                lists[t].push_back(&l);
                pools[t].push_back(pool_of(l.cmd));
                if (owners[t] && owners[t] != l.owner) failures++;
                owners[t] = l.owner;
            }
            done.arrive(kThreads);   // (alive until every thread is done)
        });
    for (std::thread& t : ts) t.join();
    check(failures == 0, "one engine context for each thread's lists");
    check(engine_ctx_objects_gone == kThreads, "each thread's engine context freed at its end");
    std::set<DirectCtx*> distinct(owners, owners + kThreads);
    check(distinct.size() == kThreads, "each thread its own engine context");
    // (no list sees another's: each holds its own two binds and nothing else)
    for (int t = 0; t < kThreads; t++)
        for (int i = 0; i < kLists; i++) {
            const EngList& l = *lists[t][i];
            const int stage = (t + i) % 8, slot = i % 16;
            int ubos = 0, texs = 0;
            for (int s = 0; s < kNvnStages; s++) {
                for (int k = 0; k < 16; k++) ubos += l.state.ubo[s][k].addr != 0;
                for (int k = 0; k < 128; k++) texs += l.state.tex[s][k] != 0;
            }
            const bool own = ubos == 1 && texs == 1 && l.state.ubo[stage][slot].addr == ((uint64_t)(t + 1) << 40 | (uint64_t)i << 8) &&
                             l.state.ubo[stage][slot].size == 0x100 + (uint64_t)t &&
                             l.state.tex[stage][i % 128] == ((uint64_t)(t + 1) << 32 | (uint64_t)i) &&
                             (l.state.bind_gen & 0xFFFFFFFFull) == 2 && (l.state.bind_gen >> 32) != 0;
            check(own, "a list holds its own binds and no other list's");
        }
    // (each thread used only its own pools)
    std::map<uint64_t, int> pool_thread;
    for (int t = 0; t < kThreads; t++)
        for (uint64_t p : pools[t]) {
            auto [it, made] = pool_thread.emplace(p, t);
            check(made || it->second == t, "a pool's command buffers went to one thread");
        }
    {
        std::lock_guard lk(fake.mu);
        for (const auto& [p, users] : fake.pool_users) check(users.size() == 1, "every call on a pool came from one thread");
    }
    check(asked_for_other == 0, "no list asked the replay's uniform generations");
    no_violations();
}

void pool_reset_after_retire() {
    const MkwVkEngine& e = table();
    fake_sent = 4, fake_done = 0;   // (the next submission signals 5)
    MkwVkEngList* ha = begin(1);
    EngList& a = *eng_list(ha);
    check(a.frame_value == 5 && a.pool_slot == 5 % kFramesInFlight, "a list's frame value: the next submission's");
    const uint64_t pool = pool_of(a.cmd);
    const VkCommandBuffer cmd_a = a.cmd;
    e.list_end(ha);

    fake_sent = 7, fake_done = 4;   // (frame value 8: the same slot; the GPU short of 5)
    MkwVkEngList* hb = begin(2);
    const VkCommandBuffer cmd_b = eng_list(hb)->cmd;
    check(eng_list(hb)->frame_value == 8 && pool_of(cmd_b) == pool, "frame value 8 takes the same slot's pool");
    check(resets_of(pool) == 0 && cmd_b != cmd_a, "the pool is not reset before the timeline passes 5");
    e.list_discard(hb);
    check(state_of(cmd_b) == EXECUTABLE, "list_discard ends the command buffer");
    MkwVkEngList* hc = begin(3);
    check(resets_of(pool) == 0, "a discarded list does not let the pool reset before 5 either");
    e.list_discard(hc);

    fake_done = 5;   // (the GPU has done 5, but ha is still unsubmitted so the pool must not reset)
    MkwVkEngList* hx = begin(9);
    check(resets_of(pool) == 0 && eng_list(hx)->cmd != cmd_a,
          "the pool is not reset while an ended list has not been submitted");
    e.list_discard(hx);
    const int made = allocated();

    e.list_submit(ha, 0);
    MkwVkEngList* hd = begin(4);
    EngList& d = *eng_list(hd);
    check(resets_of(pool) == 1, "the pool is reset once ha is submitted and the timeline passes 5");
    check(allocated() == made && pool_of(d.cmd) == pool, "the reset pool's command buffers are taken again");
    MkwVkEngList* he = begin(5);   // (another list open on the same pool: no reset under it)
    check(resets_of(pool) == 1, "no reset while a list of the pool is open");
    e.list_discard(he);
    e.list_discard(hd);

    // (a discarded list returns its command buffer: begin and discard again and again, no command buffer more)
    for (int i = 0; i < 50; i++) e.list_discard(begin(6));
    check(allocated() == made, "a discarded list's command buffer returns to its pool");

    // (another frame value's slot is another pool, left alone)
    fake_sent = 5;   // (frame value 6)
    const int resets = resets_of(pool);
    MkwVkEngList* hf = begin(7);
    check(pool_of(eng_list(hf)->cmd) != pool && resets_of(pool) == resets, "another slot, another pool");
    e.list_end(hf);

    // (a secondary list: a secondary command buffer, begun with inheritance)
    MkwVkEngList* hs = begin(8, true);
    check(eng_list(hs)->secondary, "a secondary list");
    {
        std::lock_guard lk(fake.mu);
        check(fake.cbs.at(U(eng_list(hs)->cmd)).level == VK_COMMAND_BUFFER_LEVEL_SECONDARY, "a secondary command buffer");
    }
    e.list_end(hs);
    no_violations();
}

struct Case {
    const char* name;
    void (*run)();
};
const Case kCases[] = {{"binds_reach_list_state", binds_reach_list_state},
                       {"two_lists_interleaved_one_thread", two_lists_interleaved_one_thread},
                       {"lists_on_threads_apart", lists_on_threads_apart},
                       {"pool_reset_after_retire", pool_reset_after_retire},
                       {"empty_parts_same_as_unset", empty_parts_same_as_unset}};
} // namespace

namespace vkx {
PFN_vkCreateCommandPool vkCreateCommandPool = fake_create_pool;
PFN_vkDestroyCommandPool vkDestroyCommandPool = fake_destroy_pool;
PFN_vkAllocateCommandBuffers vkAllocateCommandBuffers = fake_allocate;
PFN_vkBeginCommandBuffer vkBeginCommandBuffer = fake_begin;
PFN_vkEndCommandBuffer vkEndCommandBuffer = fake_end;
PFN_vkResetCommandPool vkResetCommandPool = fake_reset_pool;
} // namespace vkx

int main(int argc, char** argv) {
    dev.device = (VkDevice)(uintptr_t)0xde71ce;
    dev.queue_family = 3;
    for (const Case& c : kCases) {
        if (argc != 2 || std::strcmp(argv[1], c.name) != 0) continue;
        running = c.name;
        c.run();
        std::printf("PASS: %s\n", c.name);
        return 0;
    }
    std::printf("FAIL: unknown case %s\n", argc == 2 ? argv[1] : "(none)");
    return 2;
}
