//! List-gated `jump` callbacks for `0x802740c0` (`f86`, Site 38).
//!
//! Covers all compute-region command-buffer NVN `blr` call sites in `0x802740c0`:
//! - `compute.f86.s0` (`0x802742ec`, `SignalEvent` on `puVar17+0xd8`, kept on NVN when graphics)
//! - `compute.f86.s1` (`0x8027438c`, `WaitEvent` on `local_1e8`)
//! - `compute.f86.s2` (`0x8027464c`, `Barrier` on `puVar17+0xd8`, kept on NVN when graphics)
//!
//! Graphics-only shading-rate calls (`0x802748d8`, `0x80274904`) stay on NVN; `0x8067e030` is owned separately.

use game_sites::SiteCx;
use guest::GuestCtx;

use crate::compute::helpers::call;
use crate::engine::Backend;

/// `0x802742ec` (`compute.f86.s0`): `nvnCommandBufferSignalEvent` on `puVar17 + 0xd8`.
pub fn on_s0(cx: &mut SiteCx<'_, '_>) -> i32 {
    call::event_signal(cx)
}

/// Inner handler for [`on_s0`] testable on [`crate::trace::Trace`].
pub fn s0_on(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
    call::event_signal_on(g, b)
}

/// `0x8027438c` (`compute.f86.s1`): `nvnCommandBufferWaitEvent` on `local_1e8 + 0xd8`.
pub fn on_s1(cx: &mut SiteCx<'_, '_>) -> i32 {
    call::event_wait(cx)
}

/// Inner handler for [`on_s1`] testable on [`crate::trace::Trace`].
pub fn s1_on(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
    call::event_wait_on(g, b)
}

/// `0x8027464c` (`compute.f86.s2`): `nvnCommandBufferBarrier` on `puVar17 + 0xd8`.
pub fn on_s2(cx: &mut SiteCx<'_, '_>) -> i32 {
    call::barrier(cx)
}

/// Inner handler for [`on_s2`] testable on [`crate::trace::Trace`].
pub fn s2_on(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
    call::barrier_on(g, b)
}

#[cfg(test)]
mod tests {
    use guest::GuestCtx;
    use host_sys::fake;
    use host_sys::gfx_engine::{MkwVkEngEvent, MkwVkEngListDesc};

    use super::*;
    use crate::engine::ListId;
    use crate::objects;
    use crate::trace::{Call, Trace};

    const DATA: u64 = 0x8f00_0000;
    const ENG_CMD: u64 = DATA + 0x100;
    const NVN_CMD: u64 = DATA + 0x200;
    const EVENT: u64 = DATA + 0x400;

    fn setup() -> (std::sync::MutexGuard<'static, ()>, Trace, ListId) {
        let guard = objects::test_lock();
        fake::reset();
        objects::reset_for_test();
        fake::map(DATA, 0x1000);
        let t = Trace::new();
        let l = t.list_begin(&MkwVkEngListDesc::default());
        let mut raw = guest::Ctx::zeroed();
        let mut g = GuestCtx::new(&mut raw);
        objects::mark_list(&mut g, ENG_CMD, l);
        objects::clear_list(&mut g, NVN_CMD);
        (guard, t, l)
    }

    #[test]
    fn f86_sites_route_engine_lists() {
        let (_g, t, l) = setup();
        let mut raw = guest::Ctx::zeroed();

        raw.x[0] = ENG_CMD;
        raw.x[1] = EVENT;
        raw.x[2] = 0;
        raw.x[5] = 77;
        assert_eq!(s0_on(&mut GuestCtx::new(&mut raw), &t), 1);

        raw.x[1] = EVENT + 0x48;
        raw.x[2] = 0;
        raw.x[3] = 78;
        assert_eq!(s1_on(&mut GuestCtx::new(&mut raw), &t), 1);

        raw.x[1] = 0x112;
        assert_eq!(s2_on(&mut GuestCtx::new(&mut raw), &t), 1);

        let calls = t.calls();
        assert!(calls.contains(&Call::EventSignal {
            list: l,
            event: MkwVkEngEvent { address: EVENT, value: 77, mode: 0 },
        }));
        assert!(calls.contains(&Call::EventWait {
            list: l,
            event: MkwVkEngEvent { address: EVENT + 0x48, value: 78, mode: 0 },
        }));
        assert!(calls.contains(&Call::Barrier { list: l, flags: 0x112 }));
    }

    #[test]
    fn gate_leaves_nvn_lists() {
        let (_g, t, _l) = setup();
        let before = t.calls().len();
        let mut raw = guest::Ctx::zeroed();
        raw.x[0] = NVN_CMD;
        raw.x[1] = EVENT;
        raw.x[5] = 1;
        assert_eq!(s0_on(&mut GuestCtx::new(&mut raw), &t), 0);
        raw.x[3] = 2;
        assert_eq!(s1_on(&mut GuestCtx::new(&mut raw), &t), 0);
        raw.x[1] = 0x12;
        assert_eq!(s2_on(&mut GuestCtx::new(&mut raw), &t), 0);

        assert_eq!(t.calls().len(), before, "NVN command buffers must leave Backend untouched: {:?}", t.calls());
    }
}
