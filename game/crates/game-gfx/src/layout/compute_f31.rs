//! Build `e0f3ccfa` offsets, register conventions, ARM64 signatures, and `jump` site offsets for F31 recording
//! (`0x802910a0`) and its compute pass helpers (`0x80582be0`, `0x80583e70`, `0x808833e0`, `0x805848d0`, `0x80585c40`).
//!
//! REA evidence backing this layout (verified verbatim in `E:/LongshotTools/nvnre-rea/warm/` and `main-nvnre.exe`
//! via `llvm-objdump.exe`):
//! - `0x802910a0` (`compute.f31.signal0..2`) `pc`:
//!   `ev_420a4e291625bb81a4aaf3f9825c2e88be148717498cdb9a8feb490e5670526d`,
//!   `pc2`: `ev_7038c0043e92b909368e6a088d66c42b500af910a2ffb09f1415999369ceb652`,
//!   `callers`: `ev_610ed7cbcafff5f018bc105a9f785f2d2946006e057fa09f33a92108b7fa9938`,
//!   `callers2`: `ev_d3a43dd4de5d269db4f568e682c606805193f92a57d417ed5940f48c04f1346d`
//! - `0x80582be0` (`compute.f31.dispatch0`) `pc`:
//!   `ev_f9dbe42853a09ca4b40dd6b7b7b4d7dfaf116d15446c17ba2b7bf413d6156188`,
//!   `pc2`: `ev_b3ef5299849e30d24f14edcfa84ee1346deb899b3d978919fdcd6524d5ce7cc9`,
//!   `callers`: `ev_ac94003ac5dfb8ef5c79cd9a3d24acdab218d1582f8d39609a22427f675fde31`,
//!   `callers2`: `ev_d9322300809fe3008e539026d71f189931f226d41d1c312849a0e72e34d3fce0`
//! - `0x80583e70` (`compute.f31.barrier0`, `compute.f31.indirect0`) `pc`:
//!   `ev_94db9fca0763021a98accc1d63ab4ec51ab80e1f8904426868a49cb6a95c042c`,
//!   `pc2`: `ev_6c22cb822909c5f2caf80c12e07f4af5b81f045d08314a7bf44b475b68bd126c`,
//!   `callers`: `ev_328e99802ecd0edcd90b622ca3f92bec2a3e73af6810d863ae1b4bbf6748e4ec`,
//!   `callers2`: `ev_d42d4a7107b4a1b3369df6daa7dbd46153feb4d4f28cd25583eb926eb177a390`
//! - `0x808833e0` (`compute.f31.barrier1..7`, `compute.f31.indirect1..2`) `pc`:
//!   `ev_4866ecdcbd0979ff4ad7cc01cf561d248b1e34713275a98b062070084cf5c4d2`,
//!   `pc2`: `ev_f08e2c75c67c18fb736f8ba3a75593c85dc22112180f4db81b7883d43b42fcc0`,
//!   `callers`: `ev_beef51ab45829fe99161d3a7d2a658e0c63d9f235c239da05085a64d1c60cfb3`,
//!   `callers2`: `ev_1ff6e1559fa5551675deed8bc478c7c8767d1cb403aa3b5e6ca161bf123738e9`
//! - `0x805848d0` (`compute.f31.bindNamedBlock`) `pc`:
//!   `ev_87ce8088957f0bb0ace533cb006fa50ca39e88e9e75fe922e6e2c1d0c016adde`,
//!   `pc2`: `ev_503274e74978dd480fa7f63d7e5ea95ac09a92230610a922e44e6b0021ee1e86`,
//!   `callers`: `ev_83a99dc503fff351ad30f4d8ec58b7f4fc954eac75bc567260d0cd3516fc3c93`,
//!   `callers2`: `ev_bc21277671492aab54301912a6d47d8511ac5bd4d154ffc57c999a7a9b1de067`
//! - `0x80585c40` (`compute.f31.bindNamedBlockListed`) `pc`:
//!   `ev_0c8cf9aa6b5d8dde65255c66d5f5e7d6bf72a4f4969eefa01d15346b084b0ed4`,
//!   `pc2`: `ev_8c551f58ef535689a72d8c6484cd079f6087dc08d2b7adb592454b7296440f46`,
//!   `callers`: `ev_67be39436116e3c9548719fb6f9f07f11082220430db76df1ec8fab770c28761`,
//!   `callers2`: `ev_815ba7b6fd6e73c00beb571eed3016f4d63c0185ec4995d2d88be5699c4073e1`
//! - GOT `xrefs` / `xrefs2`:
//!   - `0x84cad910` (`DispatchCompute`):
//!     `ev_2aefc768ec22bb178dd47bbd48a19ee5c5bdf497eb0b779e3f050635a98a1128` /
//!     `ev_4ba45e6fc2837252f3f04d6ed5dee1ab259f312e79727e93c276caeba26f8574`
//!   - `0x84cad928` (`DispatchComputeIndirect`):
//!     `ev_f4109226c5aae530ce3c5be3f9cd799b9d2896d61c65c0725b99943bbb6739c4` /
//!     `ev_b1eb30676d64b81e46c13c111b630c460a86a133cf2c65aaf6b1e286d84d893c`
//!   - `0x84cadaa8` (`Barrier`):
//!     `ev_4240341bafd8306d835e49f7f3dfad62a76ce87b7395151fbfe4912cff34effe` /
//!     `ev_dcc27ab7a74db3d52aef186409c81c975729525eb6fb3c03d5ae01dd74f4f442`
//!   - `0x84caea20` (`SignalEvent` / `WaitEvent` cluster):
//!     `ev_996eb8b19d6efdf788cdc1f559e4ed8b949f78b64f763bd3c758ab3576a498da` /
//!     `ev_c1bfa56cf041fb564d03b813bdc74b86d1e007471d9c4031c4cafc774690755e`
//! - `[REA-PENDING]`: `analyze_function`, `inspect_native_instruction`, and `.rodata` dump at `0x83f47500`
//!   (verified offline via `llvm-objdump.exe` on `main-nvnre.exe`).

