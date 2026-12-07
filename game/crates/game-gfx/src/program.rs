//! Ported shader program bind helper (`0x802a1760`) on [`Backend`].

use guest::GuestCtx;
use host_sys::gfx_engine::{MKWVK_ENG_UNIFORM, MkwVkEngRange};

use crate::Locations;
use crate::binds::{self, Outcome};
use crate::engine::{Backend, ListId};
use crate::layout::binds as binds_layout;
use crate::layout::compute as compute_layout;
use crate::layout::helpers as layout;
use crate::mem;

/// Port of `0x802a1760` (`compute.programBind`: `x0` program, `x1` context), using global `Locations` when set or
/// `layout::helpers::PROGRAM_UNIFORM_DATA` otherwise.
pub fn bind(g: &mut GuestCtx<'_>, b: &dyn Backend, l: ListId) -> Outcome {
    struct FallbackLocs;
    impl Locations for FallbackLocs {
        fn func(&self, _name: &str) -> Option<u64> {
            None
        }
    }
    match crate::locations() {
        Some(locs) => bind_with_locs(g, b, l, locs),
        None => bind_with_locs(g, b, l, &FallbackLocs),
    }
}

/// Port of `0x802a1760` with explicit [`Locations`].
pub fn bind_with_locs(g: &mut GuestCtx<'_>, b: &dyn Backend, l: ListId, locs: &dyn Locations) -> Outcome {
    let program = g.x(layout::PROG_REG);
    let context = g.x(layout::PROG_CONTEXT_REG);

    let Some(lock) = layout::PROG_LOCK.read(program) else { return Outcome::Lifted };
    if lock != 0 {
        return Outcome::Lifted;
    }
    let Some(flags) = layout::PROG_FLAGS.read(program) else { return Outcome::Lifted };
    if (flags & 1) == 0 {
        return Outcome::Done { x0: None };
    }
    let Some(cmd) = binds_layout::CONTEXT_CMD.read(context) else { return Outcome::Lifted };
    let Some(rec_mode) = compute_layout::DL_REC_MODE.read(context) else { return Outcome::Lifted };
    let stages = if rec_mode == 1 { layout::PROG_STAGES_COMPUTE } else { layout::PROG_STAGES_ALL };
    let Some(has_ubo) = layout::PROG_HAS_UBO.read(program) else { return Outcome::Lifted };

    let ubo = if has_ubo != 0 {
        let Some(location) = layout::PROG_LOCATION.read(program) else { return Outcome::Lifted };
        if binds::slots(location).next().is_some() {
            let ubo_slot = locs.data("program.uniformData").unwrap_or(layout::PROGRAM_UNIFORM_DATA);
            let Some(ubo_obj) = mem::read_ptr(ubo_slot, 0) else { return Outcome::Lifted };
            let Some(addr) = layout::UBO_OBJ_ADDR.read(ubo_obj) else { return Outcome::Lifted };
            let Some(size) = layout::UBO_OBJ_SIZE.read(ubo_obj) else { return Outcome::Lifted };
            if mem::at(cmd, binds_layout::CMD_GUEST_FLAG.offset(), 1).is_none() {
                return Outcome::Lifted;
            }
            Some((location, addr, size))
        } else {
            None
        }
    } else {
        None
    };

    b.bind_program(l, program.wrapping_add(layout::PROG_NVN_OFFSET), stages);
    if let Some((location, addr, size)) = ubo {
        let range = [MkwVkEngRange { address: addr, size }];
        for (stage, slot) in binds::slots(location) {
            b.bind_buffers(l, MKWVK_ENG_UNIFORM, u32::from(stage), i32::from(slot).cast_unsigned(), &range);
        }
        let _ = binds_layout::CMD_GUEST_FLAG.write(cmd, 1);
    }
    Outcome::Done { x0: None }
}

#[cfg(test)]
mod tests {
    use guest::GuestCtx;
    use host_sys::fake;
    use host_sys::gfx_engine::{MKWVK_ENG_UNIFORM, MkwVkEngListDesc, MkwVkEngRange};

    use super::*;
    use crate::mem;
    use crate::trace::{Call, Trace};

    const DATA: u64 = 0x8900_0000;
    const PROGRAM: u64 = DATA;
    const CONTEXT: u64 = DATA + 0x1000;
    const CMD: u64 = DATA + 0x2000;
    const UBO_SLOT: u64 = DATA + 0x3000;
    const UBO_OBJ: u64 = DATA + 0x4000;

