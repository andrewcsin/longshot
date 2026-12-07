//! List-gated `jump` call-site callbacks for `0x8067d890` (`nvnF169_8067d890`).
//!
//! Only the 4 compute/NVN `blr` sites inside `0x8067d890` (`DispatchCompute` ×3, `Barrier` ×1) are hooked:
//! - `compute.f169.s0` (`0x8067da58`, offset `0x1c8` -> `0x1cc`): `DispatchCompute` pass 0
//! - `compute.f169.s1` (`0x8067da70`, offset `0x1e0` -> `0x1e4`): `Barrier(0x21)` pass 0
//! - `compute.f169.s2` (`0x8067de00`, offset `0x570` -> `0x574`): `DispatchCompute` pass 1
//! - `compute.f169.s3` (`0x8067debc`, offset `0x62c` -> `0x630`): `DispatchCompute` pass 2 (`1x1x1`)
//!
//! When `x0` (the command buffer) is an `"ELST"` list (`objects::list_of(g, cmd)` returns `Some(l)`), the call runs
//! on [`Backend`] and the `jump` skips the `blr`. On graphics fallback (`+0x37b1 != 1`) or the initial L90 graphics
//! `Barrier` (`0x8067d934`), `list_of` is `None` and the lifted NVN `blr` executes untouched.

use game_sites::SiteCx;
use guest::GuestCtx;

use crate::compute::helpers::call;
use crate::engine::{Backend, Port};

static S0_PORT: Port = Port::new("compute.f169.s0");
static S1_PORT: Port = Port::new("compute.f169.s1");
static S2_PORT: Port = Port::new("compute.f169.s2");
static S3_PORT: Port = Port::new("compute.f169.s3");

/// Computes `(n > 0 ? n - 1 : n + 0x1e) >> 5 + 1` as `0x8067da38..0x8067da50` and `0x8067dde8..0x8067ddfc`.
#[must_use]
pub const fn workgroup_count(n: i32) -> u32 {
    let adj = if n > 0 { n.wrapping_sub(1) } else { n.wrapping_add(0x1e) };
    (adj >> 5).wrapping_add(1).cast_unsigned()
}

/// List-gated handler for `compute.f169.s0` (`0x8067da58`, `DispatchCompute`).
pub fn s0(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
    call::dispatch_compute_on(g, b)
}

/// List-gated handler for `compute.f169.s1` (`0x8067da70`, `Barrier`).
pub fn s1(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
    call::barrier_on(g, b)
}

/// List-gated handler for `compute.f169.s2` (`0x8067de00`, `DispatchCompute`).
pub fn s2(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
    call::dispatch_compute_on(g, b)
}

/// List-gated handler for `compute.f169.s3` (`0x8067debc`, `DispatchCompute`).
pub fn s3(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
    call::dispatch_compute_on(g, b)
}

/// Site callback for `compute.f169.s0` (`0x8067da58`, `at = "jump"`).
pub fn on_s0(cx: &mut SiteCx<'_, '_>) -> i32 {
    let Some(b) = S0_PORT.backend() else { return 0 };
    s0(cx.guest(), b)
}

/// Site callback for `compute.f169.s1` (`0x8067da70`, `at = "jump"`).
pub fn on_s1(cx: &mut SiteCx<'_, '_>) -> i32 {
    let Some(b) = S1_PORT.backend() else { return 0 };
    s1(cx.guest(), b)
}

/// Site callback for `compute.f169.s2` (`0x8067de00`, `at = "jump"`).
pub fn on_s2(cx: &mut SiteCx<'_, '_>) -> i32 {
    let Some(b) = S2_PORT.backend() else { return 0 };
    s2(cx.guest(), b)
}

/// Site callback for `compute.f169.s3` (`0x8067debc`, `at = "jump"`).
pub fn on_s3(cx: &mut SiteCx<'_, '_>) -> i32 {
    let Some(b) = S3_PORT.backend() else { return 0 };
    s3(cx.guest(), b)
}

#[cfg(test)]
mod tests {
    use guest::GuestCtx;
    use host_sys::fake;
    use host_sys::gfx_engine::MkwVkEngListDesc;

    use super::*;
    use crate::engine::{self, ListId};
    use crate::layout::compute_f169 as layout;
    use crate::trace::{Call, Trace};
    use crate::{mem, objects};

    const DATA: u64 = 0x8d00_0000;
    const CMD: u64 = DATA;
    const OTHER_CMD: u64 = DATA + 0x200;

    fn setup() -> (std::sync::MutexGuard<'static, ()>, Trace, ListId) {
        let guard = objects::test_lock();
        fake::reset();
        objects::reset_for_test();
        fake::map(DATA, 0x1000);
        assert!(mem::write(CMD, 0, 0x4244_4d43u32)); // "CMDB"
        assert!(mem::write(OTHER_CMD, 0, 0x4244_4d43u32));
        let t = Trace::new();
        let l = t.list_begin(&MkwVkEngListDesc::default());
        (guard, t, l)
    }