use crate::layout::helpers::SiteSignature;
use crate::mem::Field;

// ---- registers at F23 named-block bind entries (0x805848d0 / 0x80585c40) ----

/// `0x805848d0` / `0x80585c40`: draw/compute context (`x0`, `param_1`).
pub const F23_CONTEXT_REG: usize = 0;
/// `0x805848d0` / `0x80585c40`: shader reflection object (`x1`, `param_2`).
pub const F23_SHADER_REG: usize = 1;
/// `0x805848d0` / `0x80585c40`: uniform/storage block C-string name (`x2`, `param_3`).
pub const F23_NAME_REG: usize = 2;
/// `0x805848d0` (`block`) / `0x80585c40` (`list`): target buffer descriptor (`x3`, `param_4`).
pub const F23_TARGET_REG: usize = 3;

// ---- shader reflection & symbol-table fields (0x805848d0 / 0x80585c40) ----

/// Shader busy/lock word (`u32`; `+0x10`, non-zero lifts).
pub const SHADER_LOCK: Field<u32> = Field::new(0x10);
/// Shader stage-packing mode byte (`u8`; `+0x21`, 0..=3 select stage reflection slots).
pub const SHADER_MODE: Field<u8> = Field::new(0x21);
/// Bitmask of active NVN shader stage slots (`u16`; `+0x168`).
pub const SHADER_STAGE_MASK: Field<u16> = Field::new(0x168);

/// Primary reflection table pointer on the shader object (`+0x88`).
pub const SHADER_TBL_A: u64 = 0x88;
/// Secondary reflection table pointer on the shader object (`+0x98`).
pub const SHADER_TBL_B: u64 = 0x98;
/// Tertiary reflection table pointer on the shader object (`+0xa8`).
pub const SHADER_TBL_C: u64 = 0xa8;

/// Entry count in a reflection table (`u32`; `+0x20`).
pub const TBL_COUNT: Field<u32> = Field::new(0x20);
/// Pointer to packed 16-byte `(name_cstr: u64, slot: u32, ...)` records (`u64`; `+0x24`, unaligned).
pub const TBL_ENTRIES: Field<u64> = Field::new(0x24);
/// Stride in bytes of one reflection table record (`16`).
pub const TBL_ENTRY_STRIDE: u64 = 16;
/// Offset of the `name_cstr` pointer within a reflection entry (`+0`).
pub const TBL_ENTRY_NAME: Field<u64> = Field::new(0);
/// Offset of the `u32` slot index within a reflection entry (`+8`).
pub const TBL_ENTRY_SLOT: Field<u32> = Field::new(8);

/// `.rodata` bitmask table at `0x83f47500`: stage index `0..7` -> `SHADER_STAGE_MASK` bit.
pub const STAGE_MASK_BITS: [u32; 7] = [0x1, 0x2, 0x4, 0x20, 0x40, 0x80, 0x100];

/// Maximum prefix length before `'['` copied onto the guest stack in `0x805848d0`/`0x80585c40` (`local_a4[63]`).
pub const MAX_TRUNCATED_NAME_LEN: usize = 63;

