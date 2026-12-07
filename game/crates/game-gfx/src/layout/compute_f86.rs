//! Build `e0f3ccfa` addresses, offsets, and ARM64 signature for `0x802740c0` (`f86`, Site 38).
//!
//! REA evidence backing this layout (verified in `E:/LongshotTools/nvnre-rea/` and `main-nvnre.exe` via
//! `llvm-objdump.exe`):
//! - `0x802740c0` (`nvnF86_802740c0`) `procedure_pseudo_code`:
//!   `ev_d943b3aaccca6be00b5a8cce6004ecfb3f156ba402e6eb88c0e484bc3a30b842`,
//!   `procedure_callers`: `ev_2253b20c4ff246a085b4e8493b5fc84c5e713e1346d281784887d6b9f27b355b`,
//!   `procedure_callees`: `ev_265b9bbe4bdd9467c0212ff1f6e36604bea0cec4cf170489b77637c468402a14`
//! - Static proc slots (`0x84d67fd8` `Barrier`, `0x84d68168` `WaitEvent`, `0x84d68170` `SignalEvent`) verified via
//!   `llvm-objdump.exe` on `main-nvnre.exe` and `procs.pkl`.

/// Anchor signature of `0x802740c0` (`f_802740c0` + `0x20`, unique across `.text` in `main-nvnre.exe`).
#[allow(dead_code)]
pub const F86_SIG: &str = "a9064ff4 d10a43ff b9401c28 aa0003f5 35004388 a940d82a";
/// Offset of [`F86_SIG`] inside `0x802740c0`.
#[allow(dead_code)]
pub const F86_SIG_OFFSET: u64 = 0x20;

/// Graphics `nvnCommandBufferSignalEvent` on `puVar17 + 0xd8` (`0x802742ec`).
#[allow(dead_code)]
pub const S0_OFFSET: u64 = 0x22c;
/// Compute `nvnCommandBufferWaitEvent` on `local_1e8 + 0xd8` (`0x8027438c`).
#[allow(dead_code)]
pub const S1_OFFSET: u64 = 0x2cc;
/// Graphics `nvnCommandBufferBarrier` on `puVar17 + 0xd8` (`0x8027464c`, `iVar5 == 1`).
#[allow(dead_code)]
pub const S2_OFFSET: u64 = 0x58c;
