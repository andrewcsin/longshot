//! List-gated `jump` callbacks for `0x80664d00` (`f203`, Site 37) and its callee `0x80295f30` (`f117`).
//!
//! Covers every static command-buffer `blr` in both functions:
//! - `0x80664d00`: `compute.f203.s0` (`0x80664f10`, `SignalEvent` on `param_2+0xd8`, kept on NVN when graphics),
//!   `compute.f203.s1` (`0x80664f8c`, `WaitEvent` on `local_1d8`), `compute.f203.s2` (`0x80665064`, `SignalEvent` on
//!   `local_1d8`).
//! - `0x80295f30`: `compute.f203.h0` (`0x80295ff4`, `DispatchCompute`), `compute.f203.h1` (`0x80296014`, `Barrier`),
//!   `compute.f203.h2` (`0x802961b0`, `DispatchCompute`), `compute.f203.h3` (`0x802961d0`, vtable `+0x58`
//!   `0x834bc040` barrier helper).

use game_sites::SiteCx;
use guest::GuestCtx;

use crate::binds::Outcome;
use crate::compute::helpers::call;
use crate::engine::{Backend, ListId, Port};
use crate::layout::binds as binds_layout;
use crate::layout::compute_f203 as layout;
use crate::objects;

static VTABLE_BARRIER_PORT: Port = Port::new("compute.f203.h3");

/// `0x80664f10` (`compute.f203.s0`): `nvnCommandBufferSignalEvent` on `param_2 + 0xd8`.
pub fn on_s0(cx: &mut SiteCx<'_, '_>) -> i32 {
    call::event_signal(cx)
}

/// Inner handler for [`on_s0`] testable on [`crate::trace::Trace`].
pub fn s0_on(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
    call::event_signal_on(g, b)
}

/// `0x80664f8c` (`compute.f203.s1`): `nvnCommandBufferWaitEvent` on `local_1d8 + 0xd8`.
pub fn on_s1(cx: &mut SiteCx<'_, '_>) -> i32 {
    call::event_wait(cx)
}

/// Inner handler for [`on_s1`] testable on [`crate::trace::Trace`].
pub fn s1_on(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
    call::event_wait_on(g, b)
}

/// `0x80665064` (`compute.f203.s2`): `nvnCommandBufferSignalEvent` on `local_1d8 + 0xd8`.
pub fn on_s2(cx: &mut SiteCx<'_, '_>) -> i32 {
    call::event_signal(cx)
}

/// Inner handler for [`on_s2`] testable on [`crate::trace::Trace`].
pub fn s2_on(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
    call::event_signal_on(g, b)
}

/// `0x80295ff4` (`compute.f203.h0`): `nvnCommandBufferDispatchCompute(cmd, 1, 1, 1)`.
pub fn on_h0(cx: &mut SiteCx<'_, '_>) -> i32 {
    call::dispatch_compute(cx)
}

/// Inner handler for [`on_h0`] testable on [`crate::trace::Trace`].
pub fn h0_on(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
    call::dispatch_compute_on(g, b)
}

/// `0x80296014` (`compute.f203.h1`): `nvnCommandBufferBarrier(cmd, 0x21)`.
pub fn on_h1(cx: &mut SiteCx<'_, '_>) -> i32 {
    call::barrier(cx)
}

/// Inner handler for [`on_h1`] testable on [`crate::trace::Trace`].
pub fn h1_on(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
    call::barrier_on(g, b)
}

/// `0x802961b0` (`compute.f203.h2`): `nvnCommandBufferDispatchCompute(cmd, groups_x, 1, 1)`.
pub fn on_h2(cx: &mut SiteCx<'_, '_>) -> i32 {
    call::dispatch_compute(cx)
}

/// Inner handler for [`on_h2`] testable on [`crate::trace::Trace`].
pub fn h2_on(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
    call::dispatch_compute_on(g, b)
}

/// `0x802961d0` (`compute.f203.h3`): vtable `+0x58` call to `0x834bc040(obj, ctx, flags_ptr)`.
pub fn on_h3(cx: &mut SiteCx<'_, '_>) -> i32 {
    let Some(b) = VTABLE_BARRIER_PORT.backend() else { return 0 };
    h3_on(cx.guest(), b)
}

