// The op stream's own checks (the renderer process plan's phase 0a): what the renderer makes sure of in a recording before
// it walks it, since the recording is the game's. In-process the host made the copy; with the renderer in its own process
// a hijacked game could write anything there, so nothing past these checks trusts a header's size.
#pragma once
#include "../render/rx_nvn.h"
#include "../render/render_arena.h"
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace mkwvk {

/// host/nvn_native.c's copy_prefix, before every recording copy the host hands the renderer (flatten)
struct RecCopyPrefix { uint64_t magic, bytes, cls; };
constexpr uint64_t kRecCopyMagic = 0x59504f43444d43ull;   // ("CMDCOPY": COPY_MAGIC)
constexpr uint64_t kRecCopyMax = 1ull << 32;   // (no recording is 4 GB: a length past it is not one)

enum StreamBad { kStreamOk = 0, kStreamNoCopy, kStreamLength, kStreamShort, kStreamSize, kStreamNoEnd };

/// Whether the recording at rec is one the replay may walk: its copy's prefix there, its length sane, and every op's size
/// at least its header and inside the length, up to a NOP_END inside it. The replay's walks (replay, op_next and the
/// look-aheads) step by the headers' sizes and stop only at NOP_END: a size of 0 never ended, one under 8 read the next
/// header from inside this one, and one past the copy read past it.
inline StreamBad stream_check_recording(const uint8_t* rec) {
    RecCopyPrefix pre;
    std::memcpy(&pre, rec - sizeof pre, sizeof pre);
    if (pre.magic != kRecCopyMagic) return kStreamNoCopy;
    if (pre.bytes < sizeof pre + sizeof(nvn_op_hdr) || pre.bytes > kRecCopyMax) return kStreamLength;
    const uint8_t* const end = rec + (pre.bytes - sizeof pre);
    for (const uint8_t* p = rec;;) {
        if (static_cast<size_t>(end - p) < sizeof(nvn_op_hdr)) return p == end ? kStreamNoEnd : kStreamShort;
        nvn_op_hdr h;
        std::memcpy(&h, p, sizeof h);
        if (h.size < sizeof h || h.size > static_cast<size_t>(end - p)) return kStreamSize;
        if (h.op == NOP_END) return kStreamOk;
        p += h.size;
    }
}

/// A pointer a record holds, before the replay reads through it (the plan's section 9, row 2). A program (NOP_BIND_PROGRAM)
/// is the game's own object: wholly in the guest window [base, base + size). A texture (NOP_SET_RT, the copies,
/// NOP_CLEAR_TEX) is the host's copy of one (host/nvn_native.c tex_copy): wholly in the render arena. Both 8-aligned. Any
/// other is none (nullptr): with the renderer in its own process a hijacked game could write any address there.
template <class T>
inline const T* rec_guest_obj(const T* p, const uint8_t* base, uint64_t size) {
    const uintptr_t q = reinterpret_cast<uintptr_t>(p), b = reinterpret_cast<uintptr_t>(base);
    return p && !(q & 7) && q >= b && q - b <= size && sizeof(T) <= size - (q - b) ? p : nullptr;
}
inline const nvn_tex* rec_tex(const nvn_tex* p) {
    return p && !(reinterpret_cast<uintptr_t>(p) & 7) && render_arena_holds(p, sizeof *p) ? p : nullptr;
}
/// a texture a record names, none or a copy in the arena: whether the op may use it
inline bool rec_tex_ok(const nvn_tex* p) { return !p || rec_tex(p); }
/// NOP_SET_RT's targets: each outside the arena taken as none
inline void rec_check_rt(nvn_p_set_rt& r) {
    for (auto& c : r.color) c = rec_tex(c);
    r.depth = rec_tex(r.depth);
}

}  // namespace mkwvk