    #[test]
    fn gate_leaves_nvn_lists() {
        let (_g, t, _l) = setup();
        let mut raw = guest::Ctx::zeroed();
        raw.x[0] = CMD;
        raw.x[1] = 4;
        raw.x[2] = 1;
        raw.x[3] = 1;

        assert_eq!(s0(&mut GuestCtx::new(&mut raw), &t), 0);
        raw.x[1] = u64::from(layout::PASS0_BARRIER_FLAGS);
        assert_eq!(s1(&mut GuestCtx::new(&mut raw), &t), 0);
        raw.x[1] = 8;
        assert_eq!(s2(&mut GuestCtx::new(&mut raw), &t), 0);
        raw.x[1] = 1;
        assert_eq!(s3(&mut GuestCtx::new(&mut raw), &t), 0);

        assert_eq!(mem::read::<u32>(CMD, 0), Some(0x4244_4d43));
        assert_eq!(t.calls().len(), 1);
    }

    #[test]
    fn engine_list_routes_all_four_sites() {
        let (_g, t, l) = setup();
        objects::mark_list(&mut GuestCtx::new(&mut guest::Ctx::zeroed()), CMD, l);

        let mut raw = guest::Ctx::zeroed();
        raw.x[0] = CMD;

        let x0 = workgroup_count(63); // 2
        raw.x[1] = u64::from(x0);
        raw.x[2] = 1;
        raw.x[3] = 1;
        assert_eq!(s0(&mut GuestCtx::new(&mut raw), &t), 1);

        raw.x[1] = u64::from(layout::PASS0_BARRIER_FLAGS);
        assert_eq!(s1(&mut GuestCtx::new(&mut raw), &t), 1);

        let x1 = workgroup_count(65); // 3
        raw.x[1] = u64::from(x1);
        raw.x[2] = 1;
        raw.x[3] = 1;
        assert_eq!(s2(&mut GuestCtx::new(&mut raw), &t), 1);

        raw.x[1] = 1;
        raw.x[2] = 1;
        raw.x[3] = 1;
        assert_eq!(s3(&mut GuestCtx::new(&mut raw), &t), 1);

        // Unmarked graphics CB stays lifted even while engine list is live.
        raw.x[0] = OTHER_CMD;
        raw.x[1] = u64::from(layout::GRAPHICS_BARRIER_BASE);
        assert_eq!(s1(&mut GuestCtx::new(&mut raw), &t), 0);

        let calls = t.calls();
        assert_eq!(calls, vec![
            Call::ListBegin { desc: MkwVkEngListDesc::default(), list: l },
            Call::Dispatch { list: l, x: 2, y: 1, z: 1 },
            Call::Barrier { list: l, flags: 0x21 },
            Call::Dispatch { list: l, x: 3, y: 1, z: 1 },
            Call::Dispatch { list: l, x: 1, y: 1, z: 1 },
        ]);
    }

    #[test]
    fn workgroup_count_matches_arm64() {
        assert_eq!(workgroup_count(0), 1);
        assert_eq!(workgroup_count(1), 1);
        assert_eq!(workgroup_count(32), 1);
        assert_eq!(workgroup_count(33), 2);
        assert_eq!(workgroup_count(-1), 1);
        assert_eq!(workgroup_count(-31), 0);
    }

    #[test]
    fn sites_registered_in_compute_table() {
        use game_sites::{Handler, SiteId};

        let (_g, t, l) = setup();
        objects::mark_list(&mut GuestCtx::new(&mut guest::Ctx::zeroed()), CMD, l);
        let mut raw = guest::Ctx::zeroed();
        raw.x[0] = CMD;
        raw.x[1] = 2;
        raw.x[2] = 1;
        raw.x[3] = 1;
        engine::with_backend(&t, || {
            for (name, f) in [
                ("compute.f169.s0", on_s0 as fn(&mut SiteCx<'_, '_>) -> i32),
                ("compute.f169.s1", on_s1),
                ("compute.f169.s2", on_s2),
                ("compute.f169.s3", on_s3),
            ] {
                assert!(
                    crate::compute::SITES.iter().any(|&(n, p)| n == name && p as usize == f as usize),
                    "missing {name}"
                );
                let site = SiteId::by_name(name).unwrap_or_else(|| panic!("missing SiteId {name}"));
                assert_eq!(Handler::Fn(f).run_for_test(site, &mut raw), 1);
            }
        });
        assert_eq!(layout::FN_ADDR, 0x8067_d890);
        assert_eq!(layout::S0_DISPATCH_0_ADDR, 0x8067_da58);
        assert_eq!(layout::S1_BARRIER_0_ADDR, 0x8067_da70);
        assert_eq!(layout::S2_DISPATCH_1_ADDR, 0x8067_de00);
        assert_eq!(layout::S3_DISPATCH_2_ADDR, 0x8067_debc);
        assert_eq!(t.calls().len(), 5);
    }
}
