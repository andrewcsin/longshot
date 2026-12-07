// (longshot) The engine API's command lists, inside the renderer (engine_api.cpp; the C table is engine_api.h's MkwVkEngine): what
// a list is (EngList), and the scope every entry of the table runs in (EngBind), shared by the renderer files the later steps of
// the port add (dispatch and submit, draws and secondaries).
//
// A list is begun, recorded and ended or discarded on one thread, the one that began it: its command buffer comes from that
// thread's pool for the list's frame value, and a pool is used by its thread alone (Vulkan's external synchronization of a pool
// and its command buffers). Each thread that begins a list has its own engine context (a Direct one, vk_direct_ctx.h: ctx_new
// once, ctx_free at the thread's end), so its TLS_OBJECTs are its own; each list has its own stream block, so its
// STREAM_OBJECTs are the list's, and a thread may alternate between lists it has open.
// Nothing an entry does is shared with another thread (spike R5: a shared counter per call cost 12-29 times the call at 6
// threads); a thread's pools are taken from, and given back to, a shared spare list only at its first list and at its end.
#pragma once

#include <atomic>
#include <cstdint>
#include <vector>

#include "engine_api.h"
#include "vk_direct_ctx.h"
#include "vk_loader.h"
#include "vk_state.h"

namespace mkwvk {
struct EngDrawRes;
struct Texture;
}

