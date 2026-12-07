// tests/test_engine_compute.py's cases: compute recording entries on engine lists (gpu/vk/engine_api.cpp,
// gpu/vk/vk_state_apply.{h,cpp}, gpu/vk/vk_replay.cpp), compiled with gpu/vk/vk_direct_ctx.cpp, gpu/vk/vk_state_apply.cpp,
// gpu/vk/census.cpp, gpu/vk/draw_tuple.cpp and the replay cases cut from gpu/vk/vk_replay.cpp against a fake driver.
#include "engine_list.h"
#include "census.h"
#include "settings/settings.h"
#include "vk_draw.h"
#include "vk_internal.h"
#include "vk_state_apply.h"
#include "vk_xfer.h"

#include <array>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace mkwvk {

Device dev;
const MkwVkHost* host = nullptr;

std::atomic<uint64_t> fake_sent{0}, fake_done{0};
uint64_t vk_timeline_sent() { return fake_sent.load(); }
uint64_t vk_timeline_completed() { return fake_done.load(); }

std::mutex log_mu;
std::vector<std::string> log_lines;
void logf(const char* fmt, ...) {
    char b[1024];
    va_list a;
    va_start(a, fmt);
    std::vsnprintf(b, sizeof b, fmt, a);
    va_end(a);
    std::lock_guard lk(log_mu);
    log_lines.emplace_back(b);
}

LsSettings fake_settings{};
const LsSettings& settings_now() { return fake_settings; }
bool settings_start_ready() { return true; }
const LsSettings& settings_start() { return fake_settings; }

bool sim_turf_pools_on() { return true; }

struct CallEntry {
    std::string kind;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    uint32_t x = 0, y = 0, z = 0;
    uint64_t indirect = 0;
    uint64_t prog_serial = 0;
    uint64_t ubo0_addr = 0, ubo0_size = 0;
    uint64_t ssbo1_addr = 0, ssbo1_size = 0;
    uint64_t tex2 = 0, img0 = 0, samp2 = 0;
    uint64_t ubo5_gen = 0;
    uint64_t addr = 0, size = 0;
    std::vector<uint8_t> bytes;
    uint64_t src_gpu = 0, dst_gpu = 0;
    NVNcopyRegion sr{}, dr{};
    int32_t copy_flags = 0;
    bool turf_valid = false, turf_actor = false;
    float turf_pos[3]{};
};

std::vector<CallEntry> call_log;
bool inspect_dispatch_ctx = false;
const NvnState* expected_dispatch_state = nullptr;
const uint64_t* expected_dispatch_ubo_gen = nullptr;
uint64_t expected_census_site = 0;

const char* running = "";
void check(bool ok, const char* what) {
    if (ok) return;
    std::printf("FAIL: %s: %s\n", running, what);
    std::exit(1);
}

void dispatch(VkCommandBuffer cmd, NvnState& s, uint32_t x, uint32_t y, uint32_t z, uint64_t indirect,
              const TurfActorSnapshot& turf_actor) {
    if (inspect_dispatch_ctx) {
        check(&s == expected_dispatch_state, "dispatch receives list's NvnState");
        check(state_ubo_gen(s) == expected_dispatch_ubo_gen, "dispatch sees list's ubo_gen");
        const CensusCtx& c = ccx();
        check(c.owner == nullptr, "dispatch sets ccx().owner to nullptr");
        check(c.depth == (expected_census_site ? 1 : 0), "dispatch sets ccx().depth");
        if (expected_census_site) check(c.path[0] == expected_census_site, "dispatch sets ccx().path[0] to census_site");
        check(ctx().op_since.load(std::memory_order_relaxed) != UINT64_MAX, "dispatch runs inside CtxOp");
    }
    CallEntry e;
    e.kind = "dispatch";
    e.cmd = cmd;
    e.x = x, e.y = y, e.z = z, e.indirect = indirect;
    e.prog_serial = s.has_prog ? s.prog.serial : 0;
    e.ubo0_addr = s.ubo[5][0].addr, e.ubo0_size = s.ubo[5][0].size;
    e.ssbo1_addr = s.ssbo[5][1].addr, e.ssbo1_size = s.ssbo[5][1].size;
    e.tex2 = s.tex[5][2], e.img0 = s.img[5][0], e.samp2 = s.samp[5][2];
    const uint64_t* ug = state_ubo_gen(s);
    e.ubo5_gen = ug ? ug[5] : 0;
    e.turf_valid = turf_actor.valid;
    e.turf_actor = turf_actor.actor_turf;
    std::memcpy(e.turf_pos, turf_actor.position, sizeof e.turf_pos);
    call_log.push_back(std::move(e));
}

