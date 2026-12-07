// (longshot) Queue-order submission, cross-queue event resolution, fence waits, and deferred mark replay for
// engine command lists (engine_list.h, engine_api.h). Scheduling and Vulkan queue submission run through vk_replay.cpp
// hooks so engine lists interleave on the exact same per-queue and event scheduler as NVN submissions.
#include "engine_list.h"

#include <cstring>

#include "vk_internal.h"
#include "vk_texture.h"
#include "../render/rx_nvn.h"

namespace mkwvk::engine {

uint64_t resolve_event_gpu(uint64_t address) {
    if (!address) return 0;
    nvn_event ev{};
    if (host && host->guest_base && host->guest_size) {
        const uintptr_t base = reinterpret_cast<uintptr_t>(host->guest_base());
        const uint64_t sz = host->guest_size();
        if (base && sz && address >= base && address - base + sizeof ev <= sz) {
            std::memcpy(&ev, reinterpret_cast<const void*>(static_cast<uintptr_t>(address)), sizeof ev);
            if (ev.magic == NVN_MAGIC('E', 'V', 'N', 'T') && ev.gpu) return ev.gpu;
        } else if (base && sz && address < sz && sz - address >= sizeof ev) {
            std::memcpy(&ev, reinterpret_cast<const void*>(base + static_cast<uintptr_t>(address)), sizeof ev);
            if (ev.magic == NVN_MAGIC('E', 'V', 'N', 'T') && ev.gpu) return ev.gpu;
        }
    }
    if (host && host->gpu_read && host->gpu_read(address, &ev, sizeof ev)) {
        if (ev.magic == NVN_MAGIC('E', 'V', 'N', 'T') && ev.gpu) return ev.gpu;
    }
    return address;
}

void apply_marks(const EngList& l) {
    for (const Mark& m : l.marks) {
        if (m.kind == kEngMarkTextureWritten) {
            texture_written(reinterpret_cast<Texture*>(static_cast<uintptr_t>(m.a)),
                            reinterpret_cast<const char*>(static_cast<uintptr_t>(m.b)));
        } else if (m.kind == kEngMarkMemoryStampGpu) {
            memory_stamp_gpu(m.a, m.b);
        } else if (m.kind == kEngMarkDirectWrite) {
            memory_eng_direct_write(m.a, m.b);
        } else if (m.kind == kEngMarkTextureGpuWrote) {
            texture_gpu_wrote(m.a, m.b);
        } else if (m.kind == kEngMarkNoteGpuWrite) {
            memory_note_gpu_write(m.a, m.b);
        }
    }
    for (const EngCounter& c : l.counters) {
        uint64_t rec[2];
        report_counter_write(c.type, c.address, c.samples_passed, rec);
    }
}

uint64_t list_submit(MkwVkEngList* h, uint64_t queue_object) {
    if (!h) return 0;
    EngList* l = eng_list(h);
    if (!l->cmd) {
        if (l->pool_in_flight) l->pool_in_flight->fetch_sub(1, std::memory_order_release);
        if (l->pin) {
            ctx_list_pin_discard(l->pin);
            l->pin = nullptr;
        }
        delete l;
        return 0;
    }
    return replay_engine_submit_q(l, queue_object);
}

int wait(uint64_t value, uint64_t timeout_ns) {
    return replay_engine_wait(value, timeout_ns);
}

} // namespace mkwvk::engine
