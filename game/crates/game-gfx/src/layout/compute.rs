//! Build `e0f3ccfa` offsets, flags, register conventions, and R7 `USED` estimates for the compute lifecycle
//! (`compute::life`).
//!
//! REA evidence backing this layout (verified in `E:/LongshotTools/nvnre-rea/` and `main-nvnre.exe`):
//! - `0x806650d0` (`nvnF96_806650d0`) `procedure_pseudo_code`:
//!   `ev_df830df9750a04a6d451eb9cca4a3a9051df8569de8a83a8e022f0436a0b1bee`
//!   (`procedure_callers`: `ev_13d4b99da9fbbcd870fef498830e322bd1663d60b1633a36b6344399e2abd48c`, 7 callers)
//! - `0x806668b0` (`nvnF53_806668b0`) `procedure_pseudo_code`:
//!   `ev_4c36105f2a4c9d1e605351994c878f2764c80953125609b4601911bb564f55ef`
//!   (`procedure_callers`: `ev_8e01eb6712372f0e1cba48fae64d28d0d6ae56e531a32e1ddabad07eebf4d1c3`, 7 callers)
//! - `0x8007de00` (`nvnF53_8007de00`) `procedure_pseudo_code`:
//!   `ev_4b3e00928642b94f68b7c524536b0b2ea8b2146eeb79e423a8846a2e42f67801`
//!   (`procedure_callers`: `ev_95a61b52316614e6b8a91d4163be8fe9b30fc9c896b807f5e3e50590b8f2aaf5`, 11 callers)
//! - `0x80527f00` (`nvnF201_80527f00`) `procedure_pseudo_code`:
//!   `ev_56b35f1b4011cbe4065e42e16bcca0a7327d4a1711f86c2d72f7a3306d6b5cf1`
//!   (`procedure_callers`: `ev_ca50b6f38d3dc7c9699a439efc72bf00296366c6a64bf27b31b26fd3f051c82d`)
//! - `0x84ca2d60` (`PTR_DAT_84ca2d60` -> `DAT_84e9fca8`) `xrefs`:
//!   `ev_ef4b84cb410790a2007ecef02460118ece74299b39b45a014e3e6c7f4ebc1afb`
//! - `got_pfnc_nvnCommandBufferGetCommandMemoryUsed` `find_xrefs_to_name`:
//!   `ev_2fd94ab24ebd14d6906286ea4435bc14ebcc8873c18915bd787511fc38fda23c`
//! - `[REA-PENDING]`: `trace_native_values` on `dl+0x182` and `[g+0x270]`, `analyze_function`, and
//!   `inspect_native_instruction` on the DL-entry stores (verified offline via `llvm-objdump` on `main-nvnre.exe`).

use crate::mem::Field;

// ---- registers at site entries ----

/// `0x806650d0` (`compute.begin`): destination DL (`x0`, `param_1`).
pub const BEGIN_DST_DL_REG: usize = 0;
/// `0x806650d0` (`compute.begin`): source DL (`x1`, `param_2`).
pub const BEGIN_SRC_DL_REG: usize = 1;
/// `0x806650d0` (`compute.begin`): queue index (`w2`, `param_3`).
pub const BEGIN_QUEUE_REG: usize = 2;
/// `0x806650d0` (`compute.begin`): flags (`w3`, `param_4`).
pub const BEGIN_FLAGS_REG: usize = 3;
/// `0x806650d0` (`compute.begin`): sort key (`w4`, `param_5`).
pub const BEGIN_SORT_KEY_REG: usize = 4;

/// `0x806668b0` (`compute.end`): DL (`x0`, `param_1`).
pub const END_DL_REG: usize = 0;

/// `0x8007de00` (`compute.endDeferred`): `g + 0x28` (`x0`, `param_1`).
pub const END_DEF_G28_REG: usize = 0;
/// `0x8007de00` (`compute.endDeferred`): DL (`x1`, `param_2`).
pub const END_DEF_DL_REG: usize = 1;
/// `0x8007de00` (`compute.endDeferred`): queue index (`w2`, `param_3`).
pub const END_DEF_QUEUE_REG: usize = 2;
/// `0x8007de00` (`compute.endDeferred`): DL slot offset (`w3`, `param_4`).
pub const END_DEF_SLOT_REG: usize = 3;
/// `0x8007de00` (`compute.endDeferred`): immediate submit flag (`w4`, `param_5`).
pub const END_DEF_IMMEDIATE_REG: usize = 4;

