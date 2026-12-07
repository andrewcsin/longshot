// (longshot) The engine API (engine_api.h MkwVkEngine) over the renderer: its command lists and the state they bind
// (engine_list.h). The table is the renderer's only with RX_VK_ENGINE (vk_main.cpp). No game knowledge, no name of the console's
// graphics API. tests/test_engine_api.py runs it against a fake Vulkan.
#include "engine_list.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "census.h"
#include "cxx_escape.h"
#include "vk_draw.h"
#include "vk_internal.h"
#include "vk_state_apply.h"
#include "vk_xfer.h"

namespace mkwvk::engine {
namespace {

/// The groups of the port RX_VK_ENGINE_PARTS may name, each the closed unit of a data-model change: its producers and every
/// consumer (EnginePortDesign §7.1). A step of the port that merges a group appends its name
constexpr std::array<const char*, 1> kGroups{"compute"};
static_assert(kGroups.size() <= 64);
uint64_t groups_on = 0;   // (bit g: kGroups[g] is on. Written once, before the table is handed out)

/// One of a thread's command pools: the command buffers of its lists whose frame value falls in its slot
struct Pool {
    VkCommandPool pool = VK_NULL_HANDLE;
    EngDrawRes* draw_res = nullptr;
    std::atomic<uint64_t> retire{0};     // (highest timeline value of a list ended/submitted since its reset)
    uint32_t open = 0;                   // (its lists begun and not yet ended or discarded: no reset under them)
    std::atomic<uint32_t> in_flight{0};  // (submitted lists whose vkQueueSubmit2 has not finished yet: no reset while > 0)
    std::vector<VkCommandBuffer> free[2], used[2];   // (by level, primary and secondary; free: in the initial state)
};
std::atomic<uint64_t> next_list_id{1};

struct EngDrawScope {
    EngDrawPrev prev;
    explicit EngDrawScope(EngList& l)
        : prev(eng_draw_enter(l.draw_res, l.cmd, l.frame_value, l.list_id, &l.work_since_barrier)) {}
    ~EngDrawScope() { eng_draw_leave(prev); }
    EngDrawScope(const EngDrawScope&) = delete;
    EngDrawScope& operator=(const EngDrawScope&) = delete;
};

void atomic_max(std::atomic<uint64_t>& dst, uint64_t v) {
    uint64_t cur = dst.load(std::memory_order_relaxed);
    while (cur < v && !dst.compare_exchange_weak(cur, v, std::memory_order_release, std::memory_order_relaxed)) {}
}
struct Pools {
    Pool slot[kFramesInFlight];
};

/// The pools of the threads that ended, for the next thread that begins a list: a thread's end makes no driver call, and there
/// are never more pools than the most threads that had lists at once. (Never freed: a thread may end after the statics go)
std::mutex& spare_mu() {
    static std::mutex* const m = new std::mutex;
    return *m;
}
std::vector<Pools*>& spare() {
    static std::vector<Pools*>* const v = new std::vector<Pools*>;
    return *v;
}

/// The calling thread's engine context and pools: made at its first list or entry. At its end the context is freed and the
/// pools are spares
struct EngThread {
    DirectCtx* ctx = nullptr;
    Pools* pools = nullptr;
};
constinit thread_local EngThread* t_eng = nullptr;

EngThread& eng_thread_make() {
    // (function-local, as vk_direct_ctx.cpp's ctx_of_thread: its initializer and destructor stay with this one use)
    struct Own {
        EngThread t;
        ~Own() {
            t_eng = nullptr;
            if (t_eng_ctx == t.ctx) t_eng_ctx = nullptr;
            if (t.pools) {
                std::lock_guard lk(spare_mu());
                spare().push_back(t.pools);
            }
            if (t.ctx) ctx_free(t.ctx);
        }
    };
    static thread_local Own own;
    if (!own.t.ctx) own.t.ctx = ctx_new();
    t_eng = &own.t;
    t_eng_ctx = own.t.ctx;
    return own.t;
}

EngThread& eng_thread() {
    EngThread* t = t_eng;
    return t ? *t : eng_thread_make();
}

Pools& thread_pools(EngThread& t) {
    if (!t.pools) {
        std::lock_guard lk(spare_mu());
        if (!spare().empty()) t.pools = spare().back(), spare().pop_back();
    }
    if (!t.pools) t.pools = new Pools;
    return *t.pools;
}

/// The frame value of a list begun now: the next value a submission signals. (E1's submission of the engine's own lists gives
/// the value it signals in its place)
uint64_t frame_value_now() { return vk_timeline_sent() + 1; }

/// A command buffer of the level from the pool (made at its first use), in the initial state; null when the driver gives none.
/// The pool is reset first when none of its lists is open and the GPU has passed the last one ended from it
VkCommandBuffer take(Pool& p, bool secondary) {
    if (!p.pool) {
        VkCommandPoolCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        ci.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;   // (a list's command buffer lives one frame)
        ci.queueFamilyIndex = dev.queue_family;
        if (vkCreateCommandPool(dev.device, &ci, nullptr, &p.pool) != VK_SUCCESS) {
            p.pool = VK_NULL_HANDLE;
            return VK_NULL_HANDLE;
        }
    }
    if (!p.open && p.in_flight.load(std::memory_order_acquire) == 0 && (!p.used[0].empty() || !p.used[1].empty()) &&
        vk_timeline_completed() >= p.retire.load(std::memory_order_acquire) &&
        vkResetCommandPool(dev.device, p.pool, 0) == VK_SUCCESS) {
        for (int k = 0; k < 2; k++) {
            p.free[k].insert(p.free[k].end(), p.used[k].begin(), p.used[k].end());
            p.used[k].clear();
        }
        p.retire.store(0, std::memory_order_relaxed);
        if (p.draw_res) eng_draw_res_reset(p.draw_res);
    }
    std::vector<VkCommandBuffer>& free = p.free[secondary];
    VkCommandBuffer cb = VK_NULL_HANDLE;
    if (!free.empty()) {
        cb = free.back();
        free.pop_back();
    } else {
        VkCommandBufferAllocateInfo ai{};
        ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        ai.commandPool = p.pool;
        ai.level = secondary ? VK_COMMAND_BUFFER_LEVEL_SECONDARY : VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = 1;
        if (vkAllocateCommandBuffers(dev.device, &ai, &cb) != VK_SUCCESS) return VK_NULL_HANDLE;
    }
    p.used[secondary].push_back(cb);   // (back to free at the pool's reset, whether the list ends, is discarded or fails)
    return cb;
}

/// The pool a list's command buffer came from: the calling thread's, which began it
Pool& pool_of(const EngList& l) { return t_eng->pools->slot[l.pool_slot]; }

MkwVkEngList* list_begin(const MkwVkEngListDesc* d) {
    EngThread& t = eng_thread();
    Pools& pools = thread_pools(t);
    const uint64_t value = frame_value_now();
    const uint8_t slot = (uint8_t)(value % kFramesInFlight);
    const bool secondary = d && d->secondary;
    Pool& p = pools.slot[slot];
    const VkCommandBuffer cb = take(p, secondary);
    if (!cb) return nullptr;
    // (a secondary is begun outside any rendering here: E2's secondaries inside their caller's rendering give its formats)
    VkCommandBufferInheritanceInfo inherit{};
    inherit.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO;
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    bi.pInheritanceInfo = secondary ? &inherit : nullptr;
    if (vkBeginCommandBuffer(cb, &bi) != VK_SUCCESS) return nullptr;
    if (!p.draw_res) p.draw_res = eng_draw_res_new();
    EngList* l = new EngList();
    state_gens_fresh(l->state, l->ubo_gen);
    l->cmd = cb;
    l->census_site = d ? d->census_site : 0;
    l->frame_value = value;
    l->pool_slot = slot;
    l->secondary = secondary;
    l->owner = t.ctx;
    l->pool_retire = &p.retire;
    l->pool_in_flight = &p.in_flight;
    l->draw_res = p.draw_res;
    l->list_id = next_list_id.fetch_add(1, std::memory_order_relaxed);
    l->pin = ctx_list_pin_begin();
    l->open = true;
    p.open++;
    p.in_flight.fetch_add(1, std::memory_order_acq_rel);
    return reinterpret_cast<MkwVkEngList*>(l);
}

void list_end(MkwVkEngList* h) {
    if (!h) return;
    EngList& l = *eng_list(h);
    if (!t_eng || !t_eng->pools || t_eng->ctx != l.owner) {
        logf("vk: engine: list_end called off owner thread");
        return;
    }
    EngBind bind(l);
    {
        EngDrawScope draw_scope(l);
        eng_draw_finish_cmd(l.cmd, l.draw_res, l.has_work);
    }
    vkEndCommandBuffer(l.cmd);
    Pool& p = pool_of(l);
    atomic_max(p.retire, l.frame_value);
    if (l.open) {
        l.open = false;
        p.open--;
    }
}

void list_discard(MkwVkEngList* h) {
    if (!h) return;
    EngList* l = eng_list(h);
    if (!t_eng || !t_eng->pools || t_eng->ctx != l->owner) {
        logf("vk: engine: list_discard called off owner thread");
        return;
    }
    {
        EngBind bind(*l);
        if (l->open) {
            vkEndCommandBuffer(l->cmd);   // (never submitted: its command buffer is the pool's again at its next reset)
            pool_of(*l).open--;
            l->open = false;
        }
    }
    if (l->pool_in_flight) l->pool_in_flight->fetch_sub(1, std::memory_order_release);
    if (l->pin) {
        ctx_list_pin_discard(l->pin);
        l->pin = nullptr;
    }
    delete l;
}

// (the ABI's unsigned stage, slot and count are the records' signed ones bit for bit: a slot of 0xffffffff is -1, which binds
// nothing, as the replay's records have it)
void bind_buffers(MkwVkEngList* h, uint32_t kind, uint32_t stage, uint32_t first, uint32_t n, const MkwVkEngRange* r) {
    if (!h) return;
    EngList& l = *eng_list(h);
    EngBind bind(l);
    apply_bind_buffers(l.state, kind, (int32_t)stage, (int32_t)first, (int32_t)n, r, l.ubo_gen);
}

void bind_handles(MkwVkEngList* h, uint32_t kind, uint32_t stage, uint32_t first, uint32_t n, const uint64_t* hv) {
    if (!h) return;
    EngList& l = *eng_list(h);
    EngBind bind(l);
    apply_bind_handles(l.state, kind, (int32_t)stage, (int32_t)first, (int32_t)n, hv);
}

STREAM_OBJECT(list_op_pos, uint32_t)
uint32_t next_op_pos() { return list_op_pos()++; }

template <class T>
const T* guest_obj(uint64_t addr) {
    if (!addr || !host || !host->guest_base || !host->guest_size) return nullptr;
    const uint64_t gsz = host->guest_size();
    if (addr > gsz || gsz - addr < sizeof(T)) return nullptr;
    return reinterpret_cast<const T*>(host->guest_base() + addr);
}

struct EngCensusScope {
    CensusCtx& c;
    uint64_t path[4];
    uint8_t depth;
    const void* owner;
    explicit EngCensusScope(uint64_t site) : c(ccx()), depth(c.depth), owner(c.owner) {
        std::copy(c.path, c.path + 4, path);
        c.path[0] = site;
        c.path[1] = c.path[2] = c.path[3] = 0;
        c.depth = site ? 1 : 0;
        c.owner = nullptr;
    }
    ~EngCensusScope() {
        std::copy(path, path + 4, c.path);
        c.depth = depth;
        c.owner = owner;
    }
    EngCensusScope(const EngCensusScope&) = delete;
    EngCensusScope& operator=(const EngCensusScope&) = delete;
};

void run_dispatch(EngList& l, uint32_t x, uint32_t y, uint32_t z, uint64_t indirect) {
    EngBind bind(l);
    l.has_work = true;
    EngDrawScope draw_scope(l);
    next_op_pos();
    if (!l.state.render_enabled) return;
    CtxOp op(ctx());
    ReplayStateScope state_scope(l.state, l.ubo_gen);
    EngCensusScope census_scope(l.census_site);
    ::mkwvk::dispatch(l.cmd, l.state, x, y, z, indirect, replay_turf_actor());
}

void bind_program(MkwVkEngList* h, uint64_t program_object, uint32_t stages) {
    if (!h) return;
    EngList& l = *eng_list(h);
    EngBind bind(l);
    const nvn_p_bind_program p{guest_obj<nvn_prog>(program_object), (int32_t)stages};
    op_apply_bind_program(l.state, p);
}

void eng_dispatch(MkwVkEngList* h, uint32_t x, uint32_t y, uint32_t z) {
    if (!h) return;
    run_dispatch(*eng_list(h), x, y, z, 0);
}

void dispatch_indirect(MkwVkEngList* h, uint64_t address) {
    if (!h) return;
    run_dispatch(*eng_list(h), 1, 1, 1, address);
}

void barrier(MkwVkEngList* h, uint32_t flags) {
    if (!h) return;
    EngList& l = *eng_list(h);
    EngBind bind(l);
    l.has_work = true;
    EngDrawScope draw_scope(l);
    next_op_pos();
    CtxOp op(ctx());
    barrier_for(flags, l.cmd);
}

void event_signal(MkwVkEngList* h, const MkwVkEngEvent* e) {
    if (!h || !e) return;
    EngList& l = *eng_list(h);
    EngBind bind(l);
    l.events.push_back({kEngEventSignal, *e, next_op_pos()});
    if (e->mode == 0 && e->address) {
        l.has_work = true;
        EngDrawScope draw_scope(l);
        eng_draw_event_signal(l.cmd, e->address, e->value, e->mode);
    }
}

void event_wait(MkwVkEngList* h, const MkwVkEngEvent* e) {
    if (!h || !e) return;
    EngList& l = *eng_list(h);
    EngBind bind(l);
    l.events.push_back({kEngEventWait, *e, next_op_pos()});
}

void report_counter(MkwVkEngList* h, uint32_t type, uint64_t address) {
    if (!h) return;
    EngList& l = *eng_list(h);
    EngBind bind(l);
    next_op_pos();
    uint64_t rec[2];
    report_counter_write(type, address, l.state.samples_passed, rec);
}

void copy_texture(MkwVkEngList* h, uint64_t src_object, uint64_t dst_object, const void* regions, uint32_t region_bytes) {
    if (!h) return;
    EngList& l = *eng_list(h);
    EngBind bind(l);
    next_op_pos();
    nvn_p_copy_tt p{};
    if (regions) {
        if (region_bytes == sizeof p) {
            std::memcpy(&p, regions, sizeof p);
        } else if (region_bytes == sizeof p - offsetof(nvn_p_copy_tt, sv)) {
            std::memcpy(&p.sv, regions, region_bytes);
        } else if (region_bytes == 2 * sizeof(NVNcopyRegion)) {
            std::memcpy(&p.sr, regions, sizeof p.sr);
            std::memcpy(&p.dr, static_cast<const uint8_t*>(regions) + sizeof p.sr, sizeof p.dr);
        } else if (region_bytes == sizeof(NVNcopyRegion)) {
            std::memcpy(&p.sr, regions, sizeof p.sr);
            p.dr = p.sr;
        }
    }
    if (const nvn_tex* src = guest_obj<nvn_tex>(src_object)) p.src = src;
    if (const nvn_tex* dst = guest_obj<nvn_tex>(dst_object)) p.dst = dst;
    if (!p.src || !p.dst) return;
    l.has_work = true;
    EngDrawScope draw_scope(l);
    CtxOp op(ctx());
    copy_t2t(l.cmd, l.state, p);
}

/// RX_VK_ENGINE_PARTS into groups_on (unset or empty: every group), each name it gives that is no group logged; the groups on, as text
std::string read_parts() {
    const char* v = getenv("RX_VK_ENGINE_PARTS");
    groups_on = 0;
    if (!v || !*v) {
        groups_on = kGroups.size() == 64 ? ~0ull : (1ull << kGroups.size()) - 1;
    } else {
        for (const char* a = v; *a;) {
            const char* b = a;
            while (*b && *b != ',') b++;
            std::string name(a, b);
            name.erase(0, name.find_first_not_of(" \t"));
            name.erase(name.find_last_not_of(" \t") + 1);
            a = *b ? b + 1 : b;
            if (name.empty()) continue;
            uint32_t g = 0;
            bool known = false;
            for (const char* group : kGroups) {
                if ((known = name == group)) break;
                g++;
            }
            if (known) groups_on |= 1ull << g;
            else logf("vk: engine: RX_VK_ENGINE_PARTS names %s, which is no group of the port: ignored", name.c_str());
        }
    }
    std::string on;
    uint32_t g = 0;
    for (const char* known : kGroups) {
        if (groups_on >> g++ & 1) on += (on.empty() ? "" : ", ") + std::string(known);
    }
    return on.empty() ? "(none)" : on;
}

} // namespace

DirectCtx& eng_ctx_make() { return *eng_thread_make().ctx; }

EngList* engine_list_of_ctx() { return t_eng_list; }

bool engine_group_on(uint32_t group) { return group < 64 && (groups_on >> group & 1); }

const MkwVkEngine& engine_table_raw() {
    static const MkwVkEngine table = [] {
        static MkwVkEngine t{MKWVK_ENGINE_VERSION, sizeof(MkwVkEngine), list_begin, list_end, list_discard, bind_buffers,
                             bind_handles, bind_program, eng_dispatch, dispatch_indirect, barrier, event_signal, event_wait,
                             report_counter, copy_texture, list_submit, wait};
        // (each entry's exceptions said and stopped on, not left to the game's Rust: renderer_guard.h's rule for the table)
#define MKWVK_ENGINE_GUARD(m) cxx_escape::Entry<&MkwVkEngine::m>::wrap(t, "engine." #m)
        MKWVK_ENGINE_GUARD(list_begin);
        MKWVK_ENGINE_GUARD(list_end);
        MKWVK_ENGINE_GUARD(list_discard);
        MKWVK_ENGINE_GUARD(bind_buffers);
        MKWVK_ENGINE_GUARD(bind_handles);
        MKWVK_ENGINE_GUARD(bind_program);
        MKWVK_ENGINE_GUARD(dispatch);
        MKWVK_ENGINE_GUARD(dispatch_indirect);
        MKWVK_ENGINE_GUARD(barrier);
        MKWVK_ENGINE_GUARD(event_signal);
        MKWVK_ENGINE_GUARD(event_wait);
        MKWVK_ENGINE_GUARD(report_counter);
        MKWVK_ENGINE_GUARD(copy_texture);
        MKWVK_ENGINE_GUARD(list_submit);
        MKWVK_ENGINE_GUARD(wait);
#undef MKWVK_ENGINE_GUARD
        const std::string on = read_parts();
        logf("vk: engine: table v%d, groups: %s", MKWVK_ENGINE_VERSION, on.c_str());
        return t;
    }();
    return table;
}

const MkwVkEngine* engine_table() {
    const MkwVkEngine& t = engine_table_raw();
    if (!t.bind_program || !t.dispatch || !t.dispatch_indirect || !t.barrier || !t.event_signal || !t.event_wait ||
        !t.report_counter || !t.copy_texture || !t.list_submit || !t.wait) {
        return nullptr;
    }
    return &t;
}

} // namespace mkwvk::engine