void end_pass(VkCommandBuffer cmd) {
    CallEntry e;
    e.kind = "end_pass";
    e.cmd = cmd;
    call_log.push_back(std::move(e));
}

void full_barrier(VkCommandBuffer cmd, const char* why) {
    CallEntry e;
    e.kind = "full_barrier";
    e.cmd = cmd;
    if (why) e.bytes.assign(why, why + std::strlen(why));
    call_log.push_back(std::move(e));
}

void copy_t2t(VkCommandBuffer cmd, NvnState&, const nvn_p_copy_tt& p) {
    CallEntry e;
    e.kind = "copy_t2t";
    e.cmd = cmd;
    e.src_gpu = p.src ? p.src->gpu : 0;
    e.dst_gpu = p.dst ? p.dst->gpu : 0;
    e.sr = p.sr;
    e.dr = p.dr;
    e.copy_flags = p.flags;
    call_log.push_back(std::move(e));
}

int guest_cpu_write(uint64_t gpu, const void* src, uint64_t n) {
    CallEntry e;
    e.kind = "guest_cpu_write";
    e.addr = gpu, e.size = n;
    const auto* p = static_cast<const uint8_t*>(src);
    e.bytes.assign(p, p + n);
    call_log.push_back(std::move(e));
    return host->gpu_write(gpu, src, n);
}

void memory_cpu_owned(uint64_t guest, uint64_t size) {
    CallEntry e;
    e.kind = "memory_cpu_owned";
    e.addr = guest, e.size = size;
    call_log.push_back(std::move(e));
}

// ---- Stubs for replay()'s cut cases from vk_replay.cpp ----
namespace engine {
uint64_t list_submit(MkwVkEngList*, uint64_t) { return 0; }
int wait(uint64_t, uint64_t) { return 1; }
} // namespace engine

namespace {
struct ReplayStream {
    ReplayStream() { state_gens_fresh(own_state, state_ubo_gen_arr.data()); }
    NvnState own_state;
    std::array<uint64_t, 8> state_ubo_gen_arr{};
    NvnState* cur_state = &own_state;
    uint64_t* cur_ubo_gen = state_ubo_gen_arr.data();
    uint64_t rec_cur_value = 1;
};
STREAM_OBJECT(rstream, ReplayStream)
NvnState state;
std::map<const NvnState*, std::array<uint64_t, 8>> q_ubo_gens;
std::atomic<uint64_t> state_gen_base{0};

std::map<int32_t, int64_t> st_barrier_flags;
std::mutex st_barrier_flags_mu;
int64_t st_barriers = 0;

struct OccRun {};
OccRun occ_close(NvnState&, bool) { return {}; }
void occ_reported(OccRun, uint64_t, uint64_t, bool, uint64_t) {}
bool dump_on() { return false; }
int dump_seq() { return 0; }
void skip_tail_before_dispatch(VkCommandBuffer&, const NvnState&) {}
void mesh_conv_at_barrier(VkCommandBuffer, const uint8_t*, const uint8_t*) {}

std::atomic<uint64_t> ts_anchor_ns{0};

TurfActorSnapshot capture_turf_actor() {
    TurfActorSnapshot snapshot;
    snapshot.actor_turf = sim_turf_pools_on();
    if (snapshot.actor_turf && host->turf_actor_position)
        snapshot.valid = host->turf_actor_position(snapshot.position) != 0;
    return snapshot;
}
} // namespace