/// Inner handler for [`on_h3`] gating on `*(ctx + 0xd8)` before delegating to [`vtable_barrier`].
pub fn h3_on(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
    let context = g.x(layout::VTABLE_BARRIER_CTX_REG);
    let Some(cmd) = binds_layout::CONTEXT_CMD.read(context) else { return 0 };
    let Some(l) = objects::list_of(g, cmd) else { return 0 };
    match vtable_barrier(g, b, l) {
        Outcome::Done { .. } => 1,
        Outcome::Lifted => 0,
    }
}

/// Port of `0x834bc040(obj, ctx, flags_ptr)` (called at `0x802961d0`).
pub fn vtable_barrier(g: &mut GuestCtx<'_>, b: &dyn Backend, l: ListId) -> Outcome {
    let obj = g.x(layout::VTABLE_BARRIER_OBJ_REG);
    let Some(guard) = layout::VTABLE_BARRIER_GUARD.read(obj) else { return Outcome::Lifted };
    if guard == 0 {
        return Outcome::Done { x0: None };
    }
    let context = g.x(layout::VTABLE_BARRIER_CTX_REG);
    if binds_layout::CONTEXT_CMD.read_ptr(context).is_none() {
        return Outcome::Lifted;
    }
    let flags_ptr = g.x(layout::VTABLE_BARRIER_FLAGS_PTR_REG);
    let Some(word) = layout::VTABLE_BARRIER_WORD.read(flags_ptr) else { return Outcome::Lifted };
    let bit0 = word & 1;
    let flags = if (word & 2) != 0 {
        layout::VTABLE_BARRIER_FLAGS_BIT1_BASE | bit0
    } else if bit0 != 0 {
        layout::VTABLE_BARRIER_FLAGS_BIT0
    } else {
        0
    };
    b.barrier(l, flags);
    Outcome::Done { x0: None }
}

#[cfg(test)]
mod tests {
    use guest::GuestCtx;
    use host_sys::fake;
    use host_sys::gfx_engine::{MkwVkEngEvent, MkwVkEngListDesc};

    use super::*;
    use crate::{mem, objects};
    use crate::trace::{Call, Trace};

    const DATA: u64 = 0x8d00_0000;
    const ENG_CMD: u64 = DATA + 0x100;
    const NVN_CMD: u64 = DATA + 0x200;
    const ENG_CTX: u64 = DATA + 0x400;
    const NVN_CTX: u64 = DATA + 0x600;
    const OBJ: u64 = DATA + 0x800;
    const FLAGS_PTR: u64 = DATA + 0x900;
    const EVENT: u64 = DATA + 0xa00;

    fn setup() -> (std::sync::MutexGuard<'static, ()>, Trace, ListId) {
        let guard = objects::test_lock();
        fake::reset();
        objects::reset_for_test();
        fake::map(DATA, 0x2000);
        let t = Trace::new();
        let l = t.list_begin(&MkwVkEngListDesc::default());
        let mut raw = guest::Ctx::zeroed();
        let mut g = GuestCtx::new(&mut raw);
        objects::mark_list(&mut g, ENG_CMD, l);
        objects::clear_list(&mut g, NVN_CMD);
        assert!(mem::write(ENG_CTX, 0xd8, ENG_CMD));
        assert!(mem::write(NVN_CTX, 0xd8, NVN_CMD));
        assert!(mem::write(OBJ, 0x30, 0x1234_u64));
        (guard, t, l)
    }

