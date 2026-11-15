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
    // Each preparation worker compiles with a pipeline cache of its own, merged into the start's cache after the workers join
    // (worker_caches.h; vk_draw.cpp create_cached), and a compile in play goes into a cache of its own merged into the play
    // generation's at once. MoltenVK holds one lock per pipeline cache across the SPIR-V to MSL conversion and Metal's compile
    // (MVKPipeline.mm getShaderLibrary), so the workers sharing one cache compiled one pipeline at a time: 5 compute variants a
    // second in the Mac's first start. Not a change to what is built, nor to the cache's file: the same pipelines end up in the
    // same cache. MoltenVK's driver only (on with pipelineCreationCacheControl, which keeps the start's cache asked first, and never
    // with vk_draw.cpp's fetch lock, Intel's: worker_caches_on).
    // RX_VK_WORKER_CACHES
    bool worker_caches = false;
    // The pipeline cache's files (cache/longshot_vk_pipelines.bin and its play files) are neither read at the start nor written (vk_draw.cpp
    // pcache_load_off, pcache_files_unused): the cache starts empty each run and lives in memory, and play's generations are not
    // written. MoltenVK 1.4.2 keeps MSL, not GPU code, in a pipeline cache, and reading one compiles every stored library one after
    // another on the reading thread (MVKPipeline.mm readData): a later start that read 80 saved libraries took 6.6 s to have its 64
    // pipelines, one that compiled them from SPIR-V on 16 threads 1.4 s (a GPU check on an M4 Max, Metal's own cache blocked); at
    // the game's scale the read is tens of minutes at every start. Its driver keeps nothing of its own across runs that a cache-only
    // ask finds, so the files were the only carrier, and nothing else reads them. MoltenVK's driver only. Its switch is the cache file's own,
    // RX_VK_PCACHE_LOAD (1: read and written as on every other driver; 0: not read, which elsewhere keeps its old meaning), applied
    // where the files are read, not in vendor_fixes_env
    bool pcache_no_load = false;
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
    // The compiles run in Metal's compiler service, a process of its own whose compiles of the biggest programs take minutes and
    // which can end in one (an LLVM bad_alloc on an M4 Max, reports/2026-11-14-mac-startup-12.md), so (precompile_handoff.h):
    // the start's precompile lets the title start once nothing has finished for RX_VK_PRECOMPILE_STALL_S seconds, or once
    // everything is handed out and only long compiles still run, and builds the rest behind the game (every item still built);
    // it takes the noted pipelines first and what an earlier run found slow last; a compile over RX_VK_SLOW_COMPILE_S seconds
    // is named with its program, kind, stage and SPIR-V words while it runs and when it ends; and a pipeline whose compile failed
    // is compiled once more with a new pipeline cache, as MoltenVK keeps a failed library in the cache it was compiled with
    // (MVKShaderModule.mm addShaderLibrary). MoltenVK's and KosmicKrisp's drivers: KosmicKrisp too compiles Metal source in that
    // service, at pipeline creation (Mesa 269a955c kk_shader.c, MTL4Compiler), and its compiles grow faster with size than
    // MoltenVK's (reports/2026-11-14-kk-slow.md section 5, KK-03: 1.0x MoltenVK's at 3,003 SPIR-V words, 2.5x at 29,310, 5.8x
    // at 110,406; 16 at once 4.7x), so start 20, which compiled every compute variant in its preparation, never left it.
    // RX_VK_COMPILER_SERVICE
    bool compiler_service = false;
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
    // (Widen8: widen8.h) An 8-bit indexed draw with restart off draws vertex 255 where its indices hold 0xFF, as NVN draws it: MoltenVK's
    // public build widens 0xFF to 0xFFFF whatever the draw's restart state (convertUint8Indices) and Metal restarts there, so those
    // primitives were lost. The draw binds indices widened zero-extended by LS at the draw from its own binding (or a range so widened
    // for an earlier draw of its pass with the same binding), its pass ended and begun again for it as MoltenVK's own widening ends the
    // Metal pass (widen8::at_draw). MoltenVK's driver only. RX_VK_INDEX8_RAW=0: MoltenVK's values, as before
    bool index8_raw = false;
};

/// Which of the fixes the device needs (before the RX_VK_ switches: vendor_fixes_env)
inline VendorFixes vendor_fixes(const VendorFacts& f) {
    VendorFixes x;
    x.fetch_bounds = f.vendor_id != 0x10DE;
    x.worker_caches = f.driver_id == VK_DRIVER_ID_MOLTENVK;
    x.pcache_no_load = f.driver_id == VK_DRIVER_ID_MOLTENVK;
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
    x.compiler_service = f.driver_id == VK_DRIVER_ID_MOLTENVK || f.driver_id == VK_DRIVER_ID_MESA_KOSMICKRISP;
    x.index8_size = f.driver_id == VK_DRIVER_ID_MOLTENVK;
    x.index8_raw = f.driver_id == VK_DRIVER_ID_MOLTENVK;
    return x;
}

/// The RX_VK_ switches over them: 0 off, anything else on, unset as the device has it. get: getenv, or a test's own
template <class Get> void vendor_fixes_env(VendorFixes& x, Get get) {
    const auto over = [&](const char* name, bool& v) {
        if (const char* e = get(name); e && *e) v = std::atoi(e) != 0;
    };
    over("RX_VK_WORKER_CACHES", x.worker_caches);
    over("RX_VK_FETCH_BOUNDS", x.fetch_bounds);
    over("RX_VK_NAN_BITS", x.nan_bits);
    over("RX_VK_GATHER_OFFSET", x.gather_offset);
    over("RX_VK_SET_FOR_TABLES", x.set_for_tables);
    over("RX_VK_SET_FOR_LENGTHS", x.set_for_lengths);
    over("RX_VK_COMPILER_SERVICE", x.compiler_service);
    over("RX_VK_INDEX8_SIZE", x.index8_size);
    over("RX_VK_INDEX8_RAW", x.index8_raw);
}

} // namespace mkwvk