const uint64_t* state_ubo_gen(const NvnState& s) {
    const ReplayStream& rs = rstream();
    if (&s == rs.cur_state) return rs.cur_ubo_gen;
    if (&s == &state) return rs.state_ubo_gen_arr.data();
    auto it = q_ubo_gens.find(&s);
    return it != q_ubo_gens.end() ? it->second.data() : nullptr;
}
uint64_t* ubo_gen_for(const NvnState& s) {
    ReplayStream& rs = rstream();
    if (&s == rs.cur_state) return rs.cur_ubo_gen;
    if (&s == &state) return rs.state_ubo_gen_arr.data();
    return q_ubo_gens[&s].data();
}
void state_gens_fresh(NvnState& s, uint64_t* ubo_gen) {
    const uint64_t base = state_gen_base.fetch_add(1ull << 32, std::memory_order_relaxed) + (1ull << 32);
    s.bind_gen = base, s.rt_serial = base;
    for (int k = 0; k < kNvnStages; k++) s.tex_gen[k] = base, s.ssbo_gen[k] = base;
    for (int k = 0; k < 8; k++) ubo_gen[k] = base;
}

#include "replay_cut.inc"

struct EngDrawRes {};
EngDrawRes* eng_draw_res_new() { return new EngDrawRes(); }
void eng_draw_res_reset(EngDrawRes*) {}
EngDrawPrev eng_draw_enter(EngDrawRes*, VkCommandBuffer, uint64_t, uint64_t, bool*) { return {}; }
void eng_draw_leave(const EngDrawPrev&) {}
void eng_draw_finish_cmd(VkCommandBuffer, EngDrawRes*, bool) {}
void eng_draw_event_signal(VkCommandBuffer, uint64_t, uint32_t, uint32_t) {}

} // namespace mkwvk

