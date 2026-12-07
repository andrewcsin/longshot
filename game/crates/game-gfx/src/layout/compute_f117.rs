//! Build `e0f3ccfa` addresses, ARM64 signature, field offsets, and jump-site descriptors for `0x8067e030` (`nvnF117`).
//!
//! REA evidence backing this layout (verified in `E:/LongshotTools/nvnre-rea/` and `main-nvnre.exe` via
//! `llvm-objdump.exe`, `200` instructions `0x8067e030..=0x8067e34c`, zero floating-point instructions):
//! - `0x8067e030` (`nvnF117_8067e030`) `procedure_pseudo_code`:
//!   `ev_5b0e065e37c8896c0438fc203adb55a9c8a1ac95890f9cebd4a0e259f2a1fe32`
//! - `0x8067e030` `procedure_callers`:
//!   `ev_f84aaae438d19571aaa6988edd4b350f9ee2f38a58aca55669a12ae6b9124965` (`0x802740c0`, `0x8027e840`)
//! - `0x84cad910` (`got_pfnc_nvnCommandBufferDispatchCompute`) `xrefs`:
//!   `ev_4ba45e6fc2837252f3f04d6ed5dee1ab259f312e79727e93c276caeba26f8574` (`0x8067e11c`)
//! - `0x84d67df8` (`pfnc_nvnCommandBufferDispatchCompute`) `xrefs`:
//!   `ev_1c3e1a804e2453c4d903d3c5b69983008f7915b8854e401ca9f2934fe929a9ad` (`0x8067e120`, `0x8067e1f8`)
//! - `0x84d67fd8` (`pfnc_nvnCommandBufferBarrier`) `xrefs`:
//!   `ev_b0edf75ee219a2a4a2560a59421dd97e517ba224103bdc478c081681914f3e90` (`0x8067e15c`)
//! - `[REA-PENDING]`: `analyze_function` and `inspect_native_instruction` on `0x8067e030` are absent from the offline
//!   cache; all instruction addresses, bytes, `blr` sites, and offsets were verified via `llvm-objdump.exe` on
//!   `E:/LongshotTools/nvnre-rea/main-nvnre.exe`.

use crate::mem::Field;

/// Entry address of `nvnF117_8067e030` in build `e0f3ccfa`.
#[allow(dead_code)]
pub const FN_ADDR: u64 = 0x8067_e030;

/// First `nvnCommandBufferDispatchCompute` call site (`0x8067e124`, offset `0xf4`, `to = 0xf8`).
#[allow(dead_code)]
pub const S0_DISPATCH_0_ADDR: u64 = 0x8067_e124;
/// Conditional `nvnCommandBufferBarrier` call site (`0x8067e160`, offset `0x130`, `to = 0x134`, `0x11` or `0x111`).
#[allow(dead_code)]
pub const S1_BARRIER_0_ADDR: u64 = 0x8067_e160;
/// Second `nvnCommandBufferDispatchCompute` call site (`0x8067e208`, offset `0x1d8`, `to = 0x1dc`, `1x1x1`).
#[allow(dead_code)]
pub const S2_DISPATCH_1_ADDR: u64 = 0x8067_e208;

/// Byte offset from `FN_ADDR` to the unique 4-word anchor signature for `compute.f117.s0`.
#[allow(dead_code)]
pub const S0_SIG_OFFSET: u64 = 0xdc;
/// Unique 4-word ARM64 signature at `0x8067e10c` (`matches 1x in .text`).
#[allow(dead_code)]
pub const S0_SIGNATURE: &str = "b977c661 b977ca62 f9406e80 52800023";

// ---- fields of `param_1` (`x0` at `0x8067e030` entry) ----

/// Enable/mode flags (`u32`; `+0x08`: bit 7 gates entry, bit 16 gates standalone F96 recording).
#[allow(dead_code)]
pub const ENABLE_FLAGS: Field<u32> = Field::new(0x08);
/// Texture-select mode byte (`u8`; `+0x0d`: bit 4 selects `param_1 + 0x120`).
#[allow(dead_code)]
pub const MODE_BYTE: Field<u8> = Field::new(0x0d);
/// Pass status flags (`u16`; `+0x10`: bit 6 set on standalone F96 path).
#[allow(dead_code)]
pub const PASS_FLAGS: Field<u16> = Field::new(0x10);
/// Default texture descriptor offset (`+0x120`).
#[allow(dead_code)]
pub const TEX_DEFAULT_OFF: u64 = 0x120;
/// Secondary texture descriptor offset (`+0x518`).
#[allow(dead_code)]
pub const TEX_ALT_OFF: u64 = 0x518;
/// Offset inside `param_1` of the embedded standalone compute DL (`+0x3568`).
#[allow(dead_code)]
pub const COMPUTE_DL_OFFSET: u64 = 0x3568;
/// Pass 0 dispatch X count (`u32`; `+0x37c4`).
#[allow(dead_code)]
pub const DISPATCH_X: Field<u32> = Field::new(0x37c4);
/// Pass 0 dispatch Y count (`u32`; `+0x37c8`).
#[allow(dead_code)]
pub const DISPATCH_Y: Field<u32> = Field::new(0x37c8);
/// Offset inside selected texture descriptor (`lVar8 + 0x10`) checked before emitting `Barrier`.
#[allow(dead_code)]
pub const BARRIER_TEX_COND_OFF: u64 = 0x10;

/// Base barrier flags (`0x11` at `0x8067e134` when `(g + 0x9cc) & 2 == 0`).
#[allow(dead_code)]
pub const BARRIER_FLAGS_BASE: u32 = 0x11;
/// Extended barrier flags (`0x111` at `0x8067e14c` when `(g + 0x9cc) & 2 != 0`).
#[allow(dead_code)]
pub const BARRIER_FLAGS_EXT: u32 = 0x111;