namespace mkwvk::engine {

/// The frames a thread's lists may be in flight for: one command pool for each, per thread
inline constexpr uint32_t kFramesInFlight = 3;

/// An event signal or wait recorded in an engine list, and its position in the list's recorded operations
struct EngEvent {
    uint8_t kind = 0;
    MkwVkEngEvent e{};
    uint32_t position = 0;
};

struct MirrorBind {
    uint64_t pool_lo = 0;
    VkBuffer mirror = VK_NULL_HANDLE;
};

struct MirrorWrite {
    uint64_t pool_lo = 0;
    uint64_t off = 0, end = 0;
    VkBuffer mirror = VK_NULL_HANDLE;
};

struct EngTexUse {
    Texture* tex = nullptr;
    uint64_t gpu = 0;
    VkImage image = VK_NULL_HANDLE;
    bool for_sampling = false;
    bool depth_sample = false;
};

struct EngCounter {
    uint32_t type = 0;
    uint64_t address = 0;
    uint64_t samples_passed = 0;
};

enum EngEventKind : uint8_t { kEngEventSignal = 0, kEngEventWait = 1 };

/// A memory or texture write mark recorded during an engine list's execution: texture written (a = const Texture*),
/// or pages written (a = address, b = size)
struct Mark {
    uint8_t kind = 0;
    uint64_t a = 0, b = 0;
};

enum EngMarkKind : uint8_t {
    kEngMarkTextureWritten = 0,
    kEngMarkMemoryStampGpu = 1,
    kEngMarkDirectWrite = 2,
    kEngMarkTextureGpuWrote = 3,
    kEngMarkNoteGpuWrite = 4,
};

/// A command list (MkwVkEngList, opaque to the game)
struct EngList {
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    StreamCtx stream;   // (the list's stream block: an entry's STREAM_OBJECTs)
    /// What the list bound (the dispatch's and the draw's state: E1 points the stream's current state at it), applied by
    /// vk_state_apply.h's bodies as the replay applies the same records, generations included
    NvnState state;
    /// The uniform buffers' generations beside state, as each of the replay's states has its own (vk_replay.cpp ubo_gen_for): the
    /// list's own, so that no entry asks the replay's map, which a game thread would race the replay thread on
    uint64_t ubo_gen[kNvnStages] = {};
    uint64_t census_site = 0;   // (MkwVkEngListDesc's)
    /// The timeline value whose completion retires the list's command buffer: its pool is reset once vk_timeline_completed()
    /// reaches the highest of its ended lists'. Until a submission of the engine's own (E1) gives the value it signals, the
    /// next value a submission signals when the list was begun (vk_timeline_sent() + 1)
    uint64_t frame_value = 0;
    uint8_t pool_slot = 0;   // (frame_value % kFramesInFlight: which of its thread's pools the command buffer came from)
    bool secondary = false;  // (a secondary command buffer: MkwVkEngListDesc's)
    DirectCtx* owner = nullptr;   // (the engine context of the thread that began it)
    std::atomic<uint64_t>* pool_retire = nullptr;    // (retire watermark on the owning thread's Pool)
    std::atomic<uint32_t>* pool_in_flight = nullptr; // (begun-until-submitted-and-GPU-done count on owning Pool)
    CtxListPin* pin = nullptr;                       // (grace-epoch pin held until GPU passes submitted value or discard)
    std::vector<EngEvent> events;
    std::vector<Mark> marks;
    std::vector<MirrorBind> mirror_binds;
    std::vector<MirrorWrite> mirror_writes;
    std::vector<EngTexUse> tex_uses;
    std::vector<EngCounter> counters;
    void note_mirror_bind(uint64_t pool_lo, VkBuffer mirror) {
        for (const MirrorBind& b : mirror_binds)
            if (b.pool_lo == pool_lo && b.mirror == mirror) return;
        mirror_binds.push_back({pool_lo, mirror});
    }
    void note_tex_use(Texture* tex, uint64_t gpu, VkImage image, bool for_sampling, bool depth_sample) {
        if (!tex) return;
        for (EngTexUse& u : tex_uses) {
            if (u.tex == tex && u.image == image) {
                u.for_sampling = u.for_sampling || for_sampling;
                u.depth_sample = u.depth_sample || depth_sample;
                return;
            }
        }
        tex_uses.push_back({tex, gpu, image, for_sampling, depth_sample});
    }
    EngDrawRes* draw_res = nullptr;
    uint64_t list_id = 0;
    bool open = false;
    bool work_since_barrier = false;
    bool has_work = false;
};

inline EngList* eng_list(MkwVkEngList* l) { return reinterpret_cast<EngList*>(l); }

/// The calling thread's engine context, once it has one (null before its first list or entry)
// doc: docs/dev/standards.md#rules-the-checks-enforce
inline constinit thread_local DirectCtx* t_eng_ctx = nullptr;
/// The engine list currently bound on this thread (null unless inside an EngBind scope)
inline constinit thread_local EngList* t_eng_list = nullptr;
/// The calling thread's engine context, made on its first use (ctx_new), freed when the thread ends (ctx_free)
DirectCtx& eng_ctx_make();
inline DirectCtx& eng_ctx() {
    DirectCtx* c = t_eng_ctx;
    return c ? *c : eng_ctx_make();
}
/// The engine list whose EngBind scope the calling context is inside (null unless recording an engine list)
EngList* engine_list_of_ctx();

/// The scope every entry starts with: the calling thread works in its engine context, whose stream is the list's, until the
/// scope ends (then the context and stream it had before: entries nest)
class EngBind {
public:
    explicit EngBind(EngList& l) : ctx_(eng_ctx()), stream_(ctx_.stream), prev_list_(t_eng_list), bind_(ctx_) {
        ctx_.stream = &l.stream;
        t_eng_list = &l;
    }
    ~EngBind() {
        t_eng_list = prev_list_;
        ctx_.stream = stream_;
    }
    EngBind(const EngBind&) = delete;
    EngBind& operator=(const EngBind&) = delete;

private:
    DirectCtx& ctx_;
    StreamCtx* stream_;   // (the context's stream before: its own, or an outer entry's list's)
    EngList* prev_list_;  // (the list before: null, or an outer entry's)
    CtxBind bind_;
};

/// The table MkwVkRenderer.engine holds when the renderer runs with RX_VK_ENGINE (vk_main.cpp): the same table every call,
/// RX_VK_ENGINE_PARTS read and the table's line logged at the first (null while any v2 entry is null)
const MkwVkEngine* engine_table();

/// The table's entries so far (for unit tests while v2 entries are still null)
const MkwVkEngine& engine_table_raw();

/// Whether a group of the port (its index in engine_api.cpp's kGroups) is on: RX_VK_ENGINE_PARTS names it, or is unset
bool engine_group_on(uint32_t group);

/// Submit a completed engine command list in its NVN queue's order; ends ownership of l and returns its fence value
uint64_t list_submit(MkwVkEngList* l, uint64_t queue_object);
/// Wait up to timeout_ns for the fence value returned by list_submit (1 reached, 0 timeout)
int wait(uint64_t value, uint64_t timeout_ns);

/// Replay hooks implemented in vk_replay.cpp and called by engine_submit.cpp
uint64_t replay_engine_submit_q(EngList* l, uint64_t queue_object);
int replay_engine_wait(uint64_t value, uint64_t timeout_ns);

/// Scheduler hooks implemented in engine_submit.cpp and called by vk_replay.cpp
uint64_t resolve_event_gpu(uint64_t address);
void apply_marks(const EngList& l);

} // namespace mkwvk::engine
