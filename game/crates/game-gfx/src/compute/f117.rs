//! List-gated `jump` call-site callbacks for `0x8067e030` (`nvnF117_8067e030`).
//!
//! All 3 NVN `blr` sites inside `0x8067e030` (`DispatchCompute` ×2, `Barrier` ×1) are hooked:
//! - `compute.f117.s0` (`0x8067e124`, offset `0xf4` -> `0xf8`): `DispatchCompute` pass 0
//! - `compute.f117.s1` (`0x8067e160`, offset `0x130` -> `0x134`): conditional `Barrier` (`0x11` or `0x111`)
//! - `compute.f117.s2` (`0x8067e208`, offset `0x1d8` -> `0x1dc`): `DispatchCompute` pass 1 (`1x1x1`)
//!
//! When `x0` (the command buffer) is an `"ELST"` list (`objects::list_of(g, cmd)` returns `Some(l)`), the call runs
//! on [`Backend`] and the `jump` skips the `blr`. This handles both standalone compute (`+8 >> 16 & 1 != 0`, where
//! `0x834bbd40` `SignalEvent` on graphics `param_2` passes through to NVN) and Site 38 (`0x802740c0` passing its
//! compute DL `local_2c0`). On graphics fallback (`+8 >> 16 & 1 == 0` with NVN CB), `list_of` is `None` and the
//! lifted NVN `blr` executes untouched.

use game_sites::SiteCx;
use guest::GuestCtx;

use crate::compute::helpers::call;
use crate::engine::{Backend, Port};

static S0_PORT: Port = Port::new("compute.f117.s0");
static S1_PORT: Port = Port::new("compute.f117.s1");
static S2_PORT: Port = Port::new("compute.f117.s2");

/// List-gated handler for `compute.f117.s0` (`0x8067e124`, `DispatchCompute`).
pub fn s0(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
    call::dispatch_compute_on(g, b)
}

/// List-gated handler for `compute.f117.s1` (`0x8067e160`, `Barrier`).
pub fn s1(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
    call::barrier_on(g, b)
}

/// List-gated handler for `compute.f117.s2` (`0x8067e208`, `DispatchCompute`).
pub fn s2(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
    call::dispatch_compute_on(g, b)
}

/// Site callback for `compute.f117.s0` (`0x8067e124`, `at = "jump"`).
pub fn on_s0(cx: &mut SiteCx<'_, '_>) -> i32 {
    let Some(b) = S0_PORT.backend() else { return 0 };
    s0(cx.guest(), b)
}

/// Site callback for `compute.f117.s1` (`0x8067e160`, `at = "jump"`).
pub fn on_s1(cx: &mut SiteCx<'_, '_>) -> i32 {
    let Some(b) = S1_PORT.backend() else { return 0 };
    s1(cx.guest(), b)
}

/// Site callback for `compute.f117.s2` (`0x8067e208`, `at = "jump"`).
pub fn on_s2(cx: &mut SiteCx<'_, '_>) -> i32 {
    let Some(b) = S2_PORT.backend() else { return 0 };
    s2(cx.guest(), b)
}

#[cfg(test)]
mod tests {
    use guest::GuestCtx;
    use host_sys::fake;
    use host_sys::gfx_engine::MkwVkEngListDesc;

    use super::*;
    use crate::engine::{self, ListId};
    use crate::layout::compute_f117 as layout;
    use crate::trace::{Call, Trace};
    use crate::{mem, objects};

    const DATA: u64 = 0x8e00_0000;
    const CMD: u64 = DATA;
    const GRAPHICS_CMD: u64 = DATA + 0x200;

    fn setup() -> (std::sync::MutexGuard<'static, ()>, Trace, ListId) {
        let guard = objects::test_lock();
        fake::reset();
        objects::reset_for_test();
        fake::map(DATA, 0x1000);
        assert!(mem::write(CMD, 0, 0x4244_4d43u32)); // "CMDB"
        assert!(mem::write(GRAPHICS_CMD, 0, 0x4244_4d43u32));
        let t = Trace::new();
        let l = t.list_begin(&MkwVkEngListDesc::default());
        (guard, t, l)
    }

