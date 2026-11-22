//! The scalar floating-point instructions: data processing, compares, selects, immediates, conversions, FMOV.

use crate::fp::Env;
use crate::vreg::float_type;
use crate::{Fault, Sem};
use a64::{FmovPart, Fp1Op, Fp2Op, Fp3Op, FpType, Insn, Round};
use mir::{FBinOp, FPred, FUnOp, Type, UnOp, Value};

/// Why a half-precision form is left to the old lifter.
pub(crate) const HALF: &str = "half-precision arithmetic (FEAT_FP16; the game converts and moves halves only)";

/// The rounding of an explicit-rounding form as a [`FUnOp`] (`None`: towards zero, the conversions' own). FRINTX and
/// FRINTI round as FPCR says, which here is to nearest.
pub(crate) fn rounding(round: Round) -> Option<FUnOp> {
    match round {
        Round::Nearest | Round::Exact | Round::Current => Some(FUnOp::RoundEven),
        Round::Plus => Some(FUnOp::Ceil),
        Round::Minus => Some(FUnOp::Floor),
        Round::Zero => None,
        Round::Away => Some(FUnOp::Round),
    }
}

impl Sem<'_> {
    pub(crate) fn scalar_fp(&mut self, insn: &Insn) -> Result<(), Fault> {
        match *insn {
            Insn::Fp1 { op, ty, rd, rn } => {
                if ty == FpType::H && !matches!(op, Fp1Op::Mov | Fp1Op::Abs | Fp1Op::Neg) {
                    return Err(Fault::Unsupported(HALF));
                }
                let t = float_type(ty);
                let x = self.vread(rn, t);
                let r = match op {
                    Fp1Op::Mov => x,
                    Fp1Op::Abs => self.fabs(x),
                    Fp1Op::Neg => self.fneg(x),
                    Fp1Op::Sqrt => {
                        let env = self.fp_env();
                        self.fsqrt(env, x)
                    }
                    Fp1Op::Rint(round) => {
                        let env = self.fp_env();
                        let op = rounding(round).unwrap_or(FUnOp::Trunc);
                        self.frint(env, op, x)
                    }
                };
                self.vwrite(rd, r);
            }
            Insn::FpCvt { from, to, rd, rn } => {
                let env = self.fp_env();
                let x = self.vread(rn, float_type(from));
                let r = self.fconvert(env, x, float_type(to));
                self.vwrite(rd, r);
            }
            Insn::Fp2 { op, ty, rd, rn, rm } => {
                let t = self.float_of(ty)?;
                let env = self.fp_env();
                let (a, b) = (self.vread(rn, t), self.vread(rm, t));
                let r = match op {
                    Fp2Op::Mul => self.farith(env, FBinOp::Mul, a, b),
                    Fp2Op::Div => self.farith(env, FBinOp::Div, a, b),
                    Fp2Op::Add => self.farith(env, FBinOp::Add, a, b),
                    Fp2Op::Sub => self.farith(env, FBinOp::Sub, a, b),
                    Fp2Op::Max => self.fminmax(env, a, b, true, false),
                    Fp2Op::Min => self.fminmax(env, a, b, false, false),
                    Fp2Op::MaxNm => self.fminmax(env, a, b, true, true),
                    Fp2Op::MinNm => self.fminmax(env, a, b, false, true),
                    Fp2Op::NMul => {
                        let p = self.farith(env, FBinOp::Mul, a, b);
                        self.fneg(p)
                    }
                };
                self.vwrite(rd, r);
            }
            Insn::Fp3 { op, ty, rd, rn, rm, ra } => {
                let t = self.float_of(ty)?;
                let env = self.fp_env();
                let (n, m, a) = (self.vread(rn, t), self.vread(rm, t), self.vread(ra, t));
                let (a, n) = match op {
                    Fp3Op::Madd => (a, n),
                    Fp3Op::Msub => (a, self.fneg(n)),
                    Fp3Op::Nmadd => (self.fneg(a), self.fneg(n)),
                    Fp3Op::Nmsub => (self.fneg(a), n),
                };
                let r = self.fmuladd(env, a, n, m);
                self.vwrite(rd, r);
            }
            Insn::FpCmp { ty, rn, rm, .. } => {
                let t = self.float_of(ty)?;
                let env = self.fp_env();
                let a = self.vread(rn, t);
                let b = match rm {
                    Some(rm) => self.vread(rm, t),
                    None => self.splat_k(t, 0),
                };
                let flags = self.fcmp_flags(env, a, b);
                self.set_nzcv(flags[0], flags[1], flags[2], flags[3]);
            }
            Insn::FpCondCmp { ty, rn, rm, nzcv, cond, .. } => {
                let t = self.float_of(ty)?;
                let env = self.fp_env();
                let holds = self.cond(cond);
                let (a, b) = (self.vread(rn, t), self.vread(rm, t));
                let flags = self.fcmp_flags(env, a, b);
                let mut out = [flags[0]; 4];
                for (i, f) in flags.into_iter().enumerate() {
                    let k = self.konst(Type::I1, u128::from(nzcv >> (3 - i) & 1));
                    out[i] = self.select(holds, f, k);
                }
                self.set_nzcv(out[0], out[1], out[2], out[3]);
            }
            Insn::FpCsel { ty, rd, rn, rm, cond } => {
                let t = float_type(ty).as_int();
                let holds = self.cond(cond);
                let (a, b) = (self.vread(rn, t), self.vread(rm, t));
                let r = self.select(holds, a, b);
                self.vwrite(rd, r);
            }
            Insn::FpImm { ty, rd, imm8 } => {
                let t = float_type(ty).as_int();
                let k = self.konst(t, u128::from(a64::fp_expand_imm(imm8, ty)));
                self.vwrite(rd, k);
            }
            Insn::FpToInt { ty, sf, round, unsigned, fbits, rd, rn } => {
                let t = self.float_of(ty)?;
                let env = self.fp_env();
                let x = self.vread(rn, t);
                let to = if sf { Type::I64 } else { Type::I32 };
                let r = self.ftoint(env, x, u32::from(fbits), rounding(round), to, unsigned);
                self.write(rd, r, false);
            }
            Insn::IntToFp { ty, sf, unsigned, fbits, rd, rn } => {
                let t = self.float_of(ty)?;
                let env = self.fp_env();
                let x = self.read(rn, sf, false);
                let r = self.inttof(env, x, u32::from(fbits), t, unsigned);
                self.vwrite(rd, r);
            }
            Insn::FmovGen { part, to_general, gpr, fpr } => {
                let bits = match part {
                    FmovPart::WH | FmovPart::XH => Type::I16,
                    FmovPart::WS => Type::I32,
                    FmovPart::XD | FmovPart::XTop => Type::I64,
                };
                match (to_general, part) {
                    (true, FmovPart::XTop) => {
                        let v = self.vread_hi(fpr, Type::I64);
                        self.write(gpr, v, false);
                    }
                    (true, _) => {
                        let v = self.vread(fpr, bits);
                        self.write(gpr, v, false);
                    }
                    (false, FmovPart::XTop) => {
                        let x = self.x(gpr);
                        self.vwrite_hi(fpr, x);
                    }
                    (false, _) => {
                        let x = self.x(gpr);
                        let v = self.zext(x, bits);
                        self.vwrite(fpr, v);
                    }
                }
            }
            _ => unreachable!("not a scalar floating-point instruction: {insn}"),
        }
        Ok(())
    }

    /// The float type of a single or double form (a half-precision one is not covered).
    pub(crate) fn float_of(&self, ty: FpType) -> Result<Type, Fault> {
        if ty == FpType::H { Err(Fault::Unsupported(HALF)) } else { Ok(float_type(ty)) }
    }

    /// FPCompare's flags (N, Z, C, V): less 1000, equal 0110, greater 0010, unordered 0011.
    fn fcmp_flags(&mut self, env: Env, a: Value, b: Value) -> [Value; 4] {
        let lt = self.fcompare(env, FPred::Olt, a, b);
        let eq = self.fcompare(env, FPred::Oeq, a, b);
        let uno = self.fcompare(env, FPred::Uno, a, b);
        let c = self.un(UnOp::Not, lt);
        [lt, eq, c, uno]
    }
}
