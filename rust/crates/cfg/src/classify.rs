//! What the walk needs of an instruction: a64-kit's `classify` (lift/a64_lift.py) with nx2/insn.py's PAuth forms in
//! front of it, mask for mask. Its masks are not the architecture's: BRAAZ is any op4, BLR any op2 bits the kit lets
//! through, a UDF is a plain op. The walk's results depend on exactly these, so they are kept rather than replaced by
//! the decoder's view.

/// An instruction's kind for the walk. Targets are absolute addresses.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    /// B.
    B(u64),
    /// BL.
    Bl(u64),
    /// B.cond.
    BCond(u64),
    /// CBZ, CBNZ.
    Cbz(u64),
    /// TBZ, TBNZ.
    Tbz(u64),
    /// BR, BRAA* (the register).
    Br(u8),
    /// BLR, BLRAA* (the register).
    Blr(u8),
    /// RET, RETAA, RETAB.
    Ret,
    /// SVC.
    Svc,
    /// BRK, HLT.
    Trap,
    /// ISB.
    Isb,
    /// IC IVAU.
    Ic,
    /// Anything else.
    Op,
}

/// `v`'s low `bits` bits as a signed number.
pub(crate) fn sx(v: u32, bits: u32) -> i64 {
    let shift = 64 - bits;
    ((u64::from(v) << shift) as i64) >> shift
}

/// `pc` moved by `delta` bytes (a branch's target), wrapping as the guest's 64-bit arithmetic does.
pub(crate) fn rel(pc: u64, delta: i64) -> u64 {
    pc.wrapping_add(delta as u64)
}

impl Kind {
    /// The kind of `w` at `pc`.
    pub fn of(w: u32, pc: u64) -> Kind {
        // (nx2/insn.py classify_ext, first)
        if w == 0xd65f_0bff || w == 0xd65f_0fff {
            return Kind::Ret;
        }
        if w & 0xfeff_f800 == 0xd61f_0800 {
            return Kind::Br(((w >> 5) & 31) as u8);
        }
        if w & 0xfeff_f800 == 0xd63f_0800 {
            return Kind::Blr(((w >> 5) & 31) as u8);
        }
        // (a64-kit classify)
        if w & 0x7c00_0000 == 0x1400_0000 {
            let t = rel(pc, 4 * sx(w & 0x03ff_ffff, 26));
            return if w & 0x8000_0000 != 0 { Kind::Bl(t) } else { Kind::B(t) };
        }
        if w & 0xff00_0010 == 0x5400_0000 {
            return Kind::BCond(rel(pc, 4 * sx((w >> 5) & 0x7ffff, 19)));
        }
        if w & 0x7e00_0000 == 0x3400_0000 {
            return Kind::Cbz(rel(pc, 4 * sx((w >> 5) & 0x7ffff, 19)));
        }
        if w & 0x7e00_0000 == 0x3600_0000 {
            return Kind::Tbz(rel(pc, 4 * sx((w >> 5) & 0x3fff, 14)));
        }
        match w & 0xffff_fc1f {
            0xd61f_0000 => return Kind::Br(((w >> 5) & 31) as u8),
            0xd63f_0000 => return Kind::Blr(((w >> 5) & 31) as u8),
            0xd65f_0000 => return Kind::Ret,
            _ => {}
        }
        if w & 0xffe0_001f == 0xd400_0001 {
            return Kind::Svc;
        }
        if matches!(w & 0xffe0_001f, 0xd420_0000 | 0xd440_0000) {
            return Kind::Trap;
        }
        if w & 0xffff_f0ff == 0xd503_30df {
            return Kind::Isb;
        }
        if w & 0xffff_ffe0 == 0xd50b_7520 {
            return Kind::Ic;
        }
        Kind::Op
    }

    /// The branch target inside the function a walk follows: B's, and the conditional branches'.
    pub fn target(self) -> Option<u64> {
        match self {
            Kind::B(t) | Kind::BCond(t) | Kind::Cbz(t) | Kind::Tbz(t) => Some(t),
            _ => None,
        }
    }
}

/// Bits 0-4 of `w` are not a destination: a store, a compare, a branch (a64-kit's `reads_rt_only`).
pub(crate) fn reads_rt_only(w: u32) -> bool {
    (w & 0x3a00_0000 == 0x3800_0000 && (w >> 22) & 1 == 0)
        || w & 0x1c00_0000 == 0x1400_0000
        || matches!(w & 0x7e00_0000, 0x3400_0000 | 0x3600_0000)
        || ((w >> 27) & 7 == 5 && (w >> 22) & 1 == 0)
}