/// `0x805282f0` (`compute.submitDeferred`): `NVNqueue` object (`x0`).
pub const SUBMIT_QUEUE_REG: usize = 0;
/// `0x805282f0` (`compute.submitDeferred`): handle count (`w1`).
pub const SUBMIT_COUNT_REG: usize = 1;
/// `0x805282f0` (`compute.submitDeferred`): handle array pointer (`x2`).
pub const SUBMIT_HANDLES_REG: usize = 2;
/// `0x805282f0` (`compute.submitDeferred`): `got_pfnc_nvnQueueSubmitCommands` function pointer (`x8`).
pub const SUBMIT_FN_REG: usize = 8;

/// Offset from `g` to the sub-struct passed as `x0` to `0x8007de00` (`ev_4b3e0092...`).
pub const G_SUB_OFFSET: u64 = 0x28;

/// `0x806650d0` `BeginRecording` call site address (`ev_2be004b26d5ac6e69265ac9d74d1abb7c61c6974e8048ad9c836ccbd3c655d5f`).
pub const BEGIN_CENSUS_SITE: u64 = 0x8066_5580;

// ---- display list (DL) fields ----

/// DL's graphics/recording flag byte (`ev_4c36105f...` `+9`).
pub const DL_FLAGS_9: Field<u8> = Field::new(0x09);
/// DL's active `NVNcommandBuffer*` (`ev_df830df9...` `+0xd8`).
pub const DL_CB: Field<u64> = Field::new(0xd8);
/// DL's pending mode byte (`ev_4c36105f...` `+0x168`).
pub const DL_PENDING_168: Field<u8> = Field::new(0x168);
/// DL's linked DL entry (`+0x170`; `ev_df830df9...`).
pub const DL_ENTRY_170: Field<u64> = Field::new(0x170);
/// DL's active DL entry (`+0x178`; `ev_df830df9...`).
pub const DL_ENTRY_178: Field<u64> = Field::new(0x178);
/// DL's sequence slot (`i16`; `ev_df830df9...` `+0x180`).
pub const DL_SLOT: Field<u16> = Field::new(0x180);
/// DL's queue index (`u8`; `ev_df830df9...` `+0x182`).
pub const DL_QUEUE: Field<u8> = Field::new(0x182);
/// DL's recording mode (`u8`; `ev_df830df9...` `+0x183`).
pub const DL_REC_MODE: Field<u8> = Field::new(0x183);
/// DL's fixed chunk index when `(mgr+0xe8) & 1 == 0` (`u8`; `ev_df830df9...` `+0x186`).
pub const DL_CHUNK_IDX: Field<u8> = Field::new(0x186);
/// DL's state bits (`u8`; bit 1 recording, bit 2 overlap, bit 3 immediate-submitted; `ev_df830df9...` `+0x187`).
pub const DL_STATE: Field<u8> = Field::new(0x187);
/// Offset inside `DL` of its embedded `0xC0`-byte `NVNcommandBuffer` blob (`ev_df830df9...` `+0x188`).
pub const DL_CB_EMBEDDED_OFFSET: u64 = 0x188;
/// Size in bytes of the embedded `NVNcommandBuffer` blob inside `DL`.
pub const DL_CB_EMBEDDED_SIZE: u64 = 0xC0;
/// `nvn_cmd::slot` inside an embedded `NVNcommandBuffer` (`gpu/render/rx_nvn.h:125`; non-zero means native NVN touched it).
pub const CB_SLOT: Field<u32> = Field::new(0x08);
/// `NVNcommandBuffer + 0x10` guest flag set to 1 (`ev_df830df9...` `*(puVar31 + 2) = 1`).
pub const CB_GUEST_FLAG: Field<u8> = Field::new(0x10);
/// `nvn_cmd::inline_cur` (`gpu/render/rx_nvn.h:130`; set to `!0` so NVN55 fast paths defer to API).
pub const CB_INLINE_CUR: Field<u64> = Field::new(0x20);
/// `nvn_cmd::inline_end` (`gpu/render/rx_nvn.h:130`; set to `0` so NVN55 fast paths defer to API).
pub const CB_INLINE_END: Field<u64> = Field::new(0x28);

// ---- DL entry (`0x98` bytes) fields ----