namespace {
using namespace mkwvk;
using namespace mkwvk::engine;

// ---- Fake guest window & host ----
alignas(16) uint8_t fake_guest[64 * 1024]{};
uint64_t fake_ticks_val = 1000000;
uint8_t* f_guest_base() { return fake_guest; }
uint64_t f_guest_size() { return sizeof fake_guest; }
uint64_t f_gpu_guest(uint64_t gpu) { return gpu < sizeof fake_guest ? gpu : 0; }
int f_gpu_write(uint64_t gpu, const void* src, uint64_t n) {
    if (gpu + n > sizeof fake_guest) return 0;
    std::memcpy(fake_guest + gpu, src, n);
    return 1;
}
uint64_t f_ticks() { return fake_ticks_val; }
int f_turf_actor_position(float pos[3]) {
    pos[0] = 10.0f, pos[1] = 20.0f, pos[2] = 30.0f;
    return 1;
}
MkwVkHost make_fake_host() {
    MkwVkHost h{};
    h.version = MKWVK_API_VERSION;
    h.guest_base = f_guest_base;
    h.guest_size = f_guest_size;
    h.gpu_guest = f_gpu_guest;
    h.gpu_write = f_gpu_write;
    h.ticks = f_ticks;
    h.turf_actor_position = f_turf_actor_position;
    return h;
}

// ---- Fake Vulkan driver (pool + cb lifecycle) ----
uint64_t next_handle = 0x1000;
std::map<uint64_t, uint64_t> cb_pool;
VKAPI_ATTR VkResult VKAPI_CALL fake_create_pool(VkDevice, const VkCommandPoolCreateInfo*, const VkAllocationCallbacks*,
                                                VkCommandPool* out) {
    *out = (VkCommandPool)(uintptr_t)next_handle++;
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL fake_allocate(VkDevice, const VkCommandBufferAllocateInfo* ai, VkCommandBuffer* out) {
    for (uint32_t i = 0; i < ai->commandBufferCount; i++) {
        uint64_t h = next_handle++;
        cb_pool[h] = (uint64_t)(uintptr_t)ai->commandPool;
        out[i] = (VkCommandBuffer)(uintptr_t)h;
    }
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL fake_begin(VkCommandBuffer, const VkCommandBufferBeginInfo*) { return VK_SUCCESS; }
VKAPI_ATTR VkResult VKAPI_CALL fake_end(VkCommandBuffer) { return VK_SUCCESS; }
VKAPI_ATTR VkResult VKAPI_CALL fake_reset_pool(VkDevice, VkCommandPool, VkCommandPoolResetFlags) { return VK_SUCCESS; }
VKAPI_ATTR void VKAPI_CALL fake_destroy_pool(VkDevice, VkCommandPool, const VkAllocationCallbacks*) {}

// ---- Helper to build NVN op records for replay_cut ----
void push_op(std::vector<uint8_t>& buf, uint32_t op, const void* payload, uint32_t payload_bytes) {
    const uint32_t sz = (8u + payload_bytes + 7u) & ~7u;
    const size_t at = buf.size();
    buf.resize(at + sz, 0);
    const nvn_op_hdr h{op, sz};
    std::memcpy(buf.data() + at, &h, sizeof h);
    if (payload_bytes) std::memcpy(buf.data() + at + 8, payload, payload_bytes);
}

void replay_ops(VkCommandBuffer cmd, NvnState& s, const uint8_t* p, const TurfActorSnapshot& turf_actor) {
    const uint8_t* end = nullptr;
    ReplayStream& rs = rstream();
    for (;;) {
        nvn_op_hdr h;
        std::memcpy(&h, p, sizeof h);
        if (h.op == NOP_END) return;
        const uint8_t* a = p + 8;
        const uint32_t avail = h.size - 8;
        if (!op_apply(s, h.op, a, avail)) {
            check(replay_compute_case(cmd, s, h, p, end, a, avail, turf_actor, rs), "unexpected op in replay_ops");
        }
        p += h.size;
    }
}

void seed_guest_objects() {
    std::memset(fake_guest, 0, sizeof fake_guest);
    nvn_prog p1{};
    p1.magic = NVN_MAGIC('P', 'R', 'O', 'G');
    p1.nstage = 1;
    p1.sd[0] = {0x12340000, 0x56780000};
    p1.serial = 42;
    std::memcpy(fake_guest + 0x1000, &p1, sizeof p1);

    nvn_prog p2{};
    p2.magic = NVN_MAGIC('P', 'R', 'O', 'G');
    p2.nstage = 1;
    p2.sd[0] = {0x99990000, 0xaaaa0000};
    p2.serial = 43;
    std::memcpy(fake_guest + 0x1200, &p2, sizeof p2);

    nvn_tex t1{};
    t1.magic = NVN_MAGIC('T', 'E', 'X', ' ');
    t1.d.target = 1, t1.d.format = 0x25, t1.d.width = 64, t1.d.height = 64, t1.d.depth = 1, t1.d.levels = 1;
    t1.gpu = 0x30000000;
    t1.serial = 100;
    std::memcpy(fake_guest + 0x2000, &t1, sizeof t1);

    nvn_tex t2{};
    t2.magic = NVN_MAGIC('T', 'E', 'X', ' ');
    t2.d.target = 1, t2.d.format = 0x25, t2.d.width = 64, t2.d.height = 64, t2.d.depth = 1, t2.d.levels = 1;
    t2.gpu = 0x40000000;
    t2.serial = 101;
    std::memcpy(fake_guest + 0x2200, &t2, sizeof t2);
}

void dispatch_uses_list_state() {
    seed_guest_objects();
    const MkwVkEngine& e = engine_table_raw();
    check(e.bind_program && e.dispatch && e.dispatch_indirect, "compute dispatch entries populated");

    // Put distinct state into replay_stream()'s rstream().cur_state
    NvnState replay_state{};
    uint64_t replay_ubo_gen[8]{};
    state_gens_fresh(replay_state, replay_ubo_gen);
    const nvn_p_bind_program rp{reinterpret_cast<const nvn_prog*>(fake_guest + 0x1200), 1 << 5};
    op_apply_bind_program(replay_state, rp);
    const MkwVkEngRange r_rep{0x90000, 0x80};
    apply_bind_buffers(replay_state, MKWVK_ENG_UNIFORM, 5, 0, 1, &r_rep, replay_ubo_gen);
    rstream().cur_state = &replay_state;
    rstream().cur_ubo_gen = replay_ubo_gen;
    NvnState replay_state_snap;
    std::memcpy(&replay_state_snap, &replay_state, sizeof replay_state);
    uint64_t replay_ubo_snap[8];
    std::memcpy(replay_ubo_snap, replay_ubo_gen, sizeof replay_ubo_gen);

    const MkwVkEngListDesc desc{0x80665580, 0, 0};
    MkwVkEngList* ha = e.list_begin(&desc);
    check(ha != nullptr, "list_begin succeeds");
    EngList& la = *eng_list(ha);

    e.bind_program(ha, 0x1000, 1 << 5);
    const MkwVkEngRange r_u{0x50000, 0x100};
    const MkwVkEngRange r_s{0x60000, 0x200};
    const uint64_t h_t = 0x7f00000001ull;
    e.bind_buffers(ha, MKWVK_ENG_UNIFORM, 5, 0, 1, &r_u);
    e.bind_buffers(ha, MKWVK_ENG_STORAGE, 5, 1, 1, &r_s);
    e.bind_handles(ha, MKWVK_ENG_TEXTURE, 5, 2, 1, &h_t);

    call_log.clear();
    inspect_dispatch_ctx = true;
    expected_dispatch_state = &la.state;
    expected_dispatch_ubo_gen = la.ubo_gen;
    expected_census_site = 0x80665580;

    e.dispatch(ha, 4, 2, 1);
    e.dispatch_indirect(ha, 0xabcdef00ull);

    inspect_dispatch_ctx = false;
    check(call_log.size() == 2, "two dispatch calls logged");
    check(call_log[0].cmd == la.cmd && call_log[0].x == 4 && call_log[0].y == 2 && call_log[0].z == 1 &&
              call_log[0].indirect == 0 && call_log[0].prog_serial == 42 && call_log[0].ubo0_addr == 0x50000 &&
              call_log[0].ssbo1_addr == 0x60000 && call_log[0].tex2 == h_t && call_log[0].turf_valid &&
              call_log[0].turf_actor && call_log[0].turf_pos[0] == 10.0f,
          "direct dispatch uses list A state and turf actor");
    check(call_log[1].cmd == la.cmd && call_log[1].x == 1 && call_log[1].y == 1 && call_log[1].z == 1 &&
              call_log[1].indirect == 0xabcdef00ull && call_log[1].prog_serial == 42,
          "indirect dispatch uses list A state");

    check(rstream().cur_state == &replay_state, "rstream().cur_state pointer untouched");
    check(rstream().cur_ubo_gen == replay_ubo_gen, "rstream().cur_ubo_gen pointer untouched");
    check(std::memcmp(&replay_state, &replay_state_snap, sizeof replay_state) == 0, "replay_state untouched");
    check(std::memcmp(replay_ubo_gen, replay_ubo_snap, sizeof replay_ubo_gen) == 0, "replay_ubo_gen untouched");
    check(la.owner->op_since.load(std::memory_order_relaxed) == UINT64_MAX, "CtxOp exited");

    e.list_discard(ha);
}

void same_calls_as_replay() {
    seed_guest_objects();
    const MkwVkEngine& e = engine_table_raw();
    check(e.bind_program && e.dispatch && e.dispatch_indirect && e.barrier && e.report_counter && e.copy_texture,
          "all recording entries populated");

    const MkwVkEngListDesc desc{0x80665580, 0, 0};
    MkwVkEngList* h = e.list_begin(&desc);
    check(h != nullptr, "list_begin succeeds");
    EngList& l = *eng_list(h);

    // 1. Run through replay()
    std::vector<uint8_t> rec;
    const nvn_p_bind_program bp{reinterpret_cast<const nvn_prog*>(fake_guest + 0x1000), 1 << 5};
    push_op(rec, NOP_BIND_PROGRAM, &bp, sizeof bp);
    nvn_p_bind_bufs bu{};
    bu.ssbo = 0, bu.stage = 5, bu.first = 0, bu.n = 1, bu.r[0] = {0x50000, 0x100};
    push_op(rec, NOP_BIND_BUFS, &bu, sizeof bu);
    nvn_p_bind_bufs bs{};
    bs.ssbo = 1, bs.stage = 5, bs.first = 1, bs.n = 1, bs.r[0] = {0x60000, 0x200};
    push_op(rec, NOP_BIND_BUFS, &bs, sizeof bs);
    nvn_p_bind_handles bt{};
    bt.stage = 5, bt.first = 2, bt.n = 1, bt.h[0] = 0x7f00000001ull;
    push_op(rec, NOP_BIND_TEX, &bt, sizeof bt);
    nvn_p_bind_handles bi{};
    bi.stage = 5, bi.first = 0, bi.n = 1, bi.h[0] = 0x8000000002ull;
    push_op(rec, NOP_BIND_IMG, &bi, sizeof bi);
    nvn_p_bind_handles bm{};
    bm.stage = 5, bm.first = 2, bm.n = 1, bm.h[0] = 0x9000000003ull;
    push_op(rec, NOP_BIND_SAMP, &bm, sizeof bm);
    const nvn_p_dispatch d1{8, 4, 2, 0};
    push_op(rec, NOP_DISPATCH, &d1, sizeof d1);
    const int32_t bar_flags = NVN_BARRIER_ORDER_FRAGMENTS_BIT | NVN_BARRIER_INVALIDATE_SHADER_BIT;
    push_op(rec, NOP_BARRIER, &bar_flags, sizeof bar_flags);
    const nvn_p_dispatch_indirect d2{0x70000};
    push_op(rec, NOP_DISPATCH_INDIRECT, &d2, sizeof d2);
    nvn_p_copy_tt ct{};
    ct.src = reinterpret_cast<const nvn_tex*>(fake_guest + 0x2000);
    ct.dst = reinterpret_cast<const nvn_tex*>(fake_guest + 0x2200);
    ct.sr = {0, 0, 0, 64, 64, 1};
    ct.dr = {0, 0, 0, 64, 64, 1};
    push_op(rec, NOP_COPY_T2T, &ct, sizeof ct);
    const nvn_p_counter rc{NVN_COUNTER_TYPE_TIMESTAMP, 0x3000};
    push_op(rec, NOP_REPORT_COUNTER, &rc, sizeof rc);
    push_op(rec, NOP_END, nullptr, 0);

    NvnState rs_state{};
    uint64_t rs_ubo[8]{};
    // Start replay state with identical generation base to list so ubo5_gen matches!
    rs_state.bind_gen = l.state.bind_gen;
    rs_state.rt_serial = l.state.rt_serial;
    std::memcpy(rs_state.tex_gen, l.state.tex_gen, sizeof rs_state.tex_gen);
    std::memcpy(rs_state.ssbo_gen, l.state.ssbo_gen, sizeof rs_state.ssbo_gen);
    std::memcpy(rs_ubo, l.ubo_gen, sizeof rs_ubo);
    rstream().cur_state = &rs_state;
    rstream().cur_ubo_gen = rs_ubo;

    call_log.clear();
    replay_ops(l.cmd, rs_state, rec.data(), capture_turf_actor());
    const std::vector<CallEntry> replay_log = call_log;
    uint8_t replay_counter_bytes[16];
    std::memcpy(replay_counter_bytes, fake_guest + 0x3000, 16);

    // 2. Run through engine_api.cpp
    std::memset(fake_guest + 0x3000, 0, 16);
    call_log.clear();
    e.bind_program(h, 0x1000, 1 << 5);
    const MkwVkEngRange ru{0x50000, 0x100}, rs_r{0x60000, 0x200};
    const uint64_t ht = 0x7f00000001ull, hi = 0x8000000002ull, hm = 0x9000000003ull;
    e.bind_buffers(h, MKWVK_ENG_UNIFORM, 5, 0, 1, &ru);
    e.bind_buffers(h, MKWVK_ENG_STORAGE, 5, 1, 1, &rs_r);
    e.bind_handles(h, MKWVK_ENG_TEXTURE, 5, 2, 1, &ht);
    e.bind_handles(h, MKWVK_ENG_IMAGE, 5, 0, 1, &hi);
    e.bind_handles(h, MKWVK_ENG_SAMPLER, 5, 2, 1, &hm);
    e.dispatch(h, 8, 4, 2);
    e.barrier(h, (uint32_t)bar_flags);
    e.dispatch_indirect(h, 0x70000);
    const NVNcopyRegion regs[2] = {{0, 0, 0, 64, 64, 1}, {0, 0, 0, 64, 64, 1}};
    e.copy_texture(h, 0x2000, 0x2200, regs, sizeof regs);
    e.report_counter(h, NVN_COUNTER_TYPE_TIMESTAMP, 0x3000);
    e.list_end(h);

    check(l.counters.size() == 1, "report_counter deferred until list submission");
    uint8_t zero_counter[16]{};
    check(std::memcmp(fake_guest + 0x3000, zero_counter, 16) == 0, "counter bytes not written before submit");
    for (const EngCounter& c : l.counters) {
        uint64_t rec[2];
        report_counter_write(c.type, c.address, c.samples_passed, rec);
    }

    check(call_log.size() == replay_log.size(), "same number of renderer calls as replay");
    for (size_t i = 0; i < replay_log.size(); i++) {
        const CallEntry& a = replay_log[i];
        const CallEntry& b = call_log[i];
        const bool eq = a.kind == b.kind && a.cmd == b.cmd && a.x == b.x && a.y == b.y && a.z == b.z &&
                        a.indirect == b.indirect && a.prog_serial == b.prog_serial && a.ubo0_addr == b.ubo0_addr &&
                        a.ubo0_size == b.ubo0_size && a.ssbo1_addr == b.ssbo1_addr && a.ssbo1_size == b.ssbo1_size &&
                        a.tex2 == b.tex2 && a.img0 == b.img0 && a.samp2 == b.samp2 && a.ubo5_gen == b.ubo5_gen &&
                        a.addr == b.addr && a.size == b.size && a.bytes == b.bytes && a.src_gpu == b.src_gpu &&
                        a.dst_gpu == b.dst_gpu && std::memcmp(&a.sr, &b.sr, sizeof a.sr) == 0 &&
                        std::memcmp(&a.dr, &b.dr, sizeof a.dr) == 0 && a.copy_flags == b.copy_flags &&
                        a.turf_valid == b.turf_valid && a.turf_actor == b.turf_actor &&
                        std::memcmp(a.turf_pos, b.turf_pos, sizeof a.turf_pos) == 0;
        check(eq, "each renderer call matches replay identically");
    }
    check(std::memcmp(fake_guest + 0x3000, replay_counter_bytes, 16) == 0, "counter bytes match replay");
}

void barrier_flags_map_as_replay() {
    const MkwVkEngine& e = engine_table_raw();
    check(e.barrier != nullptr, "barrier entry populated");
    const MkwVkEngListDesc desc{0x80665580, 0, 0};
    MkwVkEngList* h = e.list_begin(&desc);
    check(h != nullptr, "list_begin succeeds");
    const VkCommandBuffer cmd = eng_list(h)->cmd;

    const uint32_t bits_list[] = {
        0u,
        NVN_BARRIER_ORDER_PRIMITIVES_BIT,
        NVN_BARRIER_ORDER_FRAGMENTS_BIT,
        NVN_BARRIER_ORDER_FRAGMENTS_TILED_BIT,
        NVN_BARRIER_ORDER_INDIRECT_DATA_BIT,
        NVN_BARRIER_INVALIDATE_TEXTURE_BIT,
        NVN_BARRIER_INVALIDATE_SHADER_BIT,
        NVN_BARRIER_INVALIDATE_TEXTURE_DESCRIPTOR_BIT,
        NVN_BARRIER_INVALIDATE_ZCULL_BIT,
        0xffu,
        (uint32_t)NVN_BARRIER_BITS_LARGE,
    };
    NvnState s{};
    for (uint32_t bits : bits_list) {
        std::vector<uint8_t> rec;
        const int32_t b = (int32_t)bits;
        push_op(rec, NOP_BARRIER, &b, sizeof b);
        push_op(rec, NOP_END, nullptr, 0);

        call_log.clear();
        replay_ops(cmd, s, rec.data(), TurfActorSnapshot{});
        const std::vector<CallEntry> from_replay = call_log;

        call_log.clear();
        barrier_for(bits, cmd);
        const std::vector<CallEntry> from_helper = call_log;

        call_log.clear();
        e.barrier(h, bits);
        const std::vector<CallEntry> from_engine = call_log;

        check(from_replay.size() == 2 && from_replay[0].kind == "end_pass" && from_replay[1].kind == "full_barrier",
              "replay NOP_BARRIER emits end_pass + full_barrier");
        check(from_helper.size() == from_replay.size() && from_helper[0].kind == from_replay[0].kind &&
                  from_helper[1].kind == from_replay[1].kind && from_helper[1].bytes == from_replay[1].bytes,
              "barrier_for matches replay NOP_BARRIER");
        check(from_engine.size() == from_replay.size() && from_engine[0].kind == from_replay[0].kind &&
                  from_engine[1].kind == from_replay[1].kind && from_engine[1].bytes == from_replay[1].bytes,
              "engine barrier matches replay NOP_BARRIER");
    }
    e.list_discard(h);
    check(st_barriers > 0, "replay NOP_BARRIER incremented st_barriers");
}

void events_append_to_list() {
    seed_guest_objects();
    const MkwVkEngine& e = engine_table_raw();
    check(e.event_signal && e.event_wait, "event_signal and event_wait populated");
    const MkwVkEngListDesc desc{0x80665580, 0, 0};
    MkwVkEngList* h = e.list_begin(&desc);
    check(h != nullptr, "list_begin succeeds");
    EngList& l = *eng_list(h);

    e.bind_program(h, 0x1000, 1 << 5);
    e.dispatch(h, 1, 1, 1);
    const MkwVkEngEvent ev1{0x70001000ull, 1u, 0u};
    e.event_signal(h, &ev1);
    e.barrier(h, NVN_BARRIER_ORDER_FRAGMENTS_BIT);
    const MkwVkEngEvent ev2{0x70002000ull, 2u, 1u};
    e.event_wait(h, &ev2);
    const MkwVkEngEvent ev3{0x70003000ull, 3u, 0u};
    e.event_signal(h, &ev3);

    check(l.events.size() == 3, "three events appended to l.events");
    check(l.events[0].kind != l.events[1].kind && l.events[0].kind == l.events[2].kind,
          "signal and wait have distinct kinds");
    check(l.events[0].e.address == 0x70001000ull && l.events[0].e.value == 1u && l.events[0].e.mode == 0u,
          "event 0 fields match");
    check(l.events[1].e.address == 0x70002000ull && l.events[1].e.value == 2u && l.events[1].e.mode == 1u,
          "event 1 fields match");
    check(l.events[2].e.address == 0x70003000ull && l.events[2].e.value == 3u && l.events[2].e.mode == 0u,
          "event 2 fields match");
    check(l.events[0].position < l.events[1].position && l.events[1].position < l.events[2].position,
          "event positions increase across recorded operations");

    e.list_discard(h);
}

struct Case {
    const char* name;
    void (*run)();
};
const Case kCases[] = {
    {"dispatch_uses_list_state", dispatch_uses_list_state},
    {"same_calls_as_replay", same_calls_as_replay},
    {"barrier_flags_map_as_replay", barrier_flags_map_as_replay},
    {"events_append_to_list", events_append_to_list},
};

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
    const MkwVkHost fake_host = make_fake_host();
    host = &fake_host;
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
