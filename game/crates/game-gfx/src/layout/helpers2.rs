//! Build `e0f3ccfa` offsets, register conventions, stage maps, and ARM64 signatures for the remaining E1 compute
//! bind helpers (`compute::helpers2`): 4 `nn::gfx` compute wrappers (`0x812bd7f0`, `0x812bd9d0`, `0x8002d440`,
//! `0x812be080`), the `nn::gfx` texture wrapper (`0x80104de0`), the 7 shared engine bind helpers (`0x80583170`,
//! `0x8029f590`, `0x80298a70`, `0x800662e0`, `0x80100210`, `0x80101060`, `0x801060f0`), and the 3
//! `nvnCommandBufferBindTexturesDeferred` jump sites in `0x80101ec0`.
//!
//! REA evidence backing this layout (verified in `E:/LongshotTools/nvnre-rea/` and `main-nvnre.exe` via
//! `llvm-objdump.exe`):
//! - `0x812bd7f0` (`compute.nngfxDispatch`):
//!   `pc`: `ev_8bc71367f2bde588d8de243baf7687b163fa55604507303a1b4709da06f0db46`,
//!   `pc2`: `ev_cc1bd4e23d73e282d9683fcb755201c45eab8937909574a119c23db0e4aa0255`,
//!   `callers`: `ev_64433c0e9a7b5b0dec13ba39db508dae2ba88d2241bd47aac03b1ad92fc6d94f`,
//!   `callers2`: `ev_9916edc5a47839e98a89529239bd8dd24bf05d2a5d6d9bb6306b316e76f2de3e`
//! - `0x812bd9d0` (`compute.nngfxBindProgram`):
//!   `pc`: `ev_07ee70296ee44614ab6e7f5e89472608299b8733001d36279b65b914226b2f53`,
//!   `pc2`: `ev_70b5b533e3c7cf2ca736566db183aa2ccedf881e0d22f6dc7304158a26156e2a`,
//!   `callers`: `ev_81a6922f200e472d8cff8e36972fabd2ddcd75542e5a68db0da1fb185bbfe1d8`,
//!   `callers2`: `ev_3131002e5fa90effc4691cef2b89bfc559aa3abbe31a79c61833d1a64c52f4bc`
//! - `0x8002d440` (`compute.nngfxBindUbo`):
//!   `pc`: `ev_bcc424efd039bcb3d21933d5654f2bc021ad2c2050e6f0e25bdf970571ef8a9d`,
//!   `pc2`: `ev_db5e2eff045def4ed8a9ff4466e102d5f4c2a5f7fa2dc3f4b7e3c60878d90747`,
//!   `callers`: `ev_6c1317acaae8379ac63029a885d2ffa4bf6c41f1b7bc822585f726cfe57db908`,
//!   `callers2`: `ev_18bb7189e2e755ff597f6f65d2b259fbd14b8718e9b08bce4b4c6cdcb572b69e`
//! - `0x812be080` (`compute.nngfxBindSsbo`):
//!   `pc`: `ev_43a1b846b227d01f79871e3966adbd1b6fa1af5052d7748078ce817a74b9f879`,
//!   `pc2`: `ev_a2c8aef9f4604ff7c760afaf876825a9e05cef4fd5680c1cf024bf30cce35d06`,
//!   `callers`: `ev_33388e03a812c3578d6fc89797c91496291f0ae73090d4a8af7dc9f54b270e11`,
//!   `callers2`: `ev_d80240eee0d67f78c3c3a863b36d23daad2b4e0fa9e7d4e045fb2023b7a99c16`
//! - `0x80104de0` (`compute.nngfxBindTexture`):
//!   `pc`: `ev_51258ef1d3823cb6ed13d1b87a05ca2fc89172eb7ddf4711d539ae090f3c2101`,
//!   `pc2`: `ev_1042a2d0de692d2e564d330efffb245d36305dd95b4e802ed1da71ae89ae76d6`,
//!   `callers`: `ev_93cb29587a878e74ed460f5eaee7dab0f93571375bdc2b5a9864d7260aa42cf8`,
//!   `callers2`: `ev_7b514dfec64d2f4f0582c47713cc42f4b9db8350518f1eea425c21b47bfd3751`
//! - `0x80583170` (`compute.bindUbo583170`):
//!   `pc`: `ev_e366c47a5d16f12e30cd7b396766b2e4c2f5bd204bbc2bb5322c14d8c9ff5c8a`,
//!   `pc2`: `ev_555221f0fcecba5da6c6fbc9689ec8a08c56ab3244b9239cd50a0510288f3a71`,
//!   `callers`: `ev_dd328a25dfd3224de86b985f50c7757b31742c59e1b7cbad8df2e48af1677eed`,
//!   `callers2`: `ev_8dccc60557ec52f088109146a03b08ee5fed5417e2e47c6def407aaa71a2b428`
//! - `0x8029f590` (`compute.bindUbo29f590`):
//!   `pc`: `ev_2209c2973b2d31d47b85cfa5b9557d61e21cf56377fd38de549fd63fb9a3c6f8`,
//!   `pc2`: `ev_3d09808a758ba68189920af8f8991693bd67716c1ba8c789cc9e366d3ccc1acc`,
//!   `callers`: `ev_429f536cb61978ad7b2fb0d1c0c53b5ec635e37d1cc60ff3f0be2373dfa9ef3f`,
//!   `callers2`: `ev_cc3fd493a4541ca3ed8ebadd66a1a265aad2d3c539b4b1389f47488651e6c31c`
//! - `0x80298a70` (`compute.bindTex298a70`):
//!   `pc`: `ev_b415b4588b29ce1915d0f57360f4b470ba0ff23d12068dd49cfed0a1f51033a1`,
//!   `pc2`: `ev_85bca91bd682cdc91b0fa5336a4fe63804cf980198ad67e855bfeb001c52eb5c`,
//!   `callers`: `ev_926bcead729362ee376bf2a55c0ebc7e557535e49e3dc7ee20673b763a7a75ed`,
//!   `callers2`: `ev_26b4fd6995f7d4bacef08f90e0ce55b4dd81dc1a216cd3965512b596f4aad659`
//! - `0x800662e0` (`compute.bindImg0662e0`):
//!   `pc`: `ev_246980e6a508ab1d4ee9a576d34d833b281e53d991b2784a01c4dfe492b851bd`,
//!   `pc2`: `ev_2e5458e35f9e0fcf1cf9f5f304fc51c00c86dbcf13d1797ebd973031f544fa50`,
//!   `callers`: `ev_1f7a26242ba24841afbf9f1b26e94cb0fac6c7b0fc77deb107226937c365abb0`,
//!   `callers2`: `ev_0fe660dfee4dc6fb7dd08e61798bfae0e5dc7a15b7166db7ffd9eebb709c9300`
//! - `0x80100210` (`compute.bindSsbo100210`):
//!   `pc`: `ev_baf3c10b62723ea138a37a422d53e555efb90c862586d42f3375068cfb349d00`,
//!   `pc2`: `ev_9af5712e1ec41c92122142b242b65aeec6f93ddf9b8e350de602119f458d3068`,
//!   `callers`: `ev_33183fdd7023070a6e217626b0e7eff78aefec1a83cc2d72cd6e9f01934c0f80`,
//!   `callers2`: `ev_e0d02cb6b3046ba1e6cfc287fd21e3e271c1aa2afbeb58947a1a2c7603ad1ba4`
//! - `0x80101060` (`compute.bindUbo101060`):
//!   `pc`: `ev_1ef666a2c6f79821fa77f4857eeb816421471d28a656d03afbac9b9b1d6ee36e`,
//!   `pc2`: `ev_bb5ba11008d3e8a073610c11a3716476bb75dacc7b7f4b9ea97b701ffa045586`,
//!   `callers`: `ev_c7b03dda340dc0e99f893b826bdaaf9dad72ce9ec7f720957a2af9f944b13130`,
//!   `callers2`: `ev_33214e04a34cc3f207ff7607c0e0b51e9163b115dbe8703424a65d928b747785`
//! - `0x801060f0` (`compute.bindSsbo1060f0`):
//!   `pc`: `ev_03c9e2aa23f1d49f65250704a3243ffae2927e9b88ad256a2a7683a53f8c1ab8`,
//!   `pc2`: `ev_a710f3692a47affc5d7e0f26dcf36d28e6e974c6f5785b8fa96d6cc8fd77b656`,
//!   `callers`: `ev_418997620e5798f8ab7940819a2aa85996d161c8bd0494ba5d2492199fb254c1`,
//!   `callers2`: `ev_a22a59f6f64db6a979e263586bcbe170d61bd1ee28c70c9071a70bc80101d83e`
//! - `0x80101ec0` (`compute.bindTexDefStage0`, `Stage1`, `Stages`):
//!   `pc`: `ev_b41e969f554b931ce5856d3218d4274fefd9389ae75bacb217d0c136d0753945`,
//!   `pc2`: `ev_14cdf4fdad781e65be9c584d206870abd795187841b1c89232cd960d4fca0417`,
//!   `callers`: `ev_740f5d872cf5137ffd7b8439735817957c3fd06a3dec3c76946d9e367ac0abed`,
//!   `callers2`: `ev_b59d0514d3a37c7ec05145fa71109cbe7b24456537637f08eca5afe5e60e29f6`
//! - `[REA-PENDING]`: `0x812c3480`, `0x812c3490`, `0x812c3500` are absent from the offline cache and were verified via
//!   `llvm-objdump.exe` on `E:/LongshotTools/nvnre-rea/main-nvnre.exe` instead.

