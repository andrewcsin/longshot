//! The host's float control (x86's MXCSR) around a kernel.
//!
//! Since `LONGSHOT_FP_NATIVE` (#2235, on by default) a game thread's MXCSR follows the guest's FPCR.FZ: FTZ and DAZ set
//! while FZ is 1 (`a64_fpn_mxcsr`, host/hos_thread.c), so a hook is entered at `0x9FC0` while the game runs with FZ.
//! An area's kernels were proven exact against the game's routine entered at the default word, `0x1F80`, and a kernel
//! that leaves MXCSR's control bits as it finds them computes under the caller's: a flush the proof never saw, or a
//! flag DAZ keeps from being raised. [`at_default`] enters a kernel at the word it was proven at and puts the caller's
//! back, so the proof holds on the game's threads as written. A kernel that sets every control bit it depends on
//! itself needs no guard.

/// MXCSR's default: round to nearest, every exception masked, FTZ and DAZ clear, no flag.
pub const DEFAULT: u32 = 0x1F80;
/// The six exception flags (sticky), which the kernel is entered with as the caller had them.
const FLAGS: u32 = 0x3F;

/// The calling thread's MXCSR (x86-64); [`DEFAULT`] elsewhere.
#[inline(always)]
pub fn mxcsr() -> u32 {
    #[cfg(target_arch = "x86_64")]
    {
        let mut word: u32 = 0;
        // SAFETY: stores the calling thread's MXCSR into a local; reads no other memory.
        unsafe { std::arch::asm!("stmxcsr [{}]", in(reg) &mut word, options(nostack, preserves_flags)) };
        word
    }
    #[cfg(not(target_arch = "x86_64"))]
    DEFAULT
}

/// Sets the calling thread's MXCSR (x86-64; nothing elsewhere).
///
/// # Safety
/// `word` must be a valid MXCSR (no reserved bit set), and every float operation of the caller after it runs under it
/// until it is put back.
#[inline(always)]
pub unsafe fn set_mxcsr(word: u32) {
    #[cfg(target_arch = "x86_64")]
    // SAFETY: the caller's contract: a valid word, and the caller puts its own back.
    unsafe {
        std::arch::asm!("ldmxcsr [{}]", in(reg) &word, options(nostack, preserves_flags, readonly))
    };
    #[cfg(not(target_arch = "x86_64"))]
    let _ = word;
}

/// Runs `kernel` with MXCSR at [`DEFAULT`] (the caller's six flags kept), the word the area's offline proofs entered
/// their kernels at, and puts the caller's whole word back after; on a thread already there, no write at all. Two
/// `ldmxcsr` a call on the game's threads (FZ set); none off x86-64.
#[inline(always)]
pub fn at_default<R>(kernel: impl FnOnce() -> R) -> R {
    let caller = mxcsr();
    let entry = DEFAULT | (caller & FLAGS);
    if caller == entry {
        return kernel();
    }
    // SAFETY: `entry` is the default control word with the caller's flags; the caller's word is put back below.
    unsafe { set_mxcsr(entry) };
    let out = kernel();
    // SAFETY: the word this thread had on entry.
    unsafe { set_mxcsr(caller) };
    out
}
