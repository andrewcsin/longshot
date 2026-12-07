//! Ported F19 multi-block descriptor bind helper (`0x8067e350`) on [`Backend`].

use guest::GuestCtx;

use crate::Locations;
use crate::binds::{self, Outcome};
use crate::engine::{Backend, ListId};
use crate::layout::helpers as layout;
use crate::mem;

/// Port of `0x8067e350` (`compute.binds19`: `x0` obj, `x1` context, `x2` program, `w3` signed element index).
pub fn apply(g: &mut GuestCtx<'_>, b: &dyn Backend, l: ListId, locs: &dyn Locations) -> Outcome {
    let obj = g.x(layout::BINDS19_OBJ_REG);
    let context = g.x(layout::BINDS19_CONTEXT_REG);
    let program = g.x(layout::BINDS19_PROG_REG);
    let index = g.w(layout::BINDS19_INDEX_REG).cast_signed();

    let Some(lock) = layout::BINDS19_PROG_LOCK.read(program) else { return Outcome::Lifted };
    if lock != 0 {
        return Outcome::Lifted;
    }
    let Some(loc1_ptr) = layout::BINDS19_PROG_LOC1.read_ptr(program) else { return Outcome::Lifted };
    let Some(loc1) = mem::read::<u32>(loc1_ptr, 0) else { return Outcome::Lifted };
    let Some(loc2_ptr) = layout::BINDS19_PROG_LOC2.read_ptr(program) else { return Outcome::Lifted };
    let Some(loc2) = mem::read::<u32>(loc2_ptr, 0) else { return Outcome::Lifted };

    let Some(plan1) = binds::prepare_block_binds(locs, obj.wrapping_add(layout::BINDS19_BLOCK1_OFF), context, loc1, 0)
    else {
        return Outcome::Lifted;
    };
    let Some(plan2) = binds::prepare_block_binds(locs, obj.wrapping_add(layout::BINDS19_BLOCK2_OFF), context, loc2, 0)
    else {
        return Outcome::Lifted;
    };
    let plan3 = if index != -1 {
        let Some(kind) = layout::BINDS19_PROG_KIND.read(program) else { return Outcome::Lifted };
        let loc3_off = if kind < 2 { 0 } else { 0x10 };
        let Some(loc3) = mem::read::<u32>(loc2_ptr, loc3_off) else { return Outcome::Lifted };
        let block3 = obj
            .wrapping_add(layout::BINDS19_BLOCK3_BASE_OFF)
            .wrapping_add(i64::from(index).cast_unsigned().wrapping_mul(layout::BINDS19_BLOCK3_STRIDE));
        let Some(plan) = binds::prepare_block_binds(locs, block3, context, loc3, 0) else {
            return Outcome::Lifted;
        };
        Some(plan)
    } else {
        None
    };

    binds::apply_block_binds(b, l, &plan1);
    binds::apply_block_binds(b, l, &plan2);
    if let Some(plan) = &plan3 {
        binds::apply_block_binds(b, l, plan);
    }
    Outcome::Done { x0: None }
}

#[cfg(test)]
mod tests {
    use guest::GuestCtx;
    use host_sys::fake;
    use host_sys::gfx_engine::{MKWVK_ENG_STORAGE, MKWVK_ENG_UNIFORM, MkwVkEngListDesc, MkwVkEngRange};

    use super::*;
    use crate::mem;
    use crate::trace::{Call, Trace};

    const GETTER_FIXED: u64 = 0x8000_1000;
    const GETTER_FIELD: u64 = 0x8000_2000;
    const UNIFORM_BIND: u64 = 0x8000_3000;
    const STORAGE_BIND: u64 = 0x8000_4000;

    const DATA: u64 = 0x8a00_0000;
    const VTABLE_UBO: u64 = DATA;
    const VTABLE_SSBO: u64 = DATA + 0x100;
    const VTABLE_BAD: u64 = DATA + 0x200;
    const OBJ: u64 = DATA + 0x1000;
    const CONTEXT: u64 = DATA + 0x5000;
    const CMD: u64 = DATA + 0x6000;
    const PROGRAM: u64 = DATA + 0x7000;
    const LOC1_PTR: u64 = DATA + 0x8000;
    const LOC2_PTR: u64 = DATA + 0x8100;

    struct TestLocs;
    impl Locations for TestLocs {
        fn func(&self, name: &str) -> Option<u64> {
            match name {
                "render.blockAlignFixed" => Some(GETTER_FIXED),
                "render.blockAlignField" => Some(GETTER_FIELD),
                "render.uniformBlockBind" => Some(UNIFORM_BIND),
                "render.storageBlockBind" => Some(STORAGE_BIND),
                _ => None,
            }
        }
    }