    #[test]
    fn f203_sites_route_engine_lists() {
        let (_g, t, l) = setup();
        let mut raw = guest::Ctx::zeroed();

        raw.x[0] = ENG_CMD;
        raw.x[1] = EVENT;
        raw.x[2] = 0;
        raw.x[5] = 42;
        assert_eq!(s0_on(&mut GuestCtx::new(&mut raw), &t), 1);

        raw.x[1] = EVENT + 0x48;
        raw.x[2] = 0;
        raw.x[3] = 43;
        assert_eq!(s1_on(&mut GuestCtx::new(&mut raw), &t), 1);

        raw.x[1] = EVENT + 0x90;
        raw.x[2] = 0;
        raw.x[5] = 44;
        assert_eq!(s2_on(&mut GuestCtx::new(&mut raw), &t), 1);

        raw.x[1] = 1;
        raw.x[2] = 1;
        raw.x[3] = 1;
        assert_eq!(h0_on(&mut GuestCtx::new(&mut raw), &t), 1);

        raw.x[1] = 0x21;
        assert_eq!(h1_on(&mut GuestCtx::new(&mut raw), &t), 1);

        raw.x[1] = 7;
        raw.x[2] = 1;
        raw.x[3] = 1;
        assert_eq!(h2_on(&mut GuestCtx::new(&mut raw), &t), 1);

        for (word, want_flags) in [(1u32, 0x21u32), (2u32, 0x28u32), (3u32, 0x29u32), (0u32, 0u32)] {
            assert!(mem::write(FLAGS_PTR, 4, word));
            raw.x[0] = OBJ;
            raw.x[1] = ENG_CTX;
            raw.x[2] = FLAGS_PTR;
            assert_eq!(h3_on(&mut GuestCtx::new(&mut raw), &t), 1);
            assert!(t.calls().contains(&Call::Barrier { list: l, flags: want_flags }));
        }

        let before_guard_zero = t.calls().len();
        assert!(mem::write(OBJ, 0x30, 0u64));
        assert!(mem::write(FLAGS_PTR, 4, 1u32));
        raw.x[0] = OBJ;
        raw.x[1] = ENG_CTX;
        raw.x[2] = FLAGS_PTR;
        assert_eq!(h3_on(&mut GuestCtx::new(&mut raw), &t), 1);
        assert_eq!(t.calls().len(), before_guard_zero);

        let calls = t.calls();
        assert!(calls.contains(&Call::EventSignal {
            list: l,
            event: MkwVkEngEvent { address: EVENT, value: 42, mode: 0 },
        }));
        assert!(calls.contains(&Call::EventWait {
            list: l,
            event: MkwVkEngEvent { address: EVENT + 0x48, value: 43, mode: 0 },
        }));
        assert!(calls.contains(&Call::EventSignal {
            list: l,
            event: MkwVkEngEvent { address: EVENT + 0x90, value: 44, mode: 0 },
        }));
        assert!(calls.contains(&Call::Dispatch { list: l, x: 1, y: 1, z: 1 }));
        assert!(calls.contains(&Call::Barrier { list: l, flags: 0x21 }));
        assert!(calls.contains(&Call::Dispatch { list: l, x: 7, y: 1, z: 1 }));
    }

    #[test]
    fn gate_leaves_nvn_lists() {
        let (_g, t, _l) = setup();
        let before = t.calls().len();
        let mut raw = guest::Ctx::zeroed();
        raw.x[0] = NVN_CMD;
        raw.x[1] = EVENT;
        raw.x[5] = 9;
        assert_eq!(s0_on(&mut GuestCtx::new(&mut raw), &t), 0);
        raw.x[3] = 9;
        assert_eq!(s1_on(&mut GuestCtx::new(&mut raw), &t), 0);
        assert_eq!(s2_on(&mut GuestCtx::new(&mut raw), &t), 0);
        raw.x[1] = 1;
        raw.x[2] = 1;
        raw.x[3] = 1;
        assert_eq!(h0_on(&mut GuestCtx::new(&mut raw), &t), 0);
        raw.x[1] = 0x21;
        assert_eq!(h1_on(&mut GuestCtx::new(&mut raw), &t), 0);
        raw.x[1] = 3;
        raw.x[2] = 1;
        raw.x[3] = 1;
        assert_eq!(h2_on(&mut GuestCtx::new(&mut raw), &t), 0);

        assert!(mem::write(FLAGS_PTR, 4, 1u32));
        raw.x[0] = OBJ;
        raw.x[1] = NVN_CTX;
        raw.x[2] = FLAGS_PTR;
        assert_eq!(h3_on(&mut GuestCtx::new(&mut raw), &t), 0);

        assert_eq!(t.calls().len(), before, "NVN command buffers must leave Backend untouched: {:?}", t.calls());
    }
}
