//! What the resolver reads of the game: a module's code and image (where signatures, strings and calls are searched),
//! and the lift's functions (a [`plan::Plan`]: the old lifter's, or the new discovery's) over the image's words.

use image::Image;
use plan::Plan;
use std::collections::{BTreeMap, BTreeSet};

/// An instruction's kind as a64-kit's lifter classifies it (a64_lift.classify), which is what the site forms check:
/// the PAuth branches (BRAA, RETAA ...) are plain instructions to it, as they are to the lifted code's translator.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum InsnKind {
    /// B: to the target.
    B(u64),
    /// BL: a call of the target.
    Bl(u64),
    /// B.cond: to the target or on.
    Bcond(u64),
    /// CBZ, CBNZ: to the target or on.
    Cbz(u64),
    /// TBZ, TBNZ: to the target or on.
    Tbz(u64),
    /// BR of the register.
    Br(u8),
    /// BLR of the register.
    Blr(u8),
    /// RET.
    Ret,
    /// SVC.
    Svc,
    /// BRK or HLT.
    Trap,
    /// ISB.
    Isb,
    /// IC IVAU.
    Ic,
    /// Anything else.
    Op,
}

fn sx(v: u32, bits: u32) -> i64 {
    let shift = 64 - bits;
    ((u64::from(v) << shift) as i64) >> shift
}

impl InsnKind {
    /// The kind of the word `w` at `pc`.
    pub fn of(w: u32, pc: u64) -> InsnKind {
        let to = |imm: i64| pc.wrapping_add_signed(4 * imm);
        if w & 0x7c00_0000 == 0x1400_0000 {
            let t = to(sx(w & 0x03ff_ffff, 26));
            return if w & 0x8000_0000 != 0 { InsnKind::Bl(t) } else { InsnKind::B(t) };
        }
        if w & 0xff00_0010 == 0x5400_0000 {
            return InsnKind::Bcond(to(sx((w >> 5) & 0x7ffff, 19)));
        }
        if w & 0x7e00_0000 == 0x3400_0000 {
            return InsnKind::Cbz(to(sx((w >> 5) & 0x7ffff, 19)));
        }
        if w & 0x7e00_0000 == 0x3600_0000 {
            return InsnKind::Tbz(to(sx((w >> 5) & 0x3fff, 14)));
        }
        let reg = ((w >> 5) & 31) as u8;
        match w & 0xffff_fc1f {
            0xd61f_0000 => return InsnKind::Br(reg),
            0xd63f_0000 => return InsnKind::Blr(reg),
            0xd65f_0000 => return InsnKind::Ret,
            _ => {}
        }
        match w & 0xffe0_001f {
            0xd400_0001 => InsnKind::Svc,
            0xd420_0000 | 0xd440_0000 => InsnKind::Trap,
            _ if w & 0xffff_f0ff == 0xd503_30df => InsnKind::Isb,
            _ if w & 0xffff_ffe0 == 0xd50b_7520 => InsnKind::Ic,
            _ => InsnKind::Op,
        }
    }

    /// Its name, as the kit's kinds are named (the forms' messages).
    pub fn name(self) -> &'static str {
        match self {
            InsnKind::B(_) => "b",
            InsnKind::Bl(_) => "bl",
            InsnKind::Bcond(_) => "bcond",
            InsnKind::Cbz(_) => "cbz",
            InsnKind::Tbz(_) => "tbz",
            InsnKind::Br(_) => "br",
            InsnKind::Blr(_) => "blr",
            InsnKind::Ret => "ret",
            InsnKind::Svc => "svc",
            InsnKind::Trap => "trap",
            InsnKind::Isb => "isb",
            InsnKind::Ic => "ic",
            InsnKind::Op => "op",
        }
    }

    /// Whether it is a conditional branch (B.cond, CBZ, TBZ and their opposites).
    pub fn is_conditional(self) -> bool {
        matches!(self, InsnKind::Bcond(_) | InsnKind::Cbz(_) | InsnKind::Tbz(_))
    }
}

/// The lift's functions over the image: what locate() and place() read of the lifter.
#[derive(Clone, Copy)]
pub struct Lift<'a> {
    image: &'a Image,
    plan: &'a Plan,
}

/// One function of the lift.
#[derive(Clone, Copy)]
pub struct Function<'a> {
    /// Its entry.
    pub entry: u64,
    func: &'a plan::Function,
    image: &'a Image,
}

impl<'a> Function<'a> {
    /// Whether the instruction at `pc` is one of its own.
    pub fn contains(&self, pc: u64) -> bool {
        self.func.contains(pc)
    }

    /// Its instructions' addresses, in order.
    pub fn pcs(&self) -> impl Iterator<Item = u64> + 'a {
        self.func.pcs()
    }

    /// How many instructions it has.
    pub fn len(&self) -> usize {
        self.func.len()
    }

    /// Whether it has none.
    pub fn is_empty(&self) -> bool {
        self.func.is_empty()
    }

    /// The word at `pc`, when `pc` is one of its instructions.
    pub fn word(&self, pc: u64) -> Option<u32> {
        if self.contains(pc) { self.image.word(pc) } else { None }
    }

    /// The kind of its instruction at `pc`.
    pub fn kind(&self, pc: u64) -> Option<InsnKind> {
        self.word(pc).map(|w| InsnKind::of(w, pc))
    }

    /// Its labels: the branch targets inside it.
    pub fn labels(&self) -> &'a BTreeSet<u64> {
        &self.func.labels
    }

    /// (pc, word) of each of its instructions, in order.
    pub fn words(&self) -> Vec<(u64, u32)> {
        self.pcs().filter_map(|pc| self.image.word(pc).map(|w| (pc, w))).collect()
    }
}