use crate::layout::helpers::SiteSignature;
use crate::mem::Field;

// ---- nn::gfx::CommandBuffer wrappers (0x812bd7f0, 0x812bd9d0, 0x8002d440, 0x812be080, 0x80104de0) ----

/// `nn::gfx` command buffer wrapper (`x0`).
pub const NNGFX_CMD_REG: usize = 0;
/// Embedded `NVNcommandBuffer*` inside `nn::gfx::CommandBuffer` (`u64`; `+0xd0`).
pub const NNGFX_CMD_CB: Field<u64> = Field::new(0xd0);
/// Pointer to device slot pointer inside `nn::gfx::CommandBuffer` (`u64`; `+0x08`, read by `0x80104de0`).
pub const NNGFX_CMD_DEVICE_SLOT: Field<u64> = Field::new(0x08);

/// `nn::gfx::Shader` argument (`x1` in `0x812bd9d0`).
pub const NNGFX_PROG_REG: usize = 1;
/// `nn::gfx` stage mask argument (`w2` in `0x812bd9d0`).
pub const NNGFX_PROG_STAGES_REG: usize = 2;
/// Flags byte inside `nn::gfx::Shader` (`u8`; `+0x01`: bit 0 selects mask conversion via `0x812c3490`).
pub const NNGFX_SHADER_FLAGS: Field<u8> = Field::new(0x01);
/// Precomputed NVN stage mask inside `nn::gfx::Shader` (`u32`; `+0x04`).
pub const NNGFX_SHADER_STAGES: Field<u32> = Field::new(0x04);
/// Embedded `NVNprogram*` inside `nn::gfx::Shader` (`u64`; `+0x08`).
pub const NNGFX_SHADER_NVN_PROG: Field<u64> = Field::new(0x08);

