// (longshot) The engine API (engine_api.h MkwVkEngine) over the renderer: its command lists and the state they bind
// (engine_list.h). The table is the renderer's only with RX_VK_ENGINE (vk_main.cpp). No game knowledge, no name of the console's
// graphics API. tests/test_engine_api.py runs it against a fake Vulkan.
#include "engine_list.h"

#include <algorithm>
#include <array>
#include <mutex>
#include <string>
#include <vector>

#include "cxx_escape.h"
#include "vk_internal.h"
#include "vk_state_apply.h"

namespace mkwvk::engine {
namespace {

/// The groups of the port RX_VK_ENGINE_PARTS may name, each the closed unit of a data-model change: its producers and every
/// consumer (EnginePortDesign §7.1). A step of the port that merges a group appends its name
constexpr std::array<const char*, 0> kGroups{};
static_assert(kGroups.size() <= 64);
uint64_t groups_on = 0;   // (bit g: kGroups[g] is on. Written once, before the table is handed out)

/// One of a thread's command pools: the command buffers of its lists whose frame value falls in its slot
struct Pool {
    VkCommandPool pool = VK_NULL_HANDLE;
    uint64_t retire = 0;   // (the highest frame value of a list ended from it since its reset: the GPU past it, it may reset)
    uint32_t open = 0;     // (its lists begun and not yet ended or discarded: no reset under them)
    std::vector<VkCommandBuffer> free[2], used[2];   // (by level, primary and secondary; free: in the initial state)
};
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
    if (!p.open && (!p.used[0].empty() || !p.used[1].empty()) && vk_timeline_completed() >= p.retire &&
        vkResetCommandPool(dev.device, p.pool, 0) == VK_SUCCESS) {
        for (int k = 0; k < 2; k++) {
            p.free[k].insert(p.free[k].end(), p.used[k].begin(), p.used[k].end());
            p.used[k].clear();
        }
        p.retire = 0;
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
    EngList* l = new EngList();
    state_gens_fresh(l->state, l->ubo_gen);
    l->cmd = cb;
    l->census_site = d ? d->census_site : 0;
    l->frame_value = value;
    l->pool_slot = slot;
    l->secondary = secondary;
    l->owner = t.ctx;
    p.open++;
    return reinterpret_cast<MkwVkEngList*>(l);
}

void list_end(MkwVkEngList* h) {
    if (!h) return;
    EngList& l = *eng_list(h);
    EngBind bind(l);
    vkEndCommandBuffer(l.cmd);
    Pool& p = pool_of(l);
    p.retire = std::max(p.retire, l.frame_value);
    p.open--;
}

void list_discard(MkwVkEngList* h) {
    if (!h) return;
    EngList* l = eng_list(h);
    {
        EngBind bind(*l);
        vkEndCommandBuffer(l->cmd);   // (never submitted: its command buffer is the pool's again at its next reset)
        pool_of(*l).open--;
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
                             bind_handles, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                             nullptr, nullptr};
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