    fn init_block(addr: u64, vtable: u64, base: u64, size: u32, align: u32) {
        assert!(mem::write(addr, 0, vtable));
        assert!(mem::write(addr, 0x40, size));
        assert!(mem::write(addr, 0x48, 2u16));
        assert!(mem::write(addr, 0x4a, 0x10u8));
        assert!(mem::write(addr, 0x80, base));
        assert!(mem::write(addr, 0x88, align));
    }

    fn setup(kind: u32, index: i32) -> (std::sync::MutexGuard<'static, ()>, Trace, ListId, guest::Ctx) {
        let guard = crate::objects::test_lock();
        fake::reset();
        fake::map(DATA, 0x9000);
        assert!(mem::write(VTABLE_UBO, 0x28, GETTER_FIXED));
        assert!(mem::write(VTABLE_UBO, 0x50, UNIFORM_BIND));
        assert!(mem::write(VTABLE_SSBO, 0x28, GETTER_FIELD));
        assert!(mem::write(VTABLE_SSBO, 0x50, STORAGE_BIND));
        assert!(mem::write(VTABLE_BAD, 0x28, 0xdead_beefu64));
        assert!(mem::write(VTABLE_BAD, 0x50, UNIFORM_BIND));

        assert!(mem::write(CONTEXT, 0xd8, CMD));
        assert!(mem::write(PROGRAM, 0x14, 0u32));
        assert!(mem::write(PROGRAM, 0x50, LOC1_PTR));
        assert!(mem::write(PROGRAM, 0x58, kind));
        assert!(mem::write(PROGRAM, 0x60, LOC2_PTR));
        assert!(mem::write(LOC1_PTR, 0, 0xfd00_0001u32));
        assert!(mem::write(LOC2_PTR, 0, 0xfd00_0002u32));
        assert!(mem::write(LOC2_PTR, 0x10, 0xfd00_0003u32));

        init_block(OBJ + 0x2a98, VTABLE_UBO, 0x1_0000_0000, 0x80, 0x100);
        init_block(OBJ + 0x2b20, VTABLE_SSBO, 0x2_0000_0000, 0x60, 0x40);
        init_block(OBJ + 0x2bb0 + 0x90, VTABLE_SSBO, 0x3_0000_0000, 0x40, 0x80);

        let t = Trace::new();
        let l = t.list_begin(&MkwVkEngListDesc::default());
        let mut raw = guest::Ctx::zeroed();
        raw.x[0] = OBJ;
        raw.x[1] = CONTEXT;
        raw.x[2] = PROGRAM;
        raw.x[3] = u64::from(index.cast_unsigned());
        (guard, t, l, raw)
    }

    #[test]
    fn binds_all_three_blocks_with_kind_offset() {
        let (_g, t, l, mut raw) = setup(2, 1);
        let out = apply(&mut GuestCtx::new(&mut raw), &t, l, &TestLocs);
        assert_eq!(out, Outcome::Done { x0: None });
        assert_eq!(mem::read::<u8>(CMD, 0x10), Some(1));
        assert_eq!(
            t.calls(),
            vec![
                Call::ListBegin { desc: MkwVkEngListDesc::default(), list: l },
                Call::BindBuffers {
                    list: l,
                    kind: MKWVK_ENG_UNIFORM,
                    stage: 5,
                    first: 1,
                    ranges: vec![MkwVkEngRange { address: 0x1_0000_0200, size: 0x80 }],
                },
                Call::BindBuffers {
                    list: l,
                    kind: MKWVK_ENG_STORAGE,
                    stage: 5,
                    first: 2,
                    ranges: vec![MkwVkEngRange { address: 0x2_0000_0100, size: 0x60 }],
                },
                Call::BindBuffers {
                    list: l,
                    kind: MKWVK_ENG_STORAGE,
                    stage: 5,
                    first: 3,
                    ranges: vec![MkwVkEngRange { address: 0x3_0000_0100, size: 0x40 }],
                },
            ]
        );
    }

    #[test]
    fn minus_one_index_skips_third_block() {
        let (_g, t, l, mut raw) = setup(0, -1);
        assert_eq!(apply(&mut GuestCtx::new(&mut raw), &t, l, &TestLocs), Outcome::Done { x0: None });
        assert_eq!(t.calls().len(), 3);
    }

    #[test]
    fn atomic_lift_on_later_block_writes_nothing() {
        let (_g, t, l, mut raw) = setup(0, 1);
        assert!(mem::write(OBJ + 0x2b20, 0, VTABLE_BAD));
        assert_eq!(apply(&mut GuestCtx::new(&mut raw), &t, l, &TestLocs), Outcome::Lifted);
        assert_eq!(mem::read::<u8>(CMD, 0x10), Some(0));
        assert_eq!(t.calls(), vec![Call::ListBegin { desc: MkwVkEngListDesc::default(), list: l }]);
    }
}
