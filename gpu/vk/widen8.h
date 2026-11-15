// (longshot, Widen8: MacPerf §4 #4) On MoltenVK, LS widens a pass's 8-bit indices to 16 bits itself, on the GPU, before the pass begins,
// and its draws bind those with VK_INDEX_TYPE_UINT16. MoltenVK widens every 8-bit indexed draw itself in a compute encoder, which ends
// the Metal render pass (its attachments stored) and begins it again with loads (MVKCmdDraw.mm convertUint8IndexBuffer, called before
// every vkCmdDrawIndexed and vkCmdDrawIndexedIndirect with a VK_INDEX_TYPE_UINT8 binding): 57.5 a frame in run #31's hold.
//
// Exact by construction:
// - the values: map() is MoltenVK's own kernel (convertUint8Indices: 0xFF to 0xFFFF, the rest zero-extended), so the 16-bit buffer Metal
//   draws from is the one MoltenVK would have made, byte for byte. On MoltenVK's private-API build (convertUint8IndicesRaw, Metal's
//   restart set from the draw's state) the widened buffer stands for it only where the draw's restart is on (usable());
// - the bytes read: the widening reads the draw's own binding (the same buffer and offset its 8-bit bind would have had; a direct draw
//   its count, an indirect draw everything to the buffer's end, as MoltenVK widens a binding without a size), on the GPU, after a full
//   barrier, right before the pass begins. Inside one pass LS records only draws (every barrier, dispatch, copy and event ends it), so a
//   draw of the pass reads the bytes the widening read unless an earlier draw of the same pass may write memory: then it binds its
//   8-bit indices as before (Table::find);
// - which draws: those ahead in the replay's op stream (widen8_scan.h), found from the pass's first op; a draw found nowhere, of another
//   pass instance, or whose binding differs, binds its 8-bit indices as before.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace widen8 {

/// MoltenVK's widening of one index (MVKCommandPipelineStateFactoryShaderSource.h convertUint8Indices: 0xFF to 0xFFFF; restart false,
/// its private-API build's convertUint8IndicesRaw: zero-extended)
constexpr uint16_t map(uint8_t v, bool restart) { return restart && v == 0xFF ? (uint16_t)0xFFFF : (uint16_t)v; }

/// LS's widened indices (made with restart's mapping, MoltenVK's public kernel) stand for MoltenVK's own widening at a draw: on its public
/// build always (Metal restarts at 0xFFFF whatever the draw's state, and the kernel maps 0xFF there); on its private-API build (the raw
/// kernel, Metal's restart index 0xFF and its enable the draw's) only where the draw's restart is on. private_api: MoltenVK reports
/// provokingVertexLast, which it does exactly when its private API is on (MVKDevice.mm: provokingVertexLast = useMetalPrivateAPI)
constexpr bool usable(bool private_api, bool restart_on) { return !private_api || restart_on; }

constexpr uint32_t kGroup = 64;                     // (the shader's threads a group; each widens two indices into one word)
constexpr uint64_t kMostDirect = 1ull << 20;        // (a direct draw's indices widened at most: more binds its 8-bit ones as before)
constexpr uint64_t kMostIndirect = 1ull << 20;      // (an indirect draw's extent to its buffer's end widened at most, likewise)
constexpr size_t kMostRanges = 64;                  // (ranges widened before one pass)

/// The 16-bit indices' bytes for n indices (whole words: the odd last one's high half is 0, never read)
constexpr uint64_t dst_bytes(uint64_t n) { return (n * 2 + 3) & ~3ull; }
/// The groups that widen n indices
constexpr uint32_t groups(uint64_t n) { return (uint32_t)(((n + 1) / 2 + kGroup - 1) / kGroup); }

/// The shader's push constants (shaders/widen8.comp's block, word for word)
struct Push {
    uint32_t src_byte;   // (the first index's byte in the source window)
    uint32_t n;          // (indices)
    uint32_t restart;    // (1: 0xFF to 0xFFFF)
    uint32_t pad;
};
static_assert(sizeof(Push) == 16, "widen8::Push is the shader's four words");

/// A draw the scan found ahead: a direct one's {ibuf, count}, an indirect one's {ibuf, 0}
struct Want {
    uint64_t ibuf = 0, count = 0;
    bool indirect = false;
};

/// A range widened before a pass: what it read (the binding the draw itself makes) and where its 16-bit indices are
struct Range {
    uint64_t ibuf = 0, count = 0;   // (count: a direct draw's indices; an indirect draw's, every one to its buffer's end)
    bool indirect = false;
    uint64_t src_buffer = 0, src_offset = 0;
    uint64_t dst_buffer = 0, dst_offset = 0;
};

/// The ranges widened before one pass instance (serial, on command buffer cmd), and whether its draws so far may write memory
struct Table {
    uint64_t pass = 0, cmd = 0;
    std::vector<Range> ranges;
    bool writes = false;        // (a draw of the pass before the current one may write memory)
    bool last_writes = false;   // (the current draw may)
    void begin(uint64_t serial, uint64_t c) {
        pass = serial, cmd = c, writes = last_writes = false;
        ranges.clear();
    }
    bool live(uint64_t serial, uint64_t c) const { return pass == serial && cmd == c && !ranges.empty(); }
    /// A draw of the pass, before it is recorded: the draws before it are in writes, its own (w) waits for the next draw
    void drawn(bool w) {
        writes = writes || last_writes;
        last_writes = w;
    }
    /// The range a draw binds instead of its 8-bit indices: widened before this pass instance, from the binding the draw makes
    /// (src_buffer, src_offset), with no draw before it in the pass that may write memory. nullptr: the draw binds its 8-bit indices
    const Range* find(uint64_t serial, uint64_t c, uint64_t ibuf, uint64_t count, bool indirect, uint64_t src_buffer,
                      uint64_t src_offset) const {
        if (!live(serial, c) || writes) return nullptr;
        for (const Range& r : ranges)
            if (r.ibuf == ibuf && r.indirect == indirect && (indirect || r.count == count) && r.src_buffer == src_buffer &&
                r.src_offset == src_offset)
                return &r;
        return nullptr;
    }
    /// Already widened for this pass (the same draw again: one range serves both)
    bool has(const Want& w) const {
        for (const Range& r : ranges)
            if (r.ibuf == w.ibuf && r.indirect == w.indirect && (w.indirect || r.count == w.count)) return true;
        return false;
    }
};

} // namespace widen8