    struct TestLocs;
    impl Locations for TestLocs {
        fn func(&self, _name: &str) -> Option<u64> {
            None
        }

        fn data(&self, name: &str) -> Option<u64> {
            (name == "program.uniformData").then_some(UBO_SLOT)
        }
    }

    fn setup(rec_mode: u8, has_ubo: u32, location: u32) -> (std::sync::MutexGuard<'static, ()>, Trace, ListId, guest::Ctx) {
        let guard = crate::objects::test_lock();
        fake::reset();
        fake::map(DATA, 0x5000);
        assert!(mem::write(PROGRAM, 0x10, 0u32));
        assert!(mem::write(PROGRAM, 0x18, has_ubo));
        assert!(mem::write(PROGRAM, 0x1c, location));
        assert!(mem::write(PROGRAM, 0x20, 1u8));
        assert!(mem::write(CONTEXT, 0xd8, CMD));
        assert!(mem::write(CONTEXT, 0x183, rec_mode));
        assert!(mem::write(UBO_SLOT, 0, UBO_OBJ));
        assert!(mem::write(UBO_OBJ, 0x38, 0x180u64));
        assert!(mem::write(UBO_OBJ, 0x78, 0x2_0000_1000u64));
        let t = Trace::new();
        let l = t.list_begin(&MkwVkEngListDesc::default());
        let mut raw = guest::Ctx::zeroed();
        raw.x[0] = PROGRAM;
        raw.x[1] = CONTEXT;
        (guard, t, l, raw)
    }

    #[test]
    fn binds_compute_program_and_shared_ubo() {
        let (_g, t, l, mut raw) = setup(1, 1, 0xfd00_0004);
        let out = bind_with_locs(&mut GuestCtx::new(&mut raw), &t, l, &TestLocs);
        assert_eq!(out, Outcome::Done { x0: None });
        assert_eq!(mem::read::<u8>(CMD, 0x10), Some(1));
        assert_eq!(
            t.calls(),
            vec![
                Call::ListBegin { desc: MkwVkEngListDesc::default(), list: l },
                Call::BindProgram { list: l, program_object: PROGRAM + 0xc0, stages: 0x20 },
                Call::BindBuffers {
                    list: l,
                    kind: MKWVK_ENG_UNIFORM,
                    stage: 5,
                    first: 4,
                    ranges: vec![MkwVkEngRange { address: 0x2_0000_1000, size: 0x180 }],
                },
            ]
        );
    }

    #[test]
    fn binds_all_stages_without_ubo_when_flag_zero() {
        let (_g, t, l, mut raw) = setup(2, 0, 0xfd00_0004);
        let out = bind_with_locs(&mut GuestCtx::new(&mut raw), &t, l, &TestLocs);
        assert_eq!(out, Outcome::Done { x0: None });
        assert_eq!(mem::read::<u8>(CMD, 0x10), Some(0));
        assert_eq!(
            t.calls(),
            vec![
                Call::ListBegin { desc: MkwVkEngListDesc::default(), list: l },
                Call::BindProgram { list: l, program_object: PROGRAM + 0xc0, stages: 0xff },
            ]
        );
    }

    #[test]
    fn inactive_program_is_noop() {
        let (_g, t, l, mut raw) = setup(1, 1, 0xfd00_0004);
        assert!(mem::write(PROGRAM, 0x20, 0u8));
        let out = bind_with_locs(&mut GuestCtx::new(&mut raw), &t, l, &TestLocs);
        assert_eq!(out, Outcome::Done { x0: None });
        assert_eq!(t.calls(), vec![Call::ListBegin { desc: MkwVkEngListDesc::default(), list: l }]);
    }

    #[test]
    fn locked_or_unmapped_ubo_lifts_without_side_effects() {
        let (_g, t, l, mut raw) = setup(1, 1, 0xfd00_0004);
        assert!(mem::write(PROGRAM, 0x10, 1u32));
        assert_eq!(bind_with_locs(&mut GuestCtx::new(&mut raw), &t, l, &TestLocs), Outcome::Lifted);

        assert!(mem::write(PROGRAM, 0x10, 0u32));
        assert!(mem::write(UBO_SLOT, 0, 0u64));
        assert_eq!(bind_with_locs(&mut GuestCtx::new(&mut raw), &t, l, &TestLocs), Outcome::Lifted);
        assert_eq!(mem::read::<u8>(CMD, 0x10), Some(0));
        assert_eq!(t.calls(), vec![Call::ListBegin { desc: MkwVkEngListDesc::default(), list: l }]);
    }
}
