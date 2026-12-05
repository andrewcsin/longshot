//! The registers a hook reads and hands back, copied out of the guest thread's context and back into it, and the float
//! status.
//!
//! A hook works on a copy: in check mode the kernel's answer goes into a copy the lifted code's is compared with, and on
//! the plain path the copy is put back whole (the registers the answer did not write are put back as they were).
//!
//! The float status: a kernel runs with flush to zero as the guest thread has it (FPCR.FZ, [`Regs::fz`]), and the
//! cumulative flags it raises are ORed into the guest's FPSR ([`Regs::raise`], then [`Regs::put_fpsr`]), as the Arm's
//! float operations leave them: a flag once set stays set until the game clears it.

use game_sites::SiteCx;
use host_sys::ctx::Ctx;

/// FPSR's cumulative float flags: IOC, DZC, OFC, UFC, IXC (bits 0 to 4) and IDC (bit 7).
pub const FPSR_FLAGS: u32 = 0x9f;

/// The bits of FPCR a kernel written for the Arm's default float mode with flush to zero does not follow: FIZ, AH and
/// NEP (FEAT_AFP), the trap enables, FZ16, the rounding mode, DN, AHP, and bit 32. FZ (bit 24) is not among them.
pub const FPCR_NOT_PLAIN: u64 = 0x06C8_FF07 | 1 << 32;

/// A guest thread's registers as a hook sees them.
#[derive(Clone)]
pub struct Regs {
    /// X0 to X30, then SP.
    pub x: [u64; 32],
    /// Q0 to Q31, the low half first.
    pub v: [[u64; 2]; 32],
    /// FPCR.
    pub fpcr: u64,
    /// FPSR.
    pub fpsr: u64,
    /// N << 3 | Z << 2 | C << 1 | V.
    pub nzcv: u32,
}

impl Regs {
    /// The registers of `c`.
    ///
    /// # Safety
    ///
    /// `c` is the context the lifted code handed the running hook (its registers are this thread's for the call).
    #[must_use]
    pub unsafe fn load(c: *const Ctx) -> Self {
        // SAFETY: the caller's; each field is read alone (another thread may set the context's `poll`, never these).
        unsafe {
            Self {
                x: (*c).x,
                v: (*c).vreg,
                fpcr: (*c).fpcr,
                fpsr: (*c).fpsr,
                nzcv: u32::from((*c).n) << 3 | u32::from((*c).z) << 2 | u32::from((*c).c) << 1 | u32::from((*c).v),
            }
        }
    }

    /// The X and V registers put back into `c` (the flags and the float registers are not written: FPSR is
    /// [`Regs::store_fpsr`]'s).
    ///
    /// # Safety
    ///
    /// As [`Regs::load`].
    pub unsafe fn store(&self, c: *mut Ctx) {
        // SAFETY: the caller's.
        unsafe {
            (*c).x = self.x;
            (*c).vreg = self.v;
        }
    }

    /// FPSR put back into `c`.
    ///
    /// # Safety
    ///
    /// As [`Regs::load`].
    pub unsafe fn store_fpsr(&self, c: *mut Ctx) {
        // SAFETY: the caller's.
        unsafe { (*c).fpsr = self.fpsr };
    }

    /// The registers at the running hook's site.
    #[must_use]
    pub fn of(cx: &mut SiteCx<'_, '_>) -> Self {
        // SAFETY: the context the lifted code handed the running hook.
        unsafe { Self::load(ctx(cx)) }
    }

    /// The X and V registers put back at the running hook's site, as [`Regs::store`].
    pub fn put(&self, cx: &mut SiteCx<'_, '_>) {
        // SAFETY: as in `of`.
        unsafe { self.store(ctx(cx)) }
    }

    /// FPSR put back at the running hook's site, as [`Regs::store_fpsr`].
    pub fn put_fpsr(&self, cx: &mut SiteCx<'_, '_>) {
        // SAFETY: as in `of`.
        unsafe { self.store_fpsr(ctx(cx)) }
    }

    /// The low 32 bits of X register `n`.
    #[must_use]
    pub fn w(&self, n: usize) -> u32 {
        self.x[n] as u32
    }

    /// Whether the call runs with flush to zero (FPCR.FZ).
    #[must_use]
    pub fn fz(&self) -> i32 {
        ((self.fpcr >> 24) & 1) as i32
    }

    /// Whether FPCR is at the Arm's default but for FZ ([`FPCR_NOT_PLAIN`] all clear), whatever FPSR holds.
    #[must_use]
    pub fn fpcr_plain(&self) -> bool {
        self.fpcr & FPCR_NOT_PLAIN == 0
    }

    /// The cumulative float flags among `flags` ([`FPSR_FLAGS`]) ORed into FPSR: what a kernel raised, added to what
    /// was set (none cleared).
    pub fn raise(&mut self, flags: u32) {
        self.fpsr |= u64::from(flags & FPSR_FLAGS);
    }

    /// Q register `r` from four 32-bit lanes.
    pub fn set_q(&mut self, r: usize, l: [u32; 4]) {
        self.v[r] = [lo64(l[0], l[1]), lo64(l[2], l[3])];
    }
}

/// The context of the running hook, for the host's functions that take it (running the lifted routine).
pub fn ctx(cx: &mut SiteCx<'_, '_>) -> *mut Ctx {
    cx.guest().as_raw()
}

/// Two 32-bit lanes as the 64 bits of a register half, the first the low one.
#[must_use]
pub fn lo64(a: u32, b: u32) -> u64 {
    u64::from(a) | u64::from(b) << 32
}
