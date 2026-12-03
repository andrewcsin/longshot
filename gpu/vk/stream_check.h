// The op stream's own checks (the renderer process plan's phase 0a): what the renderer makes sure of in a recording before
// it walks it, since the recording is the game's. In-process the host made the copy; with the renderer in its own process
// a hijacked game could write anything there, so nothing past these checks trusts a header's size.
#pragma once
#include "../render/rx_nvn.h"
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

}  // namespace mkwvk
