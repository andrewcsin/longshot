// (longshot, Widen8: MacPerf §4 #4) On MoltenVK, LS widens a pass's 8-bit indices to 16 bits itself, on the GPU, before the pass begins,
// and its draws bind those with VK_INDEX_TYPE_UINT16. MoltenVK widens every 8-bit indexed draw itself in a compute encoder, which ends
// the Metal render pass (its attachments stored) and begins it again with loads (MVKCmdDraw.mm convertUint8IndexBuffer, called before
// every vkCmdDrawIndexed and vkCmdDrawIndexedIndirect with a VK_INDEX_TYPE_UINT8 binding): 57.5 a frame in run #31's hold.
//
// (vk_vendor.h index8_raw, RX_VK_INDEX8_RAW) MoltenVK's public build (the game's) widens 0xFF to 0xFFFF whatever the draw's restart
// state, and Metal restarts there: an 8-bit draw with restart off that uses vertex 255 loses those primitives. NVN draws vertex 255
// there. With index8_raw on, a draw binds the form its own restart asks for (mapped()): restart's (0xFF to 0xFFFF) where it is on, the
// zero-extended one where it is off; a restart-off 8-bit draw no range of its pass serves is widened zero-extended at the draw
// (at_draw()), so none reaches MoltenVK's conversion. A restart-on draw left to MoltenVK gets NVN's values from it.
//
// Exact by construction:
// - the values: both forms of each range are widened (restart's: MoltenVK's kernel convertUint8Indices; the zero-extended one: its
//   private-API build's convertUint8IndicesRaw), and a draw binds the one mapped() picks: either bound 16-bit is drawn as NVN draws its
//   8-bit indices (Metal restarts at 0xFFFF on the public build, which the zero-extended form never holds; on the private-API build its
//   restart enable is the draw's);
// - the bytes read: the widening reads the draw's own binding (the same buffer and offset its 8-bit bind would have had; a direct draw
//   its count, an indirect draw everything to the buffer's end, as MoltenVK widens a binding without a size), on the GPU, after a full
//   barrier, right before the pass begins. Inside one pass LS records only draws (every barrier, dispatch, copy and event ends it), so a
//   draw of the pass reads the bytes the widening read unless an earlier draw of the same pass may write memory: then it binds its
//   8-bit indices as before, or with restart off is widened at the draw (Table::find);
// - which draws: those ahead in the replay's op stream (widen8_scan.h), found from the pass's first op, and the restart-off draw that
//   began the pass again for its own range; a draw found nowhere, of another pass instance, or whose binding differs, binds its 8-bit
//   indices as before (with restart off and index8_raw on: widened at the draw).
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace widen8 {

/// One index widened: restart's form (true: 0xFF to 0xFFFF, MVKCommandPipelineStateFactoryShaderSource.h convertUint8Indices, MoltenVK's
/// public kernel) or the zero-extended one (false: NVN's 0xFF with restart off; the private-API build's convertUint8IndicesRaw)
constexpr uint16_t map(uint8_t v, bool restart) { return restart && v == 0xFF ? (uint16_t)0xFFFF : (uint16_t)v; }

/// The form a draw binds (true: restart's). raw (index8_raw on): NVN's, the draw's own restart. raw off (RX_VK_INDEX8_RAW=0): MoltenVK's
/// conversion's values, as before: its public build's 0xFF to 0xFFFF whatever the draw's state; its private-API build's NVN's (the raw
/// kernel, Metal's restart index 0xFF for an 8-bit binding and its enable the draw's, MVKCommandEncoderState.mm). private_api: MoltenVK
/// reports provokingVertexLast exactly when its private API is on (MVKDevice.mm: provokingVertexLast = useMetalPrivateAPI)
constexpr bool mapped(bool restart, bool raw, bool private_api) { return restart || (!raw && !private_api); }

/// (index8_raw) Whether a draw's indices are widened at the draw (zero-extended, from its own binding, its pass ended and begun again
/// for it, as MoltenVK ends the Metal pass for its own widening): a restart-off 8-bit draw no range of its pass serves
constexpr bool at_draw(bool raw, bool restart, bool served) { return raw && !restart && !served; }

constexpr uint32_t kGroup = 64;                     // (the shader's threads a group; each widens two indices into one word)
constexpr uint64_t kMostDirect = 1ull << 20;        // (a direct draw's indices widened at most: more binds its 8-bit ones as before)
constexpr uint64_t kMostIndirect = 1ull << 20;      // (an indirect draw's extent to its buffer's end widened at most, likewise)
constexpr size_t kMostRanges = 64;                  // (ranges widened before one pass)
constexpr uint64_t kNone = ~0ull;                   // (a form not widened)
/// The census's words (log-only, host-visible): the 0xFF the zero-extended widenings met, before a pass and at a draw
enum : uint32_t { kCensusAhead = 0, kCensusAtDraw = 1, kCensusWords = 2 };

/// The 16-bit indices' bytes for n indices (whole words: the odd last one's high half is 0, never read)
constexpr uint64_t dst_bytes(uint64_t n) { return (n * 2 + 3) & ~3ull; }
/// A range's two forms in one arena slot: restart's at its start, the zero-extended one at raw_at (aligned to align, a power of two)
constexpr uint64_t raw_at(uint64_t n, uint64_t align) { return (dst_bytes(n) + align - 1) & ~(align - 1); }
constexpr uint64_t pair_bytes(uint64_t n, uint64_t align) { return raw_at(n, align) + dst_bytes(n); }
/// The groups that widen n indices
constexpr uint32_t groups(uint64_t n) { return (uint32_t)(((n + 1) / 2 + kGroup - 1) / kGroup); }

/// The shader's push constants (shaders/widen8.comp's block, word for word)
struct Push {
    uint32_t src_byte;   // (the first index's byte in the source window)
    uint32_t n;          // (indices)
    uint32_t restart;    // (1: restart's form, 0xFF to 0xFFFF; 0: zero-extended, the 0xFF met added to census word `census`)
    uint32_t census;     // (kCensusAhead or kCensusAtDraw)
};
static_assert(sizeof(Push) == 16, "widen8::Push is the shader's four words");

/// A draw the scan found ahead: a direct one's {ibuf, count}, an indirect one's {ibuf, 0}
struct Want {
    uint64_t ibuf = 0, count = 0;
    bool indirect = false;
};

/// A range widened for a pass: what it read (the binding the draw itself makes) and where its forms' 16-bit indices are in dst_buffer
/// (before the pass: both; at a draw: the zero-extended one only)
struct Range {
    uint64_t ibuf = 0, count = 0;   // (count: a direct draw's indices; an indirect draw's, every one to its buffer's end)
    bool indirect = false;
    uint64_t src_buffer = 0, src_offset = 0;
    uint64_t dst_buffer = 0, dst_restart = kNone, dst_raw = kNone;
    /// The form a draw binds (mapped()); kNone: not widened
    uint64_t dst(bool mapped) const { return mapped ? dst_restart : dst_raw; }
    bool at_draw() const { return dst_restart == kNone; }
};

/// The ranges widened for one pass instance (serial, on command buffer cmd), and whether its draws so far may write memory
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
    /// The range a draw binds instead of its 8-bit indices: widened for this pass instance, from the binding the draw makes
    /// (src_buffer, src_offset), in the form the draw binds (mapped()), with no draw before it in the pass that may write memory.
    /// nullptr: the draw binds its 8-bit indices
    const Range* find(uint64_t serial, uint64_t c, uint64_t ibuf, uint64_t count, bool indirect, uint64_t src_buffer,
                      uint64_t src_offset, bool mapped) const {
        if (!live(serial, c) || writes) return nullptr;
        for (const Range& r : ranges)
            if (r.ibuf == ibuf && r.indirect == indirect && (indirect || r.count == count) && r.src_buffer == src_buffer &&
                r.src_offset == src_offset && r.dst(mapped) != kNone)
                return &r;
        return nullptr;
    }
    /// Already widened before this pass (the same draw again: one range serves both)
    bool has(const Want& w) const {
        for (const Range& r : ranges)
            if (r.ibuf == w.ibuf && r.indirect == w.indirect && (w.indirect || r.count == w.count)) return true;
        return false;
    }
};

} // namespace widen8
