"""What each PC gets by being what it is (gpu/vk/device_policy.h), on made-up PCs, and where the renderer fills and reads it.

device_policy() is compiled with the Vulkan headers and run on the facts of PCs players have: NVIDIA's driver on Linux
and Windows (4, 6, 8 and 24 GB cards), NVK, AMD's Windows driver in its two compiler branches, on a Navi 22 card and on
the graphics in a Ryzen 7000 desktop CPU, RADV on an RDNA 2 card, on a GCN card and on the Steam Deck, AMDVLK, Intel's
Windows driver on an integrated GPU with 4 threads and on two Arc cards, ANV, llvmpipe. For each PC the check names
every field of DevicePolicy: the yes/no fields that are on (every other one must be off) and every number. A rule that
leaks to a PC it is not for, or a new field no PC here expects, fails by name.

The values are the rules as the renderer has them today, which device_policy() repeats while most sites still decide for
themselves; where the study of these rules doubts one, the PC's comment says so and the value is today's all the same.
The sizes are in whole MB. Nothing here reads a switch: the header reads none.

Then the rules' edges (policy_rule), the log block (five "vk: policy:" lines a PC, each under 900 characters, whatever
the driver calls itself), and the source: create_device fills the facts and makes the policy before the device, the start
logs the block, the sites this step moved read the policy, and neither is in a file of the shader translation's stamp.

    python -I -B tests/test_device_policy.py --headers <Vulkan-Headers/include> [--cxx g++]
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"

# The yes/no fields, in DevicePolicy's order
BOOLS = """fetch_bounds nan_bits gather_offset frag_shuffle_fallback position_invariant mesh_no_optimizer
amd_retry_no_optimizer amd_cloth_no_optimizer fault_gate_serial task_mesh_fallback intel_compile_gate compute_builds_serial
pcache_fetch_lock split_before_draw astc_on_cpu inline_deku_web_loads dma_buf_imports nv_checkpoints allowance_at_count_rule
mirrors ub_snapshot split_ub_flush native_float_add warp64 batch_submits mma_unroll_try global_table_loop occ_copy
intel_side_by_side_auto fsr4_tune gpu_clock_peak presenter_queue pcache_small_pc small_vram_textures astc_bc_all
room_in_blocks_rule squeeze_damped linux_hold_caps_budget dlss_cnn auto_render_third rtx rdna4 threaded_auto_cpus
drop_modules_small_ram""".split()
# The numbers: the field and how the fixture prints it (sizes in whole MB; -1: no limit)
NUMS = [
    ("equal_depth_bias", "(long long)p.equal_depth_bias"),
    ("mesh_mode", "(long long)p.mesh_mode"),
    ("fallback_phi_limit", "(long long)p.fallback_phi_limit"),
    ("retired_mode", "(long long)p.retired_mode"),
    ("idle_import_high_pct", "(long long)p.idle_import_high_pct"),
    ("import_chunk_mb", "(long long)p.import_chunk_mb"),
    ("texture_budget", "mbs(p.texture_budget)"),
    ("mirror_budget", "mbs(p.mirror_budget)"),
    ("target_pool_mb", "(long long)p.target_pool_mb"),
    ("compact_min_free", "mbs(p.compact_min_free)"),
    ("wb_shadow_cap", "mbs(p.wb_shadow_cap)"),
    ("cap_spare_max", "mbs(p.cap_spare_max)"),
    ("staging_keep", "mbs(p.staging_keep)"),
    ("image_blocks_at_start", "(long long)p.image_blocks_at_start"),
    ("vma_block", "mbs(p.vma_block)"),
    ("target_block", "mbs(p.target_block)"),
    ("count_line_pct", "(long long)p.count_line_pct"),
    ("auto_tier", "(long long)p.auto_tier"),
    ("workers", "(long long)p.workers"),
    ("capture_helpers", "(long long)p.capture_helpers"),
    ("texture_threads", "(long long)p.texture_threads"),
    ("texture_gather_threads", "(long long)p.texture_gather_threads"),
    ("program_workers_in_play", "(long long)p.program_workers_in_play"),
]
NUM_NAMES = [n for n, _ in NUMS]

INTEL = 101 << 14   # (Intel's Windows driverVersion: 101 << 14 | the build)
AMD_OLD = "(AMD proprietary shader compiler)"

# The facts' columns, in the fixture's struct D's order:
#   vendor, device, driver id, driver version, device type, driverInfo, the GPU's name, windows, SteamDeck=1,
#   VRAM heap MB, allowed at the start MB, RAM MB, CPUs, usable CPUs,
#   mesh shaders, buffer device addresses, float add, cooperative matrices, NV checkpoints, 16-bit stage inputs,
#   dynamic indexing of storage buffer arrays, lanes, most lanes, the stages pinned to 32
# num: the numbers in NUM_NAMES' order:
#   equal depth bias, mesh mode, phi limit, retired mode (1 at once, 2 after a wait), idle imports' high %, import chunk MB,
#   textures MB, mirrors MB, target pool MB, compaction from MB, shadows MB, spare captures MB (-1 none), staging kept MB,
#   blocks at the start, VMA block MB, target block MB, count line %, auto tier,
#   workers, capture helpers, texture threads, gather threads, program workers in play
PCS = [
    dict(name="RTX 3090 (24 GB), NVIDIA's Linux driver, 24 threads",
         facts=(0x10DE, 0x2204, "NVIDIA_PROPRIETARY", 0, "DISCRETE_GPU", "580.105.08", "NVIDIA GeForce RTX 3090", 0, 0,
                24576, 24000, 32768, 24, 24, 1, 1, 1, 1, 1, 1, 1, 32, 32, 0),
         on="inline_deku_web_loads nv_checkpoints allowance_at_count_rule mirrors split_ub_flush native_float_add "
            "presenter_queue room_in_blocks_rule rtx threaded_auto_cpus",
         num=(0, 0, 0, 1, 85, 4, 11000, 3072, 768, 512, 3000, -1, 256, 24, 64, 32, 97, 5, 6, 4, 8, 6, 4)),
    # (an 8 GB card: every large ASTC texture as BC3, the squeeze damped, 12 blocks at the start and the 32 MB blocks)
    dict(name="RTX 4070 Laptop (8 GB), NVIDIA's Windows driver",
         facts=(0x10DE, 0x2860, "NVIDIA_PROPRIETARY", 0, "DISCRETE_GPU", "581.57", "NVIDIA GeForce RTX 4070 Laptop GPU", 1, 0,
                8188, 7400, 16200, 16, 16, 1, 1, 1, 1, 1, 1, 1, 32, 32, 0),
         on="inline_deku_web_loads nv_checkpoints allowance_at_count_rule mirrors split_ub_flush native_float_add "
            "presenter_queue astc_bc_all room_in_blocks_rule squeeze_damped rtx threaded_auto_cpus",
         num=(0, 0, 0, 1, 85, 4, 4776, 2047, 616, 462, 925, -1, 256, 12, 32, 16, 97, 3, 6, 4, 8, 6, 4)),
    # (a 4 GB card. The rules that ask the vendor take NVK for NVIDIA's compiler: no invariant positions, no fetch bounds,
    # the Deku web's loads inlined, the presenter's queue; the study doubts each. And it doubts the mirrors' 1365 MB here,
    # a third of the card, where mirror_budget.h argues for 256)
    dict(name="GTX 1650 (4 GB), NVK",
         facts=(0x10DE, 0x1F82, "MESA_NVK", 0, "DISCRETE_GPU", "Mesa 26.0.1", "NVIDIA GeForce GTX 1650 (NVK TU117)", 0, 0,
                4096, 3900, 16000, 8, 8, 0, 1, 0, 0, 0, 1, 1, 32, 32, 0),
         on="inline_deku_web_loads dma_buf_imports allowance_at_count_rule mirrors split_ub_flush presenter_queue "
            "small_vram_textures astc_bc_all room_in_blocks_rule squeeze_damped dlss_cnn drop_modules_small_ram",
         num=(0, 0, 0, 1, 85, 4, 2200, 1365, 325, 243, 487, 32, 128, 10, 32, 16, 97, 1, 2, 2, 4, 4, 2)),
    # (Navi 22: task + mesh draws on the compute fallback, and with it the retry without the optimizer)
    dict(name="RX 6700 XT, AMD's Windows driver (RDNA 2 compiler)",
         facts=(0x1002, 0x73DF, "AMD_PROPRIETARY", 0x800161, "DISCRETE_GPU", "26.10.1 " + AMD_OLD, "AMD Radeon RX 6700 XT", 1, 0,
                12272, 11500, 32600, 12, 12, 1, 1, 0, 0, 0, 1, 1, 64, 64, 0xFF),
         on="fetch_bounds nan_bits gather_offset frag_shuffle_fallback position_invariant mesh_no_optimizer "
            "amd_retry_no_optimizer amd_cloth_no_optimizer fault_gate_serial task_mesh_fallback allowance_at_count_rule "
            "mirrors split_ub_flush warp64 fsr4_tune room_in_blocks_rule threaded_auto_cpus",
         num=(0, 0, 0, 2, 0, 4, 7158, 2048, 768, 512, 1437, -1, 256, 24, 64, 32, 97, 4, 4, 4, 6, 6, 3)),
    # (the card has the float add, but no run on AMD has shown it right: the loop. The study doubts the fragment shuffles'
    # fallback and the unoptimized mesh programs on LLPC, where neither was measured)
    dict(name="RX 9070 XT, AMD's Windows driver (LLPC)",
         facts=(0x1002, 0x7550, "AMD_PROPRIETARY", 0x800161, "DISCRETE_GPU", "26.10.1 (LLPC)", "AMD Radeon RX 9070 XT", 1, 0,
                16304, 15300, 32600, 16, 16, 1, 1, 1, 1, 0, 1, 1, 64, 64, 0xFF),
         on="fetch_bounds gather_offset frag_shuffle_fallback position_invariant mesh_no_optimizer amd_cloth_no_optimizer "
            "fault_gate_serial allowance_at_count_rule mirrors split_ub_flush warp64 fsr4_tune room_in_blocks_rule rdna4 "
            "threaded_auto_cpus",
         num=(0, 0, 0, 2, 0, 4, 11000, 3072, 768, 512, 1912, -1, 256, 24, 64, 32, 97, 5, 6, 4, 8, 6, 4)),
    # (Compute for its mesh programs, with no Mesa version that ends it; one program's builds serial though issue 996 is
    # AMD's Windows driver: the study doubts both)
    dict(name="RX 6800 XT, RADV",
         facts=(0x1002, 0x73BF, "MESA_RADV", 0, "DISCRETE_GPU", "Mesa 26.2.5", "AMD Radeon RX 6800 XT (RADV NAVI21)", 0, 0,
                16368, 16000, 32000, 16, 16, 1, 1, 1, 0, 0, 1, 1, 64, 64, 0xFF),
         on="fetch_bounds gather_offset position_invariant fault_gate_serial dma_buf_imports allowance_at_count_rule mirrors "
            "split_ub_flush warp64 batch_submits mma_unroll_try fsr4_tune room_in_blocks_rule threaded_auto_cpus",
         num=(0, 2, 0, 1, 85, 4, 11000, 3072, 768, 512, 2000, -1, 256, 24, 64, 32, 97, 5, 6, 4, 8, 6, 4)),
    # (GCN: no batched submits, the phi limit. Its heap is 8192 MB exactly: the small blocks (<= 8 GB) and the large
    # card's 15% of blocks at the start (< 8 GB is the other branch), the two comparators the study names)
    dict(name="RX 580 (8 GB), RADV on GCN",
         facts=(0x1002, 0x67DF, "MESA_RADV", 0, "DISCRETE_GPU", "Mesa 26.2.5", "AMD Radeon RX 580 Series (RADV POLARIS10)", 0, 0,
                8192, 8000, 16000, 8, 8, 0, 1, 1, 0, 0, 0, 1, 64, 64, 0),
         on="fetch_bounds gather_offset position_invariant fault_gate_serial dma_buf_imports allowance_at_count_rule mirrors "
            "split_ub_flush warp64 mma_unroll_try fsr4_tune astc_bc_all room_in_blocks_rule squeeze_damped "
            "drop_modules_small_ram",
         num=(0, 2, 50000, 1, 85, 4, 4778, 2048, 666, 500, 1000, -1, 256, 24, 32, 16, 97, 1, 2, 2, 4, 4, 2)),
    # (no mirrors, so 16 MB chunks; the mirrors' budget is worked out all the same, by the heap. Uniform updates are still
    # written at each part's end and no snapshot is taken, which the study doubts for every GPU without mirrors)
    dict(name="Steam Deck (LCD), RADV",
         facts=(0x1002, 0x163F, "MESA_RADV", 0, "INTEGRATED_GPU", "Mesa 25.1.0", "AMD Custom GPU 0405 (RADV VANGOGH)", 0, 1,
                7168, 6800, 14800, 8, 8, 1, 1, 1, 0, 0, 1, 1, 64, 64, 0xFF),
         on="fetch_bounds gather_offset position_invariant fault_gate_serial dma_buf_imports allowance_at_count_rule "
            "split_ub_flush warp64 batch_submits mma_unroll_try fsr4_tune gpu_clock_peak small_vram_textures astc_bc_all "
            "squeeze_damped linux_hold_caps_budget drop_modules_small_ram",
         num=(0, 2, 0, 1, 85, 16, 2560, 1792, 566, 425, 512, -1, 256, 0, 32, 16, 90, 1, 2, 2, 4, 4, 2)),
    # (the Linux AMD rule asks the vendor, so AMDVLK gets Compute too, and LLPC's task and mesh programs go unoptimized:
    # the study doubts both)
    dict(name="RX 6800, AMDVLK",
         facts=(0x1002, 0x73BF, "AMD_OPEN_SOURCE", 0, "DISCRETE_GPU", "2025.Q2.1 (LLPC)", "AMD Radeon RX 6800", 0, 0,
                16368, 16000, 32000, 12, 12, 1, 1, 0, 0, 0, 1, 1, 64, 64, 0xFF),
         on="fetch_bounds gather_offset position_invariant mesh_no_optimizer fault_gate_serial dma_buf_imports "
            "allowance_at_count_rule mirrors split_ub_flush warp64 fsr4_tune room_in_blocks_rule threaded_auto_cpus",
         num=(0, 2, 0, 1, 85, 4, 11000, 3072, 768, 512, 2000, -1, 256, 24, 64, 32, 97, 5, 4, 4, 6, 6, 3)),
    # (4 threads beside an integrated GPU: Auto's 33%. It reports the float add, but its family is not on the list. The
    # part split before a plain draw is on though it has no mesh shaders, which the study doubts)
    dict(name="UHD Graphics (i3-1115G4, 16 GB, 4 threads), Intel's Windows driver",
         facts=(0x8086, 0x9A78, "INTEL_PROPRIETARY_WINDOWS", INTEL | 7088, "INTEGRATED_GPU", "101.7088", "Intel(R) UHD Graphics", 1, 0,
                8100, 7402, 16100, 4, 4, 0, 1, 1, 0, 0, 1, 1, 32, 32, 0xFF),
         on="fetch_bounds gather_offset position_invariant intel_compile_gate compute_builds_serial pcache_fetch_lock "
            "split_before_draw allowance_at_count_rule ub_snapshot small_vram_textures astc_bc_all squeeze_damped "
            "auto_render_third",
         num=(64, 0, 0, 2, 0, 16, 2560, 2025, 616, 462, 512, -1, 256, 0, 32, 16, 90, 1, 2, 2, 2, 2, 2)),
    # (Battlemage from 101.9154: side by side, so no gate, and the float add. Compute builds stay one at a time though
    # the gate is open, which the study doubts)
    dict(name="Arc B580, Intel's Windows driver 101.9154",
         facts=(0x8086, 0xE20B, "INTEL_PROPRIETARY_WINDOWS", INTEL | 9154, "DISCRETE_GPU", "101.9154", "Intel(R) Arc(TM) B580 Graphics",
                1, 0, 12216, 11600, 32500, 20, 20, 1, 1, 1, 0, 0, 1, 1, 32, 32, 0xFF),
         on="fetch_bounds gather_offset position_invariant compute_builds_serial pcache_fetch_lock split_before_draw "
            "allowance_at_count_rule mirrors ub_snapshot split_ub_flush native_float_add occ_copy intel_side_by_side_auto "
            "room_in_blocks_rule threaded_auto_cpus",
         num=(64, 0, 0, 2, 0, 4, 7126, 2048, 768, 512, 1450, -1, 256, 24, 64, 32, 97, 4, 6, 4, 8, 6, 4)),
    # (an Arc A card: the gate, and the loop for float adds, which the study doubts on Intel's Windows driver)
    dict(name="Arc A750, Intel's Windows driver 101.9175",
         facts=(0x8086, 0x56A1, "INTEL_PROPRIETARY_WINDOWS", INTEL | 9175, "DISCRETE_GPU", "101.9175", "Intel(R) Arc(TM) A750 Graphics",
                1, 0, 8128, 7700, 16200, 12, 12, 1, 1, 1, 0, 0, 1, 1, 32, 32, 0xFF),
         on="fetch_bounds gather_offset position_invariant intel_compile_gate compute_builds_serial pcache_fetch_lock "
            "split_before_draw allowance_at_count_rule mirrors ub_snapshot split_ub_flush occ_copy astc_bc_all "
            "room_in_blocks_rule squeeze_damped threaded_auto_cpus",
         num=(64, 0, 0, 2, 0, 4, 4741, 2032, 641, 481, 962, -1, 256, 12, 32, 16, 97, 3, 4, 4, 6, 6, 3)),
    # (the Intel rules that ask the vendor reach Mesa's driver: serial compute builds, the equal-depth margin, the part
    # split; the study doubts each, as their reasons name igvk64)
    dict(name="Iris Xe, ANV",
         facts=(0x8086, 0x9A49, "INTEL_OPEN_SOURCE_MESA", 0, "INTEGRATED_GPU", "Mesa 26.0.1", "Mesa Intel(R) Xe Graphics (TGL GT2)", 0, 0,
                11850, 10000, 15800, 8, 8, 0, 1, 1, 0, 0, 1, 1, 32, 32, 0xFF),
         on="fetch_bounds gather_offset position_invariant compute_builds_serial split_before_draw dma_buf_imports "
            "allowance_at_count_rule ub_snapshot global_table_loop small_vram_textures astc_bc_all linux_hold_caps_budget "
            "drop_modules_small_ram",
         num=(64, 0, 0, 1, 85, 16, 2560, 2048, 768, 512, 512, -1, 256, 0, 64, 32, 90, 1, 2, 2, 4, 4, 2)),
    # (neither discrete nor integrated: no mirrors, yet a dedicated card's budgets, blocks at the start and 97% line.
    # The study doubts it: the two tests are not a partition)
    dict(name="llvmpipe",
         facts=(0x10005, 0, "MESA_LLVMPIPE", 0, "CPU", "Mesa 26.0.1 (LLVM 20.1.8)", "llvmpipe (LLVM 20.1.8, 256 bits)", 0, 0,
                32000, 25600, 32000, 16, 16, 0, 1, 0, 0, 0, 1, 1, 8, 8, 0),
         on="fetch_bounds position_invariant dma_buf_imports allowance_at_count_rule split_ub_flush room_in_blocks_rule "
            "threaded_auto_cpus",
         num=(0, 0, 0, 1, 85, 16, 11000, 3072, 768, 512, 3200, -1, 256, 24, 64, 32, 97, 1, 6, 4, 8, 6, 4)),
    # (a 6 GB card: the small spares and staging, the CNN model. The study doubts its 1700 MB of mirrors, set before
    # mirror_budget.h's rule is reached)
    dict(name="RTX 3060 Laptop (6 GB), NVIDIA's Windows driver",
         facts=(0x10DE, 0x2520, "NVIDIA_PROPRIETARY", 0, "DISCRETE_GPU", "581.57", "NVIDIA GeForce RTX 3060 Laptop GPU", 1, 0,
                6144, 5700, 16200, 16, 16, 1, 1, 1, 1, 1, 1, 1, 32, 32, 0),
         on="inline_deku_web_loads nv_checkpoints allowance_at_count_rule mirrors split_ub_flush native_float_add "
            "presenter_queue astc_bc_all room_in_blocks_rule squeeze_damped dlss_cnn rtx threaded_auto_cpus",
         num=(0, 0, 0, 1, 85, 4, 3584, 1700, 475, 356, 712, 32, 128, 12, 32, 16, 97, 2, 6, 4, 8, 6, 4)),
    dict(name="RTX 4090 (24 GB), NVIDIA's Windows driver",
         facts=(0x10DE, 0x2684, "NVIDIA_PROPRIETARY", 0, "DISCRETE_GPU", "581.57", "NVIDIA GeForce RTX 4090", 1, 0,
                24564, 23500, 65000, 32, 32, 1, 1, 1, 1, 1, 1, 1, 32, 32, 0),
         on="inline_deku_web_loads nv_checkpoints allowance_at_count_rule mirrors split_ub_flush native_float_add "
            "presenter_queue room_in_blocks_rule rtx threaded_auto_cpus",
         num=(0, 0, 0, 1, 85, 4, 11000, 3072, 768, 512, 2937, -1, 256, 24, 64, 32, 97, 5, 6, 4, 8, 6, 4)),
    # (no mesh shaders: Minimum, and no task + mesh fallback to choose)
    dict(name="RX 5700 (8 GB), AMD's Windows driver (RDNA 1 compiler)",
         facts=(0x1002, 0x731F, "AMD_PROPRIETARY", 0x800161, "DISCRETE_GPU", "25.9.1 " + AMD_OLD, "AMD Radeon RX 5700", 1, 0,
                8176, 7378, 16300, 12, 12, 0, 1, 0, 0, 0, 1, 1, 64, 64, 0x20),
         on="fetch_bounds nan_bits gather_offset frag_shuffle_fallback position_invariant mesh_no_optimizer "
            "amd_cloth_no_optimizer fault_gate_serial allowance_at_count_rule mirrors split_ub_flush warp64 fsr4_tune "
            "astc_bc_all room_in_blocks_rule squeeze_damped threaded_auto_cpus",
         num=(0, 0, 0, 2, 0, 4, 4769, 2044, 614, 461, 922, -1, 256, 12, 32, 16, 97, 1, 4, 4, 6, 6, 3)),
    # (ASTC on the CPU. The process may use 8 of the PC's 24 threads: the workers go by the 24, Threaded rendering's Auto
    # by the 8, which the study names as two ways of counting)
    dict(name="Ryzen 9 7900X's graphics (32 GB), AMD's Windows driver, on 8 of 24 threads",
         facts=(0x1002, 0x164E, "AMD_PROPRIETARY", 0x800161, "INTEGRATED_GPU", "26.10.1 " + AMD_OLD, "AMD Radeon(TM) Graphics", 1, 0,
                16300, 10232, 32600, 24, 8, 1, 1, 0, 0, 0, 1, 1, 64, 64, 0xFF),
         on="fetch_bounds nan_bits gather_offset frag_shuffle_fallback position_invariant mesh_no_optimizer "
            "amd_cloth_no_optimizer fault_gate_serial astc_on_cpu allowance_at_count_rule split_ub_flush warp64 fsr4_tune "
            "astc_bc_all",
         num=(0, 0, 0, 2, 0, 16, 4096, 3072, 768, 512, 512, -1, 256, 0, 64, 32, 90, 1, 6, 4, 8, 6, 4)),
]

# The rules at their edges: the fixture's expression, and its value (sizes in whole MB; -1: no limit)
MB = "* policy_rule::kMB"
RULES = [
    ("mbs(policy_rule::cap_spare_max(0))", -1),                       # (allowance not known: no limit)
    ("mbs(policy_rule::cap_spare_max(6656 %s))" % MB, 32),
    ("mbs(policy_rule::cap_spare_max(6656 %s + 1))" % MB, -1),
    ("mbs(policy_rule::staging_keep(0))", 256),
    ("mbs(policy_rule::staging_keep(6656 %s))" % MB, 128),
    ("mbs(policy_rule::staging_keep(6656 %s + 1))" % MB, 256),
    ("(long long)policy_rule::small_vram_textures(4608 %s, false, 0)" % MB, 1),
    ("(long long)policy_rule::small_vram_textures(4608 %s + 1, false, 0)" % MB, 0),
    ("(long long)policy_rule::small_vram_textures(0, false, 0)", 0),
    ("(long long)policy_rule::small_vram_textures(0, true, 16384 %s)" % MB, 1),
    ("(long long)policy_rule::small_vram_textures(0, true, 16384 %s + 1)" % MB, 0),
    ("(long long)policy_rule::small_vram_textures(0, true, 0)", 0),   # (RAM not known: not small by it)
    ("mbs(policy_rule::wb_shadow_cap(0, false))", 512),
    ("mbs(policy_rule::wb_shadow_cap(8000 %s, true))" % MB, 512),
    ("mbs(policy_rule::wb_shadow_cap(2048 %s, true))" % MB, 256),
    ("mbs(policy_rule::wb_shadow_cap(16000 %s, false))" % MB, 2000),
    ("mbs(policy_rule::mirror_budget(0))", 3072),
    ("mbs(policy_rule::mirror_budget(6656 %s))" % MB, 1700),
    ("mbs(policy_rule::mirror_budget(6660 %s))" % MB, 1665),          # (past 6.5 GB: mirror_budget.h's quarter)
    ("mbs(policy_rule::integrated_texture_budget(3000 %s, 0))" % MB, 1024),   # (RAM not known: as 8 GB, the 1 GB floor)
    ("mbs(policy_rule::integrated_texture_budget(512 %s, 32768 %s))" % (MB, MB), 512),   # (never more than the share)
    ("mbs(policy_rule::integrated_texture_budget(6144 %s, 65536 %s))" % (MB, MB), 6144),
    ("mbs(policy_rule::vma_block(8192 %s))" % MB, 32),
    ("mbs(policy_rule::vma_block(8192 %s + 1))" % MB, 64),
    ("mbs(policy_rule::target_block(8192 %s))" % MB, 16),
    ("mbs(policy_rule::target_block(8192 %s + 1))" % MB, 32),
    # (the workers' steps: 2 up to 8 threads, 4 at 15 and 6 at 16, which the study doubts)
    ("(long long)policy_rule::workers(0)", 2),
    ("(long long)policy_rule::workers(8)", 2),
    ("(long long)policy_rule::workers(9)", 3),
    ("(long long)policy_rule::workers(15)", 4),
    ("(long long)policy_rule::workers(16)", 6),
    ("(long long)policy_rule::capture_helpers(11)", 2),
    ("(long long)policy_rule::capture_helpers(12)", 4),
    ("(long long)policy_rule::texture_threads(0)", 1),
    ("(long long)policy_rule::texture_threads(64)", 8),
    ("(long long)policy_rule::texture_gather_threads(64)", 6),
    ("(long long)policy_rule::program_workers_in_play(0, 1)", 1),     # (never more than the process may use)
    ("(long long)policy_rule::program_workers_in_play(24, 24)", 4),
    ("(long long)policy_rule::program_workers_in_play(4, 4)", 2),
    # (the float add's list: NVIDIA's driver; Intel's Windows driver by family, from the driver that was run)
    ("(long long)policy_rule::native_fadd_listed(VK_DRIVER_ID_NVIDIA_PROPRIETARY, 0x2204, 0)", 1),
    ("(long long)policy_rule::native_fadd_listed(VK_DRIVER_ID_MESA_NVK, 0x2204, 0)", 0),
    ("(long long)policy_rule::native_fadd_listed(VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS, 0x7D55, 101u << 14 | 9175u)", 1),
    ("(long long)policy_rule::native_fadd_listed(VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS, 0x7D55, 101u << 14 | 9174u)", 0),
    ("(long long)policy_rule::native_fadd_listed(VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS, 0xE20B, 101u << 14 | 9153u)", 0),
    ("(long long)policy_rule::native_fadd_listed(VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS, 0xB080, 101u << 14 | 9150u)", 1),
    ("(long long)policy_rule::native_fadd_listed(VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS, 0xB080, 101u << 14 | 9149u)", 0),
    ("(long long)policy_rule::native_fadd_listed(VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS, 0x56A1, 101u << 14 | 9999u)", 0),
    ("(long long)policy_rule::native_fadd_listed(VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA, 0x7D55, 0xFFFFFFFFu)", 0),
    ("(long long)policy_rule::native_fadd_listed(VK_DRIVER_ID_AMD_PROPRIETARY, 0x7550, 0xFFFFFFFFu)", 0),
]

FIXTURE = r"""
#include <cstdio>
#include <cstring>
#include <string>
#include "device_policy.h"
using namespace mkwvk;
struct D {
    const char* name;
    uint32_t vendor, device;
    VkDriverId driver;
    uint32_t version;
    VkPhysicalDeviceType type;
    const char* info;
    const char* gpu;
    int windows, deck;
    uint64_t vram_mb, allowed_mb, ram_mb;
    unsigned cpus, usable;
    int mesh, bda, fadd, coop, checkpoints, io16, dynamic;
    uint32_t lanes, lanes_max, sg32;
};
static DeviceFacts facts_of(const D& d) {
    DeviceFacts f;
    f.vendor_id = d.vendor, f.device_id = d.device, f.driver_version = d.version;
    f.driver_id = d.driver, f.device_type = d.type, f.driver_info = d.info, f.device_name = d.gpu;
    f.windows = d.windows != 0, f.steam_deck_env = d.deck != 0;
    f.vram_heap = d.vram_mb << 20, f.allowed_at_start = d.allowed_mb << 20, f.ram = d.ram_mb << 20;
    f.cpus_all = d.cpus, f.cpus_usable = d.usable;
    f.mesh_shader = d.mesh != 0, f.mesh_queries = d.mesh != 0, f.buffer_device_address = d.bda != 0;
    f.float32_atomic_add = d.fadd != 0, f.coop_matrix_ext = d.coop != 0, f.nv_checkpoints_ext = d.checkpoints != 0;
    f.storage_io16 = d.io16 != 0, f.storage_buffer_array_dynamic_indexing = d.dynamic != 0, f.robust_image_access = true;
    f.subgroup_size = d.lanes, f.subgroup_max = d.lanes_max, f.sg32_stages = d.sg32;
    return f;
}
static long long mbs(uint64_t bytes) { return bytes == ~0ull ? -1 : (long long)(bytes >> 20); }
static void log_block(int k, const DevicePolicy& p, const DeviceFacts& f) {
    VendorFixes x;
    x.fetch_bounds = p.fetch_bounds, x.nan_bits = p.nan_bits, x.gather_offset = p.gather_offset;
    device_policy_log(p, f, x, [&](const char* line) { std::printf("LOG %d %zu %s\n", k, std::strlen(line), line); });
}
int main() {
    const D devices[] = {
@@DEVICES@@
    };
    int k = 0;
    for (const D& d : devices) {
        const DeviceFacts f = facts_of(d);
        const DevicePolicy p = device_policy(f);
        std::printf("POLICY %d", k);
@@PRINTS@@
        std::printf("\n");
        log_block(k, p, f);
        k++;
    }
    {   // (a driver that says a lot about itself: the lines stay under their length)
        DeviceFacts f = facts_of(devices[0]);
        const std::string wordy(300, 'x');
        f.driver_info = wordy.c_str();
        log_block(-1, device_policy(f), f);
    }
    {   // (a PC nothing is known of: the defaults do not divide by a count or a size that is 0)
        const DeviceFacts none{};
        const DevicePolicy p = device_policy(none);
        std::printf("NONE %d %d %u %lld %lld\n", (int)p.mirrors, p.auto_tier, p.workers, mbs(p.texture_budget), mbs(p.mirror_budget));
    }
@@RULES@@
    return 0;
}
"""


def check_source():
    main = (VK / "vk_main.cpp").read_text(encoding="utf-8")
    create = block(main, "bool create_device() {")
    for text, why in (
        ("DeviceFacts& pf = dev.facts;", "the facts are not filled in dev.facts"),
        ("dev.policy = device_policy(pf);", "the policy is not made from the facts"),
        ("pf.driver_info = dev.driver.driverInfo;", "the facts' driverInfo does not point into the device's own copy"),
    ):
        if text not in create:
            raise SystemExit("FAIL: create_device: %s" % why)
    if not create.index("pf.sg32_stages = dev.sg32_stages;") < create.index("dev.policy = device_policy(pf);") \
            < create.index("vkCreateDevice(dev.physical, &ci"):
        raise SystemExit("FAIL: create_device: the policy is not made once every fact is filled, before the device")
    if "device_policy_log(dev.policy, dev.facts, dev.fixes," not in main:
        raise SystemExit("FAIL: vk_main.cpp does not log the policy block at the start")
    if main.index("device_policy_log(dev.policy, dev.facts, dev.fixes,") < main.index('logf("vk: create_device failed");'):
        raise SystemExit("FAIL: the policy block is logged before the device is made")
    # (the sites this step moved take their unset default from the policy, and keep their own switch)
    for path, marker, needs in (
        ("vk_texture.cpp", "bool astc_on_cpu() {", ("bool v = dev.policy.astc_on_cpu;", 'getenv("RX_VK_ASTC_CPU")')),
        ("vk_replay.cpp", "bool batch_on() {", ("e ? atoi(e) != 0 : dev.policy.batch_submits;", 'getenv("RX_VK_BATCH")')),
        ("vk_memory.cpp", "uint64_t cap_spare_max() {",
         ("policy_rule::cap_spare_max(vram_usage(&used, &allowed) ? allowed : 0)", 'getenv("RX_VK_CAP_SPARE_MB")')),
    ):
        body = block((VK / path).read_text(encoding="utf-8"), marker)
        for text in needs:
            if text not in body:
                raise SystemExit("FAIL: %s: %s no longer has %s" % (path, marker.split("(")[0].split()[-1], text))
    fsr4 = (VK / "vk_fsr4.cpp").read_text(encoding="utf-8")
    if 'env_switch("RX_VK_FSR4_TUNE") != 0 && dev.policy.fsr4_tune;' not in fsr4:
        raise SystemExit("FAIL: vk_fsr4.cpp: the tuning is not on by the policy's fsr4_tune, or its switch is gone")
    # (the header reads no switch, and nothing of it is in the translator's stamp: an edit to it must not have every player
    # translate again. nx2/translator_files.py lists the stamp's files)
    header = (VK / "device_policy.h").read_text(encoding="utf-8")
    if "getenv" in header:
        raise SystemExit("FAIL: device_policy.h reads the environment: the switches stay at the sites in this step")
    internal = (VK / "vk_internal.h").read_text(encoding="utf-8")
    if "DeviceFacts facts{};" not in internal or "DevicePolicy policy{};" not in internal:
        raise SystemExit("FAIL: vk_internal.h's Device does not hold the facts and the policy")
    sys.path.insert(0, str(ROOT / "nx2"))
    import translator_files
    for path in translator_files.files(str(VK)):
        text = Path(path).read_text(encoding="utf-8", errors="replace")
        if "device_policy" in text or "dev.policy" in text or "dev.facts" in text:
            raise SystemExit("FAIL: %s is in the shader translation's stamp and uses the device policy" % path)


def c_row(pc):
    (vendor, device, driver, version, kind, info, gpu, windows, deck, vram, allowed, ram, cpus, usable, mesh, bda, fadd, coop,
     checkpoints, io16, dynamic, lanes, lanes_max, sg32) = pc["facts"]
    return ('        {"%s", 0x%X, 0x%X, VK_DRIVER_ID_%s, 0x%Xu, VK_PHYSICAL_DEVICE_TYPE_%s, "%s", "%s", %d, %d, %dull, %dull, %dull, '
            '%du, %du, %d, %d, %d, %d, %d, %d, %d, %du, %du, 0x%Xu},'
            % (pc["name"], vendor, device, driver, version, kind, info, gpu, windows, deck, vram, allowed, ram, cpus, usable, mesh,
               bda, fadd, coop, checkpoints, io16, dynamic, lanes, lanes_max, sg32))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--headers", type=Path, required=True)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    check_source()
    for pc in PCS:   # (the table itself: every number given, every name on the list)
        if len(pc["num"]) != len(NUM_NAMES) or len(pc["facts"]) != 24:
            raise SystemExit("FAIL: the table's row for %s is short or long" % pc["name"])
        unknown = set(pc["on"].split()) - set(BOOLS)
        if unknown:
            raise SystemExit("FAIL: the table's row for %s names %s, no yes/no field" % (pc["name"], ", ".join(sorted(unknown))))
    prints = "\n".join('        std::printf(" %s=%%d", (int)p.%s);' % (n, n) for n in BOOLS) + "\n" + \
             "\n".join('        std::printf(" %s=%%lld", %s);' % (n, e) for n, e in NUMS)
    rules = "\n".join('    std::printf("RULE %d %%lld\\n", %s);' % (i, e) for i, (e, _) in enumerate(RULES))
    source = FIXTURE.replace("@@DEVICES@@", "\n".join(c_row(pc) for pc in PCS)).replace("@@PRINTS@@", prints) \
                    .replace("@@RULES@@", rules)
    with tempfile.TemporaryDirectory(prefix="device-policy-") as tmp:
        tmp = Path(tmp)
        cpp, exe = tmp / "fixture.cpp", tmp / "fixture"
        cpp.write_text(source, encoding="utf-8")
        r = subprocess.run([args.cxx, "-std=c++20", "-O1", "-Wall", "-I" + str(VK), "-I" + str(args.headers), str(cpp), "-o", str(exe)],
                           capture_output=True, text=True, timeout=300)
        if r.returncode:
            print(r.stdout + r.stderr)
            raise SystemExit("the fixture did not build")
        out = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30, check=True).stdout.splitlines()

    failures = []
    policies = {}
    logs = {}
    rule_values = {}
    none = None
    for line in out:
        word, _, rest = line.partition(" ")
        if word == "POLICY":
            k, _, fields = rest.partition(" ")
            policies[int(k)] = dict(f.split("=") for f in fields.split())
        elif word == "LOG":
            k, n, text = rest.split(" ", 2)
            logs.setdefault(int(k), []).append((int(n), text))
        elif word == "RULE":
            i, value = rest.split()
            rule_values[int(i)] = int(value)
        elif word == "NONE":
            none = rest.split()
        else:
            failures.append("a line the check does not know: %s" % line[:80])

    # (every field of the struct is one the fixture prints: a field added to DevicePolicy without a row here fails)
    header = (VK / "device_policy.h").read_text(encoding="utf-8")
    struct = block(header, "struct DevicePolicy {")
    for name in BOOLS + NUM_NAMES:
        if not any(("%s%s" % (name, end)) in struct for end in (" =", ",", ";")):
            failures.append("DevicePolicy has no field %s" % name)
    declared = 0
    for line in struct.splitlines():
        code = line.split("//")[0].strip()
        if code.endswith(";") and "=" in code and "(" not in code.split("=")[0]:
            declared += code.count("=")
    if declared != len(BOOLS) + len(NUM_NAMES):
        failures.append("DevicePolicy declares %d fields and the check names %d: add the new one to BOOLS or NUMS, with its "
                        "value on every PC" % (declared, len(BOOLS) + len(NUM_NAMES)))

    for k, pc in enumerate(PCS):
        got = policies.get(k)
        if got is None:
            failures.append("%s: no policy printed" % pc["name"])
            continue
        on = set(pc["on"].split())
        for name in BOOLS:
            if got.get(name) != ("1" if name in on else "0"):
                failures.append("%s: %s is %s, expected %s" % (pc["name"], name, got.get(name), "on" if name in on else "off"))
        for name, want in zip(NUM_NAMES, pc["num"]):
            if got.get(name) != str(want):
                failures.append("%s: %s is %s, expected %d" % (pc["name"], name, got.get(name), want))
    for k in list(range(len(PCS))) + [-1]:
        lines = logs.get(k, [])
        if len(lines) != 5:
            failures.append("PC %d: %d log lines, expected 5" % (k, len(lines)))
        for n, text in lines:
            if not text.startswith("vk: policy: ") or n != len(text) or n >= 900:
                failures.append("PC %d: a log line of %d characters that is not a 'vk: policy: ' line under 900: %s" % (k, n, text[:60]))
    for i, (expr, want) in enumerate(RULES):
        if rule_values.get(i) != want:
            failures.append("%s is %s, expected %d" % (expr, rule_values.get(i), want))
    # (nothing known: no mirrors, Minimum (no mesh shaders), 2 workers, 4 GB of textures, 3 GB of mirrors, as the rules say)
    if none != ["0", "1", "2", "4096", "3072"]:
        failures.append("a PC nothing is known of: %s, expected 0 1 2 4096 3072" % none)
    if failures:
        raise SystemExit("FAIL:\n  " + "\n  ".join(failures))
    print("ok: %d PCs, each of DevicePolicy's %d fields as today's rules have it; %d rule edges; the log block under 900 "
          "characters a line; the facts filled before the device and the moved sites reading the policy"
          % (len(PCS), len(BOOLS) + len(NUM_NAMES), len(RULES)))


if __name__ == "__main__":
    main()
