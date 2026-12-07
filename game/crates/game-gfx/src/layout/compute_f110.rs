//! Build `e0f3ccfa` addresses, offsets, and ARM64 signature for `0x80666d20` (`f110`).
//!
//! REA evidence backing this layout (verified in `E:/LongshotTools/nvnre-rea/` and `main-nvnre.exe` via
//! `llvm-objdump.exe`):
//! - `0x80666d20` (`nvnF110_80666d20`) `procedure_pseudo_code`:
//!   `ev_f1635097ef9bd5f285faa5666cf9fde768831b25fdc4e24bc341b197f6736b16`,
//!   `procedure_callers`: `ev_aec0b347db32a5065d516d2e260068a647feabd2ab21e8646c80e232d8aace60`,
//!   `procedure_callees`: `ev_b0792d5922429f4820d2bd3586710c787709fc8f908b0cf6afd10fc20e04eefd`
//! - NVN GOT `xrefs2`:
//!   - `0x84cada20` (`CopyTextureToTexture`): `ev_d4b4bf9ef8c310cdb068294aae430cb4bc11785833a09137c4f89dd4799fb9f5`
//!   - `0x84cadaa8` (`Barrier`): `ev_dcc27ab7a74db3d52aef186409c81c975729525eb6fb3c03d5ae01dd74f4f442`
//!   - `0x84caea18` (`WaitEvent`): `ev_3d9cac33de64b31fc785c48b7ff23f72da3dcaeb4356779cae2a65689a07c495`
//!   - `0x84caea20` (`SignalEvent`): `ev_c1bfa56cf041fb564d03b813bdc74b86d1e007471d9c4031c4cafc774690755e`

/// Anchor signature of `0x80666d20` (`f_80666d20` + `0x20`, unique across `.text` in `main-nvnre.exe`).
#[allow(dead_code)]
pub const F110_SIG: &str = "d11183ff b9400808 f9400809 528a7b0a 29000be4 9000000b/9f00001f";
/// Offset of [`F110_SIG`] inside `0x80666d20`.
#[allow(dead_code)]
pub const F110_SIG_OFFSET: u64 = 0x20;

/// Graphics `nvnCommandBufferSignalEvent` on `param_2 + 0xd8` (`0x8066740c`).
#[allow(dead_code)]
pub const S0_OFFSET: u64 = 0x6ec;
/// Compute `nvnCommandBufferWaitEvent` on `local_398 + 0xd8` (`0x806674ac`).
#[allow(dead_code)]
pub const S1_OFFSET: u64 = 0x78c;
/// Compute `nvnCommandBufferCopyTextureToTexture` on `local_398 + 0xd8` (`0x806675d8`).
#[allow(dead_code)]
pub const S2_OFFSET: u64 = 0x8b8;
/// Compute `nvnCommandBufferSignalEvent` on `local_398 + 0xd8` (`0x80667684`).
#[allow(dead_code)]
pub const S3_OFFSET: u64 = 0x964;
/// Graphics `nvnCommandBufferCopyTextureToTexture` on `param_2 + 0xd8` (`0x80667a18`).
#[allow(dead_code)]
pub const S4_OFFSET: u64 = 0xcf8;
/// Graphics `nvnCommandBufferBarrier` on `param_2 + 0xd8` (`0x80667a90`).
#[allow(dead_code)]
pub const S5_OFFSET: u64 = 0xd70;