impl<'a> Lift<'a> {
    /// The plan's functions over this image.
    pub fn new(image: &'a Image, plan: &'a Plan) -> Lift<'a> {
        Lift { image, plan }
    }

    /// The function at `entry`.
    pub fn function(&self, entry: u64) -> Option<Function<'a>> {
        self.plan.functions.get(&entry).map(|func| Function { entry, func, image: self.image })
    }

    /// The functions the instruction at `pc` is lifted in (its own, and any whose body runs into it), by entry.
    pub fn holders(&self, pc: u64) -> Vec<u64> {
        self.plan.functions.iter().filter(|(_, f)| f.contains(pc)).map(|(&e, _)| e).collect()
    }

    /// A call's target followed through PLT stubs (at most four) to what it calls.
    pub fn callee(&self, mut t: u64) -> u64 {
        for _ in 0..4 {
            match self.plan.plt.get(&t) {
                Some(stub) => t = stub.target,
                None => break,
            }
        }
        t
    }

    /// Whether control may enter at `addr` as a function of its own.
    pub fn is_entry(&self, addr: u64) -> bool {
        self.plan.entries.contains(&addr)
    }

    /// Whether the function at `addr` calls `__setjmp` (its callers take a host setjmp).
    pub fn is_setjmp_owner(&self, addr: u64) -> bool {
        self.plan.setjmp_owners.contains_key(&addr)
    }

    /// The jump table of the BR at `pc`, if the lift recovered one.
    pub fn jump_table(&self, pc: u64) -> &'a [u64] {
        self.plan.jump_tables.get(&pc).map_or(&[], Vec::as_slice)
    }

    /// The PLT stubs' entries.
    pub fn plt_stubs(&self) -> impl Iterator<Item = u64> + 'a {
        self.plan.plt.keys().copied()
    }
}

/// A module as the searches read it: its code as words, its image (where strings are), and the exported symbols.
#[derive(Clone, Debug)]
pub struct Space<'a> {
    /// The code's first address.
    pub base: u64,
    /// The code, as instruction words.
    pub code: Vec<u32>,
    /// The module's image.
    pub image: &'a [u8],
    /// The image's first address.
    pub image_base: u64,
    /// The exported functions' addresses, by symbol.
    pub exports: BTreeMap<String, u64>,
}

impl<'a> Space<'a> {
    /// The module `name` of the image (its `.text` as code), or `None` when the image has no such module.
    pub fn of(image: &'a Image, name: &str) -> Option<Space<'a>> {
        let m = image.module(name)?;
        let text = m.text()?;
        let bytes = image.read(text.start, usize::try_from(text.end - text.start).ok()?)?;
        let code = bytes.as_chunks::<4>().0.iter().map(|b| u32::from_le_bytes(*b)).collect();
        let module = image.read(m.base, usize::try_from(m.size).ok()?)?;
        Some(Space { base: text.start, code, image: module, image_base: m.base, exports: image.exports().clone() })
    }

    /// The word at `addr`, if it is in the code.
    pub fn word(&self, addr: u64) -> Option<u32> {
        if addr & 3 != 0 || addr < self.base {
            return None;
        }
        self.code.get(usize::try_from((addr - self.base) / 4).ok()?).copied()
    }

    /// The word index of `addr` in the code.
    pub fn index(&self, addr: u64) -> Option<usize> {
        (addr & 3 == 0 && addr >= self.base).then(|| usize::try_from((addr - self.base) / 4).ok()).flatten()
    }
}

#[cfg(test)]
mod tests {
    use super::InsnKind;

    #[test]
    fn kinds_are_the_kits() {
        let pc = 0x8000_1000;
        assert_eq!(InsnKind::of(0x1400_0002, pc), InsnKind::B(pc + 8));
        assert_eq!(InsnKind::of(0x97ff_ffff, pc), InsnKind::Bl(pc - 4));
        assert_eq!(InsnKind::of(0x54ff_ffc1, pc), InsnKind::Bcond(pc - 8));
        assert_eq!(InsnKind::of(0x3400_0083, pc), InsnKind::Cbz(pc + 16));
        assert_eq!(InsnKind::of(0xb747_ff05, pc), InsnKind::Tbz(pc - 32));
        assert_eq!(InsnKind::of(0xd63f_0100, pc), InsnKind::Blr(8));
        assert_eq!(InsnKind::of(0xd65f_03c0, pc), InsnKind::Ret);
        assert_eq!(InsnKind::of(0xd65f_0bff, pc), InsnKind::Op, "retaa is a plain instruction to the kit");
        assert_eq!(InsnKind::of(0xd420_0020, pc), InsnKind::Trap);
        assert_eq!(InsnKind::of(0xd400_1001, pc), InsnKind::Svc);
    }
}