    #[test]
    fn gate_leaves_nvn_lists() {
        let (_g, t, _l) = setup();
        let mut raw = guest::Ctx::zeroed();
        raw.x[0] = GRAPHICS_CMD;
        raw.x[1] = 16;
        raw.x[2] = 8;
        raw.x[3] = 1;

        assert_eq!(s0(&mut GuestCtx::new(&mut raw), &t), 0);
        raw.x[1] = u64::from(layout::BARRIER_FLAGS_BASE);
        assert_eq!(s1(&mut GuestCtx::new(&mut raw), &t), 0);
        raw.x[1] = 1;
        raw.x[2] = 1;
        assert_eq!(s2(&mut GuestCtx::new(&mut raw), &t), 0);

        assert_eq!(mem::read::<u32>(GRAPHICS_CMD, 0), Some(0x4244_4d43));
        assert_eq!(t.calls().len(), 1);
    }

    #[test]
    fn engine_list_routes_all_three_sites() {
        let (_g, t, l) = setup();
        objects::mark_list(&mut GuestCtx::new(&mut guest::Ctx::zeroed()), CMD, l);

        let mut raw = guest::Ctx::zeroed();
        raw.x[0] = CMD;
        raw.x[1] = 12;
        raw.x[2] = 5;
        raw.x[3] = 1;
        assert_eq!(s0(&mut GuestCtx::new(&mut raw), &t), 1);

        raw.x[1] = u64::from(layout::BARRIER_FLAGS_EXT);
        assert_eq!(s1(&mut GuestCtx::new(&mut raw), &t), 1);

        raw.x[1] = 1;
        raw.x[2] = 1;
        raw.x[3] = 1;
        assert_eq!(s2(&mut GuestCtx::new(&mut raw), &t), 1);

        // Graphics CB remains untouched even when an engine list is active.
        raw.x[0] = GRAPHICS_CMD;
        raw.x[1] = 4;
        assert_eq!(s0(&mut GuestCtx::new(&mut raw), &t), 0);

        assert_eq!(t.calls(), vec![
            Call::ListBegin { desc: MkwVkEngListDesc::default(), list: l },
            Call::Dispatch { list: l, x: 12, y: 5, z: 1 },
            Call::Barrier { list: l, flags: 0x111 },
            Call::Dispatch { list: l, x: 1, y: 1, z: 1 },
        ]);
    }

    #[test]
    fn sites_registered_in_compute_table() {
        use game_sites::{Handler, SiteId};

        let (_g, t, l) = setup();
        objects::mark_list(&mut GuestCtx::new(&mut guest::Ctx::zeroed()), CMD, l);
        let mut raw = guest::Ctx::zeroed();
        raw.x[0] = CMD;
        raw.x[1] = 3;
        raw.x[2] = 2;
        raw.x[3] = 1;
        engine::with_backend(&t, || {
            for (name, f) in [
                ("compute.f117.s0", on_s0 as fn(&mut SiteCx<'_, '_>) -> i32),
                ("compute.f117.s1", on_s1),
                ("compute.f117.s2", on_s2),
            ] {
                assert!(
                    crate::compute::SITES.iter().any(|&(n, p)| n == name && p as usize == f as usize),
                    "missing {name}"
                );
                let site = SiteId::by_name(name).unwrap_or_else(|| panic!("missing SiteId {name}"));
                assert_eq!(Handler::Fn(f).run_for_test(site, &mut raw), 1);
            }
        });
        assert_eq!(layout::FN_ADDR, 0x8067_e030);
        assert_eq!(layout::S0_DISPATCH_0_ADDR, 0x8067_e124);
        assert_eq!(layout::S1_BARRIER_0_ADDR, 0x8067_e160);
        assert_eq!(layout::S2_DISPATCH_1_ADDR, 0x8067_e208);
        assert_eq!(t.calls().len(), 4);
    }
}