/// Stride of one DL entry (`ev_df830df9...` `* 0x98`).
pub const DL_ENTRY_STRIDE: u64 = 0x98;
/// Command GPU address (`ev_df830df9...` `+8`).
pub const ENTRY_CMD_GPU: Field<u64> = Field::new(0x08);
/// Command memory pool offset (`ev_df830df9...` `+0x10`).
pub const ENTRY_CMD_POOL_OFF: Field<u32> = Field::new(0x10);
/// Command `NVNmemoryPool*` (`ev_df830df9...` `+0x18`).
pub const ENTRY_CMD_POOL: Field<u64> = Field::new(0x18);
/// Command CPU address (`ev_df830df9...` `+0x20`).
pub const ENTRY_CMD_CPU: Field<u64> = Field::new(0x20);
/// Command memory capacity (`ev_df830df9...` `+0x28`).
pub const ENTRY_CMD_CAP: Field<u32> = Field::new(0x28);
/// Command memory used (`ev_4c36105f...` `+0x2c`).
pub const ENTRY_CMD_USED: Field<u32> = Field::new(0x2c);
/// Queue name string pointer (`ev_df830df9...` `+0x30`).
pub const ENTRY_QUEUE_NAME: Field<u64> = Field::new(0x30);
/// Back-pointer to owning `DL` (`ev_df830df9...` `+0x38`).
pub const ENTRY_OWNER_DL: Field<u64> = Field::new(0x38);
/// Control memory address (`ev_df830df9...` `+0x40`).
pub const ENTRY_CTRL_ADDR: Field<u64> = Field::new(0x40);
/// Control memory capacity (`ev_df830df9...` `+0x48`).
pub const ENTRY_CTRL_CAP: Field<u32> = Field::new(0x48);
/// Control memory used (`ev_4c36105f...` `+0x4c`).
pub const ENTRY_CTRL_USED: Field<u32> = Field::new(0x4c);
/// Recorded `NVNcommandHandle` (or tagged deferred engine handle; `ev_4c36105f...` `+0x50`).
pub const ENTRY_HANDLE: Field<u64> = Field::new(0x50);
/// DL entry flags (`bit 0` valid, `bit 1` ended, `bit 2` recording, `bit 3` has control mem, `bit 4` initialized).
pub const ENTRY_FLAGS: Field<u8> = Field::new(0x58);
/// Cleared 64-bit field (`ev_df830df9...` `+0x60`).
pub const ENTRY_ZERO_60: Field<u64> = Field::new(0x60);
/// Sort key (`i32`; `ev_df830df9...` `+0x68`, sorted by `0x80527f00`).
pub const ENTRY_SORT_KEY: Field<i32> = Field::new(0x68);
/// Ring chunk index (`u8`; `ev_df830df9...` `+0x6c`).
pub const ENTRY_CHUNK_IDX: Field<u8> = Field::new(0x6c);
/// Ring frame index (`u8`; `ev_df830df9...` `+0x6d`).
pub const ENTRY_FRAME_IDX: Field<u8> = Field::new(0x6d);
/// Ring control sub-index (`u8`; `ev_df830df9...` `+0x6e`).
pub const ENTRY_CTRL_SUB_IDX: Field<u8> = Field::new(0x6e);
/// Counter 0 address pointer (`ev_df830df9...` `+0x80`).
pub const ENTRY_COUNTER_0: Field<u64> = Field::new(0x80);
/// Counter 1 address pointer (`ev_df830df9...` `+0x88`).
pub const ENTRY_COUNTER_1: Field<u64> = Field::new(0x88);
/// Counter 2 address pointer (`ev_df830df9...` `+0x90`).
pub const ENTRY_COUNTER_2: Field<u64> = Field::new(0x90);

// ---- renderer global `g` (`DAT_84e9fca8`) ----

/// Per-queue struct stride (`0x60` bytes; `ev_df830df9...`).
pub const QUEUE_STRIDE: u64 = 0x60;
/// `NVNqueue*` in `g + queue_idx * 0x60 + 0x30` (`ev_4c36105f...`).
pub const QUEUE_OBJECT_OFF: u64 = 0x30;
/// `nn::os::MutexType*` in `g + queue_idx * 0x60 + 0x38` (`ev_4c36105f...`).
pub const QUEUE_MUTEX_OFF: u64 = 0x38;
/// Deferred queue array base offset (`+0x40` count, `+0x44` cap, `+0x48` array pointer) for `g + q*0x60 + slot*0x10`.
pub const QUEUE_DEFERRED_SLOT_STRIDE: u64 = 0x10;
/// Deferred array count (`ev_4c36105f...` `+0x40`).
pub const QUEUE_DEF_COUNT_OFF: u64 = 0x40;
/// Deferred array capacity (`ev_4c36105f...` `+0x44`).
pub const QUEUE_DEF_CAP_OFF: u64 = 0x44;
/// Deferred array pointer (`ev_4c36105f...` `+0x48`).
pub const QUEUE_DEF_ARR_OFF: u64 = 0x48;
/// Queue flags (`u16`, bit 10 submit enabled, bit 11 fence enabled; `ev_4c36105f...` `+0x88`).
pub const QUEUE_FLAGS_OFF: u64 = 0x88;
/// Queue sequence counter (`u32`, `ldadd 1`; `ev_df830df9...` `+0x8c`).
pub const QUEUE_SEQ_OFF: u64 = 0x8c;

