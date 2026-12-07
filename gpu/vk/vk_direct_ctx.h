// (longshot) The context the draw path's per-thread state lives in (DirectCtx): the calling thread's own, or the one it bound
// (CtxBind). A context's objects are its slots, made on their first use there (TLS_OBJECT); the objects of the stream it
// translates are the slots of its stream block (StreamCtx, STREAM_OBJECT). Every thread's own context has the replay's stream
// block, so the replay keeps its state where it was; a Direct context (ctx_new) has one of its own and is freed by ctx_free,
// never by the end of a thread that bound it. An access is two dependent loads (the thread's context, the slot) and a null
// check: no thread_local with a constructor or destructor, whose every use llvm-mingw sends through the file's TLS init
// function (~2.4% of the replay thread on a Ryzen 9 3900X in Kokiri Forest, HOS_SAMPLE).
//
// The grace epoch: what a retirement takes out of a shared table is freed once ctx_all_past(ctx_epoch_advance()) holds, when
// no Direct context is still in an op (CtxOp) begun before it, which could still hold it. A thread's own context never holds
// an epoch, so the replay frees as it did.
#pragma once
#include <atomic>
#include <cstdint>

namespace mkwvk {

inline constexpr uint32_t kCtxSlots = 128;   // (each block's slots: TLS_OBJECTs in a context, STREAM_OBJECTs in a stream block)

enum class CtxKind : uint8_t { Thread, Direct };

/// A stream's objects (STREAM_OBJECT). The replay's is every thread's own context's, used under replay_mu as the globals it
/// holds were; a Direct context's is its own.
struct StreamCtx {
    void* slots[kCtxSlots] = {};
    StreamCtx() = default;
    StreamCtx(const StreamCtx&) = delete;
    StreamCtx& operator=(const StreamCtx&) = delete;
    ~StreamCtx();   // (deletes the objects made in it)
};

/// A context: the objects of the translation it does (TLS_OBJECT), and its stream block
struct DirectCtx {
    void* slots[kCtxSlots] = {};
    CtxKind kind = CtxKind::Thread;
    StreamCtx* stream = nullptr;
    std::atomic<uint64_t> op_since{UINT64_MAX};   // (CtxOp: the epoch its op began at; UINT64_MAX: in none)
    ~DirectCtx();   // (deletes the objects made in it; not its stream block)
};

/// The calling thread's context: the one it bound, else its own once ctx_of_thread made it (null before)
// doc: docs/dev/standards.md#rules-the-checks-enforce
inline constinit thread_local DirectCtx* t_ctx = nullptr;

/// The calling thread's own context (kind Thread, the replay's stream block): made on first use, deleted when the thread
/// ends, whatever it then has bound. The objects in it go with it: no thread_local's destructor may use them.
DirectCtx& ctx_of_thread();

/// The calling thread's context: the one it bound, else its own
inline DirectCtx& ctx() {
    if (DirectCtx* c = t_ctx) [[likely]] return *c;
    return ctx_of_thread();
}

/// The replay's stream block, every thread's own context's (static storage, never freed)
StreamCtx& replay_stream();

/// The calling thread's context's stream block
inline StreamCtx& stream() { return *ctx().stream; }

/// A Direct context, with a stream block of its own; ctx_all_past waits for its ops
DirectCtx* ctx_new();
/// Unregisters a Direct context and deletes it: every object made in it and in its stream block, once. No thread has it bound.
void ctx_free(DirectCtx* c);

/// The calling thread works in a context for the scope; the scope's end binds the one before (bindings nest)
class CtxBind {
public:
    explicit CtxBind(DirectCtx& c) : prev_(t_ctx) { t_ctx = &c; }
    ~CtxBind() { t_ctx = prev_; }
    CtxBind(const CtxBind&) = delete;
    CtxBind& operator=(const CtxBind&) = delete;

private:
    DirectCtx* prev_;
};

/// A slot in every context (TLS_OBJECT) or every stream block (STREAM_OBJECT), whose object del deletes. Taken during static
/// initialization; past kCtxSlots the process ends, logged.
uint32_t ctx_slot_new(void (*del)(void*));
uint32_t stream_slot_new(void (*del)(void*));

template <class T>
void slot_delete(void* p) {
    delete static_cast<T*>(p);
}

/// A slot's object, made on its first use (value-initialized: zeroed, as a thread_local's static storage was)
template <class T>
[[gnu::noinline]] T& ctx_make(DirectCtx& c, uint32_t slot) {
    T* p = new T();
    c.slots[slot] = p;
    return *p;
}
template <class T>
[[gnu::noinline]] T& stream_make(StreamCtx& s, uint32_t slot) {
    T* p = new T();
    s.slots[slot] = p;
    return *p;
}

// TLS_OBJECT(name, type) makes name(), the calling thread's context's object of that type, made on its first use there and
// deleted with the context, and name_made(), that object if it was made, else null. A per-thread object whose type has a
// constructor or destructor is one of these, not a thread_local (tests/test_tls_objects.py checks vk_draw.cpp).
// STREAM_OBJECT(name, type): name() the same in its stream block.
#define TLS_OBJECT(name, ...)                                                                                 \
    const uint32_t name##_slot = ::mkwvk::ctx_slot_new(&::mkwvk::slot_delete<__VA_ARGS__>);                   \
    inline __VA_ARGS__& name(::mkwvk::DirectCtx& c) {                                                         \
        void* p = c.slots[name##_slot];                                                                       \
        if (p) [[likely]] return *static_cast<__VA_ARGS__*>(p);                                               \
        return ::mkwvk::ctx_make<__VA_ARGS__>(c, name##_slot);                                                \
    }                                                                                                         \
    inline __VA_ARGS__& name() { return name(::mkwvk::ctx()); }                                               \
    [[maybe_unused]] inline __VA_ARGS__* name##_made() { return static_cast<__VA_ARGS__*>(::mkwvk::ctx().slots[name##_slot]); }
#define STREAM_OBJECT(name, ...)                                                                              \
    const uint32_t name##_slot = ::mkwvk::stream_slot_new(&::mkwvk::slot_delete<__VA_ARGS__>);                \
    inline __VA_ARGS__& name() {                                                                              \
        ::mkwvk::StreamCtx& s = ::mkwvk::stream();                                                            \
        void* p = s.slots[name##_slot];                                                                       \
        if (p) [[likely]] return *static_cast<__VA_ARGS__*>(p);                                               \
        return ::mkwvk::stream_make<__VA_ARGS__>(s, name##_slot);                                             \
    }

/// A retirement's epoch: what it took out of a shared table is freed once ctx_all_past(it)
uint64_t ctx_epoch_advance();
/// No live Direct context is in an op begun before epoch
bool ctx_all_past(uint64_t epoch);

/// A grace-epoch pin held for the lifetime of an engine command list (from list_begin until the GPU passes its submitted
/// timeline value, or list_discard). While retire_value > completed, ctx_all_past(e) returns false for every e > epoch.
struct CtxListPin {
    uint64_t epoch = UINT64_MAX;
    std::atomic<uint64_t> retire_value{UINT64_MAX};
};
CtxListPin* ctx_list_pin_begin();
void ctx_list_pin_submit(CtxListPin* p, uint64_t retire_value);
void ctx_list_pin_discard(CtxListPin* p);
void ctx_timeline_completed(uint64_t completed);

/// An op in a Direct context, for the scope: what a retirement after its start takes out stays until it ends. An op inside
/// an op is the outer one's. In a thread's own context nothing is held.
class CtxOp {
public:
    explicit CtxOp(DirectCtx& c);
    ~CtxOp();
    CtxOp(const CtxOp&) = delete;
    CtxOp& operator=(const CtxOp&) = delete;

private:
    DirectCtx* held_;   // (the context whose op_since this op set; null: the outer op's, or a thread's own context)
};

} // namespace mkwvk
