//! Build `e0f3ccfa` addresses, offsets, registers, and ARM64 signatures for `0x80664d00` (`f203`, Site 37) and its
//! helper callee `0x80295f30` (`f117`, calling `0x834bc040`).
//!
//! REA evidence backing this layout (verified in `E:/LongshotTools/nvnre-rea/` and `main-nvnre.exe` via
//! `llvm-objdump.exe`):
//! - `0x80664d00` (`nvnF203_80664d00`) `procedure_pseudo_code`:
//!   `ev_2140cf6f92ed63d6d06c74f08dfef6888ca559ab1666d53c61155c04df9746a5`,
//!   `procedure_callers`: `ev_1861a58f8f6897e5dd8d89b60a6e4796e3ba64c948726891cd84a77d9b4facee`,
//!   `procedure_callees`: `ev_e69c69692ab6d684ea17a9eb865a1bd9f0da407a896d9cca1819f0b4880d5249`
//! - `0x80295f30` (`nvnF117_80295f30`) `procedure_pseudo_code`:
//!   `ev_86831991ae591efad45384ec306149f9d35506df58c1551e4f09344d758c19d2`,
//!   `procedure_callers`: `ev_557815dd08db7e76d3f38ee8125f66e3a61193ead563d16667e25b6c6c8c54f5`
//! - `0x834bc040` (`nvnF32_834bc040`, vtable `+0x58` barrier helper called at `0x802961d0`) `procedure_pseudo_code`:
//!   `ev_19bbe3cb04ada7b5c01d7a108de5e4ee5aef38f979443b9b9f7668d88626d161`,
//!   `procedure_callers`: `ev_b6c16d37ec8cda1b8bd35ca7d4e36660aa21dd58b7515c06a9cd911befc91be0`
//! - NVN GOT `xrefs2`:
//!   - `0x84cad910` (`DispatchCompute`): `ev_4ba45e6fc2837252f3f04d6ed5dee1ab259f312e79727e93c276caeba26f8574`
//!   - `0x84cadaa8` (`Barrier`): `ev_dcc27ab7a74db3d52aef186409c81c975729525eb6fb3c03d5ae01dd74f4f442`
//!   - `0x84caea18` (`WaitEvent`): `ev_3d9cac33de64b31fc785c48b7ff23f72da3dcaeb4356779cae2a65689a07c495`
//!   - `0x84caea20` (`SignalEvent`): `ev_c1bfa56cf041fb564d03b813bdc74b86d1e007471d9c4031c4cafc774690755e`

use crate::mem::Field;

/// Anchor signature of `0x80664d00` (`f_80664d00` + `0x20`, unique across `.text` in `main-nvnre.exe`).
#[allow(dead_code)]
pub const F203_SIG: &str = "d10a43ff 90000008/9f00001f b9413018 f9409c17 910103fa aa0003f6";
/// Offset of [`F203_SIG`] inside `0x80664d00`.
#[allow(dead_code)]
pub const F203_SIG_OFFSET: u64 = 0x20;

/// Graphics `nvnCommandBufferSignalEvent` on `param_2 + 0xd8` (`0x80664f10`).
#[allow(dead_code)]
pub const S0_OFFSET: u64 = 0x210;
/// Compute `nvnCommandBufferWaitEvent` on `local_1d8 + 0xd8` (`0x80664f8c`).
#[allow(dead_code)]
pub const S1_OFFSET: u64 = 0x28c;
/// Compute `nvnCommandBufferSignalEvent` on `local_1d8 + 0xd8` (`0x80665064`).
#[allow(dead_code)]
pub const S2_OFFSET: u64 = 0x364;

/// Anchor signature of `0x80295f30` (`f_80295f30` + `0x0`, unique across `.text` in `main-nvnre.exe`).
#[allow(dead_code)]
pub const F117_SIG: &str = "b9400008 52800129 0a090108 7100051f 54000040 d65f03c0";
/// Offset of [`F117_SIG`] inside `0x80295f30`.
#[allow(dead_code)]
pub const F117_SIG_OFFSET: u64 = 0x0;

/// Compute `nvnCommandBufferDispatchCompute(cmd, 1, 1, 1)` (`0x80295ff4`).
#[allow(dead_code)]
pub const H0_OFFSET: u64 = 0xc4;
/// Compute `nvnCommandBufferBarrier(cmd, 0x21)` (`0x80296014`).
#[allow(dead_code)]
pub const H1_OFFSET: u64 = 0xe4;
/// Compute `nvnCommandBufferDispatchCompute(cmd, groups_x, 1, 1)` (`0x802961b0`).
#[allow(dead_code)]
pub const H2_OFFSET: u64 = 0x280;
/// SSBO/resource vtable `+0x58` barrier helper `0x834bc040(obj, ctx, flags_ptr)` (`0x802961d0`).
#[allow(dead_code)]
pub const H3_OFFSET: u64 = 0x2a0;

// ---- 0x834bc040 (vtable +0x58 barrier helper) register & struct layout ----

/// `0x834bc040` / `0x802961d0`: resource/SSBO object pointer (`x0`, `obj`).
pub const VTABLE_BARRIER_OBJ_REG: usize = 0;
/// `0x834bc040` / `0x802961d0`: draw/recording context (`x1`, `ctx` = `x19`, has `cmd` at `+0xd8`).
pub const VTABLE_BARRIER_CTX_REG: usize = 1;
/// `0x834bc040` / `0x802961d0`: flags struct pointer (`x2`, `flags_ptr` = `sp + 8`).
pub const VTABLE_BARRIER_FLAGS_PTR_REG: usize = 2;

/// Guard pointer inside `obj` (`+0x30`, `u64`): zero returns immediately without calling `Barrier`.
pub const VTABLE_BARRIER_GUARD: Field<u64> = Field::new(0x30);
/// Barrier mode bits read at `flags_ptr + 0x04` (`u32`).
pub const VTABLE_BARRIER_WORD: Field<u32> = Field::new(0x04);

/// Barrier flags when `bit 0` is set and `bit 1` is clear (`0x21`).
pub const VTABLE_BARRIER_FLAGS_BIT0: u32 = 0x21;
/// Base barrier flags when `bit 1` is set (`0x28 | (word & 1)`).
pub const VTABLE_BARRIER_FLAGS_BIT1_BASE: u32 = 0x28;
