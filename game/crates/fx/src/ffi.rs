//! The kernels' interface (`kernels/reverb_kernel.h`, `kernels/fxt_kernels.h`): the calls by meaning, as the C has
//! them. `fx_layout` (kernels/layout.c) is the C compiler's layout of it, which the test holds the Rust side to.

use core::ffi::{c_int, c_void};

/// The reverb's constants (`ReverbConstants`): the mixing vectors, the fold vectors, the interpolation table, the mono
/// scale, as the image holds them (the hook copies them in at each call).
#[repr(C)]
pub(crate) struct ReverbConstants {
    pub mix: [[f32; 4]; 4],
    pub fold: [[f32; 4]; 2],
    pub table: [[f32; 4]; 128],
    pub mono: f32,
}

/// The sample buffers' order in `io` (`REVERB_FRONT_LEFT` ... `REVERB_REAR_RIGHT`), as the block of addresses has them.
pub(crate) const CHANNELS: usize = 6;

/// The reverb kernel's reasons (its result's bits), lowest first, with their words in the declines' lines.
pub(crate) const REVERB_WHY: [&str; 6] = [
    "kernel: a NaN or an infinity read",
    "kernel: an invalid operation or an overflow",
    "kernel: flush-to-zero's smallest-normal boundary",
    "kernel: a stage 1 read outside its line",
    "kernel: this build has no AVX2 and FMA",
    "kernel: no temporary storage",
];

/// The reverb kernel's reason for a build that cannot do the call (`REVERB_UNSUPPORTED`).
pub(crate) const REVERB_UNSUPPORTED: u32 = 16;

/// Whether the reverb's kernel can do the work on this CPU: it is built for x86-64-v3 (build.rs) and needs AVX2 and
/// FMA; elsewhere every reverb call runs lifted, its no-ops too. Asked of the CPU once.
pub(crate) fn reverb_fast() -> bool {
    #[cfg(test)]
    if let Some(f) = FAST.get() {
        return f;
    }
    #[cfg(target_arch = "x86_64")]
    {
        static CPU: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
        *CPU.get_or_init(|| std::arch::is_x86_feature_detected!("avx2") && std::arch::is_x86_feature_detected!("fma"))
    }
    #[cfg(not(target_arch = "x86_64"))]
    {
        false
    }
}

#[cfg(test)]
thread_local! {
    /// A test's answer for [`reverb_fast`] (a CPU without AVX2 and FMA, on one that has them).
    pub(crate) static FAST: core::cell::Cell<Option<bool>> = const { core::cell::Cell::new(None) };
}

/// The float status bits the kernels are told are set already (the lift raises none of them: `crate::gate_open`).
pub(crate) const FLAGS_SET: u32 = native_hook::regs::FPSR_FLAGS;

/// The angle fraction's call (`FxtAngleCall`): its inputs by meaning.
#[repr(C)]
pub(crate) struct AngleCall {
    pub position: *const u8,
    pub matrix: *const u8,
    pub table: *const u8,
    pub near_limit: u32,
    pub spread: u32,
    pub lo: u32,
    pub hi: u32,
    pub axis: u32,
    pub side_axis: u32,
    pub fz: c_int,
}

unsafe extern "C" {
    /// The reverb over one buffer (reverb_kernel.h's `reverb_process`, built for x86-64-v3 under this name: call it
    /// only when [`reverb_fast`]): 0 done (the buffers, the object's state and the lines written), or a nonzero OR of
    /// reasons with nothing written.
    #[cfg(target_arch = "x86_64")]
    pub(crate) fn fx_reverb_process_v3(
        k: *const ReverbConstants,
        e: *mut c_void,
        bias: usize,
        io: *const *mut i32,
        channels: u32,
        count: u32,
        fz: u32,
        flags_set: u32,
        raised: *mut u32,
    ) -> c_int;

    /// The emitter axes (fxt_kernels.h): 1 done (`out` the 80 bytes), 0 declined (nothing written).
    pub(crate) fn fxt_emitter_axes(matrix: *const u8, fz: c_int, out: *mut u8, fpsr: *mut u32) -> c_int;

    /// The angle fraction (fxt_kernels.h): 1 done (`answer` the result's float bits), 0 declined (nothing written).
    pub(crate) fn fxt_angle_fraction(call: *const AngleCall, answer: *mut u32, fpsr: *mut u32) -> c_int;
}