/// Base offset of per-queue `nvn_sync` array in `g` (`g + q * 0x40 + 0x2e8`; `ev_4c36105f...`).
pub const G_SYNC_BASE: u64 = 0x2e8;
/// Stride of each `nvn_sync` slot (`0x40` bytes; `ev_4c36105f...`).
pub const G_SYNC_STRIDE: u64 = 0x40;
/// `nvn_sync::fenced` (`u32`, `gpu/render/rx_nvn.h:109`).
pub const NVN_SYNC_FENCED_OFF: u64 = 4;
/// `nvn_sync::fence` (`u64`, `gpu/render/rx_nvn.h:109`).
pub const NVN_SYNC_FENCE_OFF: u64 = 8;

/// Renderer flags word 0 (`u16`, bit 0 compute recording enabled, bit 2/3 overlap; `ev_df830df9...` `g + 0x270`).
pub const G_FLAGS_270: Field<u16> = Field::new(0x270);
/// Renderer flags word 1 (`u16`, bit 5/6 overlap, bit 9 skip fence, bit 13 sync wait; `ev_df830df9...` `g + 0x272`).
pub const G_FLAGS_272: Field<u16> = Field::new(0x272);
/// Pointer to DL ring manager `mgr` (`ev_df830df9...` `g + 0x278`).
pub const G_MGR: Field<u64> = Field::new(0x278);
/// Active deferred frame slot (`u8`; `ev_4c36105f...` `g + 0x2a8`).
pub const G_FRAME_SLOT: Field<u8> = Field::new(0x2a8);
/// Default compute overlap mode (`u8`; `ev_df830df9...` `g + 0x4a8`).
pub const G_OVERLAP_DEFAULT: Field<u8> = Field::new(0x4a8);
/// Live recording count (`i32`, `ldadd +1` on begin, `-1` on end; `ev_df830df9...` `g + 0xd1c`).
pub const G_LIVE_CB_COUNT: Field<u32> = Field::new(0xd1c);
/// Framework global's default primary CB (`*(DAT_84e9f6c8 + 0x40)`; `ev_4c36105f...`).
pub const FRAMEWORK_PRIMARY_CB: Field<u64> = Field::new(0x40);

// ---- DL ring manager `mgr` (`*(g + 0x278)`) ----

/// Mutex inside `mgr` (`ev_df830df9...` `mgr + 8`).
pub const MGR_MUTEX_OFFSET: u64 = 8;
/// Ring sequence counter (`u32`, `ldadd 1`; `ev_df830df9...` `mgr + 0xb8`).
pub const MGR_SEQ: Field<u32> = Field::new(0xb8);
/// Number of memory chunks (`u32`; `ev_df830df9...` `mgr + 0xc0`).
pub const MGR_CHUNK_COUNT: Field<u32> = Field::new(0xc0);
/// Pointer to chunk descriptor array (`ev_df830df9...` `mgr + 0xc8`).
pub const MGR_CHUNKS: Field<u64> = Field::new(0xc8);
/// Total DL entry pool capacity (`u32`; `ev_df830df9...` `mgr + 0xd0`).
pub const MGR_ENTRY_CAP: Field<u32> = Field::new(0xd0);
/// Pointer to DL entry pool (`ev_df830df9...` `mgr + 0xd8`).
pub const MGR_ENTRIES: Field<u64> = Field::new(0xd8);
/// Current frame index (`u8`; `ev_df830df9...` `mgr + 0xe1`).
pub const MGR_FRAME_IDX: Field<u8> = Field::new(0xe1);
/// Current control sub-index (`u8`; `ev_df830df9...` `mgr + 0xe4`).
pub const MGR_CTRL_SUB_IDX: Field<u8> = Field::new(0xe4);
/// Manager flags (`u8`, bit 0 auto-pick chunk; `ev_df830df9...` `mgr + 0xe8`).
pub const MGR_FLAGS_E8: Field<u8> = Field::new(0xe8);
/// Manager flags (`u8`, bit 0 skip recording mode, bit 2 skip counter reports; `ev_df830df9...` `mgr + 0xe9`).
pub const MGR_FLAGS_E9: Field<u8> = Field::new(0xe9);
/// Entries per frame stride (`u16`; `ev_df830df9...` `mgr + 0xea`).
pub const MGR_PER_FRAME: Field<u16> = Field::new(0xea);
/// Pointer to counter ring descriptor (`ev_df830df9...` `mgr + 0x140`).
pub const MGR_COUNTERS: Field<u64> = Field::new(0x140);

