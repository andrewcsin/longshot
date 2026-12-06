// (longshot) The contexts the draw path's per-thread state lives in, their slots and the grace epoch (vk_direct_ctx.h). No
// Vulkan here: tests/test_direct_ctx.py compiles this file alone.
#include "vk_direct_ctx.h"

#include <cstdlib>
#include <mutex>
#include <vector>

namespace mkwvk {
void logf(const char* fmt, ...);   // (vk_main.cpp)

namespace {
// (the slots' deleters, taken during static initialization: constant-initialized, so ready whichever file takes one first)
void (*ctx_dels[kCtxSlots])(void*);
void (*stream_dels[kCtxSlots])(void*);
uint32_t ctx_used, stream_used;

uint32_t slot_new(void (*dels[])(void*), uint32_t& used, void (*del)(void*), const char* what) {
    if (used == kCtxSlots) {
        logf("vk: more than %u %s: raise kCtxSlots (vk_direct_ctx.h)", kCtxSlots, what);
        std::abort();
    }
    dels[used] = del;
    return used++;
}

// (each made object, last slot first, once: its slot emptied before it goes)
void slots_delete(void* slots[], void (*dels[])(void*), uint32_t used) {
    for (uint32_t i = used; i-- > 0;) {
        if (void* p = slots[i]) {
            slots[i] = nullptr;
            dels[i](p);
        }
    }
}

// (the live Direct contexts, which ctx_all_past asks; never freed, so a context freed at exit still finds them)
struct Live {
    std::mutex mu;
    std::vector<DirectCtx*> ctxs;
};
Live& live() {
    static Live* const l = new Live;
    return *l;
}
std::atomic<uint64_t> epoch{0};
} // namespace

uint32_t ctx_slot_new(void (*del)(void*)) { return slot_new(ctx_dels, ctx_used, del, "TLS_OBJECTs"); }
uint32_t stream_slot_new(void (*del)(void*)) { return slot_new(stream_dels, stream_used, del, "STREAM_OBJECTs"); }

StreamCtx::~StreamCtx() { slots_delete(slots, stream_dels, stream_used); }
DirectCtx::~DirectCtx() { slots_delete(slots, ctx_dels, ctx_used); }

StreamCtx& replay_stream() {
    static StreamCtx* const s = new StreamCtx;   // (never freed: its objects outlive every thread that used them)
    return *s;
}

DirectCtx& ctx_of_thread() {
    // (function-local: its initializer and destructor stay with their one use under COFF ThinLTO, as rec::t_arena's)
    struct Own {
        DirectCtx* c = nullptr;
        ~Own() {
            DirectCtx* dead = c;
            c = nullptr;
            if (t_ctx == dead) t_ctx = nullptr;   // (a Direct context the thread ended with bound is ctx_free's)
            delete dead;
        }
    };
    static thread_local Own own;
    if (!own.c) {
        own.c = new DirectCtx;
        own.c->stream = &replay_stream();
    }
    if (!t_ctx) t_ctx = own.c;   // (ctx() finds it without this call from now on)
    return *own.c;
}

DirectCtx* ctx_new() {
    DirectCtx* c = new DirectCtx;
    c->kind = CtxKind::Direct;
    c->stream = new StreamCtx;
    Live& l = live();
    std::lock_guard lk(l.mu);
    l.ctxs.push_back(c);
    return c;
}

void ctx_free(DirectCtx* c) {
    {
        Live& l = live();
        std::lock_guard lk(l.mu);
        std::erase(l.ctxs, c);
    }
    StreamCtx* s = c->stream;
    delete c;   // (the context's objects before the stream's they may use)
    delete s;
}

uint64_t ctx_epoch_advance() { return epoch.fetch_add(1) + 1; }

bool ctx_all_past(uint64_t e) {
    // (with CtxOp's fence: either this sees an op's start, or that op's lookups see what the retirement took out; an op that
    // read e itself read it with acquire, after the fetch_add that made it, so its lookups see the removal before it too)
    std::atomic_thread_fence(std::memory_order_seq_cst);
    Live& l = live();
    std::lock_guard lk(l.mu);
    for (const DirectCtx* c : l.ctxs)
        if (c->op_since.load(std::memory_order_acquire) < e) return false;
    return true;
}

CtxOp::CtxOp(DirectCtx& c) : held_(nullptr) {
    if (c.kind != CtxKind::Direct || c.op_since.load(std::memory_order_relaxed) != UINT64_MAX) return;
    c.op_since.store(epoch.load(std::memory_order_acquire), std::memory_order_relaxed);   // (acquire: ctx_all_past)
    std::atomic_thread_fence(std::memory_order_seq_cst);   // (the start seen before the op's first lookup: ctx_all_past)
    held_ = &c;
}

CtxOp::~CtxOp() {
    if (held_) held_->op_since.store(UINT64_MAX, std::memory_order_release);   // (the op's reads before a free)
}

} // namespace mkwvk