/// Binding slot (`w1` in `0x8002d440`, `0x812be080`, `0x80104de0`).
pub const NNGFX_BIND_SLOT_REG: usize = 1;
/// `nn::gfx::ShaderStage` (`w2` in `0x8002d440`, `0x812be080`, `0x80104de0`).
pub const NNGFX_BIND_STAGE_REG: usize = 2;
/// Pointer to `nn::gfx::GpuAddress` (`x3` in `0x8002d440`, `0x812be080`).
pub const NNGFX_BIND_GPU_ADDR_PTR_REG: usize = 3;
/// Buffer byte size (`x4` in `0x8002d440`, `0x812be080`).
pub const NNGFX_BIND_SIZE_REG: usize = 4;

/// Pointer to `i32` texture descriptor ID (`x3` in `0x80104de0`).
pub const NNGFX_TEX_ID_PTR_REG: usize = 3;
/// Pointer to `i32` sampler descriptor ID (`x4` in `0x80104de0`).
pub const NNGFX_SAMP_ID_PTR_REG: usize = 4;

/// Lookup table in `0x812c3480` (`0x83e79c9c`, `.rodata`): `nn::gfx::ShaderStage` -> `NVNshaderStage`.
pub const NNGFX_STAGE_TABLE: [u32; 9] = [0, 3, 4, 2, 1, 5, 8, 6, 7];

// ---- 0x80583170 (compute.bindUbo583170: x0 context, x1 program, x2 name, w3 index, x4 block) ----

/// `0x80583170`: draw context (`x0`).
pub const B583170_CONTEXT_REG: usize = 0;
/// `0x80583170`: shader program (`x1`).
pub const B583170_PROG_REG: usize = 1;
/// `0x80583170`: uniform index (`w3`).
pub const B583170_INDEX_REG: usize = 3;
/// `0x80583170`: uniform/storage block (`x4`).
pub const B583170_BLOCK_REG: usize = 4;