/// Jump hook site specification for F31 `blr` replacements.
#[allow(dead_code)]
#[derive(Debug, Clone, Copy)]
pub struct JumpSite {
    /// Site name matching `game/sites/sites.toml` and `compute::SITES`.
    pub name: &'static str,
    /// Containing function address in `main-nvnre.exe`.
    pub fn_addr: u64,
    /// Offset of the `blr` instruction from `fn_addr`.
    pub offset: u64,
    /// Resume offset (`offset + 4`).
    pub to: u64,
}

/// ARM64 anchor signatures verified via `llvm-objdump.exe` on `E:/LongshotTools/nvnre-rea/main-nvnre.exe`.
#[allow(dead_code)]
pub const SIGNATURES: &[(&str, SiteSignature)] = &[
    (
        "compute.f31.signal0",
        SiteSignature {
            fn_addr: 0x8029_10a0,
            offset: 0x380,
            pattern: "6b09015f 5280090a b951e685 f94077e0 1a9f8129 9baa2121 f9400348 d63f0100",
        },
    ),
    (
        "compute.f31.dispatch0",
        SiteSignature {
            fn_addr: 0x8058_2be0,
            offset: 0x404,
            pattern: "f9406e60 51000748 52800022 52800023 f9448929 53027d08 11000501 f9400129",
        },
    ),
    (
        "compute.f31.barrier0",
        SiteSignature {
            fn_addr: 0x8058_3e70,
            offset: 0x150,
            pattern: "b4000008/ff00001f 90000008/9f00001f f9406ea0 52800501 f9455508 f9400108 d63f0100",
        },
    ),
    (
        "compute.f31.barrier1",
        SiteSignature {
            fn_addr: 0x8088_33e0,
            offset: 0x24,
            pattern: "f90013e2 9000001a/9f00001f f941675a f9400348 39450509 37000009/fff8001f 394ac108",
        },
    ),
    (
        "compute.f31.bindNamedBlock",
        SiteSignature {
            fn_addr: 0x8058_48d0,
            offset: 0x24,
            pattern: "91022038 52801feb 52801fe9 52801fe8 aa1f03f7 52801fed 9000000a/9f00001f",
        },
    ),
    (
        "compute.f31.bindNamedBlockListed",
        SiteSignature {
            fn_addr: 0x8058_5c40,
            offset: 0x24,
            pattern: "b9401068 b9401869 f940106a 91022038 52801fec 9000000b/9f00001f 9114016b",
        },
    ),
];

/// All 15 F31 `at = "jump"` NVN `blr` sites across `0x802910a0`, `0x80582be0`, `0x80583e70`, and `0x808833e0`.
#[allow(dead_code)]
pub const JUMP_SITES: &[JumpSite] = &[
    JumpSite { name: "compute.f31.signal0", fn_addr: 0x8029_10a0, offset: 0x39c, to: 0x3a0 },
    JumpSite { name: "compute.f31.signal1", fn_addr: 0x8029_10a0, offset: 0x460, to: 0x464 },
    JumpSite { name: "compute.f31.signal2", fn_addr: 0x8029_10a0, offset: 0x524, to: 0x528 },
    JumpSite { name: "compute.f31.dispatch0", fn_addr: 0x8058_2be0, offset: 0x424, to: 0x428 },
    JumpSite { name: "compute.f31.barrier0", fn_addr: 0x8058_3e70, offset: 0x168, to: 0x16c },
    JumpSite { name: "compute.f31.indirect0", fn_addr: 0x8058_3e70, offset: 0x838, to: 0x83c },
    JumpSite { name: "compute.f31.barrier1", fn_addr: 0x8088_33e0, offset: 0x39c, to: 0x3a0 },
    JumpSite { name: "compute.f31.barrier2", fn_addr: 0x8088_33e0, offset: 0x454, to: 0x458 },
    JumpSite { name: "compute.f31.indirect1", fn_addr: 0x8088_33e0, offset: 0x4f0, to: 0x4f4 },
    JumpSite { name: "compute.f31.barrier3", fn_addr: 0x8088_33e0, offset: 0xab8, to: 0xabc },
    JumpSite { name: "compute.f31.barrier4", fn_addr: 0x8088_33e0, offset: 0xb94, to: 0xb98 },
    JumpSite { name: "compute.f31.barrier5", fn_addr: 0x8088_33e0, offset: 0xea8, to: 0xeac },
    JumpSite { name: "compute.f31.barrier6", fn_addr: 0x8088_33e0, offset: 0x1014, to: 0x1018 },
    JumpSite { name: "compute.f31.barrier7", fn_addr: 0x8088_33e0, offset: 0x1374, to: 0x1378 },
    JumpSite { name: "compute.f31.indirect2", fn_addr: 0x8088_33e0, offset: 0x13f0, to: 0x13f4 },
];