#[cfg(test)]
unsafe extern "C" {
    static fx_layout: [u64; 51];
}

/// The Rust side of `fx_layout`, in its order.
#[cfg(test)]
fn rust_layout() -> [(&'static str, u64); 51] {
    use crate::layout::{
        EFFECT_BYTES, MUTE, ON, S1_CELLS, S1_CELLS_LEN, S1_CELLS_READ, S1_CELLS_WRITE, S1_FILTER, S1_LEN, S1_LINE,
        S1_POS, S2_A_LEN, S2_A_LINE, S2_A_POS, S2_B_LEN, S2_B_LINE, S2_B_POS, S2_CELLS, S2_CELLS_LEN, S2_CELLS_POS,
        S2_FILTER, STAGE1_ON, STAGE2_ON,
    };
    use core::mem::{offset_of, size_of};
    let o = |v: usize| v as u64;
    [
        ("sizeof ReverbConstants", o(size_of::<ReverbConstants>())),
        ("mix", o(offset_of!(ReverbConstants, mix))),
        ("fold", o(offset_of!(ReverbConstants, fold))),
        ("table", o(offset_of!(ReverbConstants, table))),
        ("mono", o(offset_of!(ReverbConstants, mono))),
        ("sizeof ReverbEffect", EFFECT_BYTES),
        ("on", ON),
        ("mute", MUTE),
        ("stage1_on", STAGE1_ON),
        ("s1_line", S1_LINE),
        ("s1_len", S1_LEN),
        ("s1_pos", S1_POS),
        ("s1_cells", S1_CELLS),
        ("s1_filter", S1_FILTER),
        ("s1_cells_len", S1_CELLS_LEN),
        ("s1_cells_write", S1_CELLS_WRITE),
        ("s1_cells_read", S1_CELLS_READ),
        ("stage2_on", STAGE2_ON),
        ("s2_cells", S2_CELLS),
        ("s2_cells_len", S2_CELLS_LEN),
        ("s2_cells_pos", S2_CELLS_POS),
        ("s2_a_line", S2_A_LINE),
        ("s2_a_len", S2_A_LEN),
        ("s2_a_pos", S2_A_POS),
        ("s2_filter", S2_FILTER),
        ("s2_b_line", S2_B_LINE),
        ("s2_b_pos", S2_B_POS),
        ("s2_b_len", S2_B_LEN),
        ("REVERB_FRONT_LEFT", 0),
        ("REVERB_FRONT_RIGHT", 1),
        ("REVERB_CENTRE", 2),
        ("REVERB_LFE", 3),
        ("REVERB_REAR_LEFT", 4),
        ("REVERB_REAR_RIGHT", 5),
        ("REVERB_NONFINITE", 1),
        ("REVERB_INVALID", 2),
        ("REVERB_BOUNDARY", 4),
        ("REVERB_OUTSIDE", 8),
        ("REVERB_UNSUPPORTED", 16),
        ("REVERB_STORAGE", 32),
        ("sizeof FxtAngleCall", o(size_of::<AngleCall>())),
        ("position", o(offset_of!(AngleCall, position))),
        ("matrix", o(offset_of!(AngleCall, matrix))),
        ("table", o(offset_of!(AngleCall, table))),
        ("near_limit", o(offset_of!(AngleCall, near_limit))),
        ("spread", o(offset_of!(AngleCall, spread))),
        ("lo", o(offset_of!(AngleCall, lo))),
        ("hi", o(offset_of!(AngleCall, hi))),
        ("axis", o(offset_of!(AngleCall, axis))),
        ("side_axis", o(offset_of!(AngleCall, side_axis))),
        ("fz", o(offset_of!(AngleCall, fz))),
    ]
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_interface_is_laid_out_as_the_kernels_have_it() {
        // SAFETY: a constant array the kernels' object defines.
        let c = unsafe { fx_layout };
        for (i, (name, v)) in rust_layout().into_iter().enumerate() {
            assert_eq!(v, c[i], "{name}");
        }
    }
}
