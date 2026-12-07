//! Build `e0f3ccfa` addresses, ARM64 signature, field offsets, and jump-site descriptors for `0x8067d890` (`nvnF169`).
//!
//! REA evidence backing this layout (verified in `E:/LongshotTools/nvnre-rea/` and `main-nvnre.exe` via
//! `llvm-objdump.exe`, `485` instructions `0x8067d890..=0x8067e020`):
//! - `0x8067d890` (`nvnF169_8067d890`) `procedure_pseudo_code`:
//!   `ev_ac0579599d7668a1d6bd90597afc9e2494004b0aa58fed3d176173fd882d84ff`
//! - `0x8067d890` `procedure_callers`:
//!   `ev_ec39254195f298163f8ffe919109b1f5ea751864bc32c5456e034038c9f66936` (`0x8067d7a0`, `0x8360d9b0`)
//! - `0x84cad910` (`got_pfnc_nvnCommandBufferDispatchCompute`) `xrefs`:
//!   `ev_4ba45e6fc2837252f3f04d6ed5dee1ab259f312e79727e93c276caeba26f8574` (`0x8067da48`, `0x8067dcdc`, `0x8067dfb8`)
//! - `0x84d67df8` (`pfnc_nvnCommandBufferDispatchCompute`) `xrefs`:
//!   `ev_1c3e1a804e2453c4d903d3c5b69983008f7915b8854e401ca9f2934fe929a9ad` (`0x8067da54`, `0x8067ddf4`, `0x8067deac`)
//! - `0x84cadaa8` (`got_pfnc_nvnCommandBufferBarrier`) `xrefs`:
//!   `ev_dcc27ab7a74db3d52aef186409c81c975729525eb6fb3c03d5ae01dd74f4f442` (`0x8067d920`)
//! - `0x84d67fd8` (`pfnc_nvnCommandBufferBarrier`) `xrefs`:
//!   `ev_b0edf75ee219a2a4a2560a59421dd97e517ba224103bdc478c081681914f3e90` (`0x8067d930`, `0x8067da68`)
//! - `0x834bc040` (`nvnF32_834bc040`, vtable `+0x58` target at `0x8067de30`) `procedure_pseudo_code`:
//!   `ev_19bbe3cb04ada7b5c01d7a108de5e4ee5aef38f979443b9b9f7668d88626d161`
//! - `[REA-PENDING]`: `analyze_function` and `inspect_native_instruction` on `0x8067d890` are absent from the offline
//!   cache; all instruction addresses, bytes, `blr` sites, and offsets were verified via `llvm-objdump.exe` on
//!   `E:/LongshotTools/nvnre-rea/main-nvnre.exe`.

use crate::mem::Field;

/// Entry address of `nvnF169_8067d890` in build `e0f3ccfa`.
#[allow(dead_code)]
pub const FN_ADDR: u64 = 0x8067_d890;

/// First `nvnCommandBufferDispatchCompute` call site (`0x8067da58`, offset `0x1c8`, `to = 0x1cc`).
#[allow(dead_code)]
pub const S0_DISPATCH_0_ADDR: u64 = 0x8067_da58;
/// Conditional `nvnCommandBufferBarrier` call site (`0x8067da70`, offset `0x1e0`, `to = 0x1e4`, `w1 = 0x21`).
#[allow(dead_code)]
pub const S1_BARRIER_0_ADDR: u64 = 0x8067_da70;
/// Second `nvnCommandBufferDispatchCompute` call site (`0x8067de00`, offset `0x570`, `to = 0x574`).
#[allow(dead_code)]
pub const S2_DISPATCH_1_ADDR: u64 = 0x8067_de00;
/// Third `nvnCommandBufferDispatchCompute` call site (`0x8067debc`, offset `0x62c`, `to = 0x630`, `1x1x1`).
#[allow(dead_code)]
pub const S3_DISPATCH_2_ADDR: u64 = 0x8067_debc;

/// Byte offset from `FN_ADDR` to the unique 6-word anchor signature for `compute.f169.s0`.
#[allow(dead_code)]
pub const S0_SIG_OFFSET: u64 = 0x18c;
/// Unique 6-word ARM64 signature at `0x8067da1c` (`matches 1x in .text`).
#[allow(dead_code)]
pub const S0_SIGNATURE: &str = "b977be68 b977c269 f9406e80 52800022 52800023 11000508";

// ---- fields of `param_1` (`x0` at `0x8067d890` entry) ----

/// Enable/mode flags (`u32`; `+0x08`: bit 3 gates entry, bit 4 gates pass 0).
#[allow(dead_code)]
pub const ENABLE_FLAGS: Field<u32> = Field::new(0x08);
/// Pass status flags (`u16`; `+0x10`: bit 3 gates pass 0, bit 5 set at return, bit 7 set on async path).
#[allow(dead_code)]
pub const PASS_FLAGS: Field<u16> = Field::new(0x10);
/// Block3 element index (`u8`; `+0x13`).
#[allow(dead_code)]
pub const SLOT_IDX: Field<u8> = Field::new(0x13);
/// Non-zero enables `Barrier(0x21)` after pass 0 dispatch (`u64`; `+0x2b50`).
#[allow(dead_code)]
pub const BARRIER_ENABLE: Field<u64> = Field::new(0x2b50);
/// Offset inside `param_1` of the embedded async compute DL (`+0x3568`).
#[allow(dead_code)]
pub const COMPUTE_DL_OFFSET: u64 = 0x3568;
/// Async compute recording flag (`u8`; `+0x37b1`: `1` begins compute DL via `0x806650d0`).
#[allow(dead_code)]
pub const ASYNC_FLAG: Field<u8> = Field::new(0x37b1);
/// Grid X dimension (`i32`; `+0x37bc`).
#[allow(dead_code)]
pub const DIM_X: Field<i32> = Field::new(0x37bc);
/// Grid Y dimension (`i32`; `+0x37c0`).
#[allow(dead_code)]
pub const DIM_Y: Field<i32> = Field::new(0x37c0);

/// Pass 0 barrier flags (`0x21` at `0x8067da6c`).
#[allow(dead_code)]
pub const PASS0_BARRIER_FLAGS: u32 = 0x21;
/// Initial graphics barrier flags on `param_2 + 0xd8` (`0x12`, or `0x112` when `g + 0x9cc` bit 1 is set).
#[allow(dead_code)]
pub const GRAPHICS_BARRIER_BASE: u32 = 0x12;
/// Extended initial graphics barrier flags on `param_2 + 0xd8` (`0x112`).
#[allow(dead_code)]
pub const GRAPHICS_BARRIER_EXT: u32 = 0x112;