/// Program lock word (`u32`; `+0x14`, non-zero lifts).
pub const B583170_PROG_LOCK: Field<u32> = Field::new(0x14);
/// Program uniform table entry count (`u32`; `+0x48`).
pub const B583170_PROG_COUNT: Field<u32> = Field::new(0x48);
/// Program uniform table base pointer (`u64`; `+0x50`, stride 16, location `u32` at `+0`).
pub const B583170_PROG_TABLE: Field<u64> = Field::new(0x50);
/// Stride of each program uniform table entry (`16` bytes).
pub const B583170_ENTRY_STRIDE: u64 = 16;

// ---- 0x8029f590 (compute.bindUbo29f590: x0 block, x1 context, x2 loc_ptr, w3 index) ----

/// `0x8029f590`: block (`x0`).
pub const B29F590_BLOCK_REG: usize = 0;
/// `0x8029f590`: draw context (`x1`).
pub const B29F590_CONTEXT_REG: usize = 1;
/// `0x8029f590`: pointer to `u32` location word (`x2`).
pub const B29F590_LOC_PTR_REG: usize = 2;
/// `0x8029f590`: block element index (`w3`).
pub const B29F590_INDEX_REG: usize = 3;

// ---- 0x80298a70 (compute.bindTex298a70: x0 context, w1 location, x2 tid_ptr, x3 sid_ptr) ----

/// `0x80298a70`: draw context (`x0`).
pub const B298A70_CONTEXT_REG: usize = 0;
/// `0x80298a70`: location word (`w1`).
pub const B298A70_LOC_REG: usize = 1;
/// `0x80298a70`: pointer to `i32` texture descriptor id (`x2`).
pub const B298A70_TID_PTR_REG: usize = 2;
/// `0x80298a70`: pointer to `i16` sampler descriptor id (`x3`).
pub const B298A70_SID_PTR_REG: usize = 3;

// ---- 0x800662e0 (compute.bindImg0662e0: x0 image_tex, x1 context, w2 location, w3 base_slot) ----

/// `0x800662e0`: texture/image owner object (`x0`).
pub const B0662E0_OBJ_REG: usize = 0;
/// `0x800662e0`: draw context (`x1`).
pub const B0662E0_CONTEXT_REG: usize = 1;
/// `0x800662e0`: location word (`w2`).
pub const B0662E0_LOC_REG: usize = 2;
/// `0x800662e0`: base binding slot offset (`w3`, added to signed byte slot).
pub const B0662E0_BASE_SLOT_REG: usize = 3;

/// Image lock/dirty word (`u32`; `+0xc0`, non-zero lifts).
pub const IMG_LOCK: Field<u32> = Field::new(0xc0);
/// Image texture descriptor id checked against `-1` (`i32`; `+0x68`).
pub const IMG_TEX_ID: Field<i32> = Field::new(0x68);
/// Image descriptor id passed to `nvnDeviceGetImageHandle` (`i32`; `+0xc8`).
pub const IMG_ID: Field<i32> = Field::new(0xc8);

// ---- 0x80100210 (compute.bindSsbo100210: x0 owner, x1 context, w2 location) ----

/// `0x80100210`: owner struct containing embedded block at `+0xc0` (`x0`).
pub const B100210_OWNER_REG: usize = 0;
/// `0x80100210`: draw context (`x1`).
pub const B100210_CONTEXT_REG: usize = 1;
/// `0x80100210`: location word (`w2`).
pub const B100210_LOC_REG: usize = 2;
/// Offset of embedded `agl` block inside `0x80100210` owner (`+0xc0`).
pub const B100210_BLOCK_OFF: u64 = 0xc0;

// ---- 0x80101060 / 0x801060f0 (compute.bindUbo101060 / bindSsbo1060f0: x0 owner, x1 block, w2 location) ----

/// `0x80101060` / `0x801060f0`: F8 binder owner struct (`x0`).
pub const F8_OWNER_REG: usize = 0;
/// `0x80101060` / `0x801060f0`: `agl` uniform/storage block (`x1`).
pub const F8_BLOCK_REG: usize = 1;
/// `0x80101060` / `0x801060f0`: location word (`w2`).
pub const F8_LOC_REG: usize = 2;
/// Draw context pointer inside F8 owner (`u64`; `+0xb0`).
pub const F8_OWNER_CONTEXT: Field<u64> = Field::new(0xb0);
/// Stage mode word inside F8 owner (`u32`; `+0xbc`, `0x20` remaps to compute stage `0xfd`).
pub const F8_OWNER_STAGE_MODE: Field<u32> = Field::new(0xbc);
/// Compute stage mode discriminant (`0x20`).
pub const F8_STAGE_MODE_COMPUTE: u32 = 0x20;