/// `w` may write X`reg`: Rd/Rt of anything but a store, compare or branch, and Rt2 of a load pair (a64-kit's
/// `writes`).
pub(crate) fn writes(w: u32, reg: u32) -> bool {
    if (w >> 25) & 7 == 7 {
        // SIMD & FP data processing: Rd is a V register, except the FP<->integer conversions and moves. (The kit also
        // tests `w & 0xbfe0dc00 == 0x0e002c00` for UMOV and SMOV, which is never true: the constant has bit 13, the
        // mask clears it. Kept as the kit has it, by leaving it out: a UMOV's or SMOV's X register is not a write.)
        return w & 31 == reg && w & 0x5f20_fc00 == 0x1e20_0000;
    }
    if w & 0x0a00_0000 == 0x0800_0000 && (w >> 26) & 1 != 0 {
        return false; // SIMD & FP load/store: Rt and Rt2 are V registers
    }
    if w & 31 == reg && !reads_rt_only(w) {
        return true;
    }
    (w >> 27) & 7 == 5 && (w >> 22) & 1 != 0 && (w >> 26) & 1 == 0 && (w >> 10) & 31 == reg
}

/// ADRP's page: the instruction's 4 KB page plus its immediate pages.
pub(crate) fn adrp_page(w: u32, pc: u64) -> u64 {
    rel(pc & !0xfff, sx(((w >> 3) & 0x1f_fffc) | ((w >> 29) & 3), 21) << 12)
}

/// ADR's address.
pub(crate) fn adr_target(w: u32, pc: u64) -> u64 {
    rel(pc, sx(((w >> 3) & 0x1f_fffc) | ((w >> 29) & 3), 21))
}

/// ADD Xd, Xn, #imm{, lsl 12}'s immediate (for words that are one: `w & 0xff80_0000 == 0x9100_0000`).
pub(crate) fn add_imm(w: u32) -> u64 {
    u64::from((w >> 10) & 0xfff) << if w & (1 << 22) != 0 { 12 } else { 0 }
}

pub(crate) fn is_adrp(w: u32) -> bool {
    w & 0x9f00_0000 == 0x9000_0000
}
pub(crate) fn is_adr(w: u32) -> bool {
    w & 0x9f00_0000 == 0x1000_0000
}
pub(crate) fn is_add_imm(w: u32) -> bool {
    w & 0xff80_0000 == 0x9100_0000
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn kinds() {
        assert_eq!(Kind::of(0x1400_0002, 0x1000), Kind::B(0x1008)); // b #8
        assert_eq!(Kind::of(0x97ff_ffff, 0x1000), Kind::Bl(0xffc)); // bl #-4
        assert_eq!(Kind::of(0x54ff_ffc1, 0x1000), Kind::BCond(0xff8)); // b.ne #-8
        assert_eq!(Kind::of(0xd61f_0200, 0), Kind::Br(16)); // br x16
        assert_eq!(Kind::of(0xd61f_083f, 0), Kind::Br(1)); // braaz x1
        assert_eq!(Kind::of(0xd73f_0822, 0), Kind::Blr(1)); // blraa x1, x2
        assert_eq!(Kind::of(0xd65f_0bff, 0), Kind::Ret); // retaa
        assert_eq!(Kind::of(0xd400_1001, 0), Kind::Svc); // svc #0x80
        assert_eq!(Kind::of(0xd420_0020, 0), Kind::Trap); // brk #1
        assert_eq!(Kind::of(0x0000_0000, 0), Kind::Op); // udf #0: a plain op to the walk, as to the kit
        assert_eq!(Kind::of(0xd503_3fdf, 0), Kind::Isb);
    }

    #[test]
    fn writes_and_stores() {
        assert!(writes(0x8b02_0020, 0)); // add x0, x1, x2
        assert!(!writes(0xf900_0020, 0)); // str x0, [x1]
        assert!(writes(0xa940_07e0, 1)); // ldp x0, x1, [sp]: Rt2
        assert!(!writes(0xa900_07e0, 1)); // stp x0, x1, [sp]
        assert!(!writes(0xfd40_0020, 0)); // ldr d0, [x1]: a V register
    }

    #[test]
    fn adr_forms() {
        assert_eq!(adrp_page(0x9000_0000, 0x1234), 0x1000); // adrp x0, #0
        assert_eq!(adrp_page(0xb000_0000, 0x1234), 0x2000); // adrp x0, #1 page
        assert_eq!(adr_target(0x1000_0060, 0x1000), 0x100c); // adr x0, #12
        assert_eq!(add_imm(0x9140_0400), 0x1000); // add x0, x0, #1, lsl #12
    }
}