/// Chunk descriptor stride (`0x28` bytes; `ev_df830df9...`).
pub const CHUNK_STRIDE: u64 = 0x28;
/// Command sub-array length in chunk (`u32`; `+0`).
pub const CHUNK_CMD_COUNT: Field<u32> = Field::new(0x00);
/// Command sub-array pointer (`u64`; `+8`).
pub const CHUNK_CMD_ARR: Field<u64> = Field::new(0x08);
/// Control sub-array length in chunk (`u32`; `+0x10`).
pub const CHUNK_CTRL_COUNT: Field<u32> = Field::new(0x10);
/// Control sub-array pointer (`u64`; `+0x18`).
pub const CHUNK_CTRL_ARR: Field<u64> = Field::new(0x18);
/// Total command memory bytes in chunk (`u32`; `+0x20`).
pub const CHUNK_CMD_TOTAL: Field<u32> = Field::new(0x20);
/// Total control memory bytes in chunk (`u32`; `+0x24`).
pub const CHUNK_CTRL_TOTAL: Field<u32> = Field::new(0x24);

/// Command sub-entry stride (`0x28` bytes; `ev_df830df9...`).
pub const CMD_SUB_STRIDE: u64 = 0x28;
/// Command base GPU address (`u64`; `+0`).
pub const CMD_SUB_GPU: Field<u64> = Field::new(0x00);
/// Command pool offset (`u32`; `+8`).
pub const CMD_SUB_POOL_OFF: Field<u32> = Field::new(0x08);
/// Command `NVNmemoryPool*` (`u64`; `+0x10`).
pub const CMD_SUB_POOL: Field<u64> = Field::new(0x10);
/// Command CPU address (`u64`; `+0x18`).
pub const CMD_SUB_CPU: Field<u64> = Field::new(0x18);
/// Command ring linear write cursor (`u32`; `+0x20`).
pub const CMD_SUB_CURSOR: Field<u32> = Field::new(0x20);
/// Command ring remaining free bytes (`u32`; `+0x24`).
pub const CMD_SUB_FREE: Field<u32> = Field::new(0x24);

/// Control sub-entry stride (`0x10` bytes; `ev_df830df9...`).
pub const CTRL_SUB_STRIDE: u64 = 0x10;
/// Control base address (`u64`; `+0`).
pub const CTRL_SUB_BASE: Field<u64> = Field::new(0x00);
/// Control ring linear write cursor (`u32`; `+8`).
pub const CTRL_SUB_CURSOR: Field<u32> = Field::new(0x08);
/// Control ring remaining free bytes (`u32`; `+0xc`).
pub const CTRL_SUB_FREE: Field<u32> = Field::new(0x0c);

/// Maximum command memory bytes exposed per recording (`ev_df830df9...` `0x2000000`).
pub const MAX_CMD_CAP: u32 = 0x0200_0000;

/// R7 (`GetCommandMemoryUsed` / `GetControlMemoryUsed`) nominal estimates matching `host/nvn_native.c` (`o->ctl_used += 64`
/// in `nvnCommandBufferEndRecording`), bounded by the chunk's remaining capacity so `dl_entry + 0x58` bit 0 and the
/// ring cursors behave identically to main.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct UsedEstimate {
    /// Nominal command memory bytes (`dl_entry + 0x2c`, clamped to `dl_entry + 0x28`).
    pub cmd_bytes: u32,
    /// Control memory bytes (`dl_entry + 0x4c`, `64` in `host/nvn_native.c:1838`, clamped to `dl_entry + 0x48`).
    pub ctrl_bytes: u32,
}

/// R7 used-memory estimate per compute recording (`layout::compute::USED`).
pub const USED: UsedEstimate = UsedEstimate { cmd_bytes: 256, ctrl_bytes: 64 };