// ---- verified ARM64 signatures (build e0f3ccfa; each matches 1x in .text) ----

/// ARM64 signatures verified via `llvm-objdump.exe` on `E:/LongshotTools/nvnre-rea/main-nvnre.exe`.
#[allow(dead_code)]
pub const SIGNATURES: &[(&str, SiteSignature)] = &[
    (
        "compute.nngfxDispatch",
        SiteSignature {
            fn_addr: 0x812b_d7f0,
            offset: 0x0,
            pattern: "90000008/9f00001f f9406800 f9448908 f9400104 d61f0080",
        },
    ),
    (
        "compute.nngfxBindProgram",
        SiteSignature {
            fn_addr: 0x812b_d9d0,
            offset: 0x0,
            pattern: "d503237f a9be7bfd a9014ff4 910003fd aa0003f3 b4000001/ff00001f f9400434 39400428",
        },
    ),
    (
        "compute.nngfxBindUbo",
        SiteSignature {
            fn_addr: 0x8002_d440,
            offset: 0x40,
            pattern: "aa0003e3 aa1603e0 2a1703e1 2a1503e2 aa1303e4 f9459d08",
        },
    ),
    (
        "compute.nngfxBindSsbo",
        SiteSignature {
            fn_addr: 0x812b_e080,
            offset: 0x40,
            pattern: "aa0003e3 aa1603e0 2a1703e1 2a1503e2 aa1303e4 f945a108",
        },
    ),
    (
        "compute.nngfxBindTexture",
        SiteSignature {
            fn_addr: 0x8010_4de0,
            offset: 0x10,
            pattern: "910003fd f9400408 aa0003f5 2a0203f3 2a0103f4 b9400061",
        },
    ),
    (
        "compute.bindUbo583170",
        SiteSignature {
            fn_addr: 0x8058_3170,
            offset: 0x1c,
            pattern: "910103fd 91005028 b8bfc109 35000009/ff00001f b9404828 f9402829",
        },
    ),
    (
        "compute.bindUbo29f590",
        SiteSignature {
            fn_addr: 0x8029_f590,
            offset: 0x1c,
            pattern: "910003fd f9400008 9000001b/9f00001f 39412814 f9404013 aa0003f6",
        },
    ),
    (
        "compute.bindTex298a70",
        SiteSignature {
            fn_addr: 0x8029_8a70,
            offset: 0x18,
            pattern: "910003fd aa0103f5 b9400041 3100043f 54000000/ff00001f 79c00062",
        },
    ),
    (
        "compute.bindImg0662e0",
        SiteSignature {
            fn_addr: 0x8006_62e0,
            offset: 0x20,
            pattern: "910303fd aa0203f4 3100069f 54000000/ff00001f 91030008 2a0303fb",
        },
    ),
    (
        "compute.bindSsbo100210",
        SiteSignature {
            fn_addr: 0x8010_0210,
            offset: 0x20,
            pattern: "aa0003f6 f84c0ec8 90000018/9f00001f 2a0203e9 39412ad5 f94042d3",
        },
    ),
    (
        "compute.bindUbo101060",
        SiteSignature {
            fn_addr: 0x8010_1060,
            offset: 0x1c,
            pattern: "910043fd b940bc08 aa0103f6 7100811f 54000000/ff00001f f94002c9",
        },
    ),
    (
        "compute.bindSsbo1060f0",
        SiteSignature {
            fn_addr: 0x8010_60f0,
            offset: 0x1c,
            pattern: "b940bc08 aa0103f6 7100811f 54000000/ff00001f f94002c9 f9405813",
        },
    ),
    (
        "compute.bindTexDefStage0",
        SiteSignature {
            fn_addr: 0x8010_1ec0,
            offset: 0xc80,
            pattern: "f9400388 52800282 52800023 aa1503e0 2a1f03e1 aa1603e4 d63f0100",
        },
    ),
    (
        "compute.bindTexDefStage1",
        SiteSignature {
            fn_addr: 0x8010_1ec0,
            offset: 0xcb0,
            pattern: "f9400388 52800021 52800282 52800023 aa1503e0 aa1603e4 d63f0100",
        },
    ),
    (
        "compute.bindTexDefStages",
        SiteSignature {
            fn_addr: 0x8010_1ec0,
            offset: 0xcf0,
            pattern: "f9400388 52800282 52800023 aa1503e0 aa1603e4 d63f0100",
        },
    ),
];
