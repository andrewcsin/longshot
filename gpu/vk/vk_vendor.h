// (longshot) Workarounds for one GPU vendor's or driver's behaviour, chosen from the device's properties alone: who made it
// (vendorID), whose driver it runs (driverID, and driverInfo where a driver names its compiler) and what kind of GPU it is.
// vendor_fixes() is plain code with no Vulkan calls, so tests/test_vendor_fixes.py runs it on made-up devices: each fix on
// the GPUs it is for and on no other, and NVIDIA's driver with none of them (the GPU every row of the game was checked on).
// Each one has an RX_VK_ switch to force it on (1) or off (0) on any GPU, to test it where it is not needed.
#pragma once

#include <cstdint>
#include <cstdlib>
#include <cstring>

#include <vulkan/vulkan_core.h>

namespace mkwvk {

struct VendorFacts {
    uint32_t vendor_id = 0;
    VkDriverId driver_id{};
    VkPhysicalDeviceType device_type = VK_PHYSICAL_DEVICE_TYPE_OTHER;
    const char* driver_info = "";   // (VkPhysicalDeviceDriverProperties::driverInfo)
};

struct VendorFixes {
    // Out-of-bounds texel fetches answered with zero in the shader (emit_spirv_image.cpp EmitImageFetch). Vulkan leaves such a
    // fetch undefined without robustImageAccess, which Longshot does not turn on; NVIDIA's GPUs (the Switch 2's among them)
    // return zero (measured on an RTX 3090: every texture type, past each edge, the last level and the last sample). The ground fog's shader reads depth at points projected off screen near the edges, and on AMD (RX 9070) those
    // pixels took the other branch: a pale stepped box at the left, right and top edges. Every GPU but NVIDIA's. RX_VK_FETCH_BOUNDS
    bool fetch_bounds = false;
    // isnan(x) as a test of x's bits, not OpIsNan (emit_spirv_floating_point.cpp IsNan), for AMD's older Windows shader compiler
    // (the driver branch for RDNA 1 and 2, RX 5000 and RX 6000: its driverInfo names the "AMD proprietary shader compiler" where
    // the RDNA 3 and 4 driver names LLPC; the test of driverInfo is totk-pc-recomp's vk_caps.c, MIT). Players of OoT ports on
    // those cards saw black and white blocks where a NaN test did not hold. The colour outputs' NaN guard is such a test too.
    // RX_VK_NAN_BITS
    bool nan_bits = false;
    // Gathers nudged by 1/512 of a texel, so that the four texels a gather picks match Maxwell's at texel edges
    // (emit_spirv_image.cpp ImageGatherSubpixelOffset, Eden's, which Hookshot had never turned on). Eden and Lichii turn it on
    // for these drivers (the AMD and Intel ones, and the mobile ones Eden runs on): shadow edges drawn as dashed lines without it.
    // RX_VK_GATHER_OFFSET
    bool gather_offset = false;
    // A program whose set has an array of storage buffers (a storage buffer table: Info::global_tables, the c0+0x880 pointer
    // table of the task and mesh programs) gets an ordinary descriptor set from the recording's pool instead of a pushed one
    // (vk_draw.cpp layout_pushes). The SPIR-V back end declares such an array once per typed view at one binding
    // (spirv_emit_context.cpp DefineSsbos; any global memory access uses the U32, U32x2 and U32x4 views), and SPIRV-Cross
    // (6c09849f, the revision MoltenVK 1.4.2 pins) aliases a fixed-size descriptor array only inside a Metal argument buffer.
    // MoltenVK binds a push set's resources one by one, never through an argument buffer (MVKDescriptorSet.mm
    // pickArgumentBufferMode), so each such pipeline failed to translate ("Attempting to alias same binding with a descriptor
    // array which is not implemented through argument buffers"); its ordinary sets are Metal 3 argument buffers. The same for a
    // stage with more than 8 storage images and storage texel buffers: SPIRV-Cross declares each access::read_write (the back end
    // marks none NonWritable or NonReadable), and Metal's compiler takes at most 8 read_write textures in a function outside an
    // argument buffer ("number of textures with read_write access exceeds maximum supported (8)"), whatever the device's
    // maxPerStageDescriptorStorageImages (256) says. And for a stage whose descriptors would not fit the Metal function's own
    // argument tables, where MoltenVK numbers a pushed set's buffers, textures and samplers by stage (vk_draw.cpp push_buffers,
    // kPushTextures, kPushSamplers): Metal's compiler refuses a buffer index past 30, a texture index past 127 and a sampler index
    // past 15, and MoltenVK keeps the top of each stage's buffer table for its implicit and vertex buffers, while its
    // maxPerStageDescriptorSampledImages (256) and maxPushDescriptors (287) count its argument buffers. All are shapes a pushed
    // set cannot take there: the pipeline fails, or a descriptor takes a vertex buffer's index, which MoltenVK does not check; an
    // ordinary set takes them. Its ordinary sets are update-after-bind layouts from update-after-bind pools (vk_draw.cpp
    // ensure_layout, make_pool), so that Vulkan's per-stage limits for them are the update-after-bind ones, which MoltenVK sets to
    // what its argument buffers hold (500000 samplers a stage here), not the 16 samplers and 31 buffers of a Metal function;
    // MoltenVK reads neither flag. Not a change to the translation: the SPIR-V and the program cache's stamp are the same either
    // way. MoltenVK's driver only. RX_VK_SET_FOR_TABLES
    bool set_for_tables = false;
    // A program whose SPIR-V reads a storage buffer's length (OpArrayLength) in any stage gets an ordinary descriptor set instead
    // of a pushed one (vk_draw.cpp layout_pushes; each stage's note: Stage::array_length, made with spirv_lengths.h). MoltenVK
    // 1.4.2 writes the buffer sizes SPIRV-Cross reads for OpArrayLength in a discretely bound set only when a set is bound
    // (MVKCommandEncoderState.mm bindDescriptorSets), never when one is pushed (pushDescriptorSet), and binds every push set
    // discretely: each pushed storage buffer's length read 0 whatever its range, where an ordinary set's (a Metal 3 argument
    // buffer with its own sizes) was exact (a GPU check on an M4 Max, reports/2026-11-14-null-range-probe.md). The back end
    // measures storage buffers in its global memory search (spirv_emit_context.cpp DefineGlobalMemoryFunctions:
    // native_global_bounds' candidates and every single storage buffer), so in a pushed program no buffer ever held a global
    // address: its global stores and atomics were dropped, the atomics returned 0, and loads the page table does not serve read
    // 0. Not a change to the translation: the SPIR-V and the program cache's stamp are the same either way. MoltenVK's driver
    // only. RX_VK_SET_FOR_LENGTHS
    bool set_for_lengths = false;
    // A direct draw's 8-bit indices are bound with their own size (vkCmdBindIndexBuffer2KHR, VK_KHR_maintenance5), not to the end
    // of their buffer. MoltenVK 1.4.2 widens 8-bit indices to 16 bits on the GPU before every indexed draw, all the bound buffer
    // holds: the bind's offset to the buffer's end when no size is given (MVKCmdDraw.mm convertUint8IndexBuffer, setContent). LS
    // binds a guest pool's whole buffer at the indices, so a six-index draw in a 64 MB pool widened 64 MB into a temporary of the
    // next power of two over twice that, 128 MB. The command pool takes each from a pool of shared MTLBuffers that it never frees
    // while it lives, keeps every one that one command buffer needed at once (MVKMTLBufferAllocation.mm), and LS has 48 recording
    // pools: run #23's 128 MB IOAccelerator regions (98 at the title, 385 after the A) and the GPU's wire limit. With the draw's
    // size MoltenVK widens exactly the indices the draw reads, at the same point of the command buffer: what is drawn is the same.
    // An indirect draw's indices are read where the GPU finds them, any to its pool's end (index_extent), so it keeps the whole
    // buffer. MoltenVK's driver only. RX_VK_INDEX8_SIZE
    bool index8_size = false;
    // A render pass whose first operations clear whole attachments begins with those attachments' LOAD_OP_CLEAR (the depth's and the
    // stencil's each its own) instead of LOAD_OP_LOAD and vkCmdClearAttachments (vk_draw.cpp begin_pass, pass_settle; load_clear.h).
    // On a tile GPU a load reads the attachment from memory into tile memory, which a clear then overwrites: Metal's clear load action
    // only fills the tiles. Run #31 (field-dawn hold): 37.8 passes a frame begin with whole clears, 76 MB of the 650 MB loaded
    // (reports/2026-11-14-mac-startup-31.md, L2). Only where it is exact: every attachment the render area's size and single-sampled,
    // the clear of the whole render area and of every channel, a value both of MoltenVK's ways write alike (load_clear.h; measured by
    // LC-01, reports/2026-11-14-load-clear.md), nothing recorded between the pass's begin and the clears. Off by default: the E-series
    // measured it under the run-to-run noise on MoltenVK (reports/2026-11-15-mac-perf-before-after.md; noise 0.17 ms), and only what is
    // measured faster is adopted. RX_VK_LOAD_CLEAR=1 turns it on (with these values, which convert with no rounding, Vulkan's rules make
    // it exact on every driver: an owner item)
    bool load_clear = false;
    // (Widen8: widen8.h) A pass's 8-bit indices are widened to 16 bits by LS on the GPU before the pass begins, and its draws bind those
    // as VK_INDEX_TYPE_UINT16: MoltenVK widens every 8-bit indexed draw's itself in a compute encoder, which ends the Metal render pass
    // (stored) and begins it again (loaded) at each such draw (MVKCmdDraw.mm convertUint8IndexBuffer). Both forms of each range
    // (restart's, 0xFF to 0xFFFF, and the zero-extended one), read from the same binding with nothing between that may write it; a
    // draw binds the one its restart asks for (widen8::mapped: index8_raw's rule, or MoltenVK's values with it off). MoltenVK's driver
    // only (widen8_on). Off by default: the E-series measured it under the run-to-run noise (reports/2026-11-15-mac-perf-before-after.md).
    // RX_VK_WIDEN8=1 turns it on. index8_raw's widening at the draw does not need it
    bool widen8 = false;
    // (Widen8: widen8.h) An 8-bit indexed draw with restart off draws vertex 255 where its indices hold 0xFF, as NVN draws it: MoltenVK's
    // public build widens 0xFF to 0xFFFF whatever the draw's restart state (convertUint8Indices) and Metal restarts there, so those
    // primitives were lost. The draw binds widened indices zero-extended (widen8::mapped), from the ranges widened before its pass
    // (widen8) or, where none serves it, widened at the draw from its own binding, its pass ended and begun again for it as MoltenVK's
    // own widening ends the Metal pass (widen8::at_draw). On with widen8 on or off. MoltenVK's driver only. RX_VK_INDEX8_RAW=0:
    // MoltenVK's values, as before
    bool index8_raw = false;
};

/// Which of the fixes the device needs (before the RX_VK_ switches: vendor_fixes_env)
inline VendorFixes vendor_fixes(const VendorFacts& f) {
    VendorFixes x;
    x.fetch_bounds = f.vendor_id != 0x10DE;
    x.nan_bits = f.driver_id == VK_DRIVER_ID_AMD_PROPRIETARY && f.driver_info && std::strstr(f.driver_info, "proprietary shader compiler");
    switch (f.driver_id) {
    case VK_DRIVER_ID_AMD_PROPRIETARY:
    case VK_DRIVER_ID_AMD_OPEN_SOURCE:
    case VK_DRIVER_ID_MESA_RADV:
    case VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS:
    case VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA:
    case VK_DRIVER_ID_QUALCOMM_PROPRIETARY:
    case VK_DRIVER_ID_MESA_TURNIP:
        x.gather_offset = true;
        break;
    default:
        break;
    }
    x.set_for_tables = f.driver_id == VK_DRIVER_ID_MOLTENVK;
    x.set_for_lengths = f.driver_id == VK_DRIVER_ID_MOLTENVK;
    x.index8_size = f.driver_id == VK_DRIVER_ID_MOLTENVK;
    x.load_clear = false;   // (off by default: under the noise, reports/2026-11-15-mac-perf-before-after.md; RX_VK_LOAD_CLEAR=1)
    x.widen8 = false;       // (off by default: under the noise, reports/2026-11-15-mac-perf-before-after.md; RX_VK_WIDEN8=1)
    x.index8_raw = f.driver_id == VK_DRIVER_ID_MOLTENVK;
    return x;
}

/// The RX_VK_ switches over them: 0 off, anything else on, unset as the device has it. get: getenv, or a test's own
template <class Get> void vendor_fixes_env(VendorFixes& x, Get get) {
    const auto over = [&](const char* name, bool& v) {
        if (const char* e = get(name); e && *e) v = std::atoi(e) != 0;
    };
    over("RX_VK_FETCH_BOUNDS", x.fetch_bounds);
    over("RX_VK_NAN_BITS", x.nan_bits);
    over("RX_VK_GATHER_OFFSET", x.gather_offset);
    over("RX_VK_SET_FOR_TABLES", x.set_for_tables);
    over("RX_VK_SET_FOR_LENGTHS", x.set_for_lengths);
    over("RX_VK_INDEX8_SIZE", x.index8_size);
    over("RX_VK_LOAD_CLEAR", x.load_clear);
    over("RX_VK_WIDEN8", x.widen8);
    over("RX_VK_INDEX8_RAW", x.index8_raw);
}

} // namespace mkwvk
